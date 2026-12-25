/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Internal definitions shared by the core translation units. Not installed.
 *
 * Module map (one file per G.8032 sub-process, see Figure 10-1):
 *   erps.c      lifecycle, input plumbing, local defect logic (§10.1.7), hold-off (§10.1.8),
 *               validity-check wiring (§10.1.6), poll / deadlines
 *   priority.c  priority logic (§10.1.1), local priority logic (§10.1.9), compat (§10.1.13)
 *   fsm.c       R-APS request processing — Table 10-2 (§10.1.2)
 *   tx.c        R-APS message transmission (§10.1.3)
 *   flush.c     flush logic (§10.1.10) and coalesced FDB flush (§9.6)
 *   fop.c       failure of protocol defects (§10.4)
 *   trace.c     counters, transition history, dumps
 *   names.c     enum <-> string, formatting helpers
 *   config.c    defaults and validation (§10.1.4, §10.1.5, §10.1.8, §10.1.13)
 *   pdu.c       R-APS PDU codec (§10.3)
 *   mgr.c       several rings: frame to ring lookup, signal fail for all rings of a port, polling
 *   port.c      default log output (erps_port.h)
 *
 * Every input runs to completion: enter(), change the state, call the platform, leave().
 */
#ifndef ERPS_INTERNAL_H
#define ERPS_INTERNAL_H

#include "erps/erps_port.h" /* first: it may change sizes used in erps.h */
#include "erps/erps.h"
#include "erps/erps_pdu.h"

#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#define ERPS_ALIGNOF(type) alignof(type)
#else
#define ERPS_ALIGNOF(type) _Alignof(type)
#endif

#define ERPS_MAGIC 0x45525053u /* "ERPS" */
#define ERPS_ROWS 71           /* Table 10-2 */
#define ERPS_WTB_EXTRA_MS 5000u /* WTB = guard + 5 s (§10.1.4 b) */
#define ERPS_PLATFORM_RETRY_US ERPS_MSEC(100)

struct erps_port {
    bool blocked;          /* PortState as decided by the state machine */
    bool hw_synced;        /* the hardware has the state in `blocked` */
    bool hw_known;         /* the platform accepted a set_port_state() at least once */
    bool hw_open;          /* last state the hardware confirmed: forwarding */
    bool unblock_held;     /* unblock not programmed yet: waits for the other port's block */
    bool ssf;              /* raw ETH_CI_SSF */
    bool sf;               /* SF declared by local defect logic (after hold-off) */
    erps_time_t holdoff_deadline;

    /* flush logic (§10.1.10): last (node ID, BPR) received on this port */
    bool pair_valid;
    uint8_t pair_node[6];
    uint8_t pair_bpr;

    bool rx_seen;
    erps_time_t last_rx_time;
    erps_raps_msg_t last_rx;

    bool fop_to;
    erps_time_t fop_to_deadline;
};

/* A transmit slot: continuous R-APS (§10.1.3) or an event burst. */
struct erps_txslot {
    bool active;
    bool held;             /* new information waits for the platform to confirm port blocks */
    uint8_t sent;          /* messages sent since the information last changed */
    erps_raps_msg_t msg;
    erps_time_t next;
};

/*
 * One ring. The members are ordered by use: first what every received message and every poll touches,
 * then configuration and counters, last the history, which is large and is written only when the
 * state machine runs a row.
 */
struct erps {
    uint32_t magic;
    int depth;             /* re-entrancy guard */
    erps_state_t state;
    erps_port_t cmd_port;  /* port of the latched operator command */
    bool running;
    bool now_valid;
    bool fs_active;        /* latched local operator commands (§10.1.9) */
    bool ms_active;
    bool state_changed;    /* set by a state machine run that changed state */
    bool flush_pending;    /* coalesced flush, committed when the input completes */
    bool flush_retry;      /* the platform failed the last flush: retried from erps_poll() */
    bool fop_pm;
    bool heap;             /* allocated by erps_create() */
    bool destroy_pending;  /* erps_destroy() called from a callback: free on unwind */
    bool reinit;           /* internal error found: run row 1 when the input completes */
    uint8_t last_row;

    erps_time_t now;       /* time of the input being processed */
    erps_time_t next;      /* earliest deadline of all, 0 = not computed since the last input */

    /* timers; ERPS_TIME_NEVER when stopped */
    erps_time_t wtr_deadline;
    erps_time_t wtb_deadline;
    erps_time_t guard_deadline;
    erps_time_t retry_deadline;
    erps_time_t fop_pm_deadline;
    erps_time_t flush_ind_until; /* Event flush indication active until (§10.1.6: 10 ms) */
    erps_time_t last_change;

