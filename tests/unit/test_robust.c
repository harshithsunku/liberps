/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Regression tests for the 0.2 robustness review: hardware failures while switching, history
 * wrap-around, guard timer edge, callbacks that remove rings, and API misuse.
 */
#include "erps/erps_mgr.h"
#include "mock.h"

/* Platform whose set_port_state() fails per port until told otherwise. */
struct hw {
    bool fail[2];
    erps_t *e;
    erps_time_t now;
    unsigned mask[2];
    unsigned calls[2];
    unsigned both_open; /* times both ports were forwarding in hardware */
    unsigned ntx;
    uint8_t last_req;
};

static int hw_tx(void *u, erps_port_t p, const uint8_t *f, size_t n)
{
    struct hw *h = u;
    (void)p;
    erps_eth_t eth;
    erps_pdu_t pdu;
    h->ntx++;
    if (erps_eth_parse(f, n, &eth) == ERPS_DROP_NONE &&
        erps_pdu_decode(f + eth.hdr_len, n - eth.hdr_len, &pdu) == ERPS_DROP_NONE)
        h->last_req = pdu.msg.req;
    return 0;
}

static int hw_port(void *u, erps_port_t p, unsigned mask)
{
    struct hw *h = u;
    h->calls[p]++;
    if (h->fail[p])
        return -5;
    h->mask[p] = mask;
    if (!h->mask[0] && !h->mask[1])
        h->both_open++;
    return 0;
}

static int hw_flush(void *u)
{
    (void)u;
    return 0;
}

static const erps_ops_t hw_ops = { .tx = hw_tx, .set_port_state = hw_port, .flush_fdb = hw_flush,
                                   .log = quiet_log };

static void hw_start(struct hw *h, erps_role_t role)
{
    erps_config_t c;
    mock_cfg(&c, role, ERPS_PORT1);
    memset(h, 0, sizeof *h);
    h->now = ERPS_SEC(1000);
    REQUIRE(erps_create(&c, &hw_ops, h, &h->e) == ERPS_OK);
    REQUIRE(erps_start(h->e, h->now) == ERPS_OK);
}

static void hw_advance(struct hw *h, erps_time_t dt)
{
    erps_time_t end = h->now + dt;
    for (;;) {
        erps_time_t d = erps_next_deadline(h->e);
        if (d > end)
            break;
        if (d > h->now)
            h->now = d;
        erps_poll(h->e, h->now);
    }
    h->now = end;
}

/* Owner in Idle: RPL (port 1) blocked, port 0 forwarding. A forced switch on port 0 must block
 * port 0 before it opens the RPL. If the hardware refuses the block, the RPL has to stay closed,
 * or the whole ring forwards. */
TEST(hwfail_unblock_waits_for_block)
{
    struct hw h;
    hw_start(&h, ERPS_ROLE_RPL_OWNER);
    hw_advance(&h, ERPS_SEC(301));
    CHECK(h.mask[0] == 0 && h.mask[1] != 0);
    unsigned open0 = h.both_open;

    h.fail[0] = true;
    h.ntx = 0;
    REQUIRE(erps_command(h.e, ERPS_CMD_FORCED_SWITCH, ERPS_PORT0, h.now, NULL) == ERPS_OK);
    CHECK(h.mask[1] != 0);         /* RPL still blocked in hardware */
    CHECK_EQ(h.both_open, open0);
    CHECK_EQ(h.ntx, 0);            /* and nothing advertised yet */
    hw_advance(&h, ERPS_SEC(1));   /* retries keep failing */
    CHECK(h.mask[1] != 0);
    CHECK_EQ(h.both_open, open0);

    h.fail[0] = false;             /* hardware recovers: block, then unblock, then advertise */
    hw_advance(&h, ERPS_MSEC(200));
    CHECK(h.mask[0] != 0);
    CHECK_EQ(h.mask[1], 0);
    CHECK_EQ(h.both_open, open0);
    CHECK(h.ntx > 0);
    CHECK_EQ(h.last_req, ERPS_RAPS_FS);
    erps_destroy(h.e);
}

/* Stopping the ring without blocking leaves the ports as they are in hardware: the status must
 * say so, also for a port whose unblock was still being held back. */
