/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The runtime: lifecycle, the loop of the ERPS thread, and synchronous calls from other threads.
 *
 * One round of the loop (step()): frames and link changes in the order in which they came, timers, calls.
 * Each input is handled with the time at which it came, and timers that ended before it run before it.
 * So a busy CPU delays the protocol but does not change what it decides.
 */
#include "rt_internal.h"

#define DEFAULT_FRAMES 256u
#define DEFAULT_PORTS 512u
#define DEFAULT_LOG 256u
#define MAX_FRAMES 65536u
#define MAX_PORTS 65536u
#define MAX_LOG 65536u
#define RESYNC_AGAIN ERPS_MSEC(100) /* after an unknown link state */
#define RESYNC_TRIES 50u

erps_time_t erpsi_rt_now(erps_rt_t *rt)
{
    return rt->p.now ? rt->p.now(rt->ctx) : (erps_time_t)ERPS_PORT_NOW_US();
}

void erpsi_rt_call_end(erps_rt_t *rt, const char *name, erps_time_t begin)
{
    erps_time_t end = erpsi_rt_now(rt);
    if (end > begin && end - begin > rt->call_max_us) {
        rt->call_max_us = end - begin;
        rt->call_max_name = name;
    }
}

static erps_time_t next_deadline(erps_rt_t *rt);

/* ---- synchronous calls ------------------------------------------------------------------------ */

static void run_here(erps_rt_t *rt, void (*fn)(erps_rt_t *, void *), void *arg)
{
    rt->busy = true;
    erps_time_t t = erpsi_rt_now(rt);
    if (t > rt->now)
        rt->now = t;
    fn(rt, arg);
    rt->busy = false;
}

/* Is this the ERPS thread? If so it stays that until go_out(): a thread that has just been created to run the
 * runtime waits while the thread that has created it configures a ring. Any other thread is a visitor until
 * go_out(): erps_rt_destroy() waits for it. */
static bool come_in(erps_rt_t *rt)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    bool own = ERPS_PORT_THREAD_SAME(rt->in.owner, ERPS_PORT_THREAD_SELF());
    rt->in.own_calls += own;
    rt->in.visitors += !own;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    return own;
}

static void go_out(erps_rt_t *rt, bool own)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    rt->in.own_calls -= own;
    rt->in.visitors -= !own;
    erpsi_rt_left(rt);
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
}

/* The calling thread becomes the ERPS thread. ERPS_E_STATE: another one is running the runtime. */
static erps_err_t take_over(erps_rt_t *rt, bool serve)
{
    for (;;) {
        ERPS_PORT_MUTEX_LOCK(&rt->lock);
        bool running = rt->in.running;
        bool wait = rt->in.own_calls != 0u && !ERPS_PORT_THREAD_SAME(rt->in.owner, ERPS_PORT_THREAD_SELF());
        rt->in.wanted = wait && !running;
        if (!running && !wait) {
            rt->in.before = rt->in.owner;
            rt->in.owner = ERPS_PORT_THREAD_SELF();
            rt->in.running = rt->in.served = serve;
        }
        ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
        if (running)
            return ERPS_E_STATE;
        if (!wait)
            return ERPS_OK;
        ERPS_PORT_EVENT_WAIT(&rt->handover, ERPS_PORT_FOREVER);
    }
}

/* Called from inside a platform function or a function of erps_rt_fd_add()? */
static bool nested(erps_rt_t *rt)
{
    bool own = come_in(rt);
    bool inside = own && (rt->busy || rt->polling);
    go_out(rt, own);
    return inside;
}

/* erpsi_rt_call() in the ERPS thread. */
static erps_err_t call_here(erps_rt_t *rt, void (*fn)(erps_rt_t *, void *), void *arg, bool reads)
{
    if (rt->busy) {
        if (!reads)
            return ERPS_E_BUSY;
        fn(rt, arg);
        return ERPS_OK;
    }
    run_here(rt, fn, arg);
#if ERPS_PORT_LINUX_LOOP
    erpsi_rt_loop_arm(rt, next_deadline(rt)); /* the host may be waiting for the descriptor */
#endif
    return ERPS_OK;
}

