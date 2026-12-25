/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ERPS runtime: everything around the protocol core that a network operating system (NOS) needs.
 *
 * The runtime owns the rings and runs them: received frames, link and CCM events, timers, commands.
 * You connect it in three steps:
 *
 *   1. Fill in an erps_platform_t: abi = ERPS_PLATFORM_ABI, and at least the functions tx,
 *      set_port_state and flush_fdb.
 *   2. Create the runtime and choose who runs it:
 *
 *        a thread of its own      erps_rt_start(rt);                     ... erps_rt_stop(rt);
 *        a thread of yours        erps_rt_run(rt);                       returns after erps_rt_quit()
 *        your event loop          watch erps_rt_fd(rt); when readable:   erps_rt_process(rt);
 *        a separate process       int main(c, v) { return erps_main(c, v, &platform, ctx); }
 *
 *   3. Pass events in, from any thread: erps_rt_rx(), erps_rt_link(). Configure rings with commands
 *      (erps_rt_exec) or with structures (erps_rt_ring_apply). Both do the same.
 *
 * Threads. One thread at a time runs the state machines; it is called the ERPS thread below: the thread of
 * erps_rt_start(), or the one that is in erps_rt_run(), or the one that calls erps_rt_process(). Until one
 * of these begins it is the thread that called erps_rt_create(). After erps_rt_stop() it is the one that
 * called that, and after erps_rt_run() the one that it was before. So you may create the runtime,
 * create a thread for erps_rt_run() and configure rings at once: your calls are carried out in either
 * of the two threads, never in both. All functions of erps_platform_t are called there, except now()
 * and wakeup(). No lock of the runtime is held during these calls, so they may take locks of your own.
 * But everything else waits until they return, also the other rings and the CCM that the library sends.
 *
 *   Never wait, any thread:   erps_rt_rx, erps_rt_rx_pdu, erps_rt_link, erps_rt_sf, erps_rt_cc_event,
 *                             erps_rt_resync, erps_rt_quit. Not for signal handlers: they take a mutex
 *   Wait for the ERPS thread, any thread:
 *                             erps_rt_exec, erps_rt_exec_script, erps_rt_ring_*, erps_rt_get_stats
 *     Do not call them while you hold a lock that a platform function also takes. ERPS_E_STATE: nobody
 *     runs the runtime, and you are not in the ERPS thread. The ERPS thread itself runs them at once;
 *     but inside a platform function only the reading ones work (erps_rt_ring_get, _status, _list,
 *     erps_rt_get_stats). All others, also those that start or end something, return ERPS_E_BUSY.
 *   One thread:               erps_rt_create, erps_rt_start, erps_rt_stop, erps_rt_destroy
 *     erps_rt_destroy() waits for calls that are in progress, but no other call may begin after it.
 *     Running the runtime while another thread does (erps_rt_start, _run, _process) gives ERPS_E_STATE.
 *
 * A NULL pointer gives ERPS_E_INVAL, unless the text below says that it may be NULL.
 */
#ifndef ERPS_RT_H
#define ERPS_RT_H

#include "erps.h"
#include "erps_cc.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct erps_rt erps_rt_t;

/* ------------------------------------------------------------------------------------------ */
/* Ring configuration                                                                         */
/* ------------------------------------------------------------------------------------------ */

/** A set of VLAN IDs. */
typedef struct {
    uint8_t bits[512]; /**< VID v is bit v % 8 of bits[v / 8] */
} erps_vlans_t;

static inline bool erps_vlans_has(const erps_vlans_t *s, unsigned vid)
{
    return vid < 4096u && (s->bits[vid / 8u] & (1u << (vid % 8u))) != 0u;
}
static inline void erps_vlans_add(erps_vlans_t *s, unsigned vid)
{
    if (vid >= 1u && vid <= 4094u)
        s->bits[vid / 8u] = (uint8_t)(s->bits[vid / 8u] | (1u << (vid % 8u)));
}