TEST(hwfail_status_is_true_after_stop)
{
    struct hw h;
    erps_status_t st;
    hw_start(&h, ERPS_ROLE_RPL_OWNER);
    hw_advance(&h, ERPS_SEC(301));
    h.fail[0] = true;
    REQUIRE(erps_command(h.e, ERPS_CMD_FORCED_SWITCH, ERPS_PORT0, h.now, NULL) == ERPS_OK);
    CHECK_EQ(erps_stop(h.e, h.now, false), ERPS_OK);
    erps_get_status(h.e, &st);
    CHECK(h.mask[1] != 0);
    CHECK(st.port[1].blocked);

    /* the same while a restarted ring waits to confirm a port that was open all the time */
    h.fail[0] = false;
    REQUIRE(erps_start(h.e, h.now) == ERPS_OK); /* owner: blocks port 1, opens port 0 */
    CHECK(h.mask[0] == 0 && h.mask[1] != 0);
    REQUIRE(erps_stop(h.e, h.now, false) == ERPS_OK);
    h.fail[1] = true;
    REQUIRE(erps_start(h.e, h.now) == ERPS_OK);
    REQUIRE(erps_stop(h.e, h.now, false) == ERPS_OK);
    erps_get_status(h.e, &st);
    CHECK(!st.port[0].blocked);
    erps_destroy(h.e);
}

/* A block that failed and is not retried any more, because the ring stops: the port is open. */
TEST(hwfail_status_is_true_after_failed_stop)
{
    struct hw h;
    erps_status_t st;
    hw_start(&h, ERPS_ROLE_RPL_OWNER);
    hw_advance(&h, ERPS_SEC(301));
    h.fail[0] = true;
    CHECK_EQ(erps_stop(h.e, h.now, true), ERPS_E_PLATFORM);
    CHECK_EQ(h.mask[0], 0);
    erps_get_status(h.e, &st);
    CHECK(!st.port[0].blocked && !st.port[0].hw_pending);
    CHECK(st.port[1].blocked && !st.port[1].hw_pending);

    h.fail[0] = false;
    REQUIRE(erps_start(h.e, h.now) == ERPS_OK);
    hw_advance(&h, ERPS_SEC(301));
    h.fail[0] = true;
    REQUIRE(erps_command(h.e, ERPS_CMD_FORCED_SWITCH, ERPS_PORT0, h.now, NULL) == ERPS_OK);
    CHECK_EQ(erps_stop(h.e, h.now, false), ERPS_OK);
    erps_get_status(h.e, &st);
    CHECK(!st.port[0].blocked && !st.port[0].hw_pending);
    erps_destroy(h.e);

    /* hardware that never accepted anything: its state is unknown */
    erps_config_t c;
    mock_cfg(&c, ERPS_ROLE_RPL_OWNER, ERPS_PORT1);
    memset(&h, 0, sizeof h);
    h.fail[0] = h.fail[1] = true;
    REQUIRE(erps_create(&c, &hw_ops, &h, &h.e) == ERPS_OK);
    erps_get_status(h.e, &st);
    CHECK(!st.port[0].hw_pending && !st.port[1].hw_pending); /* nothing asked for yet */
    REQUIRE(erps_start(h.e, 1) == ERPS_OK);
    CHECK_EQ(erps_stop(h.e, 2, true), ERPS_E_PLATFORM);
    erps_get_status(h.e, &st);
    CHECK(st.port[0].hw_pending && st.port[1].hw_pending);
    erps_destroy(h.e);
}

/* The message held back by a failed block starts with the input that confirms the last block, not
 * with the next retry up to 100 ms later. */
TEST(hwfail_held_message_starts_at_once)
{
    struct hw h;
    hw_start(&h, ERPS_ROLE_RPL_OWNER);
    hw_advance(&h, ERPS_SEC(301));
    h.fail[0] = true;
    REQUIRE(erps_command(h.e, ERPS_CMD_MANUAL_SWITCH, ERPS_PORT0, h.now, NULL) == ERPS_OK);
    h.ntx = 0;
    h.fail[0] = false;
    h.now += ERPS_MSEC(1);
    REQUIRE(erps_set_signal_fail(h.e, ERPS_PORT1, true, h.now) == ERPS_OK);
    CHECK(h.mask[1] != 0 && h.mask[0] == 0);
    CHECK_EQ(h.ntx, 2); /* one on each ring port */
    CHECK_EQ(h.last_req, ERPS_RAPS_SF);
    erps_destroy(h.e);
}

/* Second failed port, block refused: the R-APS(SF) that is already on the ring goes on, and the
 * first port stays blocked, so there is still no loop. */