/* erpsi_rt_call() in another thread: leave the call in the inbox and wait. */
static erps_err_t call_there(erps_rt_t *rt, void (*fn)(erps_rt_t *, void *), void *arg)
{
    struct rt_request c;
    c.next = NULL;
    c.fn = fn;
    c.arg = arg;
    c.done = false;
    if (ERPS_PORT_EVENT_INIT(&c.finished) != 0)
        return ERPS_E_NOMEM;
    bool signal = false;
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    bool served = rt->in.served;
    if (served) {
        if (rt->in.calls)
            rt->in.last_call->next = &c;
        else
            rt->in.calls = &c;
        rt->in.last_call = &c;
        signal = erpsi_rt_post(rt);
    }
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (signal)
        erpsi_rt_signal(rt);
    if (served)
        ERPS_PORT_EVENT_WAIT(&c.finished, ERPS_PORT_FOREVER);
    ERPS_PORT_EVENT_DESTROY(&c.finished);
    return c.done ? ERPS_OK : ERPS_E_STATE;
}

static erps_err_t call(erps_rt_t *rt, void (*fn)(erps_rt_t *, void *), void *arg, bool reads)
{
    bool own = come_in(rt);
    erps_err_t rc = own ? call_here(rt, fn, arg, reads) : call_there(rt, fn, arg);
    go_out(rt, own);
    return rc;
}

erps_err_t erpsi_rt_call(erps_rt_t *rt, void (*fn)(erps_rt_t *, void *), void *arg)
{
    return call(rt, fn, arg, false);
}

erps_err_t erpsi_rt_call_read(erps_rt_t *rt, void (*fn)(erps_rt_t *, void *), void *arg)
{
    return call(rt, fn, arg, true);
}

/* c is on the stack of a waiting thread and is gone as soon as its event is set. */
static void finish_calls(erps_rt_t *rt, struct rt_request *c, bool carry_out)
{
    while (c) {
        struct rt_request *next = c->next;
        if (carry_out)
            run_here(rt, c->fn, c->arg);
        c->done = carry_out;
        ERPS_PORT_EVENT_SET(&c->finished);
        c = next;
    }
}

/* Nobody carries out calls any more: let the waiting threads go. */
static void refuse_calls(erps_rt_t *rt)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    struct rt_request *calls = rt->in.calls;
    rt->in.calls = NULL;
    rt->in.served = false;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    finish_calls(rt, calls, false);
}

/* The end of erps_rt_run() and of erps_rt_process(). */
static void ended(erps_rt_t *rt, bool give_back)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    rt->in.running = false;
    if (give_back)
        rt->in.owner = rt->in.before;
    erpsi_rt_left(rt);
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
}

/* Wait until no other thread is in erps_rt_run(), or on its way out of any function. */
static void wait_for_others(erps_rt_t *rt)
{
    for (;;) {
        ERPS_PORT_MUTEX_LOCK(&rt->lock);
        bool wait = rt->in.running || rt->in.visitors != 0u;
        rt->in.wanted = wait;
        ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
        if (!wait)
            return;
        ERPS_PORT_EVENT_WAIT(&rt->handover, ERPS_PORT_FOREVER);
    }
}

/* ---- the loop ----------------------------------------------------------------------------------- */

static erps_time_t next_deadline(erps_rt_t *rt)
{
    const erps_time_t all[] = { erps_mgr_next_deadline(rt->mgr), rt->resync_at, rt->retry_at, rt->cc_at,
                                rt->cc_get_at };
    erps_time_t t = all[0];
    for (size_t i = 1; i < sizeof all / sizeof all[0]; i++)
        t = all[i] < t ? all[i] : t;
    return t;
}

void erpsi_rt_ask_again(erps_rt_t *rt)
{
    rt->resync_tries = RESYNC_TRIES;
    rt->resync_at = erpsi_rt_now(rt) + RESYNC_AGAIN;
}