/** What happens to the ring ports when a ring is disabled or deleted, or the runtime ends. */
typedef enum {
    ERPS_SHUTDOWN_BLOCK = 0, /**< block both ports: no loop, no traffic (default) */
    ERPS_SHUTDOWN_KEEP,      /**< leave both ports as they are, e.g. for a quick restart. The ring
                                  then starts like any other: with one port blocked */
    ERPS_SHUTDOWN_FORWARD    /**< open both ports. A loop, unless something else prevents it */
} erps_shutdown_t;

/** Complete configuration of a ring. Start from erps_ring_config_init(). */
typedef struct {
    erps_config_t cfg;        /**< protocol settings (erps.h). cfg.name identifies the ring. Set
                                   cfg.port[].name; the runtime finds handle and mac when the ring
                                   starts, so the ports may come into existence later. A node_id of
                                   zeros (default) means the MAC address of the system */
    bool enabled;             /**< run the ring (default false) */
    erps_vlans_t vlans;       /**< protected VLANs (1..4094): blocked and flushed by this ring */
    erps_cc_config_t cc;      /**< continuity check of the two ring links (default off) */
    erps_shutdown_t shutdown;
} erps_ring_config_t;

ERPS_API void erps_ring_config_init(erps_ring_config_t *c);

/* ------------------------------------------------------------------------------------------ */
/* Platform                                                                                   */
/* ------------------------------------------------------------------------------------------ */

/** Receives the output of a command, as text with several lines; usually all of it in one call. */
typedef void (*erps_rt_out_fn)(void *ctx, const char *text);

/** A running ring, as the platform sees it. Valid, at the same address, from ring_up() until ring_down()
 *  returns. Change nothing but user. */
typedef struct {
    const erps_ring_config_t *config; /**< what it runs with; node ID, port handles filled in */
    unsigned block[2];                /**< ring port 0 and 1: ERPS_BLOCK_* of the last request, which is
                                           what the hardware must have now. Set before
                                           set_port_state() is called; at first both blocked */
    void *user;                       /**< yours: set it in ring_up(), find it in all calls that get
                                           the ring */
} erps_ring_t;

/** For erps_platform_t.abi. It contains the sizes of the structures, so erps_rt_create() notices a
 *  library that was built from other headers or with other compiler options. */
#define ERPS_PLATFORM_ABI                                                                        \
    ((uint32_t)(0x10000u + sizeof(erps_platform_t) + sizeof(erps_rt_opts_t) +                    \
                sizeof(erps_ring_config_t) + sizeof(erps_ring_status_t) + sizeof(erps_rt_stats_t)))

/** The dataplane does not forward R-APS between the ring ports; the library does it, for every ring.
 *  Without this flag the hardware forwards the R-APS VLAN and also copies the frames to the CPU, except
 *  for rings with cfg.sw_raps_forwarding. */
#define ERPS_PLATFORM_SW_RAPS_FORWARDING 0x1u
/** The platform knows the protected VLANs from somewhere else. Without this flag a ring that has no
 *  VLANs does not start, because it would protect nothing. */
#define ERPS_PLATFORM_OWN_VLANS 0x2u

/**
 * What the runtime needs from the dataplane and from the system. Functions returning int: 0 = done,
 * anything else = error. A port is always given as the handle that port_lookup() returned.
 *
 * Order of the calls. A ring starts: port_lookup, system_mac, ring_up, port_link, cc_create for port 0
 * and 1, then set_port_state and the rest as the protocol needs them. It ends: set_port_state for each port
 * that is not yet as erps_shutdown_t says (so ERPS_SHUTDOWN_FORWARD opens both), cc_delete, ring_down. A
 * restart is an end, always with both ports blocked, and a start. As long as a port that shall be blocked is
 * not, neither ring_down nor the start follows: set_port_state is repeated, also after cc_delete.
 */
