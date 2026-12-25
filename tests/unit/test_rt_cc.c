/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* Continuity check in the runtime: sessions in software and in hardware, modes, configuration, commands. */
#include "cc/cc_internal.h"
#include "nos.h"

#define INTERVAL 10000u /* default */

static struct nos *asic_new(void)
{
    erps_platform_t p = nos_platform();
    nos_add_asic(&p);
    return nos_new(&p, NULL);
}

static erps_ring_config_t cc_ring(const char *name, unsigned a, unsigned b, erps_cc_mode_t mode)
{
    erps_ring_config_t c = nos_ring(name, a, b);
    nos_ring_cc(&c, mode);
    return c;
}

static const uint8_t group[6] = { 0x01, 0x80, 0xC2, 0x00, 0x00, 0x30 }; /* level 0 */

/* The peer on ring port @port sends a CCM; @change (may be NULL) makes it a wrong one. Returns its length. */
static size_t ccm_of_peer(uint8_t buf[ERPS_CCM_FRAME_MAX], unsigned port,
                          void (*change)(erps_cc_session_t *s), bool rdi)
{
    erps_cc_session_t s;
    memset(&s, 0, sizeof s);
    CHECK_EQ(erps_meg_id_icc("LINK", s.meg_id), ERPS_OK);
    s.mep = (uint16_t)(2 - port);
    s.interval = ERPS_CC_10MS;
    s.tpid = 0x8100;
    s.pcp = 7;
    s.src_mac[0] = 2;
    memcpy(s.dst_mac, group, 6);
    if (change)
        change(&s);
    return erpsi_ccm_encode(&s, rdi, buf, ERPS_CCM_FRAME_MAX);
}

static void peer_ccm(struct nos *n, unsigned port, void (*change)(erps_cc_session_t *s), bool rdi)
{
    uint8_t buf[ERPS_CCM_FRAME_MAX];
    CHECK_EQ(erps_rt_rx(n->rt, port, buf, ccm_of_peer(buf, port, change, rdi)), ERPS_OK);
}

static void wrong_meg(erps_cc_session_t *s)
{
    CHECK_EQ(erps_meg_id_icc("OTHER", s->meg_id), ERPS_OK);
}

static void other_vlan(erps_cc_session_t *s)
{
    s->vid = 55;
}

/* Both peers send for @us microseconds. */
static void peers_send(struct nos *n, erps_time_t us)
{
    for (erps_time_t t = 0; t < us; t += INTERVAL) {
        peer_ccm(n, 0, NULL, false);
        peer_ccm(n, 1, NULL, false);
        nos_pass(n, INTERVAL);
    }
}

/* ---- software ---------------------------------------------------------------------------------- */

TEST(rt_cc_software)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_SOFTWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.cc[0].runs_in, ERPS_CC_SOFTWARE);
    CHECK(!s.cc[0].known);
    CHECK_EQ(s.cc[0].state, ERPS_CC_PENDING);
    CHECK(s.cc[0].id != 0 && s.cc[1].id != 0 && s.cc[0].id != s.cc[1].id);
    CHECK_EQ(s.sf_reasons[0], 0);

    peers_send(n, ERPS_MSEC(100));
    s = status(n, "R1");
    CHECK(s.cc[0].known);
    CHECK_EQ(s.cc[0].state, 0);
    CHECK_EQ(s.cc[0].rx, 10);
    CHECK(s.cc[0].tx >= 10 && s.cc[0].tx <= 11);
    CHECK_EQ(s.sf_reasons[0] | s.sf_reasons[1], 0);

    /* port 1 loses its peer 3.5 intervals after the last CCM, which came 1 interval ago */
    for (int i = 0; i < 2; i++) {
        peer_ccm(n, 0, NULL, false);
        nos_pass(n, i ? 14999 : INTERVAL);
    }
    CHECK_EQ(status(n, "R1").sf_reasons[1], 0);
    nos_pass(n, 1);
    s = status(n, "R1");
    CHECK_EQ(s.sf_reasons[1], ERPS_SF_CC);
    CHECK_EQ(s.sf_reasons[0], 0);
    CHECK_EQ(s.cc[1].state, ERPS_CC_LOC);
    CHECK_EQ(s.cc[1].failures, 1);
    CHECK_EQ(s.cc[1].since, n->now);
    CHECK_EQ(s.status.state, ERPS_STATE_PROTECTION);
    CHECK(s.status.port[1].blocked);
    CHECK_EQ(nos_block(n, "R1", 1), BOTH_BLOCKED);
    CHECK(s.cc[1].tx_rdi);
    CHECK(!s.cc[0].tx_rdi);

    /* the peer is back; its RDI is reported but changes nothing */
    peer_ccm(n, 1, NULL, true);
    peer_ccm(n, 0, NULL, false);
    nos_pass(n, 1);
    s = status(n, "R1");
    CHECK_EQ(s.sf_reasons[1], 0);
    CHECK_EQ(s.cc[1].state, ERPS_CC_RDI);
    CHECK(!s.cc[1].tx_rdi);
    nos_end(n);
}

static unsigned rdi_frames, plain_frames;
static void count_ccm(struct nos *n, uint32_t port, const uint8_t *frame, size_t len)
{
    (void)n;
    if (port == 1 && len == 89 && frame[15] == 1) {
        if (frame[16] & 0x80)
            rdi_frames++;
        else
            plain_frames++;
    }
}

/* Whatever the reason, the peer is told that this port has failed. */
TEST(rt_cc_rdi_for_every_reason)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_SOFTWARE);
    n->sent = count_ccm;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    peers_send(n, ERPS_MSEC(20));
    rdi_frames = plain_frames = 0;
    CHECK_EQ(erps_rt_sf(n->rt, 1, true), ERPS_OK);
    peers_send(n, ERPS_MSEC(50));
    CHECK(rdi_frames >= 5);
    CHECK_EQ(status(n, "R1").sf_reasons[1], ERPS_SF_EXTERNAL);
    CHECK_EQ(erps_rt_sf(n->rt, 1, false), ERPS_OK);
    peers_send(n, ERPS_MSEC(20));
    rdi_frames = plain_frames = 0;
    peers_send(n, ERPS_MSEC(50));
    CHECK_EQ(rdi_frames, 0);
    CHECK(plain_frames >= 5);
    nos_end(n);
}