/* Events were lost. If the platform cannot tell the state of a link either, ask again soon. */
static void resync(erps_rt_t *rt, bool first)
{
    rt->resync_tries = first ? RESYNC_TRIES : rt->resync_tries - 1u;
    rt->resyncs += first;
    rt->resync_at = ERPS_TIME_NEVER;
    if (erpsi_rt_ports_refresh(rt))
        return;
    if (rt->resync_tries)
        rt->resync_at = erpsi_rt_now(rt) + RESYNC_AGAIN;
    else
        erpsi_rt_log(rt, ERPS_LOG_ERR, ERPS_CAT_PLATFORM, NULL, "the state of a link is still unknown");
}

/* Go on to time @t and run the timers that are due by then. */
static void advance(erps_rt_t *rt, erps_time_t t)
{
    if (t > rt->now)
        rt->now = t;
    if (erps_mgr_next_deadline(rt->mgr) <= rt->now)
        (void)erps_mgr_poll(rt->mgr, rt->now);
}

/* Look at the inbox once more, soon. */
static void look_again(erps_rt_t *rt)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    bool signal = erpsi_rt_post(rt);
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (signal)
        erpsi_rt_signal(rt);
}

static void handle_inputs(erps_rt_t *rt, uint32_t raps_end)
{
    /* The queue has a fixed end. States can change again and again meanwhile, so count. */
    uint32_t events = 4u * rt->in.max_ports;
    for (;;) {
        const struct rt_frame *f = erpsi_rt_queue_first(&rt->in.raps, raps_end);
        struct rt_event ev;
        if (events && erpsi_rt_event_next(rt, f ? f->when : ERPS_TIME_NEVER, &ev)) {
            if (--events == 0u)
                look_again(rt);
            advance(rt, ev.when);
            if (ev.cc)
                erpsi_rt_cc_event(rt, ev.cc, ev.state);
            else
                erpsi_rt_rings_port_event(rt, &ev);
            continue;
        }
        if (!f)
            return;
        advance(rt, f->when);
        (void)erps_mgr_rx_frame(rt->mgr, f->port, f->data, f->len, rt->now);
        erpsi_rt_queue_drop_first(rt, &rt->in.raps);
    }
}

/* Say it once per round, not once per frame. */
static void report_drops(erps_rt_t *rt, uint64_t drops)
{
    if (drops <= rt->drops_reported)
        return;
    erpsi_rt_log(rt, ERPS_LOG_WARN, ERPS_CAT_RX, NULL, "receive queue full: %llu R-APS lost, %llu in all",
                 (unsigned long long)(drops - rt->drops_reported), (unsigned long long)drops);
    rt->drops_reported = drops;
}

/* Everything that is due now. Returns false after erps_rt_quit(). */
static bool step(erps_rt_t *rt)
{
    erps_time_t looked = erpsi_rt_now(rt); /* what has arrived until now is in the inbox */
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    rt->in.woken = false; /* whoever posts something from here on signals again */
    struct rt_request *calls = rt->in.calls;
    rt->in.calls = NULL;
    uint32_t raps_end = rt->in.raps.head;
    bool lost_events = rt->in.resync, quit = rt->in.quit;
    rt->in.resync = false;
    uint64_t drops = rt->in.raps.full;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);

    rt->runs++;
    rt->busy = true;
    if (lost_events || rt->resync_at <= looked)
        resync(rt, lost_events);
    if (lost_events || rt->cc_get_at <= looked)
        erpsi_rt_cc_refresh(rt);
    erpsi_rt_cc_check(rt, looked);
    handle_inputs(rt, raps_end);
    erps_time_t now = erpsi_rt_now(rt), due = erps_mgr_next_deadline(rt->mgr);
    due = rt->cc_at < due ? rt->cc_at : due;
    if (due < now && now - due > rt->late_max_us)
        rt->late_max_us = now - due;
    advance(rt, now);
    if (rt->retry_at <= looked || (lost_events && rt->retry_at != ERPS_TIME_NEVER))
        erpsi_rt_rings_retry(rt);
    erpsi_rt_cc_run(rt, looked);
    report_drops(rt, drops);
    rt->busy = false;
    finish_calls(rt, calls, true);
    return !quit;
}