TEST(hwfail_known_message_goes_on)
{
    struct hw h;
    hw_start(&h, ERPS_ROLE_RPL_OWNER);
    hw_advance(&h, ERPS_SEC(301));
    REQUIRE(erps_set_signal_fail(h.e, ERPS_PORT0, true, h.now) == ERPS_OK);
    hw_advance(&h, ERPS_MSEC(10));
    unsigned open0 = h.both_open;
    h.fail[1] = true;
    h.ntx = 0;
    REQUIRE(erps_set_signal_fail(h.e, ERPS_PORT1, true, h.now) == ERPS_OK);
    hw_advance(&h, ERPS_SEC(11));
    CHECK_EQ(h.ntx, 4);
    /* port 0 recovers while the block of port 1 is still refused: port 0 must not open */
    REQUIRE(erps_set_signal_fail(h.e, ERPS_PORT0, false, h.now) == ERPS_OK);
    hw_advance(&h, ERPS_SEC(11));
    CHECK(h.mask[0] != 0);
    CHECK_EQ(h.both_open, open0);
    erps_destroy(h.e);
}

TEST(time_at_the_end_of_the_range)
{
    struct mock *m = mock_new(ERPS_ROLE_RPL_OWNER, ERPS_PORT1);
    CHECK_EQ(erps_start(m->e, ERPS_TIME_NEVER), ERPS_E_INVAL);
    CHECK_EQ(erps_start(m->e, ERPS_TIME_NEVER - 1), ERPS_E_INVAL);
    CHECK_EQ(erps_start(m->e, ERPS_TIME_NEVER - 2), ERPS_OK);
    CHECK_EQ(erps_poll(m->e, ERPS_TIME_NEVER), ERPS_E_INVAL);
    CHECK_EQ(erps_poll(m->e, ERPS_TIME_NEVER - 2), ERPS_OK);
    erps_status_t st;
    erps_get_status(m->e, &st);
    CHECK_EQ(st.state, ERPS_STATE_PENDING);
    mock_free(m);
}

TEST(format_length_without_buffer)
{
    erps_raps_msg_t r;
    erps_req_t q;
    memset(&r, 0, sizeof r);
    memset(&q, 0, sizeof q);
    q.type = ERPS_REQ_RAPS_SF;
    CHECK(erps_raps_msg_format(&r, NULL, 64) > 0);
    CHECK(erps_raps_msg_format(NULL, NULL, 64) > 0);
    CHECK(erps_req_format(&q, NULL, 64) > 0);
    CHECK(erps_req_format(NULL, NULL, 64) > 0);
}

/* The state machine may stop wanting the block while it is still pending: the held unblock must
 * not get stuck. */
TEST(hwfail_held_unblock_released_when_block_no_longer_wanted)
{
    struct hw h;
    hw_start(&h, ERPS_ROLE_NONE);
    uint8_t f[ERPS_FRAME_MAX_LEN];
    size_t n = mk_frame(f, sizeof f, ERPS_RAPS_NR, true, false, 0, 0x99);
    erps_rx_frame(h.e, ERPS_PORT1, f, n, h.now);
    CHECK(h.mask[0] == 0 && h.mask[1] == 0);

    h.fail[0] = true;
    erps_set_signal_fail(h.e, ERPS_PORT0, true, h.now); /* block port 0: refused */
    CHECK_EQ(h.mask[0], 0);
    n = mk_frame(f, sizeof f, ERPS_RAPS_FS, false, false, 0, 0x99);
    erps_rx_frame(h.e, ERPS_PORT1, f, n, h.now); /* row 18: unblock both ring ports */
    h.fail[0] = false;
    hw_advance(&h, ERPS_SEC(1));
    CHECK_EQ(h.mask[0], 0);
    CHECK_EQ(h.mask[1], 0);
    erps_status_t st;
    REQUIRE(erps_get_status(h.e, &st) == ERPS_OK);
    CHECK(!st.port[0].hw_pending && !st.port[1].hw_pending);
    erps_destroy(h.e);
}

TEST(hwfail_status_reports_pending)
{
    struct hw h;
    hw_start(&h, ERPS_ROLE_RPL_OWNER);
    hw_advance(&h, ERPS_SEC(301));
    h.fail[0] = true;
    erps_command(h.e, ERPS_CMD_FORCED_SWITCH, ERPS_PORT0, h.now, NULL);
    erps_status_t st;
    REQUIRE(erps_get_status(h.e, &st) == ERPS_OK);
    CHECK(st.port[0].blocked && st.port[0].hw_pending);
    CHECK(!st.port[1].blocked && st.port[1].hw_pending);
    char buf[4096];
    erps_dump(h.e, ERPS_DUMP_STATUS, ERPS_FMT_TEXT, buf, sizeof buf);
    CHECK(strstr(buf, "not in hardware yet") != NULL);
    erps_dump(h.e, ERPS_DUMP_STATUS, ERPS_FMT_JSON, buf, sizeof buf);
    CHECK(strstr(buf, "\"hw_pending\":true") != NULL);
    erps_destroy(h.e);
}