TEST(rt_cc_wrong_peer)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_SOFTWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    peers_send(n, ERPS_MSEC(50));
    peer_ccm(n, 0, wrong_meg, false); /* the wrong cable: the right CCM go on as well */
    nos_pass(n, 1);
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.cc[0].state, ERPS_CC_WRONG_MEG);
    CHECK_EQ(s.sf_reasons[0], ERPS_SF_CC);
    CHECK_EQ(s.cc[0].rx_wrong, 1);
    CHECK_EQ(run(n, "show erps ring R1 continuity-check"), ERPS_OK);
    CHECK(says(n, "Ring R1 port 0 (eth0): wrong-meg (signal fail) for 0.000 s, in software"));
    CHECK(says(n, "last wrong CCM: MEP 2, level 0, interval 10ms, MEG ID icc OTHER"));
    CHECK_EQ(run(n, "show erps log"), ERPS_OK);
    CHECK(says(n, "port eth0: wrong-meg: CCM from MEP 2, level 0, interval 10ms, MEG ID icc OTHER"));
    CHECK(says(n, "R1: port 0: continuity check: wrong-meg (signal fail)"));
    peers_send(n, ERPS_MSEC(40));
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);

    /* CCM on another port, in another VLAN, or damaged belong to no session */
    erps_rt_stats_t st;
    CHECK_EQ(erps_rt_get_stats(n->rt, &st), ERPS_OK);
    CHECK_EQ(st.ccm_unmatched, 0);
    peer_ccm(n, 5, NULL, false);
    peer_ccm(n, 0, other_vlan, false);
    n->last_frame[13] = 2; /* the last CCM we have sent, cut */
    CHECK_EQ(erps_rt_rx(n->rt, 0, n->last_frame, 40), ERPS_OK);
    nos_pass(n, 1);
    CHECK_EQ(erps_rt_get_stats(n->rt, &st), ERPS_OK);
    CHECK_EQ(st.ccm_unmatched, 3);
    nos_end(n);
}

/* 200 ms without the ERPS thread: every CCM was seen all the same. Afterwards one CCM is sent, not 20. */
TEST(rt_cc_busy_cpu_is_not_a_broken_link)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_SOFTWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    peers_send(n, ERPS_MSEC(50));
    unsigned sent = n->txs;
    for (int i = 0; i < 20; i++) {
        peer_ccm(n, 0, NULL, false);
        peer_ccm(n, 1, NULL, false);
        n->now += INTERVAL;
    }
    nos_pass(n, 0);
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.cc[0].failures + s.cc[1].failures, 0);
    CHECK_EQ(s.cc[0].late, 1);
    CHECK_EQ(n->txs - sent, 2);

    /* the thread that receives was held up as well: its CCM come a moment later */
    n->now += ERPS_MSEC(200);
    nos_pass(n, 100);
    peers_send(n, ERPS_MSEC(20));
    s = status(n, "R1");
    CHECK_EQ(s.cc[0].failures + s.cc[1].failures, 0);
    nos_end(n);
}

static void count_wakeup(void *ctx)
{
    ((struct nos *)ctx)->wakeups++;
}

/* As long as nothing changes, CCM do not wake up the ERPS thread; and a flood of them on one port does not
 * push out those on another. */
TEST(rt_cc_flood)
{
    erps_platform_t p = nos_platform();
    p.wakeup = count_wakeup;
    struct nos *n = nos_new(&p, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_SOFTWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    peers_send(n, ERPS_MSEC(50));
    unsigned wakeups = n->wakeups;
    for (int round = 0; round < 10; round++) {
        for (int i = 0; i < 1000; i++)
            peer_ccm(n, 0, NULL, false);
        peer_ccm(n, 1, NULL, false);
        CHECK_EQ(n->wakeups, wakeups);
        nos_pass(n, INTERVAL);
        wakeups = n->wakeups;
    }
    peer_ccm(n, 0, wrong_meg, false);
    CHECK_EQ(n->wakeups, wakeups + 1);
    nos_pass(n, 0);
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.cc[0].failures, 1);
    CHECK_EQ(s.cc[1].failures, 0);
    CHECK_EQ(s.cc[0].rx, 10005);
    CHECK_EQ(s.cc[1].rx, 15);
    nos_end(n);
}

