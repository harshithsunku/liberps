/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Internal definitions of the runtime (include/erps/erps_rt.h). Not installed.
 *
 *   rt.c            create, destroy, run, process; synchronous calls from other threads
 *   inbox.c         what other threads leave for the ERPS thread: frames, link states, wake-up
 *   rings.c         ring table: apply, enable, disable, signal fail, status
 *   cc.c            continuity check: sessions in software (../cc/) or in hardware
 *   log.c           messages: output and the log kept for "show erps log"
 *   port_posix.c    defaults of the operating system macros
 *   linux/loop.c    waiting in epoll;  linux/ctl.c  control socket;  linux/main.c  erps_main()
 *   ../cli/         commands
 *
 * Two kinds of data:
 *   "inbox"         written by any thread, under rt->lock. Nothing is called while the lock is held.
 *   all the rest    used by the ERPS thread only, without a lock.
 */
#ifndef ERPS_RT_INTERNAL_H
#define ERPS_RT_INTERNAL_H

#define ERPS_PORT_USE_OS 1
#include "cc/cc_internal.h"
#include "core/erps_internal.h"
#include "erps/erps_mgr.h"
#include "erps/erps_rt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- inbox ----------------------------------------------------------------------------------- */

struct rt_frame {
    erps_time_t when; /* arrival */
    uint32_t port;
    uint16_t len;
    uint8_t data[ERPS_PORT_FRAME_MAX];
};

/* Frames in arrival order. The writers move head; the ERPS thread reads a slot without the lock, since
 * nobody writes to it before tail has moved on. Both only grow; the slot is the number & mask. */
struct rt_queue {
    struct rt_frame *slot;
    uint32_t mask;
    uint32_t head, tail;
    uint32_t peak;
    uint64_t accepted, full;
};

/* A state as the other threads report it. A failure is latched in fell until the ERPS thread has seen it,
 * so a short one is not lost, and the times are kept for the hold-off timer. */
struct rt_latch {
    uint32_t reports; /* how many, to find out whether one came in between */
    uint8_t state;    /* present state, a bit mask */
    uint8_t fell;     /* the same bits: failures since the last look */
    bool changed;
    erps_time_t fell_at;    /* the first of them */
    erps_time_t changed_at; /* last change */
};

struct rt_port {
    uint32_t port;
    uint32_t users;        /* ring ports that are this port */
    uint32_t link_reports; /* erps_rt_link() so far, to find out whether one came in between */
    struct rt_latch in;    /* ERPS_SF_LINK, ERPS_SF_EXTERNAL */
};

#define RT_CC_PLACES 64u  /* a power of 2 */
#define RT_CC_WRONG 0x3Eu /* every ERPS_CC_WRONG_* bit */

/* A continuity check session. The ring ports with the same MEPs share it. */
struct rt_cc {
    /* Both lists change under the lock; the ERPS thread reads them without. */
    struct rt_cc *next;      /* all sessions */
    struct rt_cc *same_port; /* those in one place of in.cc_by_port */
    erps_cc_session_t cfg; /* without cfg.ring */
    bool hardware;         /* written under the lock */
    /* under lock */
    struct rt_latch in;  /* ERPS_CC_*: as the hardware reported it, or the state of mep */
    struct erps_mep mep; /* software: each CCM is handled in the thread that brings it */

    /* ERPS thread only */
    unsigned users;
    unsigned state; /* ERPS_CC_* */
    bool signal_fail;
    erps_time_t since;
    uint64_t failures;
    /* hardware */
    bool rdi, rdi_done;        /* wanted; what the hardware has */
    unsigned get_failures;     /* of cc_get(), one after the other */
    erps_time_t pending_until; /* then it counts as failed */
    /* software */
    struct erps_ccm_tx tx;
    uint64_t sent, tx_errors;
};

/* A change of a port (cc == NULL) or of a session in hardware. */
struct rt_event {
    erps_time_t when;
    uint32_t port;
    struct rt_cc *cc;
    unsigned state; /* new state */
};

/* A synchronous call, on the stack of the caller. */
struct rt_request {
    struct rt_request *next;
    void (*fn)(erps_rt_t *rt, void *arg);
    void *arg;
    bool done; /* false when the ERPS thread ended before it came to this call */
    ERPS_PORT_EVENT_T finished;
};

/* ---- rings ----------------------------------------------------------------------------------- */