typedef struct {
    uint32_t abi;   /**< ERPS_PLATFORM_ABI */
    uint32_t flags; /**< ERPS_PLATFORM_* */

    /* ---- required ---- */

    /** Send one complete Ethernet frame (padded, without FCS) out of @p port, also when the port is
     *  blocked. A port without link is not an error: the frame is lost, return 0. */
    int (*tx)(void *ctx, uint32_t port, const uint8_t *frame, size_t len);

    /** Block or open @p port for the VLANs of @p ring. @p block is 0 or a combination of
     *  ERPS_BLOCK_TRAFFIC (protected VLANs) and ERPS_BLOCK_RAPS (forwarding of the R-APS VLAN).
     *  Return after the hardware has done it: the next steps of the protocol rely on it. A failed
     *  call is repeated every 100 ms, and nothing opens while a block is missing. When a ring ends, it
     *  is first repeated a few times within 15 ms; a block that is still missing then goes on every
     *  100 ms. An SDK that is only busy for a moment: try again in here, for a few ms, since a ring
     *  should switch in less than 50. Blocking a port that does not exist any more succeeds: it
     *  forwards nothing.
     *  Blocking is about forwarding between ports. The CPU, and a continuity check in hardware, must
     *  still send and receive R-APS and CCM on a blocked port. */
    int (*set_port_state)(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block);

    /** Forget the MAC addresses learned on both ring ports in the protected VLANs. */
    int (*flush_fdb)(void *ctx, const erps_ring_t *ring);

    /* ---- optional: rings ---- */

    /** A ring is about to start: check it against the dataplane and reserve what it needs, for
     *  example a spanning tree group for its VLANs. Whatever is new must start blocked on both ring
     *  ports; set_port_state() follows. On error undo everything and write a reason into @p err; the
     *  ring does not start. */
    int (*ring_up)(void *ctx, erps_ring_t *ring, char *err, size_t errlen);
    /** The ring has ended: release what ring_up() reserved. Called once for each ring_up() that has
     *  succeeded; if the ports shall be blocked at the end, not before they are. Only erps_rt_destroy()
     *  and a repeated erps_rt_ring_delete() do not wait for that. ring->block says how each port was
     *  left. One that is blocked must stay blocked: move the VLANs to a group that is blocked, or take
     *  the port out of them. One that is open may go back to what is normal for a port that is in no
     *  ring. An error is logged and returned to whoever has ended the ring, but it has ended all the
     *  same, and nobody calls again: if something is still reserved, release it later yourself, for
     *  example in the next ring_up(). */
    int (*ring_down)(void *ctx, erps_ring_t *ring);
    /** The protected VLANs of a running ring change; ring->config->vlans still has the old ones. Give
     *  @p added the state in ring->block. On both ports, block or open @p removed or leave it as it is,
     *  as ring->config->shutdown says, which is the new setting already. Not called while a port state
     *  is not confirmed. On error nothing may have changed: if you cannot promise that, leave it NULL.
     *  Then such a change restarts the ring, and VLANs that leave it stay blocked. */
    int (*ring_vlans)(void *ctx, erps_ring_t *ring, const erps_vlans_t *added,
                      const erps_vlans_t *removed, char *err, size_t errlen);

    /* ---- optional: ports ---- */

    /** Port name to handle and MAC address; without a MAC address R-APS are sent with the node ID.
     *  NULL: port names are decimal handles. */
    int (*port_lookup)(void *ctx, const char *name, uint32_t *port, uint8_t mac[6]);
    /** Current link state: 1 up, 0 down, negative unknown. Asked when a ring starts and after lost
     *  events. While the answer is "unknown", or differs from an erps_rt_link() that came in between, it is
     *  asked again every 100 ms for 5 s, and what was reported since the ring started counts, otherwise
     *  up. Reports about ports that no ring uses are not kept. NULL: all reports are kept. Report every
     *  port once with erps_rt_link() before you enable rings; a port that was never reported counts as
     *  up. */
    int (*port_link)(void *ctx, uint32_t port);
    /** MAC address of the system, used as node ID. NULL: every ring needs a configured node ID. */
    int (*system_mac)(void *ctx, uint8_t mac[6]);

    /* ---- optional: continuity check in hardware (see erps_cc.h and docs/OFFLOAD.md) ---- */

    /** Can the hardware run this session? 0 yes, else no. Changes nothing, and is not a promise.
     *  NULL: ask cc_create() directly. If either says no, ERPS_CC_AUTO uses the library for this
     *  port; the other port is asked separately. */
    int (*cc_check)(void *ctx, const erps_cc_session_t *s);
    /** Create a session: send CCM, watch the peer, call erps_rt_cc_event() when something changes.
     *  @p s is valid during the call only. On error undo everything: the library may send CCM on
     *  this port next. NULL: no offload. */
    int (*cc_create)(void *ctx, const erps_cc_session_t *s);
    /** End a session: no more CCM when this returns. Required with cc_create(). */
    void (*cc_delete)(void *ctx, uint32_t id);
    /** Set or clear the RDI flag in the transmitted CCM: set while the port has failed for whatever
     *  reason. Repeated after an error. NULL: the peer is not told, except about what the hardware finds
     *  and reports itself. */
    int (*cc_set_rdi)(void *ctx, uint32_t id, bool rdi);
    /** Read the present state (ERPS_CC_*). Used every second and after lost events, so an event that
     *  the SDK never delivered does no lasting harm. As long as a session is pending, an answer without
     *  ERPS_CC_LOC and ERPS_CC_RDI is believed only after the start-up wait (see erps_cc.h). An error:
     *  the last state stays valid; if it lasts, it is logged and shown. NULL: events only.
     *
     *  An ASIC that has restarted has lost its sessions, and which ports are blocked: restart the rings
     *  (erps_rt_ring_apply() with ERPS_APPLY_RESTART_ALWAYS). */
    int (*cc_get)(void *ctx, uint32_t id, unsigned *state);

    /* ---- optional: services ---- */

    /** Called once by erps_rt_create(), when the runtime accepts events: open sockets, register
     *  SDK callbacks, add file descriptors. An error makes erps_rt_create() fail; close() is not
     *  called then, so undo everything first. */
    int (*open)(void *ctx, erps_rt_t *rt);
    /** Called once by erps_rt_destroy(), after the last ring has ended. Until this returns, your SDK
     *  callbacks may call all event functions below (rx, link, sf, cc_event, resync); what they return
     *  does not matter any more. Remove the callbacks here and wait for those that are running. */
    void (*close)(void *ctx, erps_rt_t *rt);
    /** State changes, alarms, port changes. For SNMP traps, telemetry, a state database. The reading
     *  calls work here, e.g. erps_rt_ring_status(rt, ring->config->cfg.name, &status). */
    void (*notify)(void *ctx, const erps_ring_t *ring, const erps_event_t *ev);
    /** Commands of your own, for example "show sdk ports", next to those of the library: in erpsctl and
     *  wherever else erps_rt_exec() is used. Called with a line that is not a command of the library, split
     *  into @p n >= 1 words. Write the output with @p out. ERPS_E_NOTFOUND: not yours either. "help" comes
     *  here too, after the library has listed its commands: add yours. */
    erps_err_t (*command)(void *ctx, int n, char **words, erps_rt_out_fn out, void *out_ctx);
    /** One message. NULL: ERPS_PORT_LOG in erps_port.h, by default stderr. */
    void (*log)(void *ctx, const erps_log_record_t *rec);
    /** Monotonic time in microseconds, any origin. Called from any thread, also inside the event
     *  functions below: it must not wait. It has to run at the speed of real time, since waiting is
     *  left to the operating system. NULL: ERPS_PORT_NOW_US(). */
    erps_time_t (*now)(void *ctx);
    /** Work is waiting: call erps_rt_process() soon, from the ERPS thread. Only for an event loop
     *  that cannot watch erps_rt_fd(), but called in every run mode. Called from any thread, inside the
     *  event functions below: it must not wait and must not call the runtime. Call erps_rt_process()
     *  once after erps_rt_create(); no wakeup() comes before that. If you keep a flag, clear it before
     *  erps_rt_process(), not after it. It can still come during erps_rt_destroy(): ignore it then. */
    void (*wakeup)(void *ctx);
} erps_platform_t;

