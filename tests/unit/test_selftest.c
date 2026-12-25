/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* erps_rt_self_test(): passes on a good platform, and finds what is wrong with a bad one. */
#include "nos.h"
#include "rt/rt_internal.h"

#include <time.h>

/* The switch of nos.h with a cable between eth1 and eth2, and an engine that hears the CCM of the other. */
static struct {
    bool cut, one_way, untag, stuck_clock, wrong_unit, silent_asic, no_events, no_rdi, deaf_when_blocked,
        quit;
} bad;

static erps_time_t real_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (erps_time_t)ts.tv_sec * 1000000u + (erps_time_t)ts.tv_nsec / 1000u;
}

/* Real time. But if the runtime has nothing to do before its next deadline, it is that time already. */
static bool jump;
static erps_time_t jumped;

static erps_time_t test_now(void *ctx)
{
    const struct nos *n = ctx;
    erps_time_t now = real_now() + jumped;
    if (jump && n->rt && !n->rt->busy && !n->rt->in.states_changed &&
        n->rt->in.raps.head == n->rt->in.raps.tail) {
        erps_time_t next = erps_rt_next_deadline(n->rt);
        if (next != ERPS_TIME_NEVER && next > now) {
            jumped += next - now;
            now = next;
        }
    }
    return bad.stuck_clock ? ERPS_SEC(1) : bad.wrong_unit ? now / 1000u : now;
}

static void over_cable(struct nos *n, uint32_t port, const uint8_t *frame, size_t len)
{
    const uint32_t to = 3u - port;
    uint8_t copy[256];
    if (bad.quit)
        erps_rt_quit(n->rt);
    if ((port != 1 && port != 2) || bad.cut || (bad.one_way && port == 1) || len > sizeof copy ||
        (bad.deaf_when_blocked && nos_block(n, "SELFTEST", to) != 0))
        return;
    memcpy(copy, frame, len);
    if (bad.untag && len > 18) {
        memmove(copy + 12, copy + 16, len - 16);
        len -= 4;
    }
    (void)erps_rt_rx(n->rt, to, copy, len);
}

/* cc_get() of the engine: it hears the session at the other end of the cable, if there is one. */
static int asic_get(void *ctx, uint32_t id, unsigned *state)
{
    struct nos *n = ctx;
    const struct nos_cc *c = nos_cc(n, id), *other = NULL;
    for (size_t i = 0; i < sizeof n->cc / sizeof n->cc[0]; i++)
        if (n->cc[i].active && n->cc[i].s.port == 3u - c->s.port)
            other = &n->cc[i];
    *state = !other || bad.silent_asic ? ERPS_CC_LOC : other->rdi && !bad.no_rdi ? ERPS_CC_RDI : 0;
    return 0;
}

static void asic_tell(struct nos *n)
{
    for (size_t i = 0; i < sizeof n->cc / sizeof n->cc[0] && !bad.no_events; i++) {
        unsigned state;
        if (n->cc[i].active && asic_get(n, n->cc[i].s.id, &state) == 0)
            (void)erps_rt_cc_event(n->rt, n->cc[i].s.id, state, ERPS_CC_ALL);
    }
}

static int asic_create(void *ctx, const erps_cc_session_t *s)
{
    int rc = nos_cc_create(ctx, s);
    asic_tell(ctx);
    return rc;
}

static void asic_delete(void *ctx, uint32_t id)
{
    nos_cc_delete(ctx, id);
    asic_tell(ctx);
}

static int asic_set_rdi(void *ctx, uint32_t id, bool rdi)
{
    int rc = nos_cc_set_rdi(ctx, id, rdi);
    asic_tell(ctx);
    return rc;
}

static struct nos *cabled(bool asic)
{
    erps_platform_t p = nos_platform();
    p.now = test_now;
    if (asic) {
        nos_add_asic(&p);
        p.cc_create = asic_create;
        p.cc_delete = asic_delete;
        p.cc_set_rdi = asic_set_rdi;
        p.cc_get = asic_get;
    }
    struct nos *n = nos_new(&p, NULL);
    n->sent = over_cable;
    return n;
}