/* A CCM counts only if it was sent to us and in our VLAN. */
TEST(rt_cc_address_and_tags)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_SOFTWARE);
    c.cc.port[1].vid = 55;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    uint8_t f[ERPS_CCM_FRAME_MAX + 4u], plain[ERPS_CCM_FRAME_MAX];
    static const struct {
        uint8_t dst[6];
        bool ok;
    } to[] = {
        { { 0x01, 0x80, 0xC2, 0, 0, 0x30 }, true },
        { { 0x01, 0x80, 0xC2, 0, 0, 0x31 }, false }, /* that of another level */
        { { 0x01, 0x80, 0xC2, 0, 0, 0x38 }, false }, /* that of link trace messages */
        { { 0x01, 0x80, 0xC2, 0, 0, 0x00 }, false },
        { { 2, 0, 0, 0, 0, 0 }, true }, /* port 0 itself */
        { { 2, 0, 0, 0, 0, 9 }, false },
        { { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF }, false },
    };
    uint64_t good = 0, bad = 0;
    size_t len = ccm_of_peer(plain, 0, NULL, false);
    for (size_t i = 0; i < sizeof to / sizeof to[0]; i++) {
        memcpy(plain, to[i].dst, 6);
        CHECK_EQ(erps_rt_rx(n->rt, 0, plain, len), ERPS_OK);
        good += to[i].ok;
        bad += !to[i].ok;
        CHECK_EQ(status(n, "R1").cc[0].rx, good);
    }

    /* with a tag that has a priority only: VLAN 0 is no VLAN */
    memcpy(plain, group, 6);
    memcpy(f, plain, 12);
    memcpy(f + 12, (const uint8_t[4]){ 0x81, 0x00, 0x20, 0x00 }, 4);
    memcpy(f + 16, plain + 12, len - 12);
    CHECK_EQ(erps_rt_rx(n->rt, 0, f, len + 4), ERPS_OK);
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.cc[0].rx, ++good);
    CHECK_EQ(s.cc[0].wrong_priority, 1);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(run(n, "show erps continuity-check"), ERPS_OK);
    CHECK(says(n, "port 0 (eth0): wrong-priority for"));
    CHECK(says(n, "last wrong CCM: MEP 2, level 0, interval 10ms, priority 1, MEG ID icc LINK"));

    /* port 1 is in VLAN 55: not without a tag, with a second one, or with that of a provider bridge */
    len = ccm_of_peer(plain, 1, NULL, false);
    CHECK_EQ(erps_rt_rx(n->rt, 1, plain, len), ERPS_OK);
    len = ccm_of_peer(plain, 1, other_vlan, false);
    CHECK_EQ(erps_rt_rx(n->rt, 1, plain, len), ERPS_OK);
    memcpy(f, plain, 12);
    memcpy(f + 12, (const uint8_t[4]){ 0x81, 0x00, 0xE0, 55 }, 4);
    memcpy(f + 16, plain + 12, len - 12);
    CHECK_EQ(erps_rt_rx(n->rt, 1, f, len + 4), ERPS_OK);
    plain[12] = 0x88;
    plain[13] = 0xA8;
    CHECK_EQ(erps_rt_rx(n->rt, 1, plain, len), ERPS_OK);
    s = status(n, "R1");
    CHECK_EQ(s.cc[1].rx, 1);
    CHECK_EQ(s.cc[1].rx_wrong, 0);
    erps_rt_stats_t st;
    CHECK_EQ(erps_rt_get_stats(n->rt, &st), ERPS_OK);
    CHECK_EQ(st.ccm_unmatched, bad + 3);
    CHECK_EQ(st.rx_ccm, good + bad + 4);

    /* the same from an SDK that removes the header */
    len = ccm_of_peer(plain, 1, NULL, false);
    erps_rx_meta_t meta;
    memset(&meta, 0, sizeof meta);
    memcpy(meta.dst, group, 6);
    meta.vid = 55;
    meta.pcp = 7;
    CHECK_EQ(erps_rt_rx_pdu(n->rt, 1, &meta, plain + 14, len - 14), ERPS_OK);
    CHECK_EQ(status(n, "R1").cc[1].rx, 2);
    meta.vid = 0;
    CHECK_EQ(erps_rt_rx_pdu(n->rt, 1, &meta, plain + 14, len - 14), ERPS_OK);
    len = ccm_of_peer(plain, 0, NULL, false);
    CHECK_EQ(erps_rt_rx_pdu(n->rt, 0, &meta, plain + 14, len - 14), ERPS_OK);
    s = status(n, "R1");
    CHECK_EQ(s.cc[1].rx, 2);
    CHECK_EQ(s.cc[0].rx, good + 1);
    nos_end(n);
}

/* The hold-off timer applies to the continuity check like to any other failure. */
TEST(rt_cc_holdoff)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_SOFTWARE);
    c.cfg.holdoff_ms = 200;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    peers_send(n, ERPS_MSEC(50));
    for (int i = 0; i < 20; i++) {
        peer_ccm(n, 0, NULL, false);
        nos_pass(n, INTERVAL);
    }
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.sf_reasons[1], ERPS_SF_CC);
    CHECK(s.status.state != ERPS_STATE_PROTECTION);
    for (int i = 0; i < 5; i++) {
        peer_ccm(n, 0, NULL, false);
        nos_pass(n, INTERVAL);
    }
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PROTECTION);

    /* the ring starts again: new sessions, which know nothing yet */
    uint32_t id = s.cc[1].id;
    CHECK_EQ(run(n, "erps ring R1 restart"), ERPS_OK);
    s = status(n, "R1");
    CHECK(s.cc[1].id > id);
    CHECK_EQ(s.cc[1].state, ERPS_CC_PENDING);
    CHECK_EQ(s.cc[1].rx, 0);
    nos_end(n);
}

TEST(rt_cc_tx_errors)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_SOFTWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    nos_pass(n, ERPS_MSEC(20));
    n->fail_tx = true;
    peers_send(n, ERPS_MSEC(50));
    erps_ring_status_t s = status(n, "R1");
    CHECK(s.cc[0].tx_errors >= 5);
    CHECK_EQ(run(n, "clear erps ring R1 counters"), ERPS_OK);
    s = status(n, "R1");
    CHECK_EQ(s.cc[0].tx_errors + s.cc[0].tx + s.cc[0].rx, 0);
    n->fail_tx = false;
    nos_end(n);
}

/* ---- hardware ---------------------------------------------------------------------------------------- */

/* The hardware reports state @state for ring port @p of R1. */
static void report(struct nos *n, int p, unsigned state)
{
    uint32_t id = status(n, "R1").cc[p].id;
    struct nos_cc *cc = nos_cc(n, id);
    REQUIRE(cc != NULL);
    cc->state = state;
    CHECK_EQ(erps_rt_cc_event(n->rt, id, state, ERPS_CC_ALL), ERPS_OK);
}

