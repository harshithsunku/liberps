/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* Continuity check without the runtime: CCM frames, MEG IDs, and the defects of a MEP (ITU-T G.8021). */
#include "cc/cc_internal.h"
#include "harness.h"

#include <string.h>

#define T0 ERPS_SEC(100)
#define MS10 10000u

static erps_cc_session_t session(void)
{
    static const uint8_t src[6] = { 2, 0, 0, 0, 0, 7 }, dst[6] = { 0x01, 0x80, 0xC2, 0, 0, 0x33 };
    erps_cc_session_t s;
    memset(&s, 0, sizeof s);
    s.id = 1;
    CHECK_EQ(erps_meg_id_icc("LINK1", s.meg_id), ERPS_OK);
    s.level = 3;
    s.mep = 0x0102;
    s.peer = 0x1ABC;
    s.interval = ERPS_CC_10MS;
    s.interval_us = MS10;
    s.tpid = 0x8100;
    s.pcp = 6;
    memcpy(s.src_mac, src, 6);
    memcpy(s.dst_mac, dst, 6);
    return s;
}

/* Written by hand from the figures in G.8013, not with the encoder. */
TEST(cc_frame_golden)
{
    static const uint8_t head[] = {
        0x01, 0x80, 0xC2, 0x00, 0x00, 0x33, 0x02, 0x00, 0x00, 0x00, 0x00, 0x07, /* addresses */
        0x81, 0x00, 0xC1, 0x90,                                                 /* priority 6, VLAN 400 */
        0x89, 0x02,                                                             /* OAM */
        0x60, 0x01, 0x82, 0x46,                                                 /* level 3, CCM, RDI + 10 ms, 70 */
        0x00, 0x00, 0x00, 0x00, 0x01, 0x02,                                     /* sequence, MEP ID */
        0x01, 0x20, 0x0D, 'L', 'I', 'N', 'K', '1',                              /* MEG ID */
    };
    uint8_t expected[ERPS_CCM_FRAME_MAX] = { 0 }, buf[ERPS_CCM_FRAME_MAX];
    memcpy(expected, head, sizeof head);
    erps_cc_session_t s = session();
    s.vid = 400;
    CHECK_EQ(sizeof buf, 93);
    CHECK_EQ(erpsi_ccm_encode(&s, true, buf, sizeof buf), 93);
    CHECK(memcmp(buf, expected, sizeof buf) == 0);

    s.vid = 0;
    memmove(expected + 12, expected + 16, sizeof expected - 16);
    expected[16 - 4 + 2 + 2] = 0x02; /* no RDI */
    CHECK_EQ(erpsi_ccm_encode(&s, false, buf, sizeof buf), 89);
    CHECK(memcmp(buf, expected, 89) == 0);
    CHECK_EQ(erpsi_ccm_encode(&s, false, buf, sizeof buf - 1), 0);
}

TEST(cc_decode)
{
    erps_cc_session_t s = session();
    uint8_t buf[ERPS_CCM_FRAME_MAX];
    struct erps_ccm c;
    size_t len = erpsi_ccm_encode(&s, true, buf, sizeof buf) - 14u;
    const uint8_t *pdu = buf + 14;
    REQUIRE(erpsi_ccm_decode(pdu, len, &c));
    CHECK_EQ(c.level, 3);
    CHECK_EQ(c.interval, ERPS_CC_10MS);
    CHECK(c.rdi);
    CHECK_EQ(c.mep, 0x0102);
    CHECK(memcmp(c.meg_id, s.meg_id, ERPS_MEG_ID_LEN) == 0);

    CHECK(erpsi_ccm_decode(pdu, len - 1u, &c)); /* without the End TLV */
    for (size_t n = 0; n < len - 1u; n++) {
        uint8_t *copy = malloc(n ? n : 1u); /* so that ASan sees a read behind the end */
        REQUIRE(copy != NULL);
        memcpy(copy, pdu, n);
        CHECK(!erpsi_ccm_decode(copy, n, &c));
        free(copy);
    }
    buf[14 + 3] = 69; /* TLV offset too small */
    CHECK(!erpsi_ccm_decode(pdu, len, &c));
    buf[14 + 3] = 72; /* points behind the end */
    CHECK(!erpsi_ccm_decode(pdu, len, &c));
    buf[14 + 3] = 71; /* a later version with more fields */
    buf[14] |= 0x1F;
    buf[14 + 2] |= 0x78; /* reserved bits */
    buf[14 + 8] |= 0xE0;
    REQUIRE(erpsi_ccm_decode(pdu, len, &c));
    CHECK_EQ(c.level, 3);
    CHECK_EQ(c.interval, ERPS_CC_10MS);
    CHECK_EQ(c.mep, 0x0102);
    buf[14 + 1] = 40;
    CHECK(!erpsi_ccm_decode(pdu, len, &c));
}