static size_t rings(struct nos *n)
{
    size_t count = 99;
    CHECK_EQ(erps_rt_ring_list(n->rt, NULL, 0, &count), ERPS_OK);
    return count;
}

static int self_test(struct nos *n)
{
    static const erps_self_test_t t = { "eth1", "eth2", 100, 10, ERPS_CC_10MS };
    n->out_len = 0;
    n->out[0] = '\0';
    int failed = erps_rt_self_test(n->rt, &t, nos_print, n);
    th_log("%s", n->out);
    CHECK_EQ(rings(n), 0);
    CHECK_EQ(n->ups, n->downs + (n->fail_up ? 1u : 0u));
    if (n->ups && !n->fail_up) { /* what it leaves behind is safe */
        CHECK(nos_block(n, "SELFTEST", 1) == BOTH_BLOCKED || n->fail_state);
        CHECK(nos_block(n, "SELFTEST", 2) == BOTH_BLOCKED || n->fail_state);
    }
    return failed;
}

static struct nos *begin(bool asic)
{
    memset(&bad, 0, sizeof bad);
    jump = true;
    return cabled(asic);
}

/* never both open: that would be a loop over the cable */
static void one_is_blocked(struct nos *n, const char *where, const erps_ring_t *ring)
{
    (void)where;
    (void)ring;
    CHECK((nos_block(n, "SELFTEST", 1) & ERPS_BLOCK_TRAFFIC) ||
          (nos_block(n, "SELFTEST", 2) & ERPS_BLOCK_TRAFFIC));
}

TEST(selftest_of_a_good_platform)
{
    for (int asic = 0; asic < 2; asic++) {
        struct nos *n = begin(asic != 0);
        jump = false;
        n->hook = one_is_blocked;
        CHECK_EQ(self_test(n), 0);
        CHECK(!says(n, "FAIL"));
        CHECK(says(n, "ok    link         port0 eth1: handle 1, up; port1 eth2: handle 2, up"));
        CHECK(says(n, "ok    r-aps"));
        CHECK(says(n, "ok    ccm software RDI of port0"));
        CHECK(says(n, "ok    ccm software loss is noticed after"));
        CHECK_EQ(says(n, "ok    ccm hardware loss is noticed after"), asic != 0);
        /* and again; from now on without waiting */
        jump = true;
        CHECK_EQ(self_test(n), 0);
        nos_end(n);
    }
}

TEST(selftest_finds_faults_of_the_ports)
{
    struct nos *n = begin(false);
    bad.cut = true;
    CHECK(self_test(n) >= 2);
    CHECK(says(n, "ok    link"));
    CHECK(says(n, "FAIL  r-aps        nothing from port1 has arrived at port0"));
    CHECK(says(n, "FAIL  ccm software port0 "));

    memset(&bad, 0, sizeof bad);
    bad.one_way = true;
    CHECK(self_test(n) >= 2);
    CHECK(says(n, "FAIL  r-aps        nothing from port0 has arrived at port1"));

    memset(&bad, 0, sizeof bad);
    bad.deaf_when_blocked = true; /* the usual fault: a blocked port also drops what is for the CPU */
    CHECK(self_test(n) >= 1);
    CHECK(says(n, "port0 is blocked, it must receive all the same"));

    memset(&bad, 0, sizeof bad);
    bad.untag = true;
    CHECK(self_test(n) >= 1);
    CHECK(says(n, "without the VLAN tag"));

    memset(&bad, 0, sizeof bad);
    n->fail_flush = true;
    CHECK(self_test(n) >= 1);
    CHECK(says(n, "FAIL  flush"));
    nos_end(n);
}