TEST(rt_cc_hardware)
{
    static const uint8_t dst[6] = { 0x01, 0x80, 0xC2, 0, 0, 0x32 }, src[6] = { 2, 0, 0, 0, 0, 1 };
    struct nos *n = asic_new();
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    c.cc.port[1].level = 2;
    c.cc.port[1].vid = 300;
    c.cc.port[1].pcp = 5;
    c.cc.port[1].interval = ERPS_CC_3_33MS;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK(strstr(n->calls, "up(R1) link(0) link(1) cc+(0) cc+(1) state(") == n->calls);
    CHECK_EQ(n->cc_creates, 2);
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.cc[1].runs_in, ERPS_CC_HARDWARE);
    CHECK_EQ(s.cc[1].state, ERPS_CC_PENDING);
    const struct nos_cc *hw = nos_cc(n, s.cc[1].id);
    REQUIRE(hw != NULL);
    CHECK_EQ(hw->s.port, 1);
    CHECK_EQ(hw->s.ring_port, ERPS_PORT1);
    CHECK_EQ(hw->s.level, 2);
    CHECK_EQ(hw->s.vid, 300);
    CHECK_EQ(hw->s.tpid, 0x8100);
    CHECK_EQ(hw->s.pcp, 5);
    CHECK_EQ(hw->s.mep, 2);
    CHECK_EQ(hw->s.peer, 1);
    CHECK_EQ(hw->s.interval_us, 3333);
    CHECK(memcmp(hw->s.dst_mac, dst, 6) == 0);
    CHECK(memcmp(hw->s.src_mac, src, 6) == 0);
    CHECK(memcmp(hw->s.meg_id, c.cc.port[1].meg_id, ERPS_MEG_ID_LEN) == 0);

    report(n, 0, 0);
    report(n, 1, 0);
    unsigned sent = n->txs;
    peer_ccm(n, 0, wrong_meg, false); /* a copy for the CPU: the hardware has judged it */
    nos_pass(n, ERPS_MSEC(1500));
    CHECK(n->txs - sent < 5); /* R-APS only */
    s = status(n, "R1");
    CHECK_EQ(s.cc[0].state | s.cc[1].state, 0);
    CHECK_EQ(s.cc[0].failures, 0);

    report(n, 1, ERPS_CC_LOC);
    nos_pass(n, 0);
    s = status(n, "R1");
    CHECK_EQ(s.sf_reasons[1], ERPS_SF_CC);
    CHECK_EQ(s.status.state, ERPS_STATE_PROTECTION);
    CHECK(hw->rdi);
    report(n, 1, ERPS_CC_WRONG_INTERVAL | ERPS_CC_RDI); /* reported only */
    nos_pass(n, 0);
    CHECK_EQ(status(n, "R1").sf_reasons[1], 0);
    CHECK(!hw->rdi);

    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
    CHECK(strstr(n->calls, "cc-(0) cc-(1) down(R1)") != NULL);
    CHECK_EQ(erps_rt_cc_event(n->rt, s.cc[1].id, 0, ERPS_CC_ALL), ERPS_E_NOTFOUND);
    CHECK_EQ(erps_rt_cc_event(n->rt, 0, 0, ERPS_CC_ALL), ERPS_E_NOTFOUND);
    CHECK_EQ(erps_rt_cc_event(n->rt, s.cc[1].id, 0x100, ERPS_CC_ALL), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_cc_event(NULL, 1, 0, ERPS_CC_ALL), ERPS_E_INVAL);
    erps_rt_stats_t st;
    CHECK_EQ(erps_rt_get_stats(n->rt, &st), ERPS_OK);
    CHECK_EQ(st.stale_cc_events, 4); /* two of them from nos_cc_delete() */
    nos_end(n);
}

/* A failure that is over before the ERPS thread looks must still be seen. */
TEST(rt_cc_hardware_short_failure)
{
    struct nos *n = asic_new();
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    report(n, 0, 0);
    report(n, 1, 0);
    nos_pass(n, 0);
    report(n, 0, ERPS_CC_LOC);
    report(n, 0, 0);
    report(n, 0, 0); /* repeated */
    nos_pass(n, 0);
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.cc[0].failures, 1);
    CHECK_EQ(s.cc[0].state, 0);
    CHECK_EQ(s.sf_reasons[0], 0);
    CHECK_EQ(s.status.state, ERPS_STATE_PENDING); /* protection, and since it is over, the way back */
    nos_end(n);
}

/* Events get lost in an SDK; asking finds out. */
TEST(rt_cc_hardware_lost_events)
{
    struct nos *n = asic_new();
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    report(n, 0, 0);
    report(n, 1, 0);
    nos_pass(n, 0);
    uint32_t id = status(n, "R1").cc[0].id;
    nos_cc(n, id)->state = ERPS_CC_LOC; /* no event */
    nos_pass(n, ERPS_SEC(1));
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_CC);
    nos_cc(n, id)->state = 0;
    erps_rt_resync(n->rt); /* or at once, if the platform knows that events were lost */
    nos_pass(n, 0);
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);

    n->fail_cc_get = true; /* no answer: the last state stays */
    nos_cc(n, id)->state = ERPS_CC_LOC;
    nos_pass(n, ERPS_SEC(2));
    CHECK(!status(n, "R1").cc[0].stale);
    nos_pass(n, ERPS_SEC(60));
    CHECK(status(n, "R1").cc[0].stale);
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    CHECK_EQ(run(n, "show erps continuity-check"), ERPS_OK);
    CHECK(says(n, "port 0 (eth0): ok (the hardware has stopped answering) for "));
    CHECK_EQ(run(n, "show erps log"), ERPS_OK);
    const char *first = strstr(n->out, "port eth0: the hardware does not tell the state");
    REQUIRE(first != NULL);
    CHECK(strstr(first + 1, "port eth0: the hardware does not tell") == NULL);
    n->fail_cc_get = false;
    nos_pass(n, ERPS_SEC(1));
    CHECK(!status(n, "R1").cc[0].stale);
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_CC);

    nos_cc(n, id)->state = 0x100; /* nonsense is no answer either */
    nos_pass(n, ERPS_SEC(3));
    CHECK(status(n, "R1").cc[0].stale);
    CHECK_EQ(status(n, "R1").cc[0].state, ERPS_CC_LOC);
    nos_end(n);
}

/* What the events of an SDK say, one defect at a time. */
TEST(rt_cc_hardware_events_one_by_one)
{
    struct nos *n = asic_new();
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    const uint32_t id = status(n, "R1").cc[0].id;
    static const struct {
        unsigned set, clear, state;
    } events[] = {
        { ERPS_CC_WRONG_MEG, 0, ERPS_CC_PENDING | ERPS_CC_WRONG_MEG }, /* says nothing about the peer */
        { 0, ERPS_CC_WRONG_MEG, ERPS_CC_PENDING },
        { ERPS_CC_RDI, 0, ERPS_CC_RDI },
        { ERPS_CC_LOC, 0, ERPS_CC_RDI | ERPS_CC_LOC },
        { 0, ERPS_CC_RDI, ERPS_CC_LOC },
        { ERPS_CC_WRONG_MEP, ERPS_CC_LOC, ERPS_CC_WRONG_MEP },
        { ERPS_CC_LOC, ERPS_CC_LOC, ERPS_CC_WRONG_MEP | ERPS_CC_LOC },
        { 0, 0, ERPS_CC_WRONG_MEP | ERPS_CC_LOC },
        { ERPS_CC_PENDING, ERPS_CC_ALL, ERPS_CC_PENDING },
        { 0, ERPS_CC_LOC, 0 },
    };
    for (size_t i = 0; i < sizeof events / sizeof events[0]; i++) {
        CHECK_EQ(erps_rt_cc_event(n->rt, id, events[i].set, events[i].clear), ERPS_OK);
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
        CHECK_EQ(status(n, "R1").cc[0].state, events[i].state);
    }
    CHECK_EQ(erps_rt_cc_event(n->rt, id, 0, 0x100), ERPS_E_INVAL);
    nos_end(n);
}