/* ---- MEG ID ------------------------------------------------------------------------------------ */

static const char *formatted(const uint8_t *id)
{
    static char text[128];
    char none[1];
    int n = erps_meg_id_format(id, text, sizeof text);
    CHECK_EQ(n, (int)strlen(text));
    CHECK_EQ(erps_meg_id_format(id, NULL, 0), n);
    CHECK_EQ(erps_meg_id_format(id, none, 1), n);
    return text;
}

TEST(cc_meg_id)
{
    static const uint8_t ieee[] = { 4, 3, 'd', '.', 'x', 2, 5, 'l', 'i', 'n', 'k', '1' };
    uint8_t id[ERPS_MEG_ID_LEN];
    char text[64];
    CHECK_EQ(erps_meg_id_ieee("d.x", "link1", id), ERPS_OK);
    CHECK(memcmp(id, ieee, sizeof ieee) == 0);
    CHECK_EQ(id[sizeof ieee], 0);
    CHECK(strcmp(formatted(id), "ieee d.x/link1") == 0);
    CHECK_EQ(erps_meg_id_ieee(NULL, "a", id), ERPS_OK);
    CHECK_EQ(id[0], 1);
    CHECK_EQ(id[1], 2);
    CHECK_EQ(id[2], 1);
    CHECK(strcmp(formatted(id), "ieee a") == 0);
    CHECK_EQ(erps_meg_id_ieee("", "a/b", id), ERPS_OK);
    CHECK(strcmp(formatted(id), "hex 010203612f62") == 0); /* would be read as domain a */
    CHECK_EQ(erps_meg_id_ieee("x", "a/b", id), ERPS_OK);
    CHECK(strcmp(formatted(id), "ieee x/a/b") == 0);

    CHECK_EQ(erps_meg_id_icc("ABCdef0123456", id), ERPS_OK);
    CHECK(strcmp(formatted(id), "icc ABCdef0123456") == 0);
    CHECK_EQ(erps_meg_id_icc("X", id), ERPS_OK);
    CHECK(strcmp(formatted(id), "icc X") == 0);
    id[5] = 'Y'; /* a zero inside */
    CHECK(strcmp(formatted(id), "hex 01200d580059") == 0);

    CHECK_EQ(erps_meg_id_icc("ABCdef01234567", id), ERPS_E_INVAL);
    CHECK_EQ(erps_meg_id_icc("", id), ERPS_E_INVAL);
    CHECK_EQ(erps_meg_id_icc("a b", id), ERPS_E_INVAL);
    CHECK_EQ(erps_meg_id_icc(NULL, id), ERPS_E_INVAL);
    CHECK_EQ(erps_meg_id_ieee("d", "", id), ERPS_E_INVAL);
    CHECK_EQ(erps_meg_id_ieee("d", NULL, id), ERPS_E_INVAL);
    CHECK_EQ(erps_meg_id_ieee("a\"", "b", id), ERPS_E_INVAL);
    memset(text, 'a', sizeof text);
    text[43] = '\0';
    CHECK_EQ(erps_meg_id_ieee("d", text, id), ERPS_OK); /* 44 characters in all */
    CHECK_EQ(id[ERPS_MEG_ID_LEN - 1], 'a');
    CHECK_EQ(erps_meg_id_ieee("dd", text, id), ERPS_E_INVAL);

    /* any 48 octets have a form, and lengths in them are not trusted */
    for (unsigned a = 0; a < 6; a++)
        for (unsigned b = 0; b < 256; b++) {
            memset(id, 'q', sizeof id);
            id[0] = (uint8_t)a;
            id[1] = (uint8_t)b;
            id[2] = (uint8_t)(b ^ 0xF0u);
            CHECK(formatted(id)[0] != '\0');
        }
    memset(id, 0, sizeof id);
    CHECK(strcmp(formatted(id), "hex 00") == 0);
    CHECK_EQ(erps_meg_id_format(NULL, text, sizeof text), -1);
}

