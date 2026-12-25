/* SPDX-License-Identifier: Apache-2.0 */
/*
 * erps_rt_self_test(): does the platform do what the library needs? Two ports of the switch are connected
 * with one cable, so what leaves one arrives at the other. A ring on both has one port blocked all the time,
 * and hears itself.
 */
#include "rt_internal.h"

#define RING "SELFTEST"
#define PAUSE ERPS_USEC(200) /* between two looks: the precision of what is measured */
#define NAP ERPS_MSEC(20)
#define HELD_UP ERPS_MSEC(5) /* worth to be mentioned */
#define SLOW \
    ERPS_MSEC(50) /* a failure must be known this long after the CCM have been missing for 3.5 intervals */

struct test {
    erps_rt_t *rt;
    erps_rt_out_fn out;
    void *ctx;
    erps_ring_config_t config;
    struct rt_ring *ring;
    int failed;
    bool quit;        /* erps_rt_quit(): what follows fails at once and without a message */
    unsigned refused; /* calls of set_port_state() */
    bool unsure;      /* a port may be open although the ring takes it for blocked */
    char err[160];
    ERPS_PORT_EVENT_T pause;
    erps_time_t held_up; /* the longest time between two looks */
};

ERPS_PORT_PRINTF(4, 0)
static void print_line(struct test *t, const char *kind, const char *name, const char *fmt, va_list ap)
{
    char text[256], line[300];
    if (t->quit || !t->out)
        return;
    (void)ERPS_PORT_VSNPRINTF(text, sizeof text, fmt, ap);
    (void)ERPS_PORT_SNPRINTF(line, sizeof line, "%-5s %-12s %s\n", kind, name, text);
    t->out(t->ctx, line);
}

ERPS_PORT_PRINTF(4, 5)
static void result(struct test *t, bool ok, const char *name, const char *fmt, ...)
{
    va_list ap;
    t->failed += !ok;
    va_start(ap, fmt);
    print_line(t, ok ? "ok" : "FAIL", name, fmt, ap);
    va_end(ap);
}

/* Good to know, but no fault. */
ERPS_PORT_PRINTF(3, 4)
static void note(struct test *t, const char *name, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    print_line(t, "note", name, fmt, ap);
    va_end(ap);
}

static unsigned ms(erps_time_t us)
{
    return (unsigned)((us + 500u) / 1000u);
}

/* Run until done(), at most @limit. *took is the time until then. */
static bool run_until(struct test *t, bool (*done)(const struct test *), erps_time_t limit, erps_time_t *took)
{
    erps_rt_t *rt = t->rt;
    const erps_time_t begin = erpsi_rt_now(rt);
    erps_time_t before = 0;
    for (;;) {
        (void)erps_rt_process(rt);
        ERPS_PORT_MUTEX_LOCK(&rt->lock);
        t->quit = rt->in.quit;
        ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
        *took = erpsi_rt_now(rt) - begin;
        t->held_up = *took - before > t->held_up ? *took - before : t->held_up;
        before = *took;
        if (t->quit)
            return false;
        if (done(t))
            return true;
        if (*took > limit)
            return false;
        ERPS_PORT_EVENT_WAIT(&t->pause, PAUSE);
    }
}

static bool start_ring(struct test *t, const char *name)
{
    erps_err_t rc = erps_rt_ring_apply(t->rt, &t->config, ERPS_APPLY_RESTART, t->err, sizeof t->err);
    t->ring = erpsi_rt_ring_find(t->rt, RING);
    if (rc == ERPS_OK && t->ring && t->ring->e)
        return true;
    result(t, false, name, "%s", t->err);
    return false;
}

/* Everything here waits by the clock: a wrong one would make it wait for ever. */
static bool test_clock(struct test *t)
{
    const erps_time_t begin = erpsi_rt_now(t->rt);
    ERPS_PORT_EVENT_WAIT(&t->pause, NAP);
    const erps_time_t took = erpsi_rt_now(t->rt) - begin;
    const bool ok = took >= NAP / 2u && took <= NAP * 100u;
    result(t, ok, "clock",
           ok ? "a wait of %lu us takes %llu us"
              : "a wait of %lu us takes %llu us: does the clock count microseconds?",
           (unsigned long)NAP, (unsigned long long)took);
    return ok;
}