/* An ASIC without an event for the first CCM shows "no defect" from the beginning. That is believed only when
 * it has had the time to miss some. */
TEST(rt_cc_hardware_no_defect_from_the_beginning)
{
    struct nos *n = asic_new();
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    c.cc.port[0].interval = c.cc.port[1].interval = ERPS_CC_1S;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    nos_cc(n, status(n, "R1").cc[0].id)->state = 0;
    nos_cc(n, status(n, "R1").cc[1].id)->state = ERPS_CC_WRONG_PRIORITY;
    nos_pass(n, ERPS_MSEC(3499));
    CHECK_EQ(status(n, "R1").cc[0].state, ERPS_CC_PENDING);
    CHECK_EQ(status(n, "R1").cc[1].state, ERPS_CC_PENDING | ERPS_CC_WRONG_PRIORITY);
    CHECK_EQ(n->cc_gets, 6);
    nos_pass(n, ERPS_MSEC(1));
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.cc[0].state, 0);
    CHECK_EQ(s.cc[1].state, ERPS_CC_WRONG_PRIORITY);
    CHECK_EQ(s.cc[0].failures + s.cc[1].failures, 0);
    nos_end(n);
}

/* The hardware reports something and then refuses the session. In software it starts from the beginning. */
static int create_reports_and_fails(void *ctx, const erps_cc_session_t *s)
{
    struct nos *n = ctx;
    CHECK_EQ(erps_rt_cc_event(n->rt, s->id, ERPS_CC_LOC, ERPS_CC_ALL), ERPS_OK);
    return -1;
}

TEST(rt_cc_refused_after_an_event)
{
    erps_platform_t p = nos_platform();
    nos_add_asic(&p);
    p.cc_create = create_reports_and_fails;
    struct nos *n = nos_new(&p, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_AUTO);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    nos_pass(n, 0);
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.cc[0].runs_in, ERPS_CC_SOFTWARE);
    CHECK_EQ(s.cc[0].state, ERPS_CC_PENDING);
    peers_send(n, ERPS_MSEC(20));
    CHECK_EQ(status(n, "R1").cc[0].state, 0);
    CHECK_EQ(status(n, "R1").cc[0].failures, 0);
    nos_end(n);
}

/* cc_get() answers, but meanwhile a newer event comes. */
static int get_with_event(void *ctx, uint32_t id, unsigned *state)
{
    struct nos *n = ctx;
    *state = 0;
    return erps_rt_cc_event(n->rt, id, ERPS_CC_LOC, ERPS_CC_ALL) == ERPS_OK ? 0 : -1;
}

TEST(rt_cc_event_beats_older_answer)
{
    erps_platform_t p = nos_platform();
    nos_add_asic(&p);
    p.cc_get = get_with_event;
    struct nos *n = nos_new(&p, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    nos_pass(n, ERPS_MSEC(1001));
    CHECK_EQ(status(n, "R1").cc[0].state, ERPS_CC_LOC);
    nos_end(n);
}

/* An event has ended the start-up wait, but the ERPS thread has not looked at it when it asks the hardware.
 */
TEST(rt_cc_event_before_an_early_question)
{
    struct nos *n = asic_new();
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    c.cc.port[0].interval = c.cc.port[1].interval =
        ERPS_CC_1S; /* the wait is 3.5 s, the first question after 1 s */
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    n->now += ERPS_SEC(1);
    report(n, 0, 0);
    report(n, 1, 0);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK(status(n, "R1").cc[0].known);
    CHECK_EQ(status(n, "R1").cc[0].state, 0);
    n->fail_cc_get = true;
    nos_pass(n, ERPS_SEC(5));
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    nos_end(n);
}

/* The platform has created a session again and says so, but the ERPS thread asks for the state before it
 * looks at the event. "No defect" means nothing then either. */
TEST(rt_cc_pending_again_before_a_question)
{
    struct nos *n = asic_new();
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    report(n, 0, ERPS_CC_LOC);
    report(n, 1, 0);
    nos_pass(n, ERPS_MSEC(1500)); /* the first wait is over */
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_CC);
    report(n, 0, ERPS_CC_PENDING);
    nos_cc(n, status(n, "R1").cc[0].id)->state = 0;
    erps_rt_resync(n->rt); /* ask at once */
    nos_pass(n, ERPS_MSEC(900));
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_CC);
    CHECK_EQ(status(n, "R1").cc[0].state, ERPS_CC_PENDING);
    nos_pass(n, ERPS_MSEC(200)); /* the wait is over: now it is believed */
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    nos_end(n);
}

static int slow_refusal(void *ctx, const erps_cc_session_t *s)
{
    struct nos *n = ctx;
    (void)s;
    n->now += ERPS_MSEC(18); /* twice: just more than 3.5 intervals */
    return -1;
}

/* The time that the hardware takes to refuse does not count as silence of the peer. */
TEST(rt_cc_slow_refusal)
{
    erps_platform_t p = nos_platform();
    nos_add_asic(&p);
    p.cc_create = slow_refusal;
    struct nos *n = nos_new(&p, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_AUTO);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    peers_send(n, ERPS_MSEC(100));
    erps_ring_status_t s = status(n, "R1");
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(s.cc[i].runs_in, ERPS_CC_SOFTWARE);
        CHECK_EQ(s.cc[i].state, 0);
        CHECK_EQ(s.cc[i].failures, 0);
    }
    nos_end(n);
}

static int slow_creation(void *ctx, const erps_cc_session_t *s)
{
    struct nos *n = ctx;
    n->now += ERPS_MSEC(700);
    return nos_cc_create(ctx, s);
}

