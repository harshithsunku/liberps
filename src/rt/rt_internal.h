/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Internal definitions of the runtime (include/erps/erps_rt.h). Not installed.
 *
 *   rt.c            create, destroy, run, process; synchronous calls from other threads
 *   inbox.c         what other threads leave for the ERPS thread: frames, link states, wake-up
 *   rings.c         ring table: apply, enable, disable, signal fail, status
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

/* State of a port as the other threads report it. A failure is latched in fell until the ERPS thread
 * has seen it, so a short one is not lost, and the times are kept for the hold-off timer. */
struct rt_port {
    uint32_t port;
    uint32_t users;   /* ring ports that are this port */
    uint32_t reports; /* how many, to find out whether one came in between */
    uint8_t reasons;  /* ERPS_SF_LINK, ERPS_SF_EXTERNAL: present state */
    uint8_t fell;     /* the same bits: raised since the last look */
    bool changed;
    erps_time_t fell_at;    /* the first of them */
    erps_time_t changed_at; /* last change */
};

struct rt_port_event {
    erps_time_t when;
    uint32_t port;
    unsigned reasons; /* new state */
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
    erps_ring_config_t cfg; /* as configured; cfg.enabled == (e != NULL) */
    erps_ring_config_t run; /* as running: node ID, port handles and MAC addresses filled in. Stays
                               as it was when the ring has ended */
    erps_ring_t pub;        /* the view of the platform; pub.config == &run */
    erps_t *e;              /* NULL while disabled */
    unsigned reasons[2];    /* ERPS_SF_* per ring port */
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
        struct rt_queue raps, ccm;
        struct rt_port *ports;
        uint32_t n_ports, max_ports;
        bool ports_changed;
        bool resync;
        bool quit;
        bool woken;  /* the ERPS thread has been signalled, or is awake and will look again */
        bool served; /* somebody runs the runtime: queued calls will be carried out */
        ERPS_PORT_THREAD_ID_T owner; /* the ERPS thread */
        unsigned own_calls;          /* calls that it is carrying out itself */
        bool wanted;                 /* another thread waits for the end of these to become the owner */
        struct rt_request *calls, *last_call;
        uint64_t rx_other, rx_too_long;
    } in;

    /* ERPS thread only */
    bool busy;       /* inside the core or a platform function: no nested calls */
    bool polling;    /* inside a function of erps_rt_fd_add(): the runtime must not end */
    erps_time_t now; /* time of the input being handled; never goes back */
    erps_mgr_t *mgr;
    struct rt_ring **rings;
    size_t n_rings, max_rings;
    erps_ring_config_t next; /* rt_ring_apply(): what the ring will run with. Too big for the stack */

    erps_log_level_t log_level; /* of the runtime itself and of new rings */
    uint32_t debug;
    struct rt_log_entry *log;
    uint32_t log_size;
    uint64_t log_next; /* number of messages so far */
    struct rt_monitor *monitors;

    erps_time_t resync_at; /* ask again for link states that were unknown */
    unsigned resync_tries;
    uint64_t resyncs, runs, late_max_us, call_max_us, ccm_unmatched;
    const char *call_max_name;
    uint64_t drops_reported;

    ERPS_PORT_THREAD_T thread; /* erps_rt_start() */
    ERPS_PORT_EVENT_T started;
    ERPS_PORT_EVENT_T handover; /* see in.wanted */
    ERPS_PORT_EVENT_T wake;     /* without the Linux loop */
    bool thread_running;
    struct rt_ctl *ctl;
};

/* ---- rt.c ------------------------------------------------------------------------------------ */
erps_time_t rt_now(erps_rt_t *rt);
/* Run fn(rt, arg) in the ERPS thread and wait for it. ERPS_E_BUSY: called from inside a platform
 * function; ERPS_E_STATE: nobody runs the runtime. */
erps_err_t rt_call(erps_rt_t *rt, void (*fn)(erps_rt_t *rt, void *arg), void *arg);
/* The same for a function that only reads: it also works inside a platform function. */
erps_err_t rt_call_read(erps_rt_t *rt, void (*fn)(erps_rt_t *rt, void *arg), void *arg);