/* ------------------------------------------------------------------------------------------ */
/* Runtime                                                                                    */
/* ------------------------------------------------------------------------------------------ */

/** Sizes. 0 = default. All memory is allocated by erps_rt_create() and when a ring is created. */
typedef struct {
    uint32_t rx_frames;   /**< length of the R-APS queue, in frames (256); rounded up to a power of 2 */
    uint32_t max_ports;   /**< ports whose state is kept (512): with port_link() only the ring ports
                               and those named in erps_rt_sf(), otherwise all in erps_rt_link() */
    uint32_t log_entries; /**< messages kept for "show erps log" (256) */
    bool keep_ports;      /**< erps_rt_destroy() leaves the ring ports as they are, whatever the
                               shutdown setting of the ring is */
} erps_rt_opts_t;

/** Create a runtime without rings. @p platform is copied; @p ctx is passed to its functions.
 *  @p opts may be NULL. On error *@p out is NULL. */
ERPS_API erps_err_t erps_rt_create(const erps_platform_t *platform, void *ctx,
                                   const erps_rt_opts_t *opts, erps_rt_t **out);

/** End all rings as their shutdown setting says, then free everything. The thread of erps_rt_start(), and
 *  erps_rt_run() in another thread, end first. Calls that are waiting in other threads return
 *  ERPS_E_STATE. Event sources that close() does not stop must be quiet. ERPS_E_PLATFORM: everything
 *  has ended, but the ports of a ring may not be in the state that its shutdown setting asks for.
 *  ERPS_E_BUSY: called from inside a platform function; nothing has happened. */