TEST(cc_names)
{
    char text[96];
    CHECK(strcmp(erps_cc_mode_str(ERPS_CC_AUTO), "auto") == 0);
    CHECK(strcmp(erps_cc_mode_str((erps_cc_mode_t)9), "?") == 0);
    CHECK(strcmp(erps_cc_interval_str(ERPS_CC_3_33MS), "3.33ms") == 0);
    CHECK(strcmp(erps_cc_interval_str((erps_cc_interval_t)0), "?") == 0);
    CHECK_EQ(erps_cc_interval_us(ERPS_CC_10MIN), 600000000);
    CHECK_EQ(erps_cc_interval_us((erps_cc_interval_t)8), 0);
    CHECK_EQ(erps_cc_state_format(0, text, sizeof text), 2);
    CHECK(strcmp(text, "ok") == 0);
    (void)erps_cc_state_format(ERPS_CC_LOC | ERPS_CC_RDI, text, sizeof text);
    CHECK(strcmp(text, "loc,rdi") == 0);
    CHECK((size_t)erps_cc_state_format(0xFF, text, sizeof text) == strlen(text));
    CHECK(strcmp(text, "loc,wrong-level,wrong-meg,wrong-mep,wrong-interval,wrong-priority,rdi,pending") == 0);
}

/* ---- MEP ------------------------------------------------------------------------------------------ */

/* What the peer of session() sends. */
static struct erps_ccm good(void)
{
    struct erps_ccm c;
    erps_cc_session_t s = session();
    memset(&c, 0, sizeof c);
    c.level = s.level;
    c.interval = (uint8_t)s.interval;
    c.mep = s.peer;
    memcpy(c.meg_id, s.meg_id, sizeof c.meg_id);
    return c;
}

static struct erps_mep new_mep(void)
{
    struct erps_mep m;
    erps_cc_session_t s = session();
    erpsi_mep_start(&m, &s, T0);
    return m;
}

TEST(cc_loss_after_3_5_intervals)
{
    struct erps_mep m = new_mep();
    struct erps_ccm c = good();
    CHECK_EQ(m.state, ERPS_CC_PENDING);
    erpsi_mep_check(&m, T0 + 34999);
    CHECK_EQ(m.state, ERPS_CC_PENDING);
    erpsi_mep_check(&m, T0 + 35000); /* nobody has ever answered */
    CHECK_EQ(m.state, ERPS_CC_LOC);

    c.rdi = true;
    erpsi_mep_rx(&m, &c, -1, T0 + 50000);
    CHECK_EQ(m.state, ERPS_CC_RDI);
    c.rdi = false;
    erpsi_mep_rx(&m, &c, -1, T0 + 60000);
    CHECK_EQ(m.state, 0);
    CHECK_EQ(m.rx, 2);
    erpsi_mep_check(&m, T0 + 94999);
    CHECK_EQ(m.state, 0);
    erpsi_mep_check(&m, T0 + 95000);
    CHECK_EQ(m.state, ERPS_CC_LOC);
}

/* Held up for longer than it takes to lose a peer: the CCM may still be on their way through the switch. */
TEST(cc_late_check_looks_twice)
{
    struct erps_mep m = new_mep();
    struct erps_ccm c = good();
    erpsi_mep_rx(&m, &c, -1, T0);
    erpsi_mep_check(&m, T0 + 200000);
    CHECK_EQ(m.state, 0);
    CHECK_EQ(erpsi_mep_next(&m), T0 + 210000);
    erpsi_mep_rx(&m, &c, -1, T0 + 201000); /* there it is */
    erpsi_mep_check(&m, T0 + 210000);
    CHECK_EQ(m.state, 0);
    erpsi_mep_check(&m, T0 + 400000); /* again, but now it is really gone: only one more look */
    CHECK_EQ(m.state, 0);
    erpsi_mep_check(&m, T0 + 600000);
    CHECK_EQ(m.state, ERPS_CC_LOC);
}

/* The order of the checks and which CCM count as received. */
TEST(cc_wrong_ccm)
{
    struct erps_ccm level = good(), meg = good(), mep = good(), interval = good();
    level.level = 1;
    meg.meg_id[4] ^= 1u;
    mep.mep = session().mep; /* our own CCM come back */
    interval.interval = ERPS_CC_100MS;
    const struct {
        const struct erps_ccm *c;
        unsigned state;
        erps_time_t lasts;
    } cases[] = { { &level, ERPS_CC_WRONG_LEVEL, 35000 },
                  { &meg, ERPS_CC_WRONG_MEG, 35000 },
                  { &mep, ERPS_CC_WRONG_MEP, 35000 },
                  { &interval, ERPS_CC_WRONG_INTERVAL, 350000 } }; /* 3.5 of the other interval */
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        struct erps_mep m = new_mep();
        struct erps_ccm c = good();
        erpsi_mep_rx(&m, &c, -1, T0);
        erpsi_mep_rx(&m, cases[i].c, -1, T0 + 5000);
        CHECK_EQ(m.state, cases[i].state);
        CHECK_EQ(m.rx, 1);
        CHECK_EQ(m.rx_wrong, 1);
        CHECK_EQ(m.last_wrong.mep, cases[i].c->mep);
        for (erps_time_t t = 10000; t < cases[i].lasts + 5000; t += 10000) {
            erpsi_mep_rx(&m, &c, -1, T0 + t);
            erpsi_mep_check(&m, T0 + t);
            CHECK_EQ(m.state, cases[i].state); /* good CCM do not end it */
        }
        erpsi_mep_check(&m, T0 + 5000 + cases[i].lasts - 1);
        CHECK(m.state & cases[i].state);
        erpsi_mep_check(&m, T0 + 5000 + cases[i].lasts);
        CHECK(!(m.state & cases[i].state));
    }

    /* CCM that are only wrong do not keep the link alive */
    struct erps_mep m = new_mep();
    for (erps_time_t t = 0; t <= 40000; t += 10000) {
        erpsi_mep_rx(&m, &interval, -1, T0 + t);
        erpsi_mep_check(&m, T0 + t);
    }
    CHECK_EQ(m.state, ERPS_CC_WRONG_INTERVAL | ERPS_CC_LOC);
}