/* Entries that are folded (periodic no-op rows) must not touch the oldest entry of a full
 * history ring. */
TEST(history_fold_after_wrap_keeps_oldest)
{
    erps_config_t c;
    mock_cfg(&c, ERPS_ROLE_NONE, ERPS_PORT0);
    c.history_depth = 4;
    struct mock *m = mock_new_cfg(&c);
    REQUIRE(erps_start(m->e, m->now) == ERPS_OK);
    for (int i = 0; i < 6; i++) { /* real transitions: fill and wrap */
        erps_set_signal_fail(m->e, ERPS_PORT0, (i & 1) == 0, m->now);
        mock_advance(m, ERPS_SEC(1));
    }
    erps_set_signal_fail(m->e, ERPS_PORT0, true, m->now);
    mock_advance(m, ERPS_SEC(1));
    erps_set_signal_fail(m->e, ERPS_PORT0, false, m->now);
    mock_advance(m, ERPS_SEC(1));
    rx(m, ERPS_PORT1, ERPS_RAPS_SF, false, false, 0, 0x99); /* -> Protection */
    for (int i = 0; i < 5; i++) { /* row 21, no action: folded */
        mock_advance(m, ERPS_SEC(5));
        rx(m, ERPS_PORT1, ERPS_RAPS_SF, false, false, 0, 0x99);
    }
    erps_trace_t h[8];
    size_t n = erps_get_history(m->e, h, 8);
    CHECK_EQ(n, 4);
    for (size_t i = 1; i < n; i++) {
        CHECK_EQ(h[i].seq, h[i - 1].seq + 1); /* strictly consecutive, oldest first */
        CHECK(h[i].time >= h[i - 1].time);
    }
    CHECK_EQ(h[n - 1].repeats, 4);
    mock_free(m);
}

/* A guard timer that has run out no longer discards R-APS, even if the host is late calling
 * erps_poll(). The next copy could be 5 s away. */
TEST(guard_expiry_does_not_depend_on_poll)
{
    struct mock *m = mock_started(ERPS_ROLE_NONE, ERPS_PORT0);
    erps_set_signal_fail(m->e, ERPS_PORT0, true, m->now);
    erps_set_signal_fail(m->e, ERPS_PORT0, false, m->now); /* row 20: guard starts (500 ms) */
    m->now += ERPS_MSEC(499);
    rx(m, ERPS_PORT1, ERPS_RAPS_NR, true, false, 0, 0x99);
    CHECK_EQ(m->e->state, ERPS_STATE_PENDING); /* still guarded */
    m->now += ERPS_MSEC(1);                    /* expired, erps_poll() not called yet */
    rx(m, ERPS_PORT1, ERPS_RAPS_NR, true, false, 0, 0x99);
    CHECK_EQ(m->e->state, ERPS_STATE_IDLE);
    mock_free(m);
}

/* ---- manager: callbacks that change the instance list --------------------------------------- */

struct mgr_ctx {
    erps_mgr_t *mgr;
    erps_t *e[3];
    int remove_on_sf; /* index of the ring to remove from inside notify(), -1 = none */
    bool destroy_mgr;
    unsigned sf_events;
};

static struct mgr_ctx *g_mc;

static int mc_ok_tx(void *u, erps_port_t p, const uint8_t *f, size_t n)
{
    (void)u, (void)p, (void)f, (void)n;
    return 0;
}

static int mc_ok_port(void *u, erps_port_t p, unsigned mask)
{
    (void)u, (void)p, (void)mask;
    return 0;
}

static int mc_ok_flush(void *u)
{
    (void)u;
    return 0;
}

static void mc_notify(void *u, const erps_event_t *ev)
{
    (void)u;
    struct mgr_ctx *mc = g_mc;
    if (ev->type != ERPS_EV_SF)
        return;
    mc->sf_events++;
    if (mc->remove_on_sf >= 0) {
        int i = mc->remove_on_sf;
        mc->remove_on_sf = -1;
        CHECK_EQ(erps_mgr_remove(mc->mgr, mc->e[i]), ERPS_OK);
    }
    if (mc->destroy_mgr) {
        mc->destroy_mgr = false;
        erps_mgr_destroy(mc->mgr);
    }
}