ERPS_API erps_err_t erps_rt_destroy(erps_rt_t *rt);

/** Run in a new thread (ERPS_PORT_THREAD_CREATE). */
ERPS_API erps_err_t erps_rt_start(erps_rt_t *rt);
/** End that thread. The rings stay as they are, but nobody runs them: no R-APS, no timers. Start again
 *  soon, or destroy. */
ERPS_API erps_err_t erps_rt_stop(erps_rt_t *rt);

/** Run in the calling thread until erps_rt_quit(), which also counts if it came first. */
ERPS_API erps_err_t erps_rt_run(erps_rt_t *rt);
ERPS_API void erps_rt_quit(erps_rt_t *rt);

/** For your own event loop: do everything that is due now, without waiting. Always call it in the same
 *  thread. */
ERPS_API erps_err_t erps_rt_process(erps_rt_t *rt);
/** Linux: a file descriptor that is readable whenever erps_rt_process() has something to do, timers
 *  included. Nothing else is needed. -1 on other systems: use wakeup() and the next deadline. */
ERPS_API int erps_rt_fd(const erps_rt_t *rt);
/** Time at which erps_rt_process() has to be called at the latest; ERPS_TIME_NEVER if nothing is
 *  due. ERPS thread only. Ask again after erps_rt_process() and after any call that changes a ring. */
ERPS_API erps_time_t erps_rt_next_deadline(erps_rt_t *rt);

/* ---- events: any thread, never wait ---------------------------------------------------------- */

/**
 * A frame received on @p port: Ethernet header with the VLAN tag, if there was one, no FCS. Pass
 * everything with EtherType 0x8902. It is not used any more when this returns.
 *
 * An R-APS is copied into a queue. A CCM is looked at at once, in your thread, so a flood of CCM on one
 * port does no harm to another. ERPS_OK says nothing about whether the frame belongs to a ring: see
 * raps_unmatched and ccm_unmatched in erps_rt_stats_t. ERPS_E_DROPPED: neither R-APS nor CCM, or an
 * R-APS longer than 240 octets (ERPS_PORT_FRAME_MAX when the library was built). ERPS_E_NOSPACE: the
 * queue is full. All are counted.
 */
ERPS_API erps_err_t erps_rt_rx(erps_rt_t *rt, uint32_t port, const uint8_t *frame, size_t len);
/** The same if your SDK has already removed the header: @p pdu starts after the EtherType. meta->vid = 0:
 *  the frame had no VLAN tag. More than 4094: ERPS_E_INVAL. meta->dst counts: R-APS and CCM that were
 *  sent to other addresses are not for us. */
ERPS_API erps_err_t erps_rt_rx_pdu(erps_rt_t *rt, uint32_t port, const erps_rx_meta_t *meta,
                                   const uint8_t *pdu, size_t len);