/* Nor does the time that it takes to create the sessions: the wait of each begins when it is there. */
TEST(rt_cc_slow_creation)
{
    erps_platform_t p = nos_platform();
    nos_add_asic(&p);
    p.cc_create = slow_creation;
    struct nos *n = nos_new(&p, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK); /* port 0 is ready after 700 ms, port 1 after 1400 ms */
    nos_pass(n, ERPS_MSEC(299));
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    nos_pass(n, ERPS_MSEC(2));
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_CC);
    nos_pass(n, ERPS_MSEC(698));
    CHECK_EQ(status(n, "R1").sf_reasons[1], 0);
    nos_pass(n, ERPS_MSEC(2));
    CHECK_EQ(status(n, "R1").sf_reasons[1], ERPS_SF_CC);
    nos_end(n);
}

static int creation_1ms(void *ctx, const erps_cc_session_t *s)
{
    struct nos *n = ctx;
    n->now += ERPS_MSEC(1);
    return nos_cc_create(ctx, s);
}

static int answer_3ms(void *ctx, uint32_t id, unsigned *state)
{
    struct nos *n = ctx;
    int rc = nos_cc_get(ctx, id, state);
    n->now += ERPS_MSEC(3);
    return rc;
}

/* The wait of one session ends while the hardware answers. That answer is too early to be believed, so there
 * must be another question at once: all is well here. */
TEST(rt_cc_wait_ends_during_the_answer)
{
    erps_platform_t p = nos_platform();
    nos_add_asic(&p);
    p.cc_create = creation_1ms;
    p.cc_get = answer_3ms;
    struct nos *n = nos_new(&p, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    for (int i = 0; i < 2; i++)
        nos_cc(n, status(n, "R1").cc[i].id)->state = 0;
    nos_pass(n, ERPS_MSEC(1020));
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(status(n, "R1").cc[i].state, 0);
        CHECK_EQ(status(n, "R1").cc[i].failures, 0);
    }
    nos_end(n);
}

/* The hardware never says anything: that is not "no defect". */
TEST(rt_cc_hardware_that_stays_silent)
{
    struct nos *n = asic_new();
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    c.cc.port[1].interval = ERPS_CC_1S;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    nos_pass(n, ERPS_MSEC(999));
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    nos_pass(n, ERPS_MSEC(2));
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.sf_reasons[0], ERPS_SF_CC);
    CHECK_EQ(s.cc[0].state, ERPS_CC_PENDING | ERPS_CC_LOC);
    CHECK_EQ(s.sf_reasons[1], 0); /* 3.5 s for this one */
    nos_pass(n, ERPS_MSEC(2500));
    CHECK_EQ(status(n, "R1").sf_reasons[1], ERPS_SF_CC);

    report(n, 0, ERPS_CC_PENDING | ERPS_CC_RDI); /* still not decided */
    nos_pass(n, 0);
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_CC);
    report(n, 0, 0);
    nos_pass(n, 0);
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    report(n, 0, ERPS_CC_PENDING); /* the ASIC has started again: some time, then it must know */
    nos_pass(n, ERPS_MSEC(999));
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    nos_pass(n, ERPS_MSEC(2));
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_CC);
    nos_end(n);
}

TEST(rt_cc_set_rdi_is_repeated)
{
    erps_platform_t p = nos_platform();
    nos_add_asic(&p);
    p.cc_get = NULL; /* then nothing else asks */
    struct nos *n = nos_new(&p, NULL);
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    report(n, 0, 0);
    report(n, 1, 0);
    n->fail_cc_rdi = true;
    n->link[0] = 0;
    CHECK_EQ(erps_rt_link(n->rt, 0, false), ERPS_OK);
    nos_pass(n, ERPS_MSEC(100));
    const struct nos_cc *hw = nos_cc(n, status(n, "R1").cc[0].id);
    CHECK_EQ(n->cc_rdis, 1);
    n->fail_cc_rdi = false;
    nos_pass(n, ERPS_SEC(1));
    CHECK_EQ(n->cc_rdis, 2);
    CHECK(hw->rdi);
    nos_pass(n, ERPS_SEC(10));
    CHECK_EQ(n->cc_rdis, 2);
    CHECK_EQ(n->cc_gets, 0);
    nos_end(n);
}

/* ---- modes ---------------------------------------------------------------------------------------------- */

static char why[256];

TEST(rt_cc_hardware_is_strict_and_auto_is_not)
{
    struct nos *n = asic_new();
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_HARDWARE);
    n->cc_refuse_port = 1 + 1;
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, 0, why, sizeof why), ERPS_E_PLATFORM);
    CHECK(strstr(why, "port1 continuity check: the hardware does not take this session") != NULL);
    CHECK_EQ(n->cc_creates, 2);
    CHECK_EQ(n->cc_deletes, 1); /* port 0 is taken back, and the ring with it */
    CHECK_EQ(n->downs, 1);
    CHECK_EQ(erps_rt_ring_get(n->rt, "R1", &c), ERPS_E_NOTFOUND);

    c = cc_ring("R1", 0, 1, ERPS_CC_AUTO);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.cc[0].runs_in, ERPS_CC_HARDWARE);
    CHECK_EQ(s.cc[1].runs_in, ERPS_CC_SOFTWARE);
    CHECK_EQ(erps_rt_cc_event(n->rt, s.cc[1].id, 0, ERPS_CC_ALL), ERPS_E_NOTFOUND);
    CHECK_EQ(run(n, "show erps continuity-check"), ERPS_OK);
    CHECK(says(n, "in hardware (auto)"));
    CHECK(says(n, "in software (auto)"));
    CHECK_EQ(run(n, "show erps log"), ERPS_OK);
    CHECK(says(n, "port 1: the hardware does not take the continuity check: it runs in software"));
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);

    n->cc_refuse_port = 0;
    n->cc_check_says_no = true; /* then it is not even tried */
    n->cc_creates = 0;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(n->cc_creates, 0);
    CHECK_EQ(status(n, "R1").cc[0].runs_in, ERPS_CC_SOFTWARE);
    nos_end(n);

    n = nos_new(NULL, NULL); /* a platform without the functions */
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(status(n, "R1").cc[0].runs_in, ERPS_CC_SOFTWARE);
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
    c.cc.mode = ERPS_CC_HARDWARE;
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, 0, why, sizeof why), ERPS_E_UNSUPPORTED);
    CHECK_EQ(n->ups, 1);
    nos_end(n);
}