    struct erps_port port[2];
    erps_req_t top;        /* last request signalled to the state machine */
    struct erps_txslot tx; /* continuous message */
    struct erps_txslot ev; /* event burst (parallel, §10.1.3) */
    erps_ops_t ops;
    void *user;

    erps_config_t cfg;
    erps_counters_t ctr;

    /* debugging */
    erps_trace_t *cur;     /* == &pend while a row is running, else NULL */
    erps_trace_t pend;     /* entry being filled; stored in hist[] when the row completes */
    uint32_t seq;
    uint8_t rows_hit[9];
    uint32_t hist_next;    /* next slot to write */
    uint32_t hist_count;
    erps_trace_t hist[ERPS_HISTORY_MAX];
};

static_assert(offsetof(struct erps, cfg) <= 640, "the part used by every input has grown");
static_assert(offsetof(struct erps, hist) + sizeof(erps_trace_t[ERPS_HISTORY_MAX]) ==
                  sizeof(struct erps),
              "the history must stay last");
static_assert(sizeof(struct erps) <= sizeof(erps_static_t), "erps_static_t is too small");
static_assert(ERPS_ALIGNOF(struct erps) <= ERPS_ALIGNOF(erps_static_t), "erps_static_t: alignment");

/* ---- messages -------------------------------------------------------------------------------
 *
 *   ERPS_LOG(e, NOTICE, PORT, "port %d: signal fail", p);     level ERR WARN NOTICE INFO
 *   ERPS_DBG(e, RX, "dropped: %s", why);                      "debug erps rx"
 *   ERPS_TRC(e, RX, "%s", dump);                              same switch, more detail
 *
 * The arguments are not evaluated while the message is off. If preparing them takes more than an
 * expression, put it under "if (ERPS_DBG_ON(e, RX))". */
#define ERPS_MSG_ON(e, lvl, cat)                                                             \
    ((int)(lvl) <= ERPS_PORT_LOG_MAX &&                                                      \
     ERPS_PORT_UNLIKELY((lvl) <= (e)->cfg.log_level ||                                       \
                        ((e)->cfg.debug & (unsigned)(cat)) != 0u))