/* ---- ports --------------------------------------------------------------------------------------------- */

static bool links_up(const struct test *t)
{
    return !t->ring->reasons[0] && !t->ring->reasons[1];
}

static uint64_t heard(const struct test *t, int p)
{
    erps_counters_t c;
    return erps_get_counters(t->ring->e, &c) == ERPS_OK ? c.port[p].rx_raps[ERPS_MSG_NR] : 0u;
}

static bool both_heard(const struct test *t)
{
    return heard(t, 0) && heard(t, 1);
}

static bool all_confirmed(const struct test *t)
{
    erps_status_t s;
    return erps_get_status(t->ring->e, &s) == ERPS_OK && !s.port[0].hw_pending && !s.port[1].hw_pending;
}

/* Returns whether there is a link; without one nothing else can work. */
static bool test_ports(struct test *t)
{
    const erps_port_cfg_t *port = t->ring->run.cfg.port;
    erps_time_t took;
    bool ok = run_until(t, links_up, ERPS_SEC(5), &took);
    result(t, ok, "link", "port0 %s: handle %lu, %s; port1 %s: handle %lu, %s", port[0].name,
           (unsigned long)port[0].handle, t->ring->reasons[0] ? "down" : "up", port[1].name,
           (unsigned long)port[1].handle, t->ring->reasons[1] ? "down" : "up");
    if (!ok)
        return false;

    ok = run_until(t, both_heard, ERPS_SEC(6), &took); /* R-APS come every 5 s */
    if (ok)
        result(t, ok, "r-aps", "sent and received on both ports, also on the blocked one, after %u ms",
               ms(took));
    else
        result(t, ok, "r-aps",
               "nothing from port%d has arrived at port%d: cable, tx(), or erps_rt_rx() without "
               "the VLAN tag%s",
               heard(t, 0) ? 0 : 1, heard(t, 0) ? 1 : 0,
               heard(t, 1) ? "; port0 is blocked, it must receive all the same" : "");
    return true;
}

/* ---- blocking, flush ----------------------------------------------------------------------------------- */

static bool switch_port(struct test *t, int p, unsigned block, erps_time_t *slowest)
{
    erps_rt_t *rt = t->rt;
    t->ring->pub.block[p] = block;
    for (unsigned tries = 0;; tries++) {
        const erps_time_t begin = erpsi_rt_now(rt);
        rt->busy = true; /* as whenever the runtime calls the platform */
        const int rc = rt->p.set_port_state(rt->ctx, &t->ring->pub, t->ring->run.cfg.port[p].handle, block);
        rt->busy = false;
        const erps_time_t took = erpsi_rt_now(rt) - begin;
        *slowest = took > *slowest ? took : *slowest;
        if (rc == 0)
            return true;
        t->refused++;
        if (tries == 4u)
            return false;
        ERPS_PORT_EVENT_WAIT(&t->pause, ERPS_MSEC(1) << tries);
    }
}

/* One port is open. Change the places of the two and change them back; one is always blocked. */
static bool switch_both(struct test *t, int open, erps_time_t *slowest)
{
    const unsigned both = ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS;
    const unsigned was[2] = { t->ring->pub.block[0], t->ring->pub.block[1] };
    return switch_port(t, open, both, slowest) && switch_port(t, !open, 0, slowest) &&
           switch_port(t, !open, was[!open], slowest) && switch_port(t, open, was[open], slowest);
}