struct rt_ring {
    erps_rt_t *rt;
    erps_ring_config_t cfg; /* as configured. Enabled without running: see why */
    erps_ring_config_t run; /* as running: node ID, port handles and MAC addresses filled in. Stays
                               as it was when the ring has ended */
    erps_ring_t pub;        /* the view of the platform; pub.config == &run */
    erps_t *e;              /* NULL while it does not run */
    char why[160];          /* a restart, or the end, has failed for this reason: the runtime tries again */
    bool why_logged;        /* @why is in the log */
    unsigned refused;       /* bit = ring port: the last set_port_state() has failed */
    bool ending;            /* does not run any more, but a port is not blocked: the platform still has it */
    unsigned reasons[2];    /* ERPS_SF_* per ring port */
    struct rt_cc *cc[2];    /* NULL: no continuity check */
};

struct rt_log_entry {
    erps_time_t time;
    uint32_t cat;
    uint8_t level;
    char ring[ERPS_NAME_MAX];
    char text[ERPS_PORT_LOG_KEEP];
};

/* Gets every message while it is linked in; for "erpsctl monitor". */
struct rt_monitor {
    struct rt_monitor *next;
    void (*fn)(void *ctx, const erps_log_record_t *rec);
    void *ctx;
};

struct rt_loop;
struct rt_ctl;

struct erps_rt {
    /* set once by erps_rt_create() */
    erps_platform_t p;
    void *ctx;
    bool keep_ports;
    struct rt_loop *loop;

    ERPS_PORT_MUTEX_T lock;
    struct { /* under lock */
        struct rt_queue raps;
        struct rt_port *ports;
        uint32_t n_ports, max_ports;
        struct rt_cc *cc;
        struct rt_cc *cc_by_port[RT_CC_PLACES]; /* the same, to find the one for a CCM */
        bool states_changed; /* of a port or a session */
        bool resync;
        bool quit;
        bool woken;  /* the ERPS thread has been signalled, or is awake and will look again */
        bool served; /* somebody runs the runtime: queued calls will be carried out */
        bool running; /* a thread is in erps_rt_run() or erps_rt_process(), or it is that of _start() */
        ERPS_PORT_THREAD_ID_T owner; /* the ERPS thread */
        ERPS_PORT_THREAD_ID_T before; /* who was it before erps_rt_run() */
        unsigned own_calls;           /* calls that it is carrying out itself */
        unsigned visitors;            /* other threads that will still touch the runtime */
        bool wanted;                  /* a thread waits until one of the last three has changed */
        struct rt_request *calls, *last_call;
        uint64_t rx_other, rx_too_long, rx_ccm, ccm_unmatched, stale_cc_events;
    } in;

    /* ERPS thread only */
    bool busy;       /* inside the core or a platform function: no nested calls */
    bool polling;    /* inside a function of erps_rt_fd_add(): the runtime must not end */
    erps_time_t now; /* time of the input being handled; never goes back */
    erps_mgr_t *mgr;
    struct rt_ring **rings;
    size_t n_rings, max_rings;
    erps_ring_config_t next; /* erpsi_rt_ring_apply(): what the ring will run with. Too big for the stack */

    erps_log_level_t log_level; /* of the runtime itself and of new rings */
    uint32_t debug;
    struct rt_log_entry *log;
    uint32_t log_size;
    uint64_t log_next; /* number of messages so far */
    struct rt_monitor *monitors;

    uint32_t last_cc_id;
    erps_time_t cc_at;     /* a timer of a session */
    erps_time_t cc_get_at; /* ask the hardware for the state of its sessions */

    erps_time_t retry_at;  /* start the rings that wait for it */
    erps_time_t resync_at; /* ask again for link states that were unknown */
    unsigned resync_tries;
    uint64_t resyncs, runs, late_max_us, call_max_us;
    const char *call_max_name;
    uint64_t drops_reported;

    ERPS_PORT_THREAD_T thread; /* erps_rt_start() */
    ERPS_PORT_EVENT_T started;
    erps_err_t start_result;
    ERPS_PORT_EVENT_T handover; /* see in.wanted */
    ERPS_PORT_EVENT_T wake;     /* without the Linux loop */
    bool thread_running;
    struct rt_ctl *ctl;
};