static const erps_ops_t mc_ops = { .tx = mc_ok_tx, .set_port_state = mc_ok_port,
                                   .flush_fdb = mc_ok_flush, .notify = mc_notify,
                                   .log = quiet_log };

static void mc_init(struct mgr_ctx *mc)
{
    memset(mc, 0, sizeof *mc);
    mc->remove_on_sf = -1;
    g_mc = mc;
    mc->mgr = erps_mgr_create();
    REQUIRE(mc->mgr != NULL);
    for (int i = 0; i < 3; i++) { /* three rings on the same two ports, different ring IDs */
        erps_config_t c;
        mock_cfg(&c, ERPS_ROLE_NONE, ERPS_PORT0);
        snprintf(c.name, sizeof c.name, "R%d", i);
        c.ring_id = (uint8_t)(i + 1);
        REQUIRE(erps_mgr_add(mc->mgr, &c, &mc_ops, NULL, &mc->e[i]) == ERPS_OK);
        REQUIRE(erps_start(mc->e[i], ERPS_SEC(1)) == ERPS_OK);
    }
}

TEST(mgr_ring_removed_from_callback)
{
    for (int victim = 0; victim < 3; victim++) {
        struct mgr_ctx mc;
        mc_init(&mc);
        mc.remove_on_sf = victim;
        erps_mgr_set_signal_fail(mc.mgr, 0, true, ERPS_SEC(2));
        /* ring 0 reports first; every ring that still exists must have seen the failure */
        CHECK_EQ(mc.sf_events, victim == 0 ? 3 : 2);
        CHECK_EQ(erps_mgr_count(mc.mgr), 2);
        for (size_t i = 0; i < erps_mgr_count(mc.mgr); i++) {
            erps_status_t st;
            REQUIRE(erps_mgr_at(mc.mgr, i) != NULL);
            erps_get_status(erps_mgr_at(mc.mgr, i), &st);
            CHECK(st.port[0].sf);
        }
        erps_mgr_poll(mc.mgr, ERPS_SEC(3));
        erps_mgr_destroy(mc.mgr);
    }
}

TEST(mgr_destroyed_from_callback)
{
    struct mgr_ctx mc;
    mc_init(&mc);
    mc.destroy_mgr = true;
    erps_mgr_set_signal_fail(mc.mgr, 0, true, ERPS_SEC(2));
    CHECK_EQ(mc.sf_events, 1); /* the rest of the fan-out is skipped, nothing is used after free */
}

/* ---- API misuse ----------------------------------------------------------------------------- */

TEST(api_static_init_rejects_misaligned_memory)
{
    erps_config_t c;
    mock_cfg(&c, ERPS_ROLE_NONE, ERPS_PORT0);
    char *mem = malloc(erps_instance_size() + 64);
    REQUIRE(mem != NULL);
    erps_t *e = NULL;
    CHECK_EQ(erps_init_static(mem + 1, erps_instance_size() + 32, &c, &hw_ops, NULL, &e),
             ERPS_E_INVAL);
    CHECK(e == NULL);
    CHECK_EQ(erps_init_static(mem, erps_instance_size() + 32, &c, &hw_ops, NULL, &e), ERPS_OK);
    erps_destroy(e);
    free(mem);
}