static void test_switch(struct test *t)
{
    erps_time_t slowest = 0, took;
    if (!run_until(t, all_confirmed, ERPS_SEC(2), &took)) {
        result(t, false, "blocking", "set_port_state() reports an error again and again");
        return;
    }
    const int open = t->ring->pub.block[0] == 0u ? 0 : 1;
    bool ok = true;
    for (int i = 0; i < 10 && ok; i++)
        ok = switch_both(t, open, &slowest);
    if (!ok) { /* no matter which one is open now */
        t->rt->busy = true;
        t->unsure = erpsi_rt_ring_leave_ports(t->ring, ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS) != ERPS_OK;
        t->rt->busy = false;
    }
    result(t, ok, "blocking",
           ok ? "set_port_state() takes up to %u.%03u ms"
              : "set_port_state() reports an error again and again (after %u.%03u ms)",
           (unsigned)(slowest / 1000u), (unsigned)(slowest % 1000u));
    if (ok && t->refused)
        note(t, "blocking",
             "%u calls reported an error at first. A ring repeats such a call only after 100 ms: "
             "if the switch is busy for a shorter time, repeat it in set_port_state()",
             t->refused);

    erps_time_t begin = erpsi_rt_now(t->rt);
    t->rt->busy = true;
    ok = t->rt->p.flush_fdb(t->rt->ctx, &t->ring->pub) == 0;
    t->rt->busy = false;
    took = erpsi_rt_now(t->rt) - begin;
    result(t, ok, "flush", "flush_fdb() %s %u.%03u ms", ok ? "takes" : "reports an error after",
           (unsigned)(took / 1000u), (unsigned)(took % 1000u));
}

/* ---- continuity check ---------------------------------------------------------------------------------- */

static bool sessions_ok(const struct test *t)
{
    return t->ring->cc[0]->state == 0u && t->ring->cc[1]->state == 0u;
}

static bool rdi_arrives(const struct test *t)
{
    return (t->ring->cc[1]->state & ERPS_CC_RDI) != 0u;
}

static bool loss_found(const struct test *t)
{
    return t->ring->cc[0]->signal_fail;
}

static const char *states(struct test *t)
{
    char s[2][64];
    for (int p = 0; p < 2; p++)
        (void)erps_cc_state_format(t->ring->cc[p]->state, s[p], sizeof s[p]);
    (void)ERPS_PORT_SNPRINTF(t->err, sizeof t->err, "port0 %s, port1 %s", s[0], s[1]);
    return t->err;
}

static void test_cc(struct test *t, erps_cc_mode_t mode)
{
    const char *const name = mode == ERPS_CC_HARDWARE ? "ccm hardware" : "ccm software";
    const erps_time_t loss = (erps_time_t)erps_cc_interval_us(t->config.cc.port[0].interval) * 7u / 2u;
    erps_time_t took;
    t->config.cc.mode = mode;
    if (!start_ring(t, name))
        return;
    bool ok = run_until(t, sessions_ok, loss + ERPS_SEC(2), &took);
    if (!ok) {
        result(t, ok, name, "%s: do CCM leave both ports and arrive, also on the blocked one?", states(t));
        return;
    }
    result(t, ok, name, "both ends hear each other after %u ms", ms(took));

    if (mode == ERPS_CC_SOFTWARE || t->rt->p.cc_set_rdi) {
        const uint32_t handle = t->ring->run.cfg.port[0].handle;
        (void)erps_rt_sf(t->rt, handle, true);
        ok = run_until(t, rdi_arrives, loss + ERPS_SEC(2), &took);
        (void)erps_rt_sf(t->rt, handle, false);
        if (ok)
            result(t, ok, name, "RDI of port0 is seen at port1 after %u ms", ms(took));
        else
            result(t, ok, name, "RDI of port0 is not seen at port1: cc_set_rdi(), or the event for it");
        (void)run_until(t, sessions_ok, loss + ERPS_SEC(2), &took);
    }

    /* The CCM of port 1 end. An event must tell it; to find out by asking once a second is too slow. */
    t->rt->cc_get_at = ERPS_TIME_NEVER;
    erpsi_rt_cc_release(t->rt, t->ring->cc[1]);
    t->ring->cc[1] = NULL;
    ok = run_until(t, loss_found, loss + ERPS_SEC(2), &took);
    if (!ok)
        result(t, ok, name, "port0 does not notice that no more CCM come%s",
               mode == ERPS_CC_HARDWARE ? ": is erps_rt_cc_event() called?" : "");
    else
        result(t, took <= loss + SLOW, name, "loss is noticed after %u ms; 3.5 intervals are %u ms", ms(took),
               ms(loss));
    if (erpsi_rt_cc_open(t->ring, ERPS_PORT1, &t->ring->cc[1], t->err, sizeof t->err) != ERPS_OK) {
        result(t, false, name, "a second time: %s", t->err);
        return;
    }
    ok = run_until(t, sessions_ok, loss + ERPS_SEC(2), &took);
    result(t, ok, name, ok ? "and works again after %u ms" : "but does not work again within %u ms",
           ms(took));
}