/** Link state of @p port. Report every change; repeating the same state is harmless, and so are ports
 *  that no ring uses. The time of the call counts, not the time at which the ERPS thread sees it, also for
 *  the hold-off timer. A failure is never missed; several in quick succession may count as one long one.
 *  ERPS_E_NOSPACE: more ports than max_ports.
 *
 *  A port that is removed and created again has lost its blocking: report it down, and restart its
 *  rings (erps_rt_ring_apply() with ERPS_APPLY_RESTART_ALWAYS) before you report it up. */
ERPS_API erps_err_t erps_rt_link(erps_rt_t *rt, uint32_t port, bool up);
/** Failure of @p port seen by something else, for example your own CFM process. It counts for all rings
 *  on this port. A ring port has failed while its link is down, or this is set, or its continuity check
 *  reports a failure. */
ERPS_API erps_err_t erps_rt_sf(erps_rt_t *rt, uint32_t port, bool failed);
/** Events were lost: ask port_link() and cc_get() for the state of everything. */
ERPS_API void erps_rt_resync(erps_rt_t *rt);
/** A continuity check session in hardware has news: the defects in @p set are there, those in @p clear are
 *  not (ERPS_CC_*). All others stay as they are, so the events of an SDK can be passed on one by one:
 *
 *      timeout          erps_rt_cc_event(rt, id, ERPS_CC_LOC, 0)
 *      CCM are back     erps_rt_cc_event(rt, id, 0, ERPS_CC_LOC)
 *      complete state   erps_rt_cc_event(rt, id, state, ERPS_CC_ALL)
 *
 *  A bit in both is set. News about ERPS_CC_LOC or ERPS_CC_RDI end ERPS_CC_PENDING, unless that is in
 *  @p set. ERPS_E_NOTFOUND: no such session (any more); counted, no harm. */
ERPS_API erps_err_t erps_rt_cc_event(erps_rt_t *rt, uint32_t id, unsigned set, unsigned clear);

/* ---- rings ------------------------------------------------------------------------------------- */

/** Let erps_rt_ring_apply() restart a running ring if the change needs it. */
#define ERPS_APPLY_RESTART 0x1u
/** Restart a running ring even if nothing changes, to program all of it again. */
#define ERPS_APPLY_RESTART_ALWAYS 0x2u

/**
 * Create the ring named c->cfg.name, or change it to exactly this configuration. A disabled ring may be
 * incomplete; everything is checked when it is enabled: the configuration itself, the ports, and
 * that no other ring uses the same VLANs on the same port. Enabling and disabling need no flag.
 *
 * WTR, guard and hold-off time, revertive mode, log settings, the shutdown setting and, with
 * ring_vlans(), the VLANs change while the ring runs. Anything else, and a port that now has another
 * handle, restarts it if @p flags allow, otherwise ERPS_E_STATE is returned. A running ring keeps the MAC
 * addresses that port_lookup() and system_mac() gave when it started.
 *
 * On error nothing has changed and @p err (may be NULL) holds a reason. Two exceptions:
 *
 *  - A restart fails after the old ring has ended. The ring has the new configuration and stays enabled,
 *    but it does not run and its ports are blocked. The runtime tries to start it every second, and after
 *    erps_rt_resync(), until it runs or you disable it. If the switch has not even blocked the old ports,
 *    the runtime repeats that every 100 ms and starts nothing before, because there may be a loop.
 *    erps_ring_status_t has the reason.
 *  - A ring that is disabled is always disabled. ERPS_E_PLATFORM then means that its ports may not be in the
 *    state that the shutdown setting asks for, or that ring_down() has failed. A block that is missing is
 *    repeated every 100 ms; until it is done, erps_ring_status_t says so, and no other ring can have these
 *    VLANs on these ports.
 */
ERPS_API erps_err_t erps_rt_ring_apply(erps_rt_t *rt, const erps_ring_config_t *c, unsigned flags,
                                       char *err, size_t errlen);
/** Disable and delete a ring. ERPS_E_PLATFORM: it is disabled, but its ports may still be open, or
 *  ring_down() has failed; it is not deleted. Call again to delete it, whatever the state of its ports. */