TEST(api_null_arguments_are_safe)
{
    erps_eth_t eth;
    erps_pdu_t pdu;
    erps_raps_msg_t msg;
    memset(&msg, 0, sizeof msg);
    erps_frame_params_t fp;
    memset(&fp, 0, sizeof fp);
    uint8_t buf[ERPS_FRAME_MAX_LEN] = { 0 };
    char text[32];

    CHECK_EQ(erps_eth_parse(NULL, 64, &eth), ERPS_DROP_SHORT);
    CHECK_EQ(erps_eth_parse(buf, sizeof buf, NULL), ERPS_DROP_SHORT);
    CHECK_EQ(erps_pdu_decode(NULL, 64, &pdu), ERPS_DROP_SHORT);
    CHECK_EQ(erps_pdu_decode(buf, sizeof buf, NULL), ERPS_DROP_SHORT);
    CHECK_EQ(erps_pdu_encode(7, 1, NULL, buf, sizeof buf), 0);
    CHECK_EQ(erps_pdu_encode(7, 1, &msg, NULL, sizeof buf), 0);
    CHECK_EQ(erps_frame_encode(NULL, &msg, buf, sizeof buf), 0);
    CHECK_EQ(erps_frame_encode(&fp, NULL, buf, sizeof buf), 0);
    CHECK_EQ(erps_frame_encode(&fp, &msg, NULL, sizeof buf), 0);
    CHECK(!erps_is_raps_dmac(NULL, NULL));
    CHECK_EQ(erps_msg_kind(NULL), ERPS_MSG_COUNT);

    CHECK(erps_raps_msg_format(NULL, text, sizeof text) >= 0);
    CHECK(erps_req_format(NULL, text, sizeof text) >= 0);
    CHECK_EQ(erps_trace_format(NULL, NULL, 0), 0);
    struct mock *m = mock_started(ERPS_ROLE_NONE, ERPS_PORT0);
    CHECK(erps_dump(m->e, ERPS_DUMP_ALL, ERPS_FMT_TEXT, NULL, 100) > 0); /* length query */
    CHECK_EQ(erps_dump(NULL, ERPS_DUMP_ALL, ERPS_FMT_TEXT, NULL, 100), 0);
    CHECK_EQ(erps_mgr_poll(NULL, 0), ERPS_E_INVAL);
    CHECK_EQ(erps_rx_frame(NULL, ERPS_PORT0, buf, sizeof buf, 0), ERPS_E_INVAL);
    mock_free(m);
}

/* Names end up in logs, JSON, CLI words and file names of the host system. */
TEST(config_rejects_unprintable_names)
{
    static const char *const bad[] = { "", "a b", "a\nb", "a\036b", "a\"b", "a\\b", "\xc3\xa9" };
    erps_config_t c;
    char why[160];
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        mock_cfg(&c, ERPS_ROLE_NONE, ERPS_PORT0);
        snprintf(c.name, sizeof c.name, "%s", bad[i]);
        CHECK_EQ(erps_config_validate(&c, why, sizeof why), ERPS_E_CONFIG);
        CHECK(strstr(why, "name") != NULL);
        if (!bad[i][0])
            continue; /* an unnamed port is fine */
        mock_cfg(&c, ERPS_ROLE_NONE, ERPS_PORT0);
        snprintf(c.port[1].name, sizeof c.port[1].name, "%s", bad[i]);
        CHECK_EQ(erps_config_validate(&c, why, sizeof why), ERPS_E_CONFIG);
    }
    mock_cfg(&c, ERPS_ROLE_NONE, ERPS_PORT0);
    snprintf(c.name, sizeof c.name, "Ring-1_a.b:c/d@e+f");
    snprintf(c.port[0].name, sizeof c.port[0].name, "Ethernet1/0/24");
    CHECK_EQ(erps_config_validate(&c, why, sizeof why), ERPS_OK);
}

/* Two simultaneous manual switches cancel each other (row 36). On a non-revertive ring only
 * Clear at the RPL owner brings the ring back, so it must not be refused because the message
 * that ended the manual switch was itself an R-APS(MS) (found by the chaos test). */
TEST(cmd_owner_clear_after_colliding_manual_switches)
{
    erps_config_t c;
    mock_cfg(&c, ERPS_ROLE_RPL_OWNER, ERPS_PORT1);
    c.revertive = false;
    struct mock *m = mock_new_cfg(&c);
    REQUIRE(erps_start(m->e, m->now) == ERPS_OK);
    REQUIRE(erps_command(m->e, ERPS_CMD_CLEAR, ERPS_PORT_NONE, m->now, NULL) == ERPS_OK);
    CHECK_EQ(m->e->state, ERPS_STATE_IDLE);
    REQUIRE(erps_command(m->e, ERPS_CMD_MANUAL_SWITCH, ERPS_PORT0, m->now, NULL) == ERPS_OK);
    CHECK_EQ(m->e->state, ERPS_STATE_MANUAL_SWITCH);
    rx(m, ERPS_PORT0, ERPS_RAPS_MS, false, false, 1, 0x99); /* row 36 */
    CHECK_EQ(m->e->state, ERPS_STATE_PENDING);
    mock_advance(m, ERPS_SEC(60));
    erps_reject_t why = ERPS_REJECT_NONE;
    CHECK_EQ(erps_command(m->e, ERPS_CMD_CLEAR, ERPS_PORT_NONE, m->now, &why), ERPS_OK);
    CHECK_EQ(m->e->state, ERPS_STATE_IDLE);
    CHECK_PORTS(m, 0, 1);
    CHECK_TX(m, ERPS_RAPS_NR, 1, 0, 1);
    mock_free(m);
}