TEST(cc_wrong_priority_is_only_reported)
{
    struct erps_mep m = new_mep();
    struct erps_ccm c = good();
    erpsi_mep_rx(&m, &c, 5, T0);
    CHECK_EQ(m.last_wrong_pcp, 5);
    CHECK_EQ(m.state, ERPS_CC_WRONG_PRIORITY);
    CHECK_EQ(m.rx, 1);
    erpsi_mep_rx(&m, &c, 6, T0 + 10000);
    erpsi_mep_rx(&m, &c, 6, T0 + 30000);
    erpsi_mep_check(&m, T0 + 35000);
    CHECK_EQ(m.state, 0);
}

/* A wrong CCM with the shortest interval must not shorten a defect of a longer one. */
TEST(cc_wrong_defect_keeps_the_longest_time)
{
    struct erps_mep m = new_mep();
    struct erps_ccm c = good();
    c.mep = 9;
    c.interval = ERPS_CC_1S;
    erpsi_mep_rx(&m, &c, -1, T0);
    c.interval = 0; /* invalid: counts as ours */
    erpsi_mep_rx(&m, &c, -1, T0 + 1000);
    erpsi_mep_check(&m, T0 + 3499999);
    CHECK(m.state & ERPS_CC_WRONG_MEP);
    erpsi_mep_check(&m, T0 + 3500000);
    CHECK(!(m.state & ERPS_CC_WRONG_MEP));
}

TEST(cc_transmission)
{
    struct erps_ccm_tx t;
    const erps_cc_session_t s = session();
    erpsi_ccm_tx_start(&t, &s, T0);
    CHECK(erpsi_ccm_tx_due(&t, T0)); /* at once */
    CHECK_EQ(t.at, T0 + 10000);
    CHECK(!erpsi_ccm_tx_due(&t, T0 + 9999));
    CHECK(erpsi_ccm_tx_due(&t, T0 + 10500));
    CHECK_EQ(t.at, T0 + 20000); /* a delay does not add up */
    CHECK_EQ(t.late, 0);
    CHECK(erpsi_ccm_tx_due(&t, T0 + 73000)); /* held up: one CCM, not five */
    CHECK_EQ(t.at, T0 + 80000);
    CHECK_EQ(t.late, 1);
    CHECK(!erpsi_ccm_tx_due(&t, T0 + 73000));

    CHECK_EQ(t.frame[16], ERPS_CC_10MS);
    erpsi_ccm_tx_set_rdi(&t, &s, true);
    CHECK_EQ(t.frame[16], 0x80 | ERPS_CC_10MS);
    CHECK_EQ(t.len, 89);
    erpsi_ccm_tx_set_rdi(&t, &s, false);
    CHECK_EQ(t.frame[16], ERPS_CC_10MS);
}

/* At the end of time nothing wraps around: the next time is never in the past. */
TEST(cc_last_time)
{
    const erps_time_t end = ERPS_TIME_NEVER - 2u;
    erps_cc_session_t s = session();
    s.interval = ERPS_CC_10MIN;
    s.interval_us = erps_cc_interval_us(s.interval);
    struct erps_ccm_tx t;
    erpsi_ccm_tx_start(&t, &s, end - 100000u);
    CHECK(erpsi_ccm_tx_due(&t, end - 100000u));
    CHECK(t.at > end);
    struct erps_mep m;
    erpsi_mep_start(&m, &s, end);
    erpsi_mep_check(&m, end);
    CHECK(erpsi_mep_next(&m) > end);
}