/* ---- all of it ----------------------------------------------------------------------------------------- */

static bool configure(struct test *t, const erps_self_test_t *o)
{
    erps_config_t *c = &t->config.cfg;
    uint8_t mac[6];
    erps_ring_config_init(&t->config);
    erpsi_rt_copy_text(c->name, sizeof c->name, RING);
    erpsi_rt_copy_text(c->port[0].name, sizeof c->port[0].name, o->port0);
    erpsi_rt_copy_text(c->port[1].name, sizeof c->port[1].name, o->port1);
    c->raps_vid = o->raps_vid;
    if (!t->rt->p.system_mac || t->rt->p.system_mac(t->rt->ctx, mac) != 0) {
        c->node_id[0] = 0x02;
        c->node_id[5] = 0x01;
    }
    erps_vlans_add(&t->config.vlans, o->vlan);
    for (int p = 0; p < 2; p++) {
        erps_cc_port_config_t *cc = &t->config.cc.port[p];
        (void)erps_meg_id_icc(RING, cc->meg_id);
        cc->mep = (uint16_t)(1 + p);
        cc->peer = (uint16_t)(2 - p);
        cc->interval = o->interval;
    }
    t->config.enabled = true;
    return strlen(o->port0) < sizeof c->port[0].name && strlen(o->port1) < sizeof c->port[1].name &&
           o->vlan >= 1u && o->vlan <= 4094u && erps_cc_interval_us(o->interval) != 0u;
}

int erps_rt_self_test(erps_rt_t *rt, const erps_self_test_t *o, erps_rt_out_fn out, void *out_ctx)
{
    struct test t;
    if (!rt || !o || !o->port0 || !o->port1)
        return -1;
    ERPS_PORT_MEMSET(&t, 0, sizeof t);
    t.rt = rt;
    t.out = out;
    t.ctx = out_ctx;
    if (!configure(&t, o) || erps_rt_process(rt) != ERPS_OK || ERPS_PORT_EVENT_INIT(&t.pause) != 0)
        return -1;
    if (rt->n_rings != 0u) /* they could use the same ports */
        result(&t, false, "start", "rings are configured already");
    else if (test_clock(&t) && start_ring(&t, "start") && test_ports(&t)) {
        test_switch(&t);
        if (rt->p.cc_create && !t.unsure)
            test_cc(&t, ERPS_CC_HARDWARE);
        if (!t.unsure)
            test_cc(&t, ERPS_CC_SOFTWARE);
    }
    if (erpsi_rt_ring_find(rt, RING)) {
        const bool ok = erps_rt_ring_delete(rt, RING) == ERPS_OK && !t.unsure;
        (void)erps_rt_ring_delete(rt, RING); /* it stays after an error, but only the first time */
        result(&t, ok, "end",
               ok ? "both ports are blocked, the ring is deleted"
                  : "set_port_state() or ring_down() has failed: a port may be open, check both");
    }
    if (t.held_up > HELD_UP)
        note(&t, "time",
             "the test itself was held up for up to %u ms, by a slow platform function or a busy CPU",
             ms(t.held_up));
    ERPS_PORT_EVENT_DESTROY(&t.pause);
    return t.failed;
}