/* Two rings over the same two links, with the same MEPs: one session for each link. */
TEST(rt_cc_shared_session)
{
    struct nos *n = asic_new();
    erps_ring_config_t a = cc_ring("R1", 0, 1, ERPS_CC_AUTO), b = cc_ring("R2", 0, 1, ERPS_CC_HARDWARE);
    b.cfg.raps_vid = 101;
    memset(&b.vlans, 0, sizeof b.vlans);
    erps_vlans_add(&b.vlans, 20);
    CHECK_EQ(apply(n, &a, 0), ERPS_OK);
    report(n, 0, ERPS_CC_LOC);
    report(n, 1, 0);
    nos_pass(n, 0);
    CHECK_EQ(apply(n, &b, 0), ERPS_OK);
    CHECK_EQ(n->cc_creates, 2);
    erps_ring_status_t s = status(n, "R2");
    CHECK_EQ(s.cc[0].id, status(n, "R1").cc[0].id);
    CHECK_EQ(s.sf_reasons[0], ERPS_SF_CC); /* it starts with what is known */
    report(n, 0, 0);
    report(n, 1, ERPS_CC_LOC);
    nos_pass(n, 0);
    CHECK_EQ(status(n, "R1").sf_reasons[1], ERPS_SF_CC);
    CHECK_EQ(status(n, "R2").sf_reasons[1], ERPS_SF_CC);
    CHECK_EQ(status(n, "R2").sf_reasons[0], 0);
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
    CHECK_EQ(n->cc_deletes, 0);
    CHECK_EQ(status(n, "R2").cc[1].state, ERPS_CC_LOC);

    /* another MEP in the same place, or the other mode */
    a.cc.port[0].interval = ERPS_CC_100MS;
    CHECK_EQ(erps_rt_ring_apply(n->rt, &a, 0, why, sizeof why), ERPS_E_CONFIG);
    CHECK(strstr(why, "ring R2 has another one with the same VLAN and level") != NULL);
    a.cc.port[0].interval = ERPS_CC_10MS;
    a.cc.mode = ERPS_CC_SOFTWARE;
    CHECK_EQ(erps_rt_ring_apply(n->rt, &a, 0, why, sizeof why), ERPS_E_CONFIG);
    CHECK(strstr(why, "another ring already runs it in hardware") != NULL);
    /* a level of its own: the frames of level 0 belong to the lower MEP */
    a.cc.port[0].level = a.cc.port[1].level = 4;
    CHECK_EQ(apply(n, &a, 0), ERPS_OK);
    nos_pass(n, ERPS_MSEC(40));
    peer_ccm(n, 0, NULL, false);
    nos_pass(n, 0);
    CHECK_EQ(status(n, "R1").cc[0].state, ERPS_CC_LOC); /* not wrong-level */
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R2"), ERPS_OK);
    CHECK_EQ(n->cc_deletes, 2);
    peer_ccm(n, 0, NULL, false);
    nos_pass(n, 0);
    CHECK_EQ(status(n, "R1").cc[0].state, ERPS_CC_LOC | ERPS_CC_WRONG_LEVEL);
    nos_end(n);
}

/* Settings of a session cannot change while it runs. */
TEST(rt_cc_change_needs_a_restart)
{
    struct nos *n = asic_new();
    erps_ring_config_t c = cc_ring("R1", 0, 1, ERPS_CC_AUTO);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    uint32_t id = status(n, "R1").cc[1].id;
    c.cfg.wtr_ms = 60000;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(status(n, "R1").cc[1].id, id);
    c.cc.port[1].peer = 77;
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, 0, why, sizeof why), ERPS_E_STATE);
    CHECK(strstr(why, "continuity-check cannot change while the ring is enabled") != NULL);
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART), ERPS_OK);
    CHECK(status(n, "R1").cc[1].id > id); /* a late event of the old session does no harm */
    CHECK_EQ(erps_rt_cc_event(n->rt, id, ERPS_CC_LOC, ERPS_CC_ALL), ERPS_E_NOTFOUND);
    c.cc.mode = ERPS_CC_OFF;
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART), ERPS_OK);
    CHECK_EQ(status(n, "R1").cc[1].runs_in, ERPS_CC_OFF);
    CHECK_EQ(n->cc_deletes, 4);
    c.cc.port[0].mep = 9; /* means nothing while it is off */
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    nos_end(n);
}

TEST(rt_cc_bad_settings)
{
    struct nos *n = asic_new();
    const erps_ring_config_t good = cc_ring("R1", 0, 1, ERPS_CC_SOFTWARE);
    erps_ring_config_t c;
#define REFUSED(change, text)                                                                                     \
    do {                                                                                                          \
        c = good;                                                                                                 \
        change;                                                                                                   \
        CHECK_EQ(erps_rt_ring_apply(n->rt, &c, 0, why, sizeof why), ERPS_E_CONFIG);                               \
        CHECK(strstr(why, text) != NULL);                                                                         \
    } while (0)
    REFUSED(c.cc.mode = (erps_cc_mode_t)4, "invalid continuity check mode");
    REFUSED(memset(c.cc.port[1].meg_id, 0, ERPS_MEG_ID_LEN), "port1 continuity check: meg-id is not set");
    REFUSED(c.cc.port[0].mep = 0, "mep is not set");
    REFUSED(c.cc.port[0].peer = 0, "peer is not set");
    REFUSED(c.cc.port[0].peer = 1, "mep and peer are the same");
    REFUSED(c.cc.port[0].peer = 8192, "a MEP ID is 1..8191");
    REFUSED(c.cc.port[0].interval = (erps_cc_interval_t)0, "out of range");
    REFUSED(c.cc.port[0].interval = (erps_cc_interval_t)8, "out of range");
    REFUSED(c.cc.port[0].level = 8, "out of range");
    REFUSED(c.cc.port[0].vid = 4095, "out of range");
    REFUSED(c.cc.port[0].pcp = 8, "out of range");
    REFUSED(c.cc.port[0].vid = 10, "VLAN 10 is protected by ring R1");
    REFUSED(c.cc.port[0].vid = 100; c.cc.port[0].level = 7, "the level must be lower than mel 7");
    CHECK_EQ(n->ups, 0);
    c = good;
    c.cc.port[0].vid = 100; /* the R-APS VLAN, below its level */
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);

    /* against another ring on the same port, in both directions */
    erps_ring_config_t d = cc_ring("R2", 0, 5, ERPS_CC_SOFTWARE);
    memset(&d.vlans, 0, sizeof d.vlans);
    erps_vlans_add(&d.vlans, 20);
    d.cfg.raps_vid = 101;
    d.cc.port[0].vid = 11;
    CHECK_EQ(erps_rt_ring_apply(n->rt, &d, 0, why, sizeof why), ERPS_E_CONFIG);
    CHECK(strstr(why, "VLAN 11 is protected by ring R1") != NULL);
    d.cc.port[0].vid = 0;
    CHECK_EQ(apply(n, &d, 0), ERPS_OK);
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
    c.cc.port[0].vid = 20;
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, 0, why, sizeof why), ERPS_E_CONFIG);
    CHECK(strstr(why, "VLAN 20 is protected by ring R2") != NULL);

    /* a disabled ring may be incomplete, but not wrong */
    c = good;
    c.enabled = false;
    c.cc.port[0].mep = 0;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    c.cc.port[0].mep = 9000;
    CHECK_EQ(apply(n, &c, 0), ERPS_E_CONFIG);
    nos_end(n);
}