ERPS_API erps_err_t erps_rt_ring_delete(erps_rt_t *rt, const char *name);
/** The configuration as it was applied, without what the runtime found out itself. */
ERPS_API erps_err_t erps_rt_ring_get(erps_rt_t *rt, const char *name, erps_ring_config_t *out);
/** Names of up to @p max rings. *@p count (may be NULL) is how many there are, which may be more. */
ERPS_API erps_err_t erps_rt_ring_list(erps_rt_t *rt, char (*names)[ERPS_NAME_MAX], size_t max,
                                      size_t *count);
/** Forced switch, manual switch, clear. @p why (may be NULL): the reason for ERPS_E_REJECTED, which
 *  is also the answer of a disabled ring (ERPS_REJECT_NOT_RUNNING). */
ERPS_API erps_err_t erps_rt_ring_command(erps_rt_t *rt, const char *name, erps_cmd_t cmd,
                                         erps_port_t ring_port, erps_reject_t *why);

/** Why a ring port has failed. */
#define ERPS_SF_LINK 0x1u     /**< erps_rt_link(): down */
#define ERPS_SF_CC 0x2u       /**< continuity check */
#define ERPS_SF_EXTERNAL 0x4u /**< erps_rt_sf() */

typedef struct {
    bool enabled;             /**< as configured */
    bool running;             /**< false: disabled, or it could not start again after a change */
    char why[160];            /**< it cannot start again, or cannot end because the switch does not
                                   block its ports: the reason. Otherwise empty */
    erps_status_t status;     /**< all zero while the ring does not run, like everything below */
    erps_counters_t counters; /**< since the ring was started */
    unsigned sf_reasons[2];   /**< ERPS_SF_* per ring port, before the hold-off time */
    erps_cc_status_t cc[2];
} erps_ring_status_t;

ERPS_API erps_err_t erps_rt_ring_status(erps_rt_t *rt, const char *name, erps_ring_status_t *out);

/* ---- commands ---------------------------------------------------------------------------------- */

/** Run one command, for example "show erps". Errors also appear in the output as "% reason". @p out may be
 *  NULL. It is called in your thread, after the command is done; for a script, after each line of it. */
ERPS_API erps_err_t erps_rt_exec(erps_rt_t *rt, const char *line, erps_rt_out_fn out, void *out_ctx);
/** Run a script, one command per line, for example a configuration file. Stops at the first error;
 *  *@p err_line (may be NULL) is its line number. */
ERPS_API erps_err_t erps_rt_exec_script(erps_rt_t *rt, const char *text, erps_rt_out_fn out,
                                        void *out_ctx, int *err_line);

typedef struct {
    const char *syntax; /**< e.g. "erps ring <name> force-switch port <0|1>" */
    const char *help;
} erps_rt_cmd_t;
/** All commands of the library, to register them in the CLI of a NOS. */
ERPS_API const erps_rt_cmd_t *erps_rt_commands(size_t *count);

/* ---- log --------------------------------------------------------------------------------------- */

/** For the platform: write a message into the log of the runtime, where "show erps log" and the monitor
 *  find it too. @p ring may be NULL. Only printable ASCII is kept. ERPS thread only. */
ERPS_API void erps_rt_log(erps_rt_t *rt, erps_log_level_t level, const char *ring, const char *text);

/* ---- statistics -------------------------------------------------------------------------------- */

typedef struct {
    uint64_t rx_raps, rx_ccm;           /**< from erps_rt_rx(); R-APS: without the lost ones */
    uint64_t rx_other;                  /**< not R-APS and not CCM, or too short */
    uint64_t rx_too_long;               /**< R-APS that were too long, see erps_rt_rx() */
    uint64_t rx_raps_full;              /**< dropped because the queue was full */
    uint32_t rx_raps_peak;              /**< most frames waiting at one time */
    uint64_t raps_unmatched;            /**< R-APS that belong to no ring */
    uint64_t ccm_unmatched;             /**< of rx_ccm: those that belong to no session */
    uint64_t stale_cc_events;           /**< erps_rt_cc_event() for a session that does not exist */
    uint64_t resyncs;
    uint64_t runs;                      /**< times the ERPS thread woke up */
    uint64_t late_max_us;               /**< longest delay of a timer */
    uint64_t call_max_us;               /**< longest platform call */
    const char *call_max_name;          /**< which one: a constant string, "" if none yet */
} erps_rt_stats_t;