static erps_err_t wait_for_work(erps_rt_t *rt)
{
    erps_time_t due = next_deadline(rt);
#if ERPS_PORT_LINUX_LOOP
    erpsi_rt_loop_arm(rt, due);
    return erpsi_rt_loop_poll(rt, true);
#else
    erps_time_t now = erpsi_rt_now(rt);
    ERPS_PORT_EVENT_WAIT(&rt->wake, due == ERPS_TIME_NEVER ? ERPS_PORT_FOREVER
                                    : due > now            ? due - now
                                                           : 0u);
    return ERPS_OK;
#endif
}

static erps_err_t loop(erps_rt_t *rt)
{
    erps_err_t rc = ERPS_OK;
    while (step(rt) && rc == ERPS_OK)
        rc = wait_for_work(rt);
    if (rc != ERPS_OK) {
        rt->busy = true;
        erpsi_rt_log(rt, ERPS_LOG_ERR, ERPS_CAT_PLATFORM, NULL, "waiting failed: the runtime has ended");
        rt->busy = false;
    }
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    rt->in.quit = false;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    refuse_calls(rt);
    ended(rt, true);
    return rc;
}

erps_err_t erps_rt_run(erps_rt_t *rt)
{
    if (!rt)
        return ERPS_E_INVAL;
    if (nested(rt))
        return ERPS_E_BUSY;
    erps_err_t rc = take_over(rt, true);
    return rc == ERPS_OK ? loop(rt) : rc;
}

void erps_rt_quit(erps_rt_t *rt)
{
    if (!rt)
        return;
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    rt->in.quit = true; /* stays until a loop has seen it */
    bool signal = erpsi_rt_post(rt);
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (signal)
        erpsi_rt_signal(rt);
}

static void thread_main(void *arg)
{
    erps_rt_t *rt = (erps_rt_t *)arg;
    rt->start_result = take_over(rt, true);
    bool runs = rt->start_result == ERPS_OK;
    ERPS_PORT_EVENT_SET(&rt->started);
    if (runs)
        (void)loop(rt);
}

erps_err_t erps_rt_start(erps_rt_t *rt)
{
    if (!rt)
        return ERPS_E_INVAL;
    if (nested(rt))
        return ERPS_E_BUSY;
    if (rt->thread_running)
        return ERPS_E_STATE;
    if (ERPS_PORT_THREAD_CREATE(&rt->thread, thread_main, rt) != 0)
        return ERPS_E_PLATFORM;
    ERPS_PORT_EVENT_WAIT(&rt->started, ERPS_PORT_FOREVER); /* from now on it is the ERPS thread */
    erps_err_t rc = rt->start_result;
    rt->thread_running = rc == ERPS_OK;
    if (rc != ERPS_OK)
        ERPS_PORT_THREAD_JOIN(&rt->thread);
    return rc;
}

erps_err_t erps_rt_stop(erps_rt_t *rt)
{
    if (!rt)
        return ERPS_E_INVAL;
    if (nested(rt)) /* a thread cannot wait for its own end */
        return ERPS_E_BUSY;
    if (!rt->thread_running)
        return ERPS_E_STATE;
    erps_rt_quit(rt);
    ERPS_PORT_THREAD_JOIN(&rt->thread);
    rt->thread_running = false;
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    rt->in.quit = false; /* if the thread had ended before, nobody has seen it */
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    return take_over(rt, false);
}

erps_err_t erps_rt_process(erps_rt_t *rt)
{
    if (!rt)
        return ERPS_E_INVAL;
    if (nested(rt))
        return ERPS_E_BUSY;
    erps_err_t rc = take_over(rt, true);
    if (rc != ERPS_OK)
        return rc;
#if ERPS_PORT_LINUX_LOOP
    rc = erpsi_rt_loop_poll(rt, false);
#endif
    (void)step(rt);
#if ERPS_PORT_LINUX_LOOP
    erpsi_rt_loop_arm(rt, next_deadline(rt));
#endif
    ended(rt, false);
    return rc;
}

erps_time_t erps_rt_next_deadline(erps_rt_t *rt)
{
    return rt ? next_deadline(rt) : ERPS_TIME_NEVER;
}