/* ---- commands ---------------------------------------------------------------------------------------------- */

TEST(rt_cc_commands)
{
    struct nos *n = asic_new();
    CHECK_EQ(run(n, "erps ring R1 ring-id 1 raps-vid 100 port0 eth0 port1 eth1 protected-vlans 10"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R1 continuity-check meg-id icc LINK level 1 port 1 mep 2 peer 1 port 0 mep 1 "
                    "peer 2 vlan 100 priority 4"),
             ERPS_OK);
    CHECK_EQ(run(n, "erps ring R1 timers wtr 1m continuity-check port 1 meg-id ieee net/b interval 100ms mode auto"),
             ERPS_OK);
    CHECK_EQ(run(n, "show running-config"), ERPS_OK);
    CHECK(says(n, "erps ring R1 continuity-check port 0 interval 10ms level 1 vlan 100 priority 4 meg-id icc LINK "
                  "mep 1 peer 2\n"));
    CHECK(says(n, "erps ring R1 continuity-check port 1 interval 100ms level 1 meg-id ieee net/b mep 2 peer 1\n"));
    CHECK(says(n, "erps ring R1 continuity-check mode auto\n"));
    char config[2000];
    REQUIRE(n->out_len < sizeof config);
    memcpy(config, n->out, n->out_len + 1u);

    CHECK_EQ(run(n, "show erps continuity-check"), ERPS_OK);
    CHECK(says(n, "(no continuity check runs)"));
    CHECK_EQ(run(n, "show erps continuity-check json"), ERPS_OK);
    CHECK(strcmp(n->out, "[]\n") == 0);
    CHECK_EQ(run(n, "erps ring R1 enable"), ERPS_OK);
    nos_pass(n, ERPS_MSEC(1001));
    CHECK_EQ(run(n, "show erps continuity-check"), ERPS_OK);
    CHECK(says(n, "Ring R1 port 0 (eth0): loc,pending (signal fail) for 0.001 s, in hardware (auto)\n"
                  "  MEP 1, peer 2, interval 10ms, level 1, VLAN 100 priority 4, MEG ID icc LINK\n"
                  "  failures 1, we tell the peer about a defect (RDI)\n"));
    CHECK_EQ(run(n, "show erps ring R1"), ERPS_OK);
    CHECK(says(n, "Port 0 (eth0) has failed: continuity check"));
    CHECK_EQ(run(n, "show erps ring R1 continuity-check json"), ERPS_OK);
    CHECK(says(n, "[{\"ring\":\"R1\",\"port\":0,\"name\":\"eth0\",\"mode\":\"auto\",\"runs_in\":\"hardware\","));
    CHECK(says(n, "\"meg_id\":\"ieee net/b\",\"failures\":1,\"tx\":0,"));
    CHECK_EQ(run(n, "show erps tech-support"), ERPS_OK);
    CHECK(says(n, "==== continuity-check\nRing R1 port 0"));

    struct nos *copy = asic_new();
    int line = 0;
    CHECK_EQ(erps_rt_exec_script(copy->rt, config, nos_print, copy, &line), ERPS_OK);
    CHECK_EQ(run(copy, "show running-config"), ERPS_OK);
    CHECK(strcmp(copy->out, config) == 0);
    nos_end(copy);

    static const char *const bad[] = {
        "continuity-check",
        "continuity-check mode",
        "continuity-check mode fast",
        "continuity-check port 2 mep 1",
        "continuity-check port",
        "continuity-check port 0",
        "continuity-check mep 1 port 0",
        "continuity-check port 0 mode software",
        "continuity-check mep",
        "continuity-check mep 0",
        "continuity-check peer 8192",
        "continuity-check level 8",
        "continuity-check vlan 0",
        "continuity-check priority 8",
        "continuity-check interval 20ms",
        "continuity-check meg-id icc",
        "continuity-check meg-id icc ab-c",
        "continuity-check meg-id text abc",
        "continuity-check meg-id hex 123",
        "continuity-check meg-id hex zz",
        "continuity-check meg-id ieee /a",
        "continuity-check meg-id ieee a/",
        "continuity-check wrong 1",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char text[128];
        (void)snprintf(text, sizeof text, "erps ring R2 %s", bad[i]);
        CHECK_EQ(run(n, text), ERPS_E_INVAL);
        CHECK(n->out[0] == '%');
    }
    CHECK_EQ(run(n, "erps ring R1 continuity-check level 2"), ERPS_E_STATE);
    CHECK_EQ(run(n, "erps ring R2 continuity-check vlan untagged meg-id hex 0a0B"), ERPS_OK);
    CHECK_EQ(run(n, "show running-config"), ERPS_OK);
    CHECK(says(n, "erps ring R2 continuity-check port 1 interval 10ms level 0 meg-id hex 0a0b\n"));
    nos_end(n);
}