TEST(selftest_finds_faults_of_blocking)
{
    struct nos *n = begin(false);
    n->fail_open_port = true;
    CHECK(self_test(n) >= 1);
    CHECK(says(n, "FAIL  blocking     set_port_state() reports an error"));
    n->fail_open_port = false;
    n->fail_up = true;
    CHECK_EQ(self_test(n), 1);
    CHECK(says(n, "FAIL  start        "));
    CHECK(says(n, "no free spanning tree group"));
    n->ups--; /* it is not up */
    n->fail_up = false;
    n->link[2] = 0;
    CHECK(self_test(n) >= 1);
    CHECK(says(n, "FAIL  link         port0 eth1: handle 1, up; port1 eth2: handle 2, down"));
    nos_end(n);
}

static void busy_now_and_then(struct nos *n, const char *where, const erps_ring_t *ring)
{
    static unsigned calls;
    (void)ring;
    if (strcmp(where, "state") == 0)
        n->fail_state = calls++ % 7u == 6u;
}

/* An SDK that is busy for a moment is not a fault: the ring repeats the call. */
TEST(selftest_of_a_switch_that_is_busy_at_times)
{
    struct nos *n = begin(false);
    n->hook = busy_now_and_then;
    CHECK_EQ(self_test(n), 0);
    CHECK(says(n, "ok    blocking"));
    CHECK(says(n, "note  blocking"));
    nos_end(n);
}

/* From the moment when both ports have changed their places the switch refuses everything. */
static void refuses_after_the_change(struct nos *n, const char *where, const erps_ring_t *ring)
{
    if (strcmp(where, "state") == 0 && nos_block(n, "SELFTEST", 1) == 0 && ring->block[0] == BOTH_BLOCKED)
        n->fail_state = true;
}

/* The core did not hear that a port is open, but the test must not say that all is blocked. */
TEST(selftest_that_leaves_a_port_open_says_so)
{
    struct nos *n = begin(false);
    n->hook = refuses_after_the_change;
    CHECK(self_test(n) >= 2);
    CHECK_EQ(nos_block(n, "SELFTEST", 1), 0);
    CHECK(says(n, "FAIL  blocking     set_port_state() reports an error"));
    CHECK(says(n, "FAIL  end"));
    CHECK(!says(n, "ok    end"));
    nos_end(n);
}

/* As above, but only as often as the test tries it. */
static unsigned refusals;
static void refuses_a_few_times(struct nos *n, const char *where, const erps_ring_t *ring)
{
    if (strcmp(where, "down") == 0)
        CHECK(nos_block(n, "SELFTEST", 1) == BOTH_BLOCKED && nos_block(n, "SELFTEST", 2) == BOTH_BLOCKED);
    if (strcmp(where, "state") != 0)
        return;
    n->fail_state = refusals > 0u && nos_block(n, "SELFTEST", 1) == 0 && ring->block[0] == BOTH_BLOCKED;
    refusals -= n->fail_state;
}

/* The core takes the port that is open now for blocked, so the test has to block it itself. */
TEST(selftest_closes_the_port_that_it_has_opened)
{
    struct nos *n = begin(false);
    refusals = 5;
    n->hook = refuses_a_few_times;
    CHECK_EQ(self_test(n), 1);
    CHECK_EQ(refusals, 0);
    CHECK(says(n, "FAIL  blocking     set_port_state() reports an error"));
    CHECK(says(n, "ok    end"));
    CHECK_EQ(nos_block(n, "SELFTEST", 1), BOTH_BLOCKED);
    CHECK_EQ(nos_block(n, "SELFTEST", 2), BOTH_BLOCKED);
    nos_end(n);
}

/* The switch refuses to block the open port when the ring restarts for the test of the CCM. */
static void refuses_at_the_restart(struct nos *n, const char *where, const erps_ring_t *ring)
{
    static unsigned states;
    (void)ring;
    if (strcmp(where, "up") == 0)
        states = 0;
    states += strcmp(where, "state") == 0;
    if (strcmp(where, "flush") == 0 && states > 30u) /* the last thing before the CCM */
        n->fail_state = true;
}