ERPS_API erps_err_t erps_rt_get_stats(erps_rt_t *rt, erps_rt_stats_t *out);

/* ---- test of a platform ------------------------------------------------------------------------ */

typedef struct {
    const char *port0, *port1;   /**< names of two ports, connected with each other by a cable */
    uint16_t raps_vid, vlan;     /**< VLAN of the R-APS, a protected VLAN: neither is in use on the switch */
    erps_cc_interval_t interval; /**< of the CCM */
} erps_self_test_t;

/**
 * Does the platform do what the library needs? Connect two ports of the switch with one cable; no second
 * switch is needed. Tested are the link state, R-APS sent and received on both ports, also on a blocked one,
 * blocking and flushing with the times they take (a call of set_port_state() that fails is repeated and only
 * noted, as long as it works within 15 ms), and the continuity check in hardware, if there is one, and
 * in software: reception, RDI, loss of the CCM and how long it takes to notice. Whether frames of the
 * protected VLAN are really stopped cannot be seen from here. The two ports must not be in any other VLAN:
 * for that the cable would be a loop.
 *
 * Call it after erps_rt_create(), in the thread that would run the runtime, instead of running it. It takes
 * from less than a second to 30 seconds, depending on the CCM interval, and ends early after erps_rt_quit().
 * @p out gets one line per result. Returns the number of failures; negative: wrong arguments, or the runtime
 * is running.
 */
ERPS_API int erps_rt_self_test(erps_rt_t *rt, const erps_self_test_t *o, erps_rt_out_fn out, void *out_ctx);

/* ------------------------------------------------------------------------------------------ */
/* Linux                                                                                      */
/* ------------------------------------------------------------------------------------------ */

/* On other systems the functions below return ERPS_E_UNSUPPORTED, and erps_main() does not exist. */

#define ERPS_FD_READ 0x1u
#define ERPS_FD_WRITE 0x2u
#define ERPS_FD_ERROR 0x4u /**< always reported: error, or the other side has closed */

/** Called in the ERPS thread when @p fd is ready. All functions of this header may be used in it, except
 *  start, run, process, stop and destroy: these return ERPS_E_BUSY. */
typedef void (*erps_rt_fd_fn)(void *ctx, int fd, unsigned events);

/** Watch file descriptors of your own in the ERPS thread, e.g. packet sockets. ERPS thread only. */
ERPS_API erps_err_t erps_rt_fd_add(erps_rt_t *rt, int fd, unsigned events, erps_rt_fd_fn fn,
                                   void *ctx);
ERPS_API erps_err_t erps_rt_fd_mod(erps_rt_t *rt, int fd, unsigned events);
/** Call this before you close @p fd. No call for it is made after this returns. */
ERPS_API erps_err_t erps_rt_fd_del(erps_rt_t *rt, int fd);

/** Accept commands on a Unix socket (erpsctl). ERPS thread only; closed by erps_rt_destroy(). */
ERPS_API erps_err_t erps_rt_listen(erps_rt_t *rt, const char *path);

/**
 * A complete daemon: options, configuration file, control socket, SIGINT and SIGTERM, clean end. The process
 * may have threads already, for example those of your SDK. While this runs it handles both signals and
 * ignores SIGPIPE; then it puts back what was there before. Reports to systemd when the configuration is in
 * effect (Type=notify). Returns the exit code of the process: 0 after a clean end, a self-test that has
 * passed, and --help.
 *
 *   -c, --config FILE    commands to run at the start; the first error ends the process
 *   -s, --socket PATH    control socket for erpsctl (/run/erpsd.sock)
 *   -l, --level LEVEL    log level: error, warning, notice (default), info, debug, trace
 *   -n, --keep-ports     erps_rt_opts_t.keep_ports
 *   -t, --self-test PORT0,PORT1[,RAPS-VLAN[,VLAN[,INTERVAL]]]   erps_rt_self_test(), then end
 *   -h, --help
 *
 * Options of your own: take them out of argv before. "-h" needs no switch, so call erps_main() for it before
 * you open one.
 */
ERPS_API int erps_main(int argc, char **argv, const erps_platform_t *platform, void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* ERPS_RT_H */