/* After each call of a platform function, which began at @begin: remember the slowest. */
void rt_call_end(erps_rt_t *rt, const char *name, erps_time_t begin);
/* A link state is unknown: ask again soon. */
void rt_ask_again(erps_rt_t *rt);

/* ---- inbox.c --------------------------------------------------------------------------------- */
erps_err_t rt_inbox_open(erps_rt_t *rt, uint32_t frames, uint32_t max_ports);
void rt_inbox_close(erps_rt_t *rt);
/* Lock held: something is in the inbox. True: call rt_signal() after the unlock. */
bool rt_post(erps_rt_t *rt);
void rt_signal(erps_rt_t *rt);
void rt_awake(erps_rt_t *rt);
const struct rt_frame *rt_queue_first(const struct rt_queue *q, uint32_t end);
void rt_queue_drop_first(erps_rt_t *rt, struct rt_queue *q);
/* The earliest change of a port that is not later than @limit, or false. */
bool rt_ports_next(erps_rt_t *rt, erps_time_t limit, struct rt_port_event *out);
/* A ring port starts to use @port: reserve its place and find out its present ERPS_SF_*. */
erps_err_t rt_port_use(erps_rt_t *rt, uint32_t port, unsigned *reasons);
void rt_port_release(erps_rt_t *rt, uint32_t port);
/* Ask port_link() for all ports of rings. rt_ports_next() returns those with news. False: some answers
 * were "unknown". */
bool rt_ports_refresh(erps_rt_t *rt);

/* ---- rings.c --------------------------------------------------------------------------------- */
struct rt_ring *rt_ring_find(const erps_rt_t *rt, const char *name);
erps_err_t rt_ring_apply(erps_rt_t *rt, const erps_ring_config_t *c, unsigned flags, char *err,
                         size_t errlen);
erps_err_t rt_ring_remove(erps_rt_t *rt, struct rt_ring *r, char *err, size_t errlen);
erps_err_t rt_rings_close(erps_rt_t *rt);
void rt_rings_port_event(erps_rt_t *rt, const struct rt_port_event *ev);
void rt_ring_get_status(const struct rt_ring *r, erps_ring_status_t *out);
void rt_get_stats(erps_rt_t *rt, erps_rt_stats_t *out);
void rt_clear_stats(erps_rt_t *rt);
/* Name of the port with this handle, from the configuration of the rings; "?" if none has it. */
const char *rt_port_name(const erps_rt_t *rt, uint32_t port);
/* erps_strerror() with a full sentence for the errors of rt_call(). */
const char *rt_strerror(erps_err_t rc);

/* ---- log.c ----------------------------------------------------------------------------------- */
erps_err_t rt_log_open(erps_rt_t *rt, uint32_t entries);
void rt_log_close(erps_rt_t *rt);
void rt_log_write(erps_rt_t *rt, const erps_log_record_t *rec);
ERPS_PORT_PRINTF(5, 6) void rt_log(erps_rt_t *rt, erps_log_level_t lvl, unsigned cat, const char *ring,
                                   const char *fmt, ...);
/* Kept messages, oldest first: i = 0 .. rt_log_count() - 1. */
uint32_t rt_log_count(const erps_rt_t *rt);
const struct rt_log_entry *rt_log_at(const erps_rt_t *rt, uint32_t i);

/* ---- linux/loop.c ---------------------------------------------------------------------------- */
erps_err_t rt_loop_open(erps_rt_t *rt);
void rt_loop_close(erps_rt_t *rt);
void rt_loop_signal(erps_rt_t *rt);
void rt_loop_arm(erps_rt_t *rt, erps_time_t deadline);
erps_err_t rt_loop_poll(erps_rt_t *rt, bool wait);

/* ---- linux/ctl.c ----------------------------------------------------------------------------- */
void rt_ctl_close(erps_rt_t *rt);

#ifdef __cplusplus
}
#endif

#endif /* ERPS_RT_INTERNAL_H */