TEST(selftest_that_leaves_a_port_open_later_says_so_too)
{
    for (int asic = 0; asic < 2; asic++) {
        struct nos *n = begin(asic != 0);
        n->hook = refuses_at_the_restart;
        CHECK(self_test(n) >= 2);
        CHECK(says(n, "ok    blocking"));
        CHECK(says(n, asic ? "FAIL  ccm hardware" : "FAIL  ccm software"));
        CHECK_EQ(nos_block(n, "SELFTEST", 2), 0);
        CHECK(says(n, "FAIL  end"));
        CHECK(!says(n, "ok    end"));
        nos_end(n);
    }
}

TEST(selftest_finds_faults_of_the_hardware_ccm)
{
    struct nos *n = begin(true);
    bad.silent_asic = true;
    CHECK_EQ(self_test(n), 1);
    CHECK(says(n, "FAIL  ccm hardware port0 "));
    CHECK(says(n, "ok    ccm software loss is noticed after"));

    memset(&bad, 0, sizeof bad);
    bad.no_rdi = true;
    CHECK_EQ(self_test(n), 1);
    CHECK(says(n, "FAIL  ccm hardware RDI of port0 is not seen at port1"));

    memset(&bad, 0, sizeof bad);
    bad.no_events = true;
    CHECK_EQ(self_test(n), 1);
    CHECK(says(
        n, "FAIL  ccm hardware port0 does not notice that no more CCM come: is erps_rt_cc_event() called?"));

    memset(&bad, 0, sizeof bad);
    n->cc_refuse_port = 3; /* eth2 */
    CHECK_EQ(self_test(n), 1);
    CHECK(says(n, "FAIL  ccm hardware port1 continuity check: the hardware does not take this session"));
    nos_end(n);
}

TEST(selftest_finds_a_wrong_clock)
{
    struct nos *n = begin(false);
    bad.stuck_clock = true;
    CHECK_EQ(self_test(n), 1);
    CHECK(says(n, "FAIL  clock        a wait of 20000 us takes 0 us"));
    bad.stuck_clock = false;
    bad.wrong_unit = true;
    CHECK_EQ(self_test(n), 1);
    CHECK(says(n, "FAIL  clock        a wait of 20000 us takes 2"));
    nos_end(n);
}

TEST(selftest_ends_after_quit)
{
    struct nos *n = begin(true);
    bad.quit = true;
    erps_time_t begin_at = real_now();
    CHECK(self_test(n) > 0);
    CHECK(real_now() - begin_at < ERPS_SEC(1));
    nos_end(n);
}

TEST(selftest_wants_a_free_switch)
{
    static const erps_self_test_t good = { "eth1", "eth2", 100, 10, ERPS_CC_10MS };
    struct nos *n = begin(false);
    erps_self_test_t t = good;
    CHECK(erps_rt_self_test(NULL, &t, NULL, NULL) < 0);
    CHECK(erps_rt_self_test(n->rt, NULL, NULL, NULL) < 0);
    t.port1 = NULL;
    CHECK(erps_rt_self_test(n->rt, &t, NULL, NULL) < 0);
    t.port1 = "a name that is longer than any port name may be, by far, whatever the limit is just now";
    CHECK(erps_rt_self_test(n->rt, &t, NULL, NULL) < 0);
    t = good;
    t.vlan = 0;
    CHECK(erps_rt_self_test(n->rt, &t, NULL, NULL) < 0);
    t.vlan = 5000;
    CHECK(erps_rt_self_test(n->rt, &t, NULL, NULL) < 0);
    t = good;
    t.interval = (erps_cc_interval_t)0;
    CHECK(erps_rt_self_test(n->rt, &t, NULL, NULL) < 0);
    t = good;
    t.raps_vid = 10; /* the protected VLAN */
    CHECK_EQ(erps_rt_self_test(n->rt, &t, NULL, NULL), 1);
    t = good;
    t.port0 = "nosuch";
    CHECK_EQ(erps_rt_self_test(n->rt, &t, NULL, NULL), 1);

    const erps_ring_config_t c = nos_ring("R1", 3, 4);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    n->out_len = 0;
    CHECK_EQ(erps_rt_self_test(n->rt, &good, nos_print, n), 1);
    CHECK(says(n, "FAIL  start        rings are configured already"));
    CHECK_EQ(rings(n), 1);
    nos_end(n);
}
