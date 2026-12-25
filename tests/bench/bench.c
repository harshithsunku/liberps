/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Cost of the paths that run all the time, and of the switching path. Public API only, so the same
 * file can be built against an older version to compare. Prints the best and the median of many
 * short runs: the best is the least disturbed by other programs.
 */
#include "erps/erps.h"
#include "erps/erps_mgr.h"
#include "erps/erps_pdu.h"
#include "erps/erps_rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RUNS 41
#define RAPS_VID 100

static unsigned long sink; /* keeps the calls from being optimised away */

static int b_tx(void *u, erps_port_t p, const uint8_t *f, size_t n)
{
    (void)u;
    sink += n + f[n - 1] + (unsigned)p;
    return 0;
}

static int b_port(void *u, erps_port_t p, unsigned mask)
{
    (void)u;
    sink += mask + (unsigned)p;
    return 0;
}

static int b_flush(void *u)
{
    (void)u;
    sink++;
    return 0;
}

static const erps_ops_t ops = { .tx = b_tx, .set_port_state = b_port, .flush_fdb = b_flush };

static double now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

static int cmp(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void measure(const char *name, unsigned long loops, void (*fn)(void *, unsigned long),
                    void *ctx)
{
    double t[RUNS];
    fn(ctx, loops); /* warm up */
    for (int r = 0; r < RUNS; r++) {
        double t0 = now_ns();
        fn(ctx, loops);
        t[r] = (now_ns() - t0) / (double)loops;
    }
    qsort(t, RUNS, sizeof t[0], cmp);
    printf("%-46s %9.1f %9.1f\n", name, t[0], t[RUNS / 2]);
}

struct bench {
    erps_mgr_t *m;
    size_t rings;
    erps_time_t now;
    uint8_t (*frame)[ERPS_FRAME_MAX_LEN]; /* one NR,RB per ring */
    size_t len;
    uint8_t sf[ERPS_FRAME_MAX_LEN];
};

static void die(const char *what)
{
    fprintf(stderr, "bench: %s\n", what);
    exit(1);
}

static size_t frame(uint8_t *f, uint8_t ring_id, uint16_t vid, uint8_t req, bool rb)
{
    erps_frame_params_t fp = { .ring_id = ring_id, .vid = vid, .pcp = 7, .mel = 7, .version = 1 };
    erps_raps_msg_t msg;
    memset(&msg, 0, sizeof msg);
    msg.req = req;
    msg.rb = rb;
    msg.node_id[0] = 2;
    msg.node_id[5] = 0x99;
    memcpy(fp.src, msg.node_id, 6);
    size_t n = erps_frame_encode(&fp, &msg, f, ERPS_FRAME_MAX_LEN);
    if (!n)
        die("encode");
    return n;
}

/* Rings share two ports and differ in R-APS VLAN, as on a switch with one VLAN group per ring
 * instance. All are brought to Idle, the normal state of a network. */
static void setup(struct bench *b, size_t rings)
{
    memset(b, 0, sizeof *b);
    b->m = erps_mgr_create();
    b->rings = rings;
    b->now = ERPS_SEC(1000);
    b->frame = calloc(rings, sizeof *b->frame);
    if (!b->m || !b->frame)
        die("out of memory");
    for (size_t i = 0; i < rings; i++) {
        erps_config_t c;
        erps_config_init(&c);
        snprintf(c.name, sizeof c.name, "r%zu", i);
        c.ring_id = 1;
        c.raps_vid = (uint16_t)(RAPS_VID + i);
        c.node_id[0] = 2;
        c.node_id[5] = 1;
        c.port[0].handle = 1;
        c.port[1].handle = 2;
        c.log_level = ERPS_LOG_ERR; /* measure the protocol, not the output of messages */
        erps_t *e;
        if (erps_mgr_add(b->m, &c, &ops, NULL, &e) != ERPS_OK || erps_start(e, b->now) != ERPS_OK)
            die("start");
        b->len = frame(b->frame[i], 1, c.raps_vid, ERPS_RAPS_NR, true);
        erps_mgr_rx_frame(b->m, 1, b->frame[i], b->len, b->now);
        erps_status_t st;
        erps_get_status(e, &st);
        if (st.state != ERPS_STATE_IDLE)
            die("ring not idle");
    }
    frame(b->sf, 1, RAPS_VID, ERPS_RAPS_SF, false);
}

static void teardown(struct bench *b)
{
    erps_mgr_destroy(b->m);
    free(b->frame);
}

static void rx_idle(void *ctx, unsigned long n)
{
    struct bench *b = ctx;
    size_t i = 0;
    while (n--) {
        b->now += 10;
        sink += (unsigned long)erps_mgr_rx_frame(b->m, 1, b->frame[i], b->len, b->now);
        i = i + 1 == b->rings ? 0 : i + 1;
    }
}

static void rx_foreign(void *ctx, unsigned long n)
{
    struct bench *b = ctx;
    while (n--)
        sink += (unsigned long)erps_mgr_rx_frame(b->m, 9, b->frame[0], b->len, b->now);
}

static void poll_nothing(void *ctx, unsigned long n)
{
    struct bench *b = ctx;
    while (n--)
        sink += (unsigned long)erps_mgr_poll(b->m, b->now);
}

static void next_deadline(void *ctx, unsigned long n)
{
    struct bench *b = ctx;
    while (n--)
        sink += (unsigned long)erps_mgr_next_deadline(b->m);
}

/* Local failure and recovery: hold-off is 0, so both port changes happen inside the calls. */
static void switch_over(void *ctx, unsigned long n)
{
    struct bench *b = ctx;
    while (n--) {
        b->now += ERPS_SEC(1);
        erps_mgr_set_signal_fail(b->m, 1, true, b->now);
        erps_mgr_set_signal_fail(b->m, 1, false, b->now);
        b->now += ERPS_SEC(1); /* the guard timer must be over */
        for (size_t i = 0; i < b->rings; i++)
            erps_mgr_rx_frame(b->m, 2, b->frame[i], b->len, b->now);
    }
}

static void periodic_tx(void *ctx, unsigned long n)
{
    struct bench *b = ctx;
    while (n--) {
        erps_time_t d = erps_mgr_next_deadline(b->m);
        if (d == ERPS_TIME_NEVER)
            die("no periodic Tx");
        b->now = d;
        erps_mgr_poll(b->m, b->now);
    }
}

static void codec(void *ctx, unsigned long n)
{
    struct bench *b = ctx;
    erps_eth_t eth;
    erps_pdu_t pdu;
    while (n--) {
        if (erps_eth_parse(b->sf, b->len, &eth) != ERPS_DROP_NONE)
            die("parse");
        sink += (unsigned long)erps_pdu_decode(b->sf + eth.hdr_len, b->len - eth.hdr_len, &pdu);
        sink += pdu.msg.req;
    }
}

/* ---- the runtime with a continuity check in software -------------------------------------------------- */

#define CC_INTERVAL 3333u

struct cc_bench {
    erps_rt_t *rt;
    erps_time_t now;
    uint32_t ports;
    struct {
        uint8_t data[128]; /* a CCM of the peer */
        size_t len;
    } peer[256];
};

static erps_time_t cc_now(void *ctx)
{
    return ((struct cc_bench *)ctx)->now;
}

/* The peer sends what we send, but with its own MEP ID. */
static int cc_tx(void *ctx, uint32_t port, const uint8_t *f, size_t len)
{
    struct cc_bench *b = ctx;
    sink += len + f[len - 1];
    if (b->peer[port].len == 0 && len <= sizeof b->peer[port].data && f[15] == 1) {
        memcpy(b->peer[port].data, f, len);
        b->peer[port].data[23] = 2;
        b->peer[port].len = len;
    }
    return 0;
}

static int cc_port(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block)
{
    (void)ctx, (void)ring;
    sink += port + block;
    return 0;
}

static int cc_flush(void *ctx, const erps_ring_t *ring)
{
    (void)ctx, (void)ring;
    return 0;
}

static void cc_setup(struct cc_bench *b, uint32_t rings)
{
    static const erps_platform_t p = {
        .abi = ERPS_PLATFORM_ABI, .tx = cc_tx, .set_port_state = cc_port, .flush_fdb = cc_flush, .now = cc_now
    };
    static const erps_rt_opts_t o = { .rx_frames = 1024 };
    memset(b, 0, sizeof *b);
    b->now = ERPS_SEC(1000);
    b->ports = 2u * rings;
    if (erps_rt_create(&p, b, &o, &b->rt) != ERPS_OK)
        die("erps_rt_create");
    for (uint32_t i = 0; i < rings; i++) {
        erps_ring_config_t c;
        erps_ring_config_init(&c);
        snprintf(c.cfg.name, sizeof c.cfg.name, "r%u", i);
        c.cfg.ring_id = 1;
        c.cfg.raps_vid = RAPS_VID;
        c.cfg.node_id[0] = 2;
        c.cfg.log_level = ERPS_LOG_ERR;
        c.enabled = true;
        erps_vlans_add(&c.vlans, 10);
        c.cc.mode = ERPS_CC_SOFTWARE;
        for (uint32_t k = 0; k < 2; k++) {
            c.cfg.port[k].handle = 2u * i + k;
            if (erps_meg_id_icc("BENCH", c.cc.port[k].meg_id) != ERPS_OK)
                die("MEG ID");
            c.cc.port[k].mep = 1;
            c.cc.port[k].peer = 2;
            c.cc.port[k].interval = ERPS_CC_3_33MS;
        }
        if (erps_rt_ring_apply(b->rt, &c, 0, NULL, 0) != ERPS_OK)
            die("erps_rt_ring_apply");
    }
    erps_rt_process(b->rt);
}

/* One interval: a CCM on each port, then a round of the runtime, which sends one on each port. */
static void cc_interval(void *ctx, unsigned long n)
{
    struct cc_bench *b = ctx;
    while (n--) {
        for (uint32_t i = 0; i < b->ports; i++)
            if (erps_rt_rx(b->rt, i, b->peer[i].data, b->peer[i].len) != ERPS_OK)
                die("erps_rt_rx");
        b->now += CC_INTERVAL;
        erps_rt_process(b->rt);
    }
}

static void cc_measure(uint32_t rings)
{
    struct cc_bench *b = malloc(sizeof *b);
    if (!b)
        die("out of memory");
    cc_setup(b, rings);
    char name[64];
    snprintf(name, sizeof name, "%3u ring%s: one CCM interval, all ports", rings, rings > 1 ? "s" : " ");
    measure(name, 20000 / rings, cc_interval, b);
    erps_ring_status_t st;
    if (erps_rt_ring_status(b->rt, "r0", &st) != ERPS_OK || st.cc[0].state || st.cc[1].state)
        die("continuity check failed");
    erps_rt_destroy(b->rt);
    free(b);
}

int main(void)
{
    static const size_t sizes[] = { 1, 16, 128 };
    printf("%-46s %9s %9s\n", "ns per operation", "best", "median");
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        struct bench b;
        char name[64];
        setup(&b, sizes[s]);
#define ROW(text, loops, fn)                                                                 \
    do {                                                                                     \
        snprintf(name, sizeof name, "%3zu ring%s: %s", sizes[s], sizes[s] > 1 ? "s" : " ",   \
                 text);                                                                      \
        measure(name, loops, fn, &b);                                                        \
    } while (0)
        ROW("receive the periodic R-APS in Idle", 100000, rx_idle);
        ROW("receive an R-APS for no ring", 100000, rx_foreign);
        ROW("poll, nothing due", 200000 / sizes[s], poll_nothing);
        ROW("next deadline", 200000 / sizes[s], next_deadline);
        ROW("fail, recover, back to Idle", 20000 / sizes[s], switch_over);
#undef ROW
        teardown(&b);
    }
    struct bench b;
    setup(&b, 1);
    erps_mgr_set_signal_fail(b.m, 1, true, b.now);
    measure("send the periodic R-APS on two ports", 20000, periodic_tx, &b);
    measure("decode one frame", 200000, codec, &b);
    teardown(&b);
    cc_measure(1);
    cc_measure(16);
    cc_measure(64);
    printf("%-46s %9zu\n", "instance size, octets", erps_instance_size());
    return sink == 42 ? 1 : 0;
}