/* ---- rt.c ------------------------------------------------------------------------------------ */
erps_time_t erpsi_rt_now(erps_rt_t *rt);
/* Run fn(rt, arg) in the ERPS thread and wait for it. ERPS_E_BUSY: called from inside a platform
 * function; ERPS_E_STATE: nobody runs the runtime. */
erps_err_t erpsi_rt_call(erps_rt_t *rt, void (*fn)(erps_rt_t *rt, void *arg), void *arg);
/* The same for a function that only reads: it also works inside a platform function. */
erps_err_t erpsi_rt_call_read(erps_rt_t *rt, void (*fn)(erps_rt_t *rt, void *arg), void *arg);

/* After each call of a platform function, which began at @begin: remember the slowest. */
void erpsi_rt_call_end(erps_rt_t *rt, const char *name, erps_time_t begin);
/* A link state is unknown: ask again soon. */
void erpsi_rt_ask_again(erps_rt_t *rt);

/* Write a reason and return @rc. */
ERPS_PORT_PRINTF(4, 5) static inline erps_err_t refuse(char *err, size_t errlen, erps_err_t rc,
                                                      const char *fmt, ...)
{
    if (err && errlen) {
        va_list ap;
        va_start(ap, fmt);
        (void)ERPS_PORT_VSNPRINTF(err, errlen, fmt, ap);
        va_end(ap);
    }
    return rc;
}

/* ---- inbox.c --------------------------------------------------------------------------------- */
erps_err_t erpsi_rt_inbox_open(erps_rt_t *rt, uint32_t frames, uint32_t max_ports);
void erpsi_rt_inbox_close(erps_rt_t *rt);
/* Lock held: something is in the inbox. True: the caller must call erpsi_rt_signal() after the unlock. Until
 * that has returned, erps_rt_destroy() waits. */
bool erpsi_rt_post(erps_rt_t *rt);
void erpsi_rt_signal(erps_rt_t *rt);
/* Lock held: one of in.own_calls, in.visitors, in.running went down. */
void erpsi_rt_left(erps_rt_t *rt);
void erpsi_rt_awake(erps_rt_t *rt);
const struct rt_frame *erpsi_rt_queue_first(const struct rt_queue *q, uint32_t end);
void erpsi_rt_queue_drop_first(erps_rt_t *rt, struct rt_queue *q);
/* Lock held. New state; the bits of @failures in it are latched. True: something is new. */
bool erpsi_rt_latch_set(erps_rt_t *rt, struct rt_latch *l, unsigned state, unsigned failures,
                        erps_time_t when);
/* The earliest change of a state that is not later than @limit, or false. */
bool erpsi_rt_event_next(erps_rt_t *rt, erps_time_t limit, struct rt_event *out);
/* A ring port starts to use @port: reserve its place and find out its present ERPS_SF_*. */
erps_err_t erpsi_rt_port_use(erps_rt_t *rt, uint32_t port, unsigned *reasons);
void erpsi_rt_port_release(erps_rt_t *rt, uint32_t port);
/* Ask port_link() for all ports of rings. erpsi_rt_event_next() returns those with news. False: some answers
 * were "unknown". */
bool erpsi_rt_ports_refresh(erps_rt_t *rt);

/* ---- rings.c --------------------------------------------------------------------------------- */
struct rt_ring *erpsi_rt_ring_find(const erps_rt_t *rt, const char *name);
erps_err_t erpsi_rt_ring_set_ports(struct rt_ring *r, unsigned ports, unsigned block, unsigned tries);
erps_err_t erpsi_rt_ring_apply(erps_rt_t *rt, const erps_ring_config_t *c, unsigned flags, char *err,
                               size_t errlen);
erps_err_t erpsi_rt_ring_remove(erps_rt_t *rt, struct rt_ring *r, char *err, size_t errlen);
erps_err_t erpsi_rt_rings_close(erps_rt_t *rt);
/* Try again to start the rings that are enabled, but do not run. */
void erpsi_rt_rings_retry(erps_rt_t *rt);
void erpsi_rt_rings_port_event(erps_rt_t *rt, const struct rt_event *ev);
/* The state of session @s has changed. */
void erpsi_rt_rings_cc_event(erps_rt_t *rt, const struct rt_cc *s);
void erpsi_rt_ring_get_status(const struct rt_ring *r, erps_ring_status_t *out);
void erpsi_rt_get_stats(erps_rt_t *rt, erps_rt_stats_t *out);
void erpsi_rt_clear_stats(erps_rt_t *rt);
/* Name of the port with this handle, from the configuration of the rings; "?" if none has it. */
const char *erpsi_rt_port_name(const erps_rt_t *rt, uint32_t port);
/* erps_strerror() with a full sentence for the errors of erpsi_rt_call(). */
const char *erpsi_rt_strerror(erps_err_t rc);