#if !ERPS_PORT_LINUX_LOOP
int erps_rt_fd(const erps_rt_t *rt)
{
    (void)rt;
    return -1;
}
erps_err_t erps_rt_fd_add(erps_rt_t *rt, int fd, unsigned events, erps_rt_fd_fn fn, void *ctx)
{
    (void)rt, (void)fd, (void)events, (void)fn, (void)ctx;
    return ERPS_E_UNSUPPORTED;
}
erps_err_t erps_rt_fd_mod(erps_rt_t *rt, int fd, unsigned events)
{
    (void)rt, (void)fd, (void)events;
    return ERPS_E_UNSUPPORTED;
}
erps_err_t erps_rt_fd_del(erps_rt_t *rt, int fd)
{
    (void)rt, (void)fd;
    return ERPS_E_UNSUPPORTED;
}
erps_err_t erps_rt_listen(erps_rt_t *rt, const char *path)
{
    (void)rt, (void)path;
    return ERPS_E_UNSUPPORTED;
}
#endif

/* ---- statistics --------------------------------------------------------------------------------- */

void erpsi_rt_get_stats(erps_rt_t *rt, erps_rt_stats_t *out)
{
    ERPS_PORT_MEMSET(out, 0, sizeof *out);
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    out->rx_raps = rt->in.raps.accepted;
    out->rx_ccm = rt->in.rx_ccm;
    out->ccm_unmatched = rt->in.ccm_unmatched;
    out->rx_other = rt->in.rx_other;
    out->rx_too_long = rt->in.rx_too_long;
    out->rx_raps_full = rt->in.raps.full;
    out->rx_raps_peak = rt->in.raps.peak;
    out->stale_cc_events = rt->in.stale_cc_events;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    erps_mgr_unmatched_t um;
    erps_mgr_get_unmatched(rt->mgr, &um);
    out->raps_unmatched = um.count;
    out->resyncs = rt->resyncs;
    out->runs = rt->runs;
    out->late_max_us = rt->late_max_us;
    out->call_max_us = rt->call_max_us;
    out->call_max_name = rt->call_max_name;
}

void erpsi_rt_clear_stats(erps_rt_t *rt)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    rt->in.raps.accepted = rt->in.raps.full = 0;
    rt->in.raps.peak = 0;
    rt->in.rx_other = rt->in.rx_too_long = rt->in.stale_cc_events = 0;
    rt->in.rx_ccm = rt->in.ccm_unmatched = 0;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    rt->drops_reported = 0;
    rt->resyncs = rt->runs = rt->late_max_us = rt->call_max_us = 0;
    rt->call_max_name = "";
    erps_mgr_clear_unmatched(rt->mgr);
}

static void do_get_stats(erps_rt_t *rt, void *arg)
{
    erpsi_rt_get_stats(rt, (erps_rt_stats_t *)arg);
}

erps_err_t erps_rt_get_stats(erps_rt_t *rt, erps_rt_stats_t *out)
{
    return rt && out ? erpsi_rt_call_read(rt, do_get_stats, out) : ERPS_E_INVAL;
}

/* ---- lifecycle ---------------------------------------------------------------------------------- */

static uint32_t size_or(uint32_t wanted, uint32_t standard, uint32_t max)
{
    return wanted == 0 ? standard : wanted < max ? wanted : max;
}

static erps_err_t open_events(erps_rt_t *rt)
{
    ERPS_PORT_EVENT_T *const all[] = { &rt->started, &rt->handover, &rt->wake };
    const size_t count = sizeof all / sizeof all[0];
    size_t ready = 0;
    while (ready < count && ERPS_PORT_EVENT_INIT(all[ready]) == 0)
        ready++;
    if (ready == count)
        return ERPS_OK;
    while (ready > 0) {
        ready--; /* not in the argument: a macro may use it twice */
        ERPS_PORT_EVENT_DESTROY(all[ready]);
    }
    return ERPS_E_PLATFORM;
}

static void free_all(erps_rt_t *rt)
{
#if ERPS_PORT_LINUX_LOOP
    erpsi_rt_loop_close(rt);
#endif
    ERPS_PORT_EVENT_DESTROY(&rt->started);
    ERPS_PORT_EVENT_DESTROY(&rt->handover);
    ERPS_PORT_EVENT_DESTROY(&rt->wake);
    erps_mgr_destroy(rt->mgr);
    erpsi_rt_log_close(rt);
    erpsi_rt_inbox_close(rt);
    ERPS_PORT_FREE(rt);
}