#define ERPS_LOG(e, lvl, cat, ...)                                                           \
    do {                                                                                     \
        if (ERPS_MSG_ON(e, ERPS_LOG_##lvl, ERPS_CAT_##cat))                                  \
            erps__log(e, ERPS_LOG_##lvl, ERPS_CAT_##cat, __VA_ARGS__);                       \
    } while (0)
#define ERPS_DBG(e, cat, ...) ERPS_LOG(e, DEBUG, cat, __VA_ARGS__)
#define ERPS_TRC(e, cat, ...) ERPS_LOG(e, TRACE, cat, __VA_ARGS__)
#define ERPS_DBG_ON(e, cat) ERPS_MSG_ON(e, ERPS_LOG_DEBUG, ERPS_CAT_##cat)
#define ERPS_TRC_ON(e, cat) ERPS_MSG_ON(e, ERPS_LOG_TRACE, ERPS_CAT_##cat)

ERPS_PORT_COLD ERPS_PORT_PRINTF(4, 5) void erps__log(erps_t *e, erps_log_level_t lvl, unsigned cat,
                                                     const char *fmt, ...);

/* The state of the ring is impossible. Count it, report it, and restart from row 1. */
ERPS_PORT_COLD void erps__internal_error(erps_t *e, const char *what);

/* ---- erps.c ---------------------------------------------------------------------------- */
void erps__notify(erps_t *e, erps_event_t *ev);
void erps__platform_error(erps_t *e, const char *op, int rc, erps_port_t port);
void erps__port_set(erps_t *e, erps_port_t p, bool blocked);
erps_time_t erps__deadline_after(const erps_t *e, uint64_t ms);
bool erps__blocks_confirmed(const erps_t *e);
erps_time_t erps__next(erps_t *e); /* erps_next_deadline() that keeps the result */

/* Saturating time addition: never wraps into the past, never reaches ERPS_TIME_NEVER. */
static inline erps_time_t erps__tadd(erps_time_t t, erps_time_t d)
{
    return (t >= ERPS_TIME_NEVER - 1 - d) ? ERPS_TIME_NEVER - 1 : t + d;
}

static inline erps_event_t erps__event(erps_event_type_t type)
{
    erps_event_t ev;
    ERPS_PORT_MEMSET(&ev, 0, sizeof ev);
    ev.type = type;
    return ev;
}

/* A running ring is in one of the states A..E of Table 10-2. */
static inline bool erps__state_valid(erps_state_t s)
{
    return (int)s >= (int)ERPS_STATE_IDLE && (int)s <= (int)ERPS_STATE_PENDING;
}

static inline erps_port_t erps__other(erps_port_t p)
{
    return p == ERPS_PORT0 ? ERPS_PORT1 : ERPS_PORT0;
}
static inline bool erps__is_owner(const erps_t *e)
{
    return e->cfg.role == ERPS_ROLE_RPL_OWNER;
}
static inline bool erps__is_neighbour(const erps_t *e)
{
    return e->cfg.role == ERPS_ROLE_RPL_NEIGHBOUR;
}
/* Revertive mode as seen by the state machine (compat v1 forces revertive, §10.1.13 a2). */
static inline bool erps__revertive(const erps_t *e)
{
    return e->cfg.compat_version == 1 ? true : e->cfg.revertive;
}
static inline uint8_t erps__ports_mask(const erps_t *e)
{
    return (uint8_t)((e->port[0].blocked ? 1u : 0u) | (e->port[1].blocked ? 2u : 0u));
}
static inline uint8_t erps__sf_mask(const erps_t *e)
{
    return (uint8_t)((e->port[0].sf ? 1u : 0u) | (e->port[1].sf ? 2u : 0u));
}

/* ---- priority.c ------------------------------------------------------------------------ */
void erps__prio_persistent(const erps_t *e, erps_req_t *out);
bool erps__req_same(const erps_req_t *a, const erps_req_t *b);
void erps__prio_event(erps_t *e, const erps_req_t *ev);
void erps__prio_raps(erps_t *e, const erps_req_t *ev);
erps_err_t erps__prio_command(erps_t *e, erps_cmd_t cmd, erps_port_t port, erps_reject_t *why);

/* ---- fsm.c ------------------------------------------------------------------------------ */
void erps__fsm_init(erps_t *e);                          /* row 1 */
void erps__fsm_run(erps_t *e, const erps_req_t *req);    /* rows 2..71 */
uint8_t erps__fsm_row(erps_state_t s, erps_req_type_t t);
bool erps__fsm_row_is_noop(erps_state_t s, erps_req_type_t t);

/* ---- tx.c ------------------------------------------------------------------------------- */
void erps__tx_start(erps_t *e, const erps_raps_msg_t *m);
void erps__tx_stop(erps_t *e);
void erps__tx_event(erps_t *e);
void erps__tx_release(erps_t *e); /* start held messages once the blocks are confirmed */
void erps__tx_poll(erps_t *e);
erps_time_t erps__tx_next(const erps_t *e);
void erps__tx_reset(erps_t *e);
bool erps__msg_same(const erps_raps_msg_t *a, const erps_raps_msg_t *b);

/* ---- flush.c ---------------------------------------------------------------------------- */
void erps__flush_rx(erps_t *e, erps_port_t p, const erps_raps_msg_t *m);
void erps__flush_clear_pairs(erps_t *e);
void erps__flush_request(erps_t *e);
void erps__flush_commit(erps_t *e);

/* ---- fop.c ------------------------------------------------------------------------------ */
void erps__fop_rx(erps_t *e, erps_port_t p, const erps_raps_msg_t *m);
void erps__fop_poll(erps_t *e);
erps_time_t erps__fop_next(const erps_t *e);
void erps__fop_reset(erps_t *e);

/* ---- trace.c ---------------------------------------------------------------------------- */
void erps__trace_begin(erps_t *e, const erps_req_t *req, uint8_t row);
void erps__trace_action(erps_t *e, erps_action_t a);
void erps__trace_tx(erps_t *e, const erps_raps_msg_t *m);
void erps__trace_end(erps_t *e);

/* ---- names.c ---------------------------------------------------------------------------- */
int erps__fmt_mac(const uint8_t mac[6], char *buf, size_t len);

/* ---- test hooks: hidden (not exported), used by unit tests ------------------------------ */
/* Run one Table 10-2 row for an arbitrary request, bypassing the priority logic. */
void erps__test_fsm_run(erps_t *e, const erps_req_t *req, erps_time_t now);
void erps__test_set_state(erps_t *e, erps_state_t s);

#ifdef __cplusplus
}
#endif

#endif /* ERPS_INTERNAL_H */