/* ---- cc.c ------------------------------------------------------------------------------------ */
/* Check the settings of ring @c, which are complete if @all. */
erps_err_t erpsi_rt_cc_validate(const erps_rt_t *rt, const erps_ring_config_t *c, bool all, char *err,
                                size_t errlen);
bool erpsi_rt_cc_same_config(const erps_cc_config_t *a, const erps_cc_config_t *b);
/* Port @pa of ring @a and port @pb of ring @b are the same port: can both rings run? */
erps_err_t erpsi_rt_cc_check_shared(const erps_ring_config_t *a, int pa, const erps_ring_config_t *b, int pb,
                                    char *err, size_t errlen);
/* The session for port @p of ring @r, which starts: *out = NULL if it has none. */
erps_err_t erpsi_rt_cc_open(struct rt_ring *r, erps_port_t p, struct rt_cc **out, char *err, size_t errlen);
void erpsi_rt_cc_release(erps_rt_t *rt, struct rt_cc *s); /* s may be NULL */
/* Any thread: a CCM has arrived. @pdu begins behind the EtherType. */
void erpsi_rt_cc_rx(erps_rt_t *rt, uint32_t port, const erps_eth_t *eth, const uint8_t *pdu, size_t len);
/* The state in s->in has changed. */
void erpsi_rt_cc_event(erps_rt_t *rt, struct rt_cc *s, unsigned state);
/* Find out which CCM are missing at time @looked; erpsi_rt_event_next() returns the news. */
void erpsi_rt_cc_check(erps_rt_t *rt, erps_time_t looked);
/* Send what is due, and look which sessions in hardware have been silent for too long. */
void erpsi_rt_cc_run(erps_rt_t *rt, erps_time_t looked);
/* Read the states from the hardware. */
void erpsi_rt_cc_refresh(erps_rt_t *rt);
void erpsi_rt_cc_set_rdi(erps_rt_t *rt, struct rt_cc *s, bool rdi);        /* s may be NULL */
void erpsi_rt_cc_get_status(erps_rt_t *rt, const struct rt_cc *s, erps_cc_status_t *out); /* s may be NULL */
void erpsi_rt_cc_clear_counters(erps_rt_t *rt, struct rt_cc *s);                          /* s may be NULL */

/* ---- log.c ----------------------------------------------------------------------------------- */
/* Copy as much of a text as fits, and always end it. */
void erpsi_rt_copy_text(char *dst, size_t size, const char *src);
erps_err_t erpsi_rt_log_open(erps_rt_t *rt, uint32_t entries);
void erpsi_rt_log_close(erps_rt_t *rt);
void erpsi_rt_log_write(erps_rt_t *rt, const erps_log_record_t *rec);
ERPS_PORT_PRINTF(5, 6)
void erpsi_rt_log(erps_rt_t *rt, erps_log_level_t lvl, unsigned cat, const char *ring, const char *fmt, ...);
/* Kept messages, oldest first: i = 0 .. erpsi_rt_log_count() - 1. */
uint32_t erpsi_rt_log_count(const erps_rt_t *rt);
const struct rt_log_entry *erpsi_rt_log_at(const erps_rt_t *rt, uint32_t i);

/* ---- linux/loop.c ---------------------------------------------------------------------------- */
erps_err_t erpsi_rt_loop_open(erps_rt_t *rt);
void erpsi_rt_loop_close(erps_rt_t *rt);
void erpsi_rt_loop_signal(erps_rt_t *rt);
void erpsi_rt_loop_arm(erps_rt_t *rt, erps_time_t deadline);
erps_err_t erpsi_rt_loop_poll(erps_rt_t *rt, bool wait);

/* ---- linux/ctl.c ----------------------------------------------------------------------------- */
void erpsi_rt_ctl_close(erps_rt_t *rt);

#ifdef __cplusplus
}
#endif

#endif /* ERPS_RT_INTERNAL_H */