erps_err_t erps_rt_create(const erps_platform_t *platform, void *ctx, const erps_rt_opts_t *opts,
                          erps_rt_t **out)
{
    if (!out)
        return ERPS_E_INVAL;
    *out = NULL;
    if (!platform || platform->abi != ERPS_PLATFORM_ABI || !platform->tx ||
        !platform->set_port_state || !platform->flush_fdb ||
        (platform->cc_create && !platform->cc_delete))
        return ERPS_E_INVAL;
    erps_rt_opts_t o;
    ERPS_PORT_MEMSET(&o, 0, sizeof o);
    if (opts)
        o = *opts;

    erps_rt_t *rt = (erps_rt_t *)ERPS_PORT_MALLOC(sizeof *rt);
    if (!rt)
        return ERPS_E_NOMEM;
    ERPS_PORT_MEMSET(rt, 0, sizeof *rt);
    rt->p = *platform;
    rt->ctx = ctx;
    rt->keep_ports = o.keep_ports;
    rt->log_level = ERPS_LOG_NOTICE;
    rt->call_max_name = "";
    rt->retry_at = rt->resync_at = rt->cc_at = rt->cc_get_at = ERPS_TIME_NEVER;
    erps_err_t rc = erpsi_rt_inbox_open(rt, size_or(o.rx_frames, DEFAULT_FRAMES, MAX_FRAMES),
                                        size_or(o.max_ports, DEFAULT_PORTS, MAX_PORTS));
    if (rc != ERPS_OK) {
        ERPS_PORT_FREE(rt);
        return rc;
    }
    rc = open_events(rt);
    if (rc != ERPS_OK) {
        erpsi_rt_inbox_close(rt);
        ERPS_PORT_FREE(rt);
        return rc;
    }
#if ERPS_PORT_LINUX_LOOP
    rc = erpsi_rt_loop_open(rt);
#endif
    if (rc == ERPS_OK)
        rc = erpsi_rt_log_open(rt, size_or(o.log_entries, DEFAULT_LOG, MAX_LOG));
    if (rc == ERPS_OK) {
        rt->mgr = erps_mgr_create();
        rc = rt->mgr ? ERPS_OK : ERPS_E_NOMEM;
    }
    if (rc != ERPS_OK) {
        free_all(rt);
        return rc;
    }
    rt->now = erpsi_rt_now(rt);
    (void)take_over(rt, false);
    if (rt->p.open) {
        rt->busy = true;
        int failed = rt->p.open(ctx, rt);
        rt->busy = false;
        if (failed) {
#if ERPS_PORT_LINUX_LOOP
            erpsi_rt_ctl_close(rt);
#endif
            free_all(rt);
            return ERPS_E_PLATFORM;
        }
    }
#if ERPS_PORT_LINUX_LOOP
    erpsi_rt_loop_signal(rt); /* erps_rt_fd() is readable: the first round is due */
#endif
    *out = rt;
    return ERPS_OK;
}

erps_err_t erps_rt_destroy(erps_rt_t *rt)
{
    if (!rt)
        return ERPS_OK;
    if (nested(rt))
        return ERPS_E_BUSY;
    if (rt->thread_running)
        (void)erps_rt_stop(rt);
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    bool running = rt->in.running;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (running) /* erps_rt_run() in another thread */
        erps_rt_quit(rt);
    refuse_calls(rt);
    wait_for_others(rt);
    (void)take_over(rt, false); /* what the platform calls from close() is a call of the ERPS thread */

    rt->busy = true;
    erps_err_t rc = erpsi_rt_rings_close(rt);
#if ERPS_PORT_LINUX_LOOP
    erpsi_rt_ctl_close(rt);
#endif
    if (rt->p.close)
        rt->p.close(rt->ctx, rt);
    wait_for_others(rt); /* events have still arrived */
    free_all(rt);
    return rc;
}
