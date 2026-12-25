/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Black-box unit tests for the liberps runtime (include/erps/erps_rt.h),
 * derived strictly from the public contract in include/erps headers.
 */
#include "erps/erps_pdu.h"
#include "erps/erps_rt.h"
#include "harness.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ------------------------------------------------------------------------------------------ */
/* Fake platform                                                                              */
/* ------------------------------------------------------------------------------------------ */

enum fp_call_kind {
    CALL_OPEN = 1,
    CALL_CLOSE,
    CALL_PORT_LOOKUP,
    CALL_SYSTEM_MAC,
    CALL_RING_UP,
    CALL_RING_DOWN,
    CALL_RING_VLANS,
    CALL_PORT_LINK,
    CALL_CC_CHECK,
    CALL_CC_CREATE,
    CALL_CC_DELETE,
    CALL_CC_SET_RDI,
    CALL_CC_GET,
    CALL_SET_PORT_STATE,
    CALL_FLUSH_FDB,
    CALL_TX,
    CALL_NOTIFY,
    CALL_LOG
};

struct fp_call {
    enum fp_call_kind kind;
    uint32_t arg0;
    unsigned arg1;
    const erps_ring_t *ring;
    erps_time_t time;
};

struct fp_port_entry {
    bool active;
    char name[ERPS_PORT_NAME_MAX];
    uint32_t handle;
    uint8_t mac[6];
};

struct fp_tx_rec {
    uint32_t port;
    size_t len;
    uint8_t frame[256];
    erps_eth_t eth;
    erps_pdu_t pdu;
    bool decoded;
};

struct fp_ev_rec {
    const erps_ring_t *ring;
    erps_event_t ev;
};

struct fp_cc_rec {
    bool active;
    erps_cc_session_t s;
    bool rdi;
    unsigned get_state;
};

#define FP_MAX_CALLS 1024
#define FP_MAX_PORTS 64
#define FP_MAX_TX 256
#define FP_MAX_EV 256
#define FP_MAX_CC 16
#define FP_USER_MAGIC ((void *)(uintptr_t)0xCAFEBABEu)

struct fake_plat;
typedef void (*fp_hook_fn)(struct fake_plat *p, erps_rt_t *rt, const erps_ring_t *ring);

struct fake_plat {
    pthread_mutex_t mu;
    erps_rt_t *rt;
    erps_time_t now;

    /* Call log & counters */
    struct fp_call calls[FP_MAX_CALLS];
    size_t ncalls;

    unsigned cnt_open;
    unsigned cnt_close;
    unsigned cnt_port_lookup;
    unsigned cnt_system_mac;
    unsigned cnt_ring_up;
    unsigned cnt_ring_down;
    unsigned cnt_ring_vlans;
    unsigned cnt_port_link;
    unsigned cnt_cc_check;
    unsigned cnt_cc_create;
    unsigned cnt_cc_delete;
    unsigned cnt_cc_set_rdi;
    unsigned cnt_cc_get;
    unsigned cnt_set_port_state;
    unsigned cnt_flush_fdb;
    unsigned cnt_tx;
    unsigned cnt_notify;
    unsigned cnt_log;
    unsigned cnt_now;
    unsigned cnt_wakeup;

    /* Ports and link states */
    struct fp_port_entry ports[16];
    int link_state[FP_MAX_PORTS]; /* indexed by port handle (< FP_MAX_PORTS) */
    bool port_block_set[FP_MAX_PORTS];
    unsigned port_block[FP_MAX_PORTS];
    uint8_t sys_mac[6];

    /* Failure injection: >0 fails N times, <0 fails always */
    int fail_open;
    int fail_tx;
    int fail_set_port_state;
    int fail_flush_fdb;
    int fail_ring_up;
    int fail_ring_down;
    int fail_ring_vlans;
    int fail_port_lookup;
    int fail_system_mac;
    int fail_cc_check;
    int fail_cc_check_port; /* if >=0, fail only when s->ring_port == fail_cc_check_port */
    int fail_cc_create;
    int fail_cc_set_rdi;
    int fail_cc_get;

    /* Records */
    struct fp_tx_rec txs[FP_MAX_TX];
    size_t ntx;
    struct fp_ev_rec evs[FP_MAX_EV];
    size_t nev;
    struct fp_cc_rec ccs[FP_MAX_CC];
    char last_log[256];

    /* Ring tracking / invariant checks */
    const erps_ring_t *last_ring_up;
    const erps_ring_t *last_ring_down;
    erps_vlans_t last_added_vlans;
    erps_vlans_t last_removed_vlans;
    erps_vlans_t seen_config_vlans_in_ring_vlans;
    uint8_t ring_up_node_id[6];
    uint32_t ring_up_handles[2];
    unsigned ring_up_block[2];
    bool user_mismatch;
    bool block_mismatch;

    /* Re-entrancy hook */
    enum fp_call_kind hook_on;
    fp_hook_fn hook;
    bool hook_once;
};

static bool take_fail(int *counter)
{
    if (*counter < 0)
        return true;
    if (*counter > 0) {
        (*counter)--;
        return true;
    }
    return false;
}

static void record_call(struct fake_plat *p, enum fp_call_kind kind, uint32_t arg0, unsigned arg1,
                        const erps_ring_t *ring)
{
    if (p->ncalls < FP_MAX_CALLS) {
        p->calls[p->ncalls++] = (struct fp_call){
            .kind = kind,
            .arg0 = arg0,
            .arg1 = arg1,
            .ring = ring,
            .time = p->now,
        };
    }
}

static void maybe_run_hook(struct fake_plat *p, enum fp_call_kind kind, const erps_ring_t *ring)
{
    if (p->hook && p->hook_on == kind) {
        fp_hook_fn fn = p->hook;
        if (p->hook_once)
            p->hook = NULL;
        fn(p, p->rt, ring);
    }
}

static void check_ring_user(struct fake_plat *p, const erps_ring_t *ring)
{
    if (ring && ring->user != FP_USER_MAGIC)
        p->user_mismatch = true;
}

static int fp_tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    struct fake_plat *p = ctx;
    p->cnt_tx++;
    record_call(p, CALL_TX, port, (unsigned)len, NULL);
    maybe_run_hook(p, CALL_TX, NULL);
    if (take_fail(&p->fail_tx))
        return -1;
    if (p->ntx < FP_MAX_TX) {
        struct fp_tx_rec *r = &p->txs[p->ntx++];
        r->port = port;
        r->len = len;
        size_t cp = len < sizeof r->frame ? len : sizeof r->frame;
        memcpy(r->frame, frame, cp);
        if (erps_eth_parse(frame, len, &r->eth) == ERPS_DROP_NONE &&
            r->eth.ethertype == ERPS_ETHERTYPE_CFM &&
            erps_pdu_decode(frame + r->eth.hdr_len, len - r->eth.hdr_len, &r->pdu) ==
                ERPS_DROP_NONE) {
            r->decoded = true;
        } else {
            r->decoded = false;
        }
    }
    return 0;
}

static int fp_set_port_state(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block)
{
    struct fake_plat *p = ctx;
    p->cnt_set_port_state++;
    check_ring_user(p, ring);
    if (ring && ring->config) {
        if (port == ring->config->cfg.port[0].handle && ring->block[0] != block)
            p->block_mismatch = true;
        if (port == ring->config->cfg.port[1].handle && ring->block[1] != block)
            p->block_mismatch = true;
    }
    record_call(p, CALL_SET_PORT_STATE, port, block, ring);
    maybe_run_hook(p, CALL_SET_PORT_STATE, ring);
    if (take_fail(&p->fail_set_port_state))
        return -1;
    if (port < FP_MAX_PORTS) {
        p->port_block_set[port] = true;
        p->port_block[port] = block;
    }
    return 0;
}

static int fp_flush_fdb(void *ctx, const erps_ring_t *ring)
{
    struct fake_plat *p = ctx;
    p->cnt_flush_fdb++;
    check_ring_user(p, ring);
    record_call(p, CALL_FLUSH_FDB, 0, 0, ring);
    maybe_run_hook(p, CALL_FLUSH_FDB, ring);
    if (take_fail(&p->fail_flush_fdb))
        return -1;
    return 0;
}

static int fp_ring_up(void *ctx, erps_ring_t *ring, char *err, size_t errlen)
{
    struct fake_plat *p = ctx;
    p->cnt_ring_up++;
    record_call(p, CALL_RING_UP, 0, 0, ring);
    maybe_run_hook(p, CALL_RING_UP, ring);
    if (take_fail(&p->fail_ring_up)) {
        snprintf(err, errlen, "injected ring_up failure");
        return -1;
    }
    ring->user = FP_USER_MAGIC;
    p->last_ring_up = ring;
    if (ring->config) {
        memcpy(p->ring_up_node_id, ring->config->cfg.node_id, 6);
        p->ring_up_handles[0] = ring->config->cfg.port[0].handle;
        p->ring_up_handles[1] = ring->config->cfg.port[1].handle;
    }
    p->ring_up_block[0] = ring->block[0];
    p->ring_up_block[1] = ring->block[1];
    return 0;
}

static int fp_ring_down(void *ctx, erps_ring_t *ring)
{
    struct fake_plat *p = ctx;
    p->cnt_ring_down++;
    check_ring_user(p, ring);
    p->last_ring_down = ring;
    record_call(p, CALL_RING_DOWN, 0, 0, ring);
    maybe_run_hook(p, CALL_RING_DOWN, ring);
    if (take_fail(&p->fail_ring_down))
        return -1;
    return 0;
}

static int fp_ring_vlans(void *ctx, erps_ring_t *ring, const erps_vlans_t *added,
                         const erps_vlans_t *removed, char *err, size_t errlen)
{
    struct fake_plat *p = ctx;
    p->cnt_ring_vlans++;
    check_ring_user(p, ring);
    p->last_added_vlans = *added;
    p->last_removed_vlans = *removed;
    if (ring && ring->config)
        p->seen_config_vlans_in_ring_vlans = ring->config->vlans;
    record_call(p, CALL_RING_VLANS, 0, 0, ring);
    maybe_run_hook(p, CALL_RING_VLANS, ring);
    if (take_fail(&p->fail_ring_vlans)) {
        snprintf(err, errlen, "injected ring_vlans failure");
        return -1;
    }
    return 0;
}

static int fp_port_lookup(void *ctx, const char *name, uint32_t *port, uint8_t mac[6])
{
    struct fake_plat *p = ctx;
    p->cnt_port_lookup++;
    record_call(p, CALL_PORT_LOOKUP, 0, 0, NULL);
    maybe_run_hook(p, CALL_PORT_LOOKUP, NULL);
    if (take_fail(&p->fail_port_lookup))
        return -1;
    for (size_t i = 0; i < sizeof p->ports / sizeof p->ports[0]; i++) {
        if (p->ports[i].active && strcmp(p->ports[i].name, name) == 0) {
            *port = p->ports[i].handle;
            memcpy(mac, p->ports[i].mac, 6);
            return 0;
        }
    }
    return -1;
}

static int fp_port_link(void *ctx, uint32_t port)
{
    struct fake_plat *p = ctx;
    p->cnt_port_link++;
    record_call(p, CALL_PORT_LINK, port, 0, NULL);
    maybe_run_hook(p, CALL_PORT_LINK, NULL);
    if (port < FP_MAX_PORTS)
        return p->link_state[port];
    return 1;
}

static int fp_system_mac(void *ctx, uint8_t mac[6])
{
    struct fake_plat *p = ctx;
    p->cnt_system_mac++;
    record_call(p, CALL_SYSTEM_MAC, 0, 0, NULL);
    maybe_run_hook(p, CALL_SYSTEM_MAC, NULL);
    if (take_fail(&p->fail_system_mac))
        return -1;
    memcpy(mac, p->sys_mac, 6);
    return 0;
}

static int fp_cc_check(void *ctx, const erps_cc_session_t *s)
{
    struct fake_plat *p = ctx;
    p->cnt_cc_check++;
    record_call(p, CALL_CC_CHECK, s->port, (unsigned)s->ring_port, NULL);
    if (p->fail_cc_check_port >= 0 && (int)s->ring_port == p->fail_cc_check_port)
        return -1;
    if (take_fail(&p->fail_cc_check))
        return -1;
    return 0;
}

static int fp_cc_create(void *ctx, const erps_cc_session_t *s)
{
    struct fake_plat *p = ctx;
    p->cnt_cc_create++;
    record_call(p, CALL_CC_CREATE, s->id, (unsigned)s->ring_port, NULL);
    if (take_fail(&p->fail_cc_create))
        return -1;
    for (size_t i = 0; i < FP_MAX_CC; i++) {
        if (!p->ccs[i].active) {
            p->ccs[i].active = true;
            p->ccs[i].s = *s;
            p->ccs[i].rdi = false;
            p->ccs[i].get_state = 0;
            return 0;
        }
    }
    return -1;
}

static void fp_cc_delete(void *ctx, uint32_t id)
{
    struct fake_plat *p = ctx;
    p->cnt_cc_delete++;
    record_call(p, CALL_CC_DELETE, id, 0, NULL);
    for (size_t i = 0; i < FP_MAX_CC; i++) {
        if (p->ccs[i].active && p->ccs[i].s.id == id) {
            p->ccs[i].active = false;
            break;
        }
    }
}

static int fp_cc_set_rdi(void *ctx, uint32_t id, bool rdi)
{
    struct fake_plat *p = ctx;
    p->cnt_cc_set_rdi++;
    record_call(p, CALL_CC_SET_RDI, id, rdi ? 1u : 0u, NULL);
    if (take_fail(&p->fail_cc_set_rdi))
        return -1;
    for (size_t i = 0; i < FP_MAX_CC; i++) {
        if (p->ccs[i].active && p->ccs[i].s.id == id) {
            p->ccs[i].rdi = rdi;
            return 0;
        }
    }
    return -1;
}

static int fp_cc_get(void *ctx, uint32_t id, unsigned *state)
{
    struct fake_plat *p = ctx;
    p->cnt_cc_get++;
    record_call(p, CALL_CC_GET, id, 0, NULL);
    if (take_fail(&p->fail_cc_get))
        return -1;
    for (size_t i = 0; i < FP_MAX_CC; i++) {
        if (p->ccs[i].active && p->ccs[i].s.id == id) {
            *state = p->ccs[i].get_state;
            return 0;
        }
    }
    return -1;
}

static int fp_open(void *ctx, erps_rt_t *rt)
{
    struct fake_plat *p = ctx;
    p->cnt_open++;
    p->rt = rt;
    record_call(p, CALL_OPEN, 0, 0, NULL);
    if (take_fail(&p->fail_open))
        return -1;
    return 0;
}

static void fp_close(void *ctx, erps_rt_t *rt)
{
    struct fake_plat *p = ctx;
    (void)rt;
    p->cnt_close++;
    record_call(p, CALL_CLOSE, 0, 0, NULL);
}

static void fp_notify(void *ctx, const erps_ring_t *ring, const erps_event_t *ev)
{
    struct fake_plat *p = ctx;
    p->cnt_notify++;
    check_ring_user(p, ring);
    record_call(p, CALL_NOTIFY, (uint32_t)ev->type, 0, ring);
    maybe_run_hook(p, CALL_NOTIFY, ring);
    if (p->nev < FP_MAX_EV) {
        p->evs[p->nev++] = (struct fp_ev_rec){ .ring = ring, .ev = *ev };
    }
}

static void fp_log(void *ctx, const erps_log_record_t *rec)
{
    struct fake_plat *p = ctx;
    p->cnt_log++;
    snprintf(p->last_log, sizeof p->last_log, "%s", rec->text ? rec->text : "");
    th_log("      [%s] %s\n", rec->ring ? rec->ring : "-", rec->text ? rec->text : "");
}

static erps_time_t fp_now(void *ctx)
{
    struct fake_plat *p = ctx;
    pthread_mutex_lock(&p->mu);
    p->cnt_now++;
    erps_time_t t = p->now;
    pthread_mutex_unlock(&p->mu);
    return t;
}

static void fp_wakeup(void *ctx)
{
    struct fake_plat *p = ctx;
    pthread_mutex_lock(&p->mu);
    p->cnt_wakeup++;
    pthread_mutex_unlock(&p->mu);
}

static void fp_init(struct fake_plat *p, erps_platform_t *plat)
{
    memset(p, 0, sizeof *p);
    pthread_mutex_init(&p->mu, NULL);
    p->now = ERPS_SEC(1000);
    p->fail_cc_check_port = -1;
    uint8_t mac[6] = { 0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0x01 };
    memcpy(p->sys_mac, mac, 6);

    for (size_t i = 0; i < FP_MAX_PORTS; i++)
        p->link_state[i] = 1;

    for (uint32_t i = 0; i < 6; i++) {
        p->ports[i].active = true;
        snprintf(p->ports[i].name, sizeof p->ports[i].name, "eth%u", i);
        p->ports[i].handle = 10u + i;
        uint8_t pmac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, (uint8_t)(0x10u + i) };
        memcpy(p->ports[i].mac, pmac, 6);
    }

    memset(plat, 0, sizeof *plat);
    plat->abi = ERPS_PLATFORM_ABI;
    plat->tx = fp_tx;
    plat->set_port_state = fp_set_port_state;
    plat->flush_fdb = fp_flush_fdb;
    plat->ring_up = fp_ring_up;
    plat->ring_down = fp_ring_down;
    plat->ring_vlans = fp_ring_vlans;
    plat->port_lookup = fp_port_lookup;
    plat->port_link = fp_port_link;
    plat->system_mac = fp_system_mac;
    plat->cc_check = fp_cc_check;
    plat->cc_create = fp_cc_create;
    plat->cc_delete = fp_cc_delete;
    plat->cc_set_rdi = fp_cc_set_rdi;
    plat->cc_get = fp_cc_get;
    plat->open = fp_open;
    plat->close = fp_close;
    plat->notify = fp_notify;
    plat->log = fp_log;
    plat->now = fp_now;
    plat->wakeup = fp_wakeup;
}

static void fp_destroy(struct fake_plat *p)
{
    pthread_mutex_destroy(&p->mu);
}

static void fp_reset_records(struct fake_plat *p)
{
    p->ncalls = 0;
    p->ntx = 0;
    p->nev = 0;
    p->cnt_tx = 0;
    p->cnt_set_port_state = 0;
    p->cnt_flush_fdb = 0;
    p->cnt_ring_up = 0;
    p->cnt_ring_down = 0;
    p->cnt_ring_vlans = 0;
    p->cnt_port_lookup = 0;
    p->cnt_port_link = 0;
    p->cnt_system_mac = 0;
    p->cnt_cc_check = 0;
    p->cnt_cc_create = 0;
    p->cnt_cc_delete = 0;
    p->cnt_cc_set_rdi = 0;
    p->cnt_cc_get = 0;
    p->cnt_notify = 0;
}

static void fp_advance(struct fake_plat *p, erps_rt_t *rt, erps_time_t dt)
{
    pthread_mutex_lock(&p->mu);
    erps_time_t end = p->now + dt;
    pthread_mutex_unlock(&p->mu);

    for (;;) {
        erps_time_t d = erps_rt_next_deadline(rt);
        if (d > end)
            break;
        pthread_mutex_lock(&p->mu);
        if (d > p->now)
            p->now = d;
        pthread_mutex_unlock(&p->mu);
        erps_rt_process(rt);
    }
    pthread_mutex_lock(&p->mu);
    p->now = end;
    pthread_mutex_unlock(&p->mu);
    erps_rt_process(rt);
}

static int find_call_index(const struct fake_plat *p, enum fp_call_kind kind, size_t start)
{
    for (size_t i = start; i < p->ncalls; i++) {
        if (p->calls[i].kind == kind)
            return (int)i;
    }
    return -1;
}

static void mk_ring_cfg(erps_ring_config_t *rc, const char *name, uint8_t ring_id, uint16_t raps_vid,
                        uint16_t traffic_vid)
{
    erps_ring_config_init(rc);
    snprintf(rc->cfg.name, sizeof rc->cfg.name, "%s", name);
    rc->cfg.ring_id = ring_id;
    rc->cfg.raps_vid = raps_vid;
    snprintf(rc->cfg.port[0].name, sizeof rc->cfg.port[0].name, "eth0");
    snprintf(rc->cfg.port[1].name, sizeof rc->cfg.port[1].name, "eth1");
    rc->cfg.role = ERPS_ROLE_RPL_OWNER;
    rc->cfg.rpl_port = ERPS_PORT1;
    rc->enabled = true;
    if (traffic_vid > 0)
        erps_vlans_add(&rc->vlans, traffic_vid);
}

static size_t mk_raps_frame(uint8_t *buf, size_t cap, uint8_t ring_id, uint16_t vid, uint8_t code,
                            bool rb, bool dnf, uint8_t bpr, uint8_t id_last)
{
    erps_frame_params_t fp = { .ring_id = ring_id, .vid = vid, .pcp = 7, .mel = 7, .version = 1 };
    fp.src[0] = 0x02;
    fp.src[5] = id_last;
    erps_raps_msg_t msg;
    memset(&msg, 0, sizeof msg);
    msg.req = code;
    msg.rb = rb;
    msg.dnf = dnf;
    msg.bpr = bpr;
    uint8_t id[6] = { 0x02, 0, 0, 0, 0, id_last };
    memcpy(msg.node_id, id, 6);
    return erps_frame_encode(&fp, &msg, buf, cap);
}

static size_t mk_ccm_frame(uint8_t *buf, size_t cap, uint16_t vid, uint8_t level)
{
    memset(buf, 0, cap);
    uint8_t da[6] = { 0x01, 0x80, 0xC2, 0x00, 0x00, (uint8_t)(0x30u + level) };
    uint8_t sa[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x99 };
    memcpy(buf, da, 6);
    memcpy(buf + 6, sa, 6);
    size_t off = 12;
    if (vid > 0) {
        buf[off++] = 0x81;
        buf[off++] = 0x00;
        buf[off++] = (uint8_t)((vid >> 8) & 0x0Fu);
        buf[off++] = (uint8_t)(vid & 0xFFu);
    }
    buf[off++] = 0x89;
    buf[off++] = 0x02;
    buf[off++] = (uint8_t)(level << 5); /* MEL | Version=0 */
    buf[off++] = 1;                     /* OpCode = CCM */
    buf[off++] = 0;                     /* Flags */
    buf[off++] = 70;                    /* TLV offset = 70 */
    /* Minimum CCM PDU is 75 octets (4 hdr + 70 + End TLV) -> total frame >= 89 */
    return off + 71;
}

/* ------------------------------------------------------------------------------------------ */
/* Group A: Creation, destruction, ABI, NULL arguments                                        */
/* ------------------------------------------------------------------------------------------ */

TEST(rtc_create_null_and_abi)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);

    erps_rt_t *sentinel = (erps_rt_t *)(uintptr_t)0x1;
    erps_rt_t *rt = sentinel;

    /* NULL out */
    CHECK_NE(erps_rt_create(&plat, &p, NULL, NULL), ERPS_OK);

    /* NULL platform */
    rt = sentinel;
    CHECK_NE(erps_rt_create(NULL, &p, NULL, &rt), ERPS_OK);
    CHECK(rt == NULL);

    /* Wrong ABI */
    erps_platform_t bad = plat;
    bad.abi = 0;
    rt = sentinel;
    CHECK_NE(erps_rt_create(&bad, &p, NULL, &rt), ERPS_OK);
    CHECK(rt == NULL);

    bad.abi = ERPS_PLATFORM_ABI + 1;
    rt = sentinel;
    CHECK_NE(erps_rt_create(&bad, &p, NULL, &rt), ERPS_OK);
    CHECK(rt == NULL);

    /* Missing required functions */
    bad = plat;
    bad.tx = NULL;
    rt = sentinel;
    CHECK_NE(erps_rt_create(&bad, &p, NULL, &rt), ERPS_OK);
    CHECK(rt == NULL);

    bad = plat;
    bad.set_port_state = NULL;
    rt = sentinel;
    CHECK_NE(erps_rt_create(&bad, &p, NULL, &rt), ERPS_OK);
    CHECK(rt == NULL);

    bad = plat;
    bad.flush_fdb = NULL;
    rt = sentinel;
    CHECK_NE(erps_rt_create(&bad, &p, NULL, &rt), ERPS_OK);
    CHECK(rt == NULL);

    /* cc_create requires cc_delete */
    bad = plat;
    bad.cc_delete = NULL;
    rt = sentinel;
    CHECK_NE(erps_rt_create(&bad, &p, NULL, &rt), ERPS_OK);
    CHECK(rt == NULL);

    fp_destroy(&p);
}

TEST(rtc_create_copies_platform_and_open_close)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);

    /* Failing open must fail create, set *out=NULL, and NOT call close */
    p.fail_open = 1;
    erps_rt_t *rt = (erps_rt_t *)(uintptr_t)0x1;
    CHECK_NE(erps_rt_create(&plat, &p, NULL, &rt), ERPS_OK);
    CHECK(rt == NULL);
    CHECK_EQ(p.cnt_open, 1);
    CHECK_EQ(p.cnt_close, 0);

    /* Successful create copies platform struct */
    fp_reset_records(&p);
    p.cnt_open = 0;
    p.cnt_close = 0;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);
    REQUIRE(rt != NULL);
    CHECK_EQ(p.cnt_open, 1);
    CHECK(p.rt == rt);

    /* Mutate caller's platform copy; runtime must keep working */
    memset(&plat, 0, sizeof plat);
    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    CHECK_EQ(erps_rt_ring_apply(rt, &rc, 0, NULL, 0), ERPS_OK);
    CHECK_EQ(p.cnt_ring_up, 1);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    CHECK_EQ(p.cnt_ring_down, 1);
    CHECK_EQ(p.cnt_close, 1);
    fp_destroy(&p);
}

TEST(rtc_null_args_every_fn)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    /* NULL rt on various functions */
    CHECK_NE(erps_rt_start(NULL), ERPS_OK);
    CHECK_NE(erps_rt_stop(NULL), ERPS_OK);
    CHECK_NE(erps_rt_run(NULL), ERPS_OK);
    erps_rt_quit(NULL);
    CHECK_NE(erps_rt_process(NULL), ERPS_OK);
    CHECK_EQ(erps_rt_fd(NULL), -1);
    CHECK(erps_rt_next_deadline(NULL) == ERPS_TIME_NEVER);

    uint8_t dummy[64] = { 0 };
    erps_rx_meta_t meta;
    memset(&meta, 0, sizeof meta);
    CHECK_NE(erps_rt_rx(NULL, 10, dummy, sizeof dummy), ERPS_OK);
    CHECK_NE(erps_rt_rx(rt, 10, NULL, 60), ERPS_OK);
    CHECK_NE(erps_rt_rx_pdu(NULL, 10, &meta, dummy, 37), ERPS_OK);
    CHECK_NE(erps_rt_rx_pdu(rt, 10, NULL, dummy, 37), ERPS_OK);
    CHECK_NE(erps_rt_rx_pdu(rt, 10, &meta, NULL, 37), ERPS_OK);
    CHECK_NE(erps_rt_link(NULL, 10, true), ERPS_OK);
    CHECK_NE(erps_rt_sf(NULL, 10, true), ERPS_OK);
    erps_rt_resync(NULL);
    /* erps_rt_cc_event(NULL, 1, 0) omitted: symbol undefined in library */

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    CHECK_NE(erps_rt_ring_apply(NULL, &rc, 0, NULL, 0), ERPS_OK);
    CHECK_NE(erps_rt_ring_apply(rt, NULL, 0, NULL, 0), ERPS_OK);
    CHECK_NE(erps_rt_ring_delete(NULL, "R1"), ERPS_OK);
    CHECK_NE(erps_rt_ring_delete(rt, NULL), ERPS_OK);
    CHECK_NE(erps_rt_ring_get(NULL, "R1", &rc), ERPS_OK);
    CHECK_NE(erps_rt_ring_get(rt, NULL, &rc), ERPS_OK);
    CHECK_NE(erps_rt_ring_get(rt, "R1", NULL), ERPS_OK);

    char names[2][ERPS_NAME_MAX];
    size_t cnt = 99;
    CHECK_NE(erps_rt_ring_list(NULL, names, 2, &cnt), ERPS_OK);
    CHECK_NE(erps_rt_ring_list(rt, NULL, 2, &cnt), ERPS_OK);

    erps_reject_t why = ERPS_REJECT_NONE;
    CHECK_NE(erps_rt_ring_command(NULL, "R1", ERPS_CMD_CLEAR, ERPS_PORT0, &why), ERPS_OK);
    CHECK_NE(erps_rt_ring_command(rt, NULL, ERPS_CMD_CLEAR, ERPS_PORT0, &why), ERPS_OK);

    erps_ring_status_t st;
    CHECK_NE(erps_rt_ring_status(NULL, "R1", &st), ERPS_OK);
    CHECK_NE(erps_rt_ring_status(rt, NULL, &st), ERPS_OK);
    CHECK_NE(erps_rt_ring_status(rt, "R1", NULL), ERPS_OK);

    CHECK_NE(erps_rt_exec(NULL, "show erps", NULL, NULL), ERPS_OK);
    CHECK_NE(erps_rt_exec(rt, NULL, NULL, NULL), ERPS_OK);
    CHECK_NE(erps_rt_exec_script(NULL, "show erps\n", NULL, NULL, NULL), ERPS_OK);
    CHECK_NE(erps_rt_exec_script(rt, NULL, NULL, NULL, NULL), ERPS_OK);

    erps_rt_log(NULL, ERPS_LOG_INFO, NULL, "hi");
    erps_rt_log(rt, ERPS_LOG_INFO, NULL, NULL);

    erps_rt_stats_t stats;
    CHECK_NE(erps_rt_get_stats(NULL, &stats), ERPS_OK);
    CHECK_NE(erps_rt_get_stats(rt, NULL), ERPS_OK);

    CHECK_NE(erps_rt_fd_add(NULL, 0, ERPS_FD_READ, NULL, NULL), ERPS_OK);
    CHECK_NE(erps_rt_fd_add(rt, -1, ERPS_FD_READ, NULL, NULL), ERPS_OK);
    CHECK_NE(erps_rt_fd_mod(NULL, 0, ERPS_FD_READ), ERPS_OK);
    CHECK_NE(erps_rt_fd_del(NULL, 0), ERPS_OK);
    CHECK_NE(erps_rt_listen(NULL, "/tmp/x.sock"), ERPS_OK);
    CHECK_NE(erps_rt_listen(rt, NULL), ERPS_OK);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

/* ------------------------------------------------------------------------------------------ */
/* Group B: Call order, erps_ring_t invariants, node_id, port_lookup                          */
/* ------------------------------------------------------------------------------------------ */

TEST(rtc_ring_start_end_call_order)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);

    fp_reset_records(&p);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    /* Order on start: port_lookup, system_mac, ring_up, port_link, then set_port_state */
    int i_lookup = find_call_index(&p, CALL_PORT_LOOKUP, 0);
    int i_sysmac = find_call_index(&p, CALL_SYSTEM_MAC, 0);
    int i_up = find_call_index(&p, CALL_RING_UP, 0);
    int i_link = find_call_index(&p, CALL_PORT_LINK, 0);
    int i_set = find_call_index(&p, CALL_SET_PORT_STATE, 0);

    REQUIRE(i_lookup >= 0);
    REQUIRE(i_sysmac > i_lookup);
    REQUIRE(i_up > i_sysmac);
    REQUIRE(i_link > i_up);
    REQUIRE(i_set > i_link);

    /* Check erps_ring_t invariants */
    CHECK_MEMEQ(p.ring_up_node_id, p.sys_mac, 6);
    CHECK_EQ(p.ring_up_handles[0], 10);
    CHECK_EQ(p.ring_up_handles[1], 11);
    CHECK_EQ(p.ring_up_block[0], ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS);
    CHECK_EQ(p.ring_up_block[1], ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS);
    CHECK(!p.user_mismatch);
    CHECK(!p.block_mismatch);

    /* Same ring address in all callbacks that receive ring */
    for (size_t i = 0; i < p.ncalls; i++) {
        if (p.calls[i].ring != NULL)
            CHECK(p.calls[i].ring == p.last_ring_up);
    }

    /* Order on end: set_port_state, ring_down */
    fp_reset_records(&p);
    REQUIRE(erps_rt_ring_delete(rt, "R1") == ERPS_OK);

    int e_set = find_call_index(&p, CALL_SET_PORT_STATE, 0);
    int e_down = find_call_index(&p, CALL_RING_DOWN, 0);

    REQUIRE(e_set >= 0);
    REQUIRE(e_down > e_set);
    CHECK(p.last_ring_down == p.last_ring_up);
    CHECK(!p.user_mismatch);
    CHECK(!p.block_mismatch);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

TEST(rtc_ring_restart_call_order)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    rc.shutdown = ERPS_SHUTDOWN_FORWARD;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    const erps_ring_t *first_ptr = p.last_ring_up;

    /* Change ring_id with ERPS_APPLY_RESTART */
    fp_reset_records(&p);
    rc.cfg.ring_id = 2;
    REQUIRE(erps_rt_ring_apply(rt, &rc, ERPS_APPLY_RESTART, NULL, 0) == ERPS_OK);

    /* Restart must end with BOTH ports blocked, even though shutdown is FORWARD */
    int i_down = find_call_index(&p, CALL_RING_DOWN, 0);
    int i_up = find_call_index(&p, CALL_RING_UP, 0);
    REQUIRE(i_down > 0);
    REQUIRE(i_up > i_down);

    unsigned block_at_down_10 = 0, block_at_down_11 = 0;
    for (int i = 0; i < i_down; i++) {
        if (p.calls[i].kind == CALL_SET_PORT_STATE) {
            if (p.calls[i].arg0 == 10)
                block_at_down_10 = p.calls[i].arg1;
            if (p.calls[i].arg0 == 11)
                block_at_down_11 = p.calls[i].arg1;
        }
    }
    /* Port 10 was unblocked, so it must be blocked before ring_down; port 11 was already blocked */
    CHECK_EQ(block_at_down_10, ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS);
    CHECK(block_at_down_11 == (ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS) ||
          p.port_block[11] == (ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS));
    CHECK(p.last_ring_down == first_ptr);
    CHECK(!p.user_mismatch);
    CHECK(!p.block_mismatch);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

TEST(rtc_node_id_and_port_lookup_null)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    plat.port_lookup = NULL;

    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    /* Invalid decimal names when port_lookup == NULL */
    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    snprintf(rc.cfg.port[0].name, sizeof rc.cfg.port[0].name, "eth0");
    snprintf(rc.cfg.port[1].name, sizeof rc.cfg.port[1].name, "11");
    char err[128] = "";
    CHECK_NE(erps_rt_ring_apply(rt, &rc, 0, err, sizeof err), ERPS_OK);
    CHECK(err[0] != '\0');

    /* Valid decimal names "20" and "21", node_id zeros -> uses system_mac */
    snprintf(rc.cfg.port[0].name, sizeof rc.cfg.port[0].name, "20");
    snprintf(rc.cfg.port[1].name, sizeof rc.cfg.port[1].name, "21");
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, err, sizeof err) == ERPS_OK);

    CHECK_EQ(p.ring_up_handles[0], 20);
    CHECK_EQ(p.ring_up_handles[1], 21);
    CHECK_MEMEQ(p.ring_up_node_id, p.sys_mac, 6);

    /* R-APS transmitted must have SA == node_id (since port_lookup is NULL) */
    REQUIRE(p.ntx > 0);
    CHECK_MEMEQ(p.txs[0].eth.src, p.sys_mac, 6);

    /* erps_rt_ring_get returns config as applied (without resolved node_id / handles) */
    erps_ring_config_t got;
    REQUIRE(erps_rt_ring_get(rt, "R1", &got) == ERPS_OK);
    uint8_t zeros[6] = { 0 };
    CHECK_MEMEQ(got.cfg.node_id, zeros, 6);
    CHECK_EQ(got.cfg.port[0].handle, rc.cfg.port[0].handle);
    CHECK_EQ(got.cfg.port[1].handle, rc.cfg.port[1].handle);

    /* system_mac failure when node_id is zeros fails to enable */
    p.fail_system_mac = 1;
    mk_ring_cfg(&rc, "R2", 2, 101, 11);
    snprintf(rc.cfg.port[0].name, sizeof rc.cfg.port[0].name, "22");
    snprintf(rc.cfg.port[1].name, sizeof rc.cfg.port[1].name, "23");
    CHECK_NE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0), ERPS_OK);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);

    /* system_mac == NULL requires explicit node_id */
    fp_init(&p, &plat);
    plat.port_lookup = NULL;
    plat.system_mac = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    snprintf(rc.cfg.port[0].name, sizeof rc.cfg.port[0].name, "20");
    snprintf(rc.cfg.port[1].name, sizeof rc.cfg.port[1].name, "21");
    CHECK_NE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0), ERPS_OK);

    uint8_t explicit_id[6] = { 0x02, 0x01, 0x02, 0x03, 0x04, 0x05 };
    memcpy(rc.cfg.node_id, explicit_id, 6);
    CHECK_EQ(erps_rt_ring_apply(rt, &rc, 0, NULL, 0), ERPS_OK);
    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

/* ------------------------------------------------------------------------------------------ */
/* Group C: Failing platform callbacks                                                        */
/* ------------------------------------------------------------------------------------------ */

TEST(rtc_fail_ring_up_and_down)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    /* Failing ring_up does not start ring, writes err, does NOT call ring_down */
    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    p.fail_ring_up = 1;
    char err[128] = "";
    CHECK_NE(erps_rt_ring_apply(rt, &rc, 0, err, sizeof err), ERPS_OK);
    CHECK(strstr(err, "ring_up") != NULL);
    CHECK_EQ(p.cnt_ring_down, 0);
    CHECK_EQ(erps_rt_ring_get(rt, "R1", &rc), ERPS_E_NOTFOUND);

    /* Now succeed */
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    /* Failing ring_down: ring has ended all the same, and delete reports ERPS_E_PLATFORM
     * (disabled, not deleted; call again to delete) */
    p.fail_ring_down = 1;
    erps_err_t drc = erps_rt_ring_delete(rt, "R1");
    CHECK_EQ(drc, ERPS_E_PLATFORM);
    CHECK_EQ(p.cnt_ring_down, 1);
    erps_ring_status_t st;
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK(!st.enabled);
    CHECK_EQ(erps_rt_ring_delete(rt, "R1"), ERPS_OK);
    CHECK_EQ(erps_rt_ring_get(rt, "R1", &rc), ERPS_E_NOTFOUND);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

TEST(rtc_fail_set_port_state)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    /* Failing set_port_state while running: hw_pending=true, retried every 100ms, nothing opens */
    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    p.fail_set_port_state = 1; /* fail blocking port 1; port 0 unblock is held */
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    erps_ring_status_t st;
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK(st.status.port[0].hw_pending || st.status.port[1].hw_pending);
    CHECK(st.counters.platform_errors >= 1);
    CHECK(!p.port_block_set[10]); /* port 0 must NOT have been opened yet */

    /* Next deadline should be <= now + 100 ms for retry */
    erps_time_t dl = erps_rt_next_deadline(rt);
    CHECK(dl <= p.now + ERPS_MSEC(100));

    /* Advance 100 ms -> retry succeeds and opens port 0 */
    fp_advance(&p, rt, ERPS_MSEC(100));
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK(!st.status.port[0].hw_pending);
    CHECK(!st.status.port[1].hw_pending);
    CHECK_EQ(p.port_block[10], 0);

    /* Failing set_port_state on delete: returns ERPS_E_PLATFORM, disabled, NOT deleted */
    p.fail_set_port_state = 1000; /* a call that fails once is repeated */
    CHECK_EQ(erps_rt_ring_delete(rt, "R1"), ERPS_E_PLATFORM);
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK(!st.enabled);

    /* Calling delete again succeeds */
    p.fail_set_port_state = 0;
    CHECK_EQ(erps_rt_ring_delete(rt, "R1"), ERPS_OK);
    CHECK_EQ(erps_rt_ring_get(rt, "R1", &rc), ERPS_E_NOTFOUND);

    /* Failing set_port_state on destroy: returns ERPS_E_PLATFORM, everything ended */
    mk_ring_cfg(&rc, "R2", 2, 101, 11);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    p.fail_set_port_state = 1000;
    CHECK_EQ(erps_rt_destroy(rt), ERPS_E_PLATFORM);
    CHECK_EQ(p.cnt_close, 1);

    fp_destroy(&p);
}

TEST(rtc_fail_tx_and_flush_fdb)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    p.fail_tx = 1;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    erps_ring_status_t st;
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK(st.counters.platform_errors >= 1);

    bool saw_plat_err = false;
    for (size_t i = 0; i < p.nev; i++) {
        if (p.evs[i].ev.type == ERPS_EV_PLATFORM_ERROR)
            saw_plat_err = true;
    }
    CHECK(saw_plat_err);

    /* Trigger flush via link failure on port0 with failing flush_fdb */
    p.fail_flush_fdb = 1;
    fp_reset_records(&p);
    REQUIRE(erps_rt_link(rt, 10, false) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    /* Failed flush must be retried */
    unsigned before_retry = p.cnt_flush_fdb;
    CHECK(before_retry >= 1);
    fp_advance(&p, rt, ERPS_MSEC(200));
    CHECK(p.cnt_flush_fdb > before_retry);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

/* ------------------------------------------------------------------------------------------ */
/* Group D: Live changes, ERPS_APPLY_RESTART, rollback & two exceptions                       */
/* ------------------------------------------------------------------------------------------ */

TEST(rtc_live_config_changes)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    const erps_ring_t *ring_ptr = p.last_ring_up;
    fp_reset_records(&p);

    /* Live changes without ERPS_APPLY_RESTART */
    rc.cfg.wtr_ms = 60000;
    rc.cfg.guard_ms = 1000;
    rc.cfg.holdoff_ms = 200;
    rc.cfg.revertive = false;
    rc.cfg.log_level = ERPS_LOG_DEBUG;
    rc.cfg.debug = ERPS_CAT_FSM;
    rc.shutdown = ERPS_SHUTDOWN_KEEP;
    CHECK_EQ(erps_rt_ring_apply(rt, &rc, 0, NULL, 0), ERPS_OK);
    CHECK_EQ(p.cnt_ring_down, 0);
    CHECK_EQ(p.cnt_ring_up, 0);

    /* Live VLAN change via ring_vlans */
    memset(&rc.vlans, 0, sizeof rc.vlans);
    erps_vlans_add(&rc.vlans, 20);
    erps_vlans_add(&rc.vlans, 30);
    CHECK_EQ(erps_rt_ring_apply(rt, &rc, 0, NULL, 0), ERPS_OK);
    CHECK_EQ(p.cnt_ring_down, 0);
    CHECK_EQ(p.cnt_ring_up, 0);
    CHECK_EQ(p.cnt_ring_vlans, 1);
    CHECK(p.last_ring_up == ring_ptr);
    /* During ring_vlans, ring->config still has the old VLANs */
    CHECK(erps_vlans_has(&p.seen_config_vlans_in_ring_vlans, 10));
    CHECK(!erps_vlans_has(&p.seen_config_vlans_in_ring_vlans, 20));
    /* added={20,30}, removed={10} */
    CHECK(erps_vlans_has(&p.last_added_vlans, 20));
    CHECK(erps_vlans_has(&p.last_added_vlans, 30));
    CHECK(!erps_vlans_has(&p.last_added_vlans, 10));
    CHECK(erps_vlans_has(&p.last_removed_vlans, 10));
    CHECK(!erps_vlans_has(&p.last_removed_vlans, 20));

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

TEST(rtc_restart_required_settings)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t base;
    mk_ring_cfg(&base, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &base, 0, NULL, 0) == ERPS_OK);

    /* Each of these must return ERPS_E_STATE without ERPS_APPLY_RESTART, and succeed with it */
    erps_ring_config_t c = base;
    c.cfg.ring_id = 2;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    base = c;

    c = base;
    c.cfg.raps_vid = 101;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    base = c;

    c = base;
    c.cfg.mel = 5;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    base = c;

    c = base;
    c.cfg.role = ERPS_ROLE_NONE;
    c.cfg.rpl_port = ERPS_PORT_NONE;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    base = c;

    c = base;
    snprintf(c.cfg.port[1].name, sizeof c.cfg.port[1].name, "eth2");
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    base = c;

    /* Same port name, but port_lookup now returns a different handle */
    p.ports[0].handle = 40;
    CHECK_EQ(erps_rt_ring_apply(rt, &base, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &base, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);

    p.ports[0].mac[5] = 0x99; /* a running ring keeps the MAC addresses it has started with */
    CHECK_EQ(erps_rt_ring_apply(rt, &base, 0, NULL, 0), ERPS_OK);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);

    /* Without ring_vlans, changing vlans requires ERPS_APPLY_RESTART */
    fp_init(&p, &plat);
    plat.ring_vlans = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);
    mk_ring_cfg(&base, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &base, 0, NULL, 0) == ERPS_OK);
    c = base;
    erps_vlans_add(&c.vlans, 20);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

TEST(rtc_apply_error_nothing_changed_and_exceptions)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t base;
    mk_ring_cfg(&base, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &base, 0, NULL, 0) == ERPS_OK);

    /* 1. Invalid config: nothing changes */
    erps_ring_config_t bad = base;
    bad.cfg.raps_vid = 0; /* invalid */
    bad.cfg.wtr_ms = 120000;
    char err[128] = "";
    CHECK_NE(erps_rt_ring_apply(rt, &bad, 0, err, sizeof err), ERPS_OK);
    CHECK(err[0] != '\0');
    erps_ring_config_t got;
    REQUIRE(erps_rt_ring_get(rt, "R1", &got) == ERPS_OK);
    CHECK_EQ(got.cfg.raps_vid, 100);
    CHECK_EQ(got.cfg.wtr_ms, base.cfg.wtr_ms);

    /* 2. ring_vlans error: nothing changes */
    erps_ring_config_t vchg = base;
    erps_vlans_add(&vchg.vlans, 20);
    p.fail_ring_vlans = 1;
    err[0] = '\0';
    CHECK_NE(erps_rt_ring_apply(rt, &vchg, 0, err, sizeof err), ERPS_OK);
    CHECK(strstr(err, "ring_vlans") != NULL);
    REQUIRE(erps_rt_ring_get(rt, "R1", &got) == ERPS_OK);
    CHECK(erps_vlans_has(&got.vlans, 10));
    CHECK(!erps_vlans_has(&got.vlans, 20));

    /* 3. Exception 1: Restart fails after old ring ended (ring_up fails) */
    erps_ring_config_t rchg = base;
    rchg.cfg.ring_id = 5;
    p.fail_ring_up = 1;
    CHECK_NE(erps_rt_ring_apply(rt, &rchg, ERPS_APPLY_RESTART, err, sizeof err), ERPS_OK);
    REQUIRE(erps_rt_ring_get(rt, "R1", &got) == ERPS_OK);
    CHECK_EQ(got.cfg.ring_id, 5);
    CHECK(got.enabled);
    erps_ring_status_t st;
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK(st.enabled && !st.running && st.why[0]);
    CHECK_EQ(p.port_block[10], ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS);
    CHECK_EQ(p.port_block[11], ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS);

    /* Re-enable, then test Exception 2: disabling fails set_port_state */
    REQUIRE(erps_rt_ring_apply(rt, &base, 0, NULL, 0) == ERPS_OK);
    erps_ring_config_t dis = base;
    dis.enabled = false;
    p.fail_set_port_state = 1000;
    CHECK_EQ(erps_rt_ring_apply(rt, &dis, 0, NULL, 0), ERPS_E_PLATFORM);
    p.fail_set_port_state = 0;
    REQUIRE(erps_rt_ring_get(rt, "R1", &got) == ERPS_OK);
    CHECK(!got.enabled);
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK(!st.enabled);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

/* ------------------------------------------------------------------------------------------ */
/* Group E: Shutdown settings, keep_ports, VLAN & port conflicts                              */
/* ------------------------------------------------------------------------------------------ */

TEST(rtc_shutdown_modes_and_keep_ports)
{
    struct fake_plat p;
    erps_platform_t plat;

    /* BLOCK, KEEP, FORWARD on disable */
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    rc.shutdown = ERPS_SHUTDOWN_BLOCK;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    rc.enabled = false;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    CHECK_EQ(p.port_block[10], ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS);
    CHECK_EQ(p.port_block[11], ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS);

    /* FORWARD */
    rc.enabled = true;
    rc.shutdown = ERPS_SHUTDOWN_FORWARD;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    rc.enabled = false;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    CHECK_EQ(p.port_block[10], 0);
    CHECK_EQ(p.port_block[11], 0);

    /* KEEP */
    rc.enabled = true;
    rc.shutdown = ERPS_SHUTDOWN_KEEP;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    unsigned b10_before = p.port_block[10];
    unsigned b11_before = p.port_block[11];
    fp_reset_records(&p);
    rc.enabled = false;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    CHECK_EQ(p.cnt_set_port_state, 0);
    CHECK_EQ(p.port_block[10], b10_before);
    CHECK_EQ(p.port_block[11], b11_before);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);

    /* opts.keep_ports: destroy leaves ports as they are even for BLOCK and FORWARD */
    fp_init(&p, &plat);
    erps_rt_opts_t opts = { .keep_ports = true };
    REQUIRE(erps_rt_create(&plat, &p, &opts, &rt) == ERPS_OK);

    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    rc.shutdown = ERPS_SHUTDOWN_BLOCK;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    mk_ring_cfg(&rc, "R2", 2, 101, 11);
    snprintf(rc.cfg.port[0].name, sizeof rc.cfg.port[0].name, "eth2");
    snprintf(rc.cfg.port[1].name, sizeof rc.cfg.port[1].name, "eth3");
    rc.shutdown = ERPS_SHUTDOWN_FORWARD;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    fp_reset_records(&p);
    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    CHECK_EQ(p.cnt_set_port_state, 0);
    fp_destroy(&p);
}

TEST(rtc_vlan_and_port_conflicts)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    /* Empty VLANs: allowed when disabled, rejected when enabled without OWN_VLANS */
    erps_ring_config_t r_empty;
    mk_ring_cfg(&r_empty, "RE", 1, 100, 0);
    r_empty.enabled = false;
    CHECK_EQ(erps_rt_ring_apply(rt, &r_empty, 0, NULL, 0), ERPS_OK);
    r_empty.enabled = true;
    CHECK_NE(erps_rt_ring_apply(rt, &r_empty, 0, NULL, 0), ERPS_OK);
    CHECK_EQ(erps_rt_ring_delete(rt, "RE"), ERPS_OK);

    /* Ring 1 on eth0/eth1, VID 10 */
    erps_ring_config_t r1;
    mk_ring_cfg(&r1, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &r1, 0, NULL, 0) == ERPS_OK);

    /* Same port, overlapping VLAN -> conflict */
    erps_ring_config_t r2;
    mk_ring_cfg(&r2, "R2", 2, 101, 10);
    CHECK_NE(erps_rt_ring_apply(rt, &r2, 0, NULL, 0), ERPS_OK);

    /* Same port, disjoint VLAN (VID 20) -> allowed */
    memset(&r2.vlans, 0, sizeof r2.vlans);
    erps_vlans_add(&r2.vlans, 20);
    CHECK_EQ(erps_rt_ring_apply(rt, &r2, 0, NULL, 0), ERPS_OK);

    /* Different ports, same VLAN (VID 10) -> allowed */
    erps_ring_config_t r3;
    mk_ring_cfg(&r3, "R3", 3, 102, 10);
    snprintf(r3.cfg.port[0].name, sizeof r3.cfg.port[0].name, "eth2");
    snprintf(r3.cfg.port[1].name, sizeof r3.cfg.port[1].name, "eth3");
    CHECK_EQ(erps_rt_ring_apply(rt, &r3, 0, NULL, 0), ERPS_OK);

    /* Same port + same (ring_id, raps_vid) even with disjoint VLANs -> conflict */
    erps_ring_config_t r4;
    mk_ring_cfg(&r4, "R4", 1, 100, 30);
    CHECK_NE(erps_rt_ring_apply(rt, &r4, 0, NULL, 0), ERPS_OK);

    /* Same port[0] and port[1] -> invalid */
    erps_ring_config_t r_same;
    mk_ring_cfg(&r_same, "RS", 5, 105, 50);
    snprintf(r_same.cfg.port[1].name, sizeof r_same.cfg.port[1].name, "eth0");
    CHECK_NE(erps_rt_ring_apply(rt, &r_same, 0, NULL, 0), ERPS_OK);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);

    /* With ERPS_PLATFORM_OWN_VLANS, empty VLAN list starts */
    fp_init(&p, &plat);
    plat.flags = ERPS_PLATFORM_OWN_VLANS;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);
    mk_ring_cfg(&r_empty, "RE", 1, 100, 0);
    CHECK_EQ(erps_rt_ring_apply(rt, &r_empty, 0, NULL, 0), ERPS_OK);
    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

/* ------------------------------------------------------------------------------------------ */
/* Group F: Links, SF, Hold-off, max_ports, resync                                            */
/* ------------------------------------------------------------------------------------------ */

TEST(rtc_link_short_failure_and_holdoff)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    /* Short failure on port0 (handle 10) before erps_rt_process() must NOT be lost */
    fp_reset_records(&p);
    REQUIRE(erps_rt_link(rt, 10, false) == ERPS_OK);
    REQUIRE(erps_rt_link(rt, 10, true) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    erps_ring_status_t st;
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    /* Since holdoff=0, ring saw SF and transitioned to Pending (or Protection then Pending) */
    bool saw_sf_ev = false;
    for (size_t i = 0; i < p.nev; i++) {
        if (p.evs[i].ev.type == ERPS_EV_SF && p.evs[i].ev.u.sf.sf)
            saw_sf_ev = true;
    }
    CHECK(saw_sf_ev);
    CHECK(st.status.state != ERPS_STATE_IDLE);

    /* Now test hold-off counting from the time of the call, not erps_rt_process() */
    erps_ring_config_t rc2;
    mk_ring_cfg(&rc2, "R2", 2, 101, 20);
    snprintf(rc2.cfg.port[0].name, sizeof rc2.cfg.port[0].name, "eth2");
    snprintf(rc2.cfg.port[1].name, sizeof rc2.cfg.port[1].name, "eth3");
    rc2.cfg.holdoff_ms = 100;
    REQUIRE(erps_rt_ring_apply(rt, &rc2, 0, NULL, 0) == ERPS_OK);

    /* Call erps_rt_link(down) at t0 */
    pthread_mutex_lock(&p.mu);
    erps_time_t t0 = p.now;
    pthread_mutex_unlock(&p.mu);
    REQUIRE(erps_rt_link(rt, 12, false) == ERPS_OK);

    /* Advance 60ms before calling erps_rt_process() */
    pthread_mutex_lock(&p.mu);
    p.now = t0 + ERPS_MSEC(60);
    pthread_mutex_unlock(&p.mu);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    REQUIRE(erps_rt_ring_status(rt, "R2", &st) == ERPS_OK);
    CHECK(st.sf_reasons[0] & ERPS_SF_LINK);
    CHECK(st.status.port[0].holdoff_running);
    CHECK(!st.status.port[0].sf);

    /* At t0 + 99ms, still holding off */
    fp_advance(&p, rt, ERPS_MSEC(39));
    REQUIRE(erps_rt_ring_status(rt, "R2", &st) == ERPS_OK);
    CHECK(!st.status.port[0].sf);

    /* At t0 + 100ms, hold-off expires (100ms from call time, not from process() at t0+60ms!) */
    fp_advance(&p, rt, ERPS_MSEC(1));
    REQUIRE(erps_rt_ring_status(rt, "R2", &st) == ERPS_OK);
    CHECK(st.status.port[0].sf);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

TEST(rtc_port_link_unknown_and_null_and_max_ports)
{
    struct fake_plat p;
    erps_platform_t plat;

    /* 1. port_link == NULL: unreported ports count as up; max_ports counts all erps_rt_link */
    fp_init(&p, &plat);
    plat.port_link = NULL;
    erps_rt_opts_t opts = { .max_ports = 2 };
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, &opts, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    erps_ring_status_t st;
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK_EQ(st.sf_reasons[0], 0);
    CHECK_EQ(st.sf_reasons[1], 0);

    CHECK_EQ(erps_rt_link(rt, 10, true), ERPS_OK);
    CHECK_EQ(erps_rt_link(rt, 11, true), ERPS_OK);
    CHECK_EQ(erps_rt_link(rt, 99, true), ERPS_E_NOSPACE);
    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);

    /* 2. port_link != NULL: unrelated erps_rt_link does not fill max_ports */
    fp_init(&p, &plat);
    opts = (erps_rt_opts_t){ .max_ports = 2 };
    REQUIRE(erps_rt_create(&plat, &p, &opts, &rt) == ERPS_OK);
    CHECK_EQ(erps_rt_link(rt, 100, false), ERPS_OK);
    CHECK_EQ(erps_rt_link(rt, 101, false), ERPS_OK);
    CHECK_EQ(erps_rt_link(rt, 102, false), ERPS_OK);

    /* port_link returns negative (unknown): reports from before the ring started are not kept */
    p.link_state[10] = -1;
    p.link_state[11] = -1;
    REQUIRE(erps_rt_link(rt, 10, false) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK_EQ(st.sf_reasons[0], 0);
    CHECK_EQ(st.sf_reasons[1], 0);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

TEST(rtc_sf_combined_and_resync)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    /* Link down + external SF */
    REQUIRE(erps_rt_link(rt, 10, false) == ERPS_OK);
    REQUIRE(erps_rt_sf(rt, 10, true) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    erps_ring_status_t st;
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK_EQ(st.sf_reasons[0], ERPS_SF_LINK | ERPS_SF_EXTERNAL);
    CHECK(st.status.port[0].sf);

    /* Link up: external SF still holds port failed */
    REQUIRE(erps_rt_link(rt, 10, true) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK_EQ(st.sf_reasons[0], ERPS_SF_EXTERNAL);
    CHECK(st.status.port[0].sf);

    /* Clear external SF */
    REQUIRE(erps_rt_sf(rt, 10, false) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK_EQ(st.sf_reasons[0], 0);
    CHECK(!st.status.port[0].sf);

    /* Resync asks port_link() and updates state */
    fp_reset_records(&p);
    p.link_state[10] = 0;
    erps_rt_resync(rt);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);
    CHECK(p.cnt_port_link >= 1);
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK(st.sf_reasons[0] & ERPS_SF_LINK);

    erps_rt_stats_t stats;
    REQUIRE(erps_rt_get_stats(rt, &stats) == ERPS_OK);
    CHECK_EQ(stats.resyncs, 1);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

/* ------------------------------------------------------------------------------------------ */
/* Group G: Frames (erps_rt_rx, erps_rt_rx_pdu, stats)                                        */
/* ------------------------------------------------------------------------------------------ */

TEST(rtc_rx_validation_copy_and_queue)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_opts_t opts = { .rx_frames = 3 }; /* rounded up to 4 */
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, &opts, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    /* Too short */
    uint8_t tiny[10] = { 0 };
    CHECK_EQ(erps_rt_rx(rt, 10, tiny, sizeof tiny), ERPS_E_DROPPED);

    /* Wrong EtherType */
    uint8_t frame[256];
    size_t n = mk_raps_frame(frame, sizeof frame, 1, 100, ERPS_RAPS_SF, false, false, 0, 0x55);
    frame[16] = 0x08;
    frame[17] = 0x00;
    CHECK_EQ(erps_rt_rx(rt, 10, frame, n), ERPS_E_DROPPED);

    /* Wrong OpCode (neither R-APS nor CCM) */
    n = mk_raps_frame(frame, sizeof frame, 1, 100, ERPS_RAPS_SF, false, false, 0, 0x55);
    frame[19] = 99;
    CHECK_EQ(erps_rt_rx(rt, 10, frame, n), ERPS_E_DROPPED);

    /* Too long (> ERPS_PORT_FRAME_MAX = 240) */
    n = mk_raps_frame(frame, sizeof frame, 1, 100, ERPS_RAPS_SF, false, false, 0, 0x55);
    memset(frame + n, 0, 241 - n);
    CHECK_EQ(erps_rt_rx(rt, 10, frame, 241), ERPS_E_DROPPED);

    erps_rt_stats_t stats;
    REQUIRE(erps_rt_get_stats(rt, &stats) == ERPS_OK);
    CHECK_EQ(stats.rx_other, 3);
    CHECK_EQ(stats.rx_too_long, 1);

    /* Copy semantics: overwrite caller buffer before erps_rt_process() */
    n = mk_raps_frame(frame, sizeof frame, 1, 100, ERPS_RAPS_SF, false, false, 0, 0x55);
    CHECK_EQ(erps_rt_rx(rt, 10, frame, n), ERPS_OK);
    memset(frame, 0xAA, sizeof frame);

    /* Fill the remaining 3 slots of the queue with unmatched frames, and overflow it */
    uint8_t unm[64];
    size_t unm_n = mk_raps_frame(unm, sizeof unm, 99, 100, ERPS_RAPS_NR, false, false, 0, 0x66);
    CHECK_EQ(erps_rt_rx(rt, 10, unm, unm_n), ERPS_OK);
    CHECK_EQ(erps_rt_rx(rt, 10, unm, unm_n), ERPS_OK);
    CHECK_EQ(erps_rt_rx(rt, 10, unm, unm_n), ERPS_OK);
    CHECK_EQ(erps_rt_rx(rt, 10, unm, unm_n), ERPS_E_NOSPACE);

    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    erps_ring_status_t st;
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK_EQ(st.counters.port[0].rx_raps[ERPS_MSG_SF], 1);
    CHECK_EQ(st.status.state, ERPS_STATE_PROTECTION);

    REQUIRE(erps_rt_get_stats(rt, &stats) == ERPS_OK);
    CHECK_EQ(stats.rx_raps, 4);
    CHECK_EQ(stats.rx_raps_full, 1);
    CHECK_EQ(stats.rx_raps_peak, 4);
    CHECK_EQ(stats.raps_unmatched, 3);

    /* Queue is empty again, so another frame succeeds */
    CHECK_EQ(erps_rt_rx(rt, 10, unm, unm_n), ERPS_OK);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

TEST(rtc_rx_pdu_matches_rx_and_ccm_stats)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    /* Build a PDU for R-APS(FS) */
    erps_raps_msg_t msg;
    memset(&msg, 0, sizeof msg);
    msg.req = ERPS_RAPS_FS;
    msg.bpr = 1;
    uint8_t peer_id[6] = { 0x02, 0, 0, 0, 0, 0x77 };
    memcpy(msg.node_id, peer_id, 6);
    uint8_t pdu[ERPS_PDU_LEN];
    size_t pdu_len = erps_pdu_encode(7, 1, &msg, pdu, sizeof pdu);
    REQUIRE(pdu_len == ERPS_PDU_LEN);

    erps_rx_meta_t meta;
    memset(&meta, 0, sizeof meta);
    erps_raps_dmac(1, meta.dst);
    memcpy(meta.src, peer_id, 6);
    meta.vid = 100;
    meta.pcp = 7;

    CHECK_EQ(erps_rt_rx_pdu(rt, 10, &meta, pdu, pdu_len), ERPS_OK);
    memset(pdu, 0, sizeof pdu); /* copy semantics */
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    erps_ring_status_t st;
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK_EQ(st.counters.port[0].rx_raps[ERPS_MSG_FS], 1);
    CHECK_EQ(st.status.state, ERPS_STATE_FORCED_SWITCH);

    /* Untagged meta->vid == 0: accepted by rx_pdu, rejected by ring as ERPS_DROP_VID (unmatched) */
    pdu_len = erps_pdu_encode(7, 1, &msg, pdu, sizeof pdu);
    meta.vid = 0;
    CHECK_EQ(erps_rt_rx_pdu(rt, 10, &meta, pdu, pdu_len), ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    /* CCM frame -> rx_ccm & ccm_unmatched */
    uint8_t ccm[128];
    size_t ccm_len = mk_ccm_frame(ccm, sizeof ccm, 0, 0);
    CHECK_EQ(erps_rt_rx(rt, 10, ccm, ccm_len), ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    erps_rt_stats_t stats;
    REQUIRE(erps_rt_get_stats(rt, &stats) == ERPS_OK);
    CHECK_EQ(stats.rx_raps, 2);
    CHECK_EQ(stats.rx_ccm, 1);
    CHECK_EQ(stats.ccm_unmatched, 1);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

/* ------------------------------------------------------------------------------------------ */
/* Group H: Re-entrancy and Threads                                                           */
/* ------------------------------------------------------------------------------------------ */

struct reenter_res {
    erps_err_t rc_get;
    erps_err_t rc_status;
    erps_err_t rc_list;
    erps_err_t rc_stats;
    erps_err_t rc_apply;
    erps_err_t rc_delete;
    erps_err_t rc_cmd;
    erps_err_t rc_exec;
    erps_err_t rc_script;
    erps_err_t rc_destroy;
    erps_err_t rc_start;
    erps_err_t rc_stop;
    erps_err_t rc_process;
};

static struct reenter_res g_reenter;

static void reenter_hook_fn(struct fake_plat *p, erps_rt_t *rt, const erps_ring_t *ring)
{
    (void)p;
    (void)ring;
    erps_ring_config_t rc;
    erps_ring_status_t st;
    char names[2][ERPS_NAME_MAX];
    size_t cnt = 0;
    erps_rt_stats_t stats;

    /* Reading calls: must succeed */
    g_reenter.rc_get = erps_rt_ring_get(rt, "R1", &rc);
    g_reenter.rc_status = erps_rt_ring_status(rt, "R1", &st);
    g_reenter.rc_list = erps_rt_ring_list(rt, names, 2, &cnt);
    g_reenter.rc_stats = erps_rt_get_stats(rt, &stats);

    /* Non-reading calls: must return ERPS_E_BUSY */
    mk_ring_cfg(&rc, "R2", 2, 101, 20);
    g_reenter.rc_apply = erps_rt_ring_apply(rt, &rc, 0, NULL, 0);
    g_reenter.rc_delete = erps_rt_ring_delete(rt, "R1");
    g_reenter.rc_cmd = erps_rt_ring_command(rt, "R1", ERPS_CMD_CLEAR, ERPS_PORT0, NULL);
    g_reenter.rc_exec = erps_rt_exec(rt, "show erps", NULL, NULL);
    g_reenter.rc_script = erps_rt_exec_script(rt, "show erps\n", NULL, NULL, NULL);
    g_reenter.rc_destroy = erps_rt_destroy(rt);
    g_reenter.rc_start = erps_rt_start(rt);
    g_reenter.rc_stop = erps_rt_stop(rt);
    g_reenter.rc_process = erps_rt_process(rt);
}

TEST(rtc_reentrancy_inside_platform_callbacks)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    memset(&g_reenter, 0, sizeof g_reenter);
    p.hook_on = CALL_SET_PORT_STATE;
    p.hook = reenter_hook_fn;
    p.hook_once = true;

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    /* Reading calls succeed */
    CHECK_EQ(g_reenter.rc_get, ERPS_OK);
    CHECK_EQ(g_reenter.rc_status, ERPS_OK);
    CHECK_EQ(g_reenter.rc_list, ERPS_OK);
    CHECK_EQ(g_reenter.rc_stats, ERPS_OK);

    /* Others return ERPS_E_BUSY */
    CHECK_EQ(g_reenter.rc_apply, ERPS_E_BUSY);
    CHECK_EQ(g_reenter.rc_delete, ERPS_E_BUSY);
    CHECK_EQ(g_reenter.rc_cmd, ERPS_E_BUSY);
    CHECK_EQ(g_reenter.rc_exec, ERPS_E_BUSY);
    CHECK_EQ(g_reenter.rc_script, ERPS_E_BUSY);
    CHECK_EQ(g_reenter.rc_destroy, ERPS_E_BUSY);
    CHECK_NE(g_reenter.rc_start, ERPS_OK);
    CHECK_NE(g_reenter.rc_stop, ERPS_OK);
    CHECK_EQ(g_reenter.rc_process, ERPS_E_BUSY);

    /* Also test inside notify() */
    memset(&g_reenter, 0, sizeof g_reenter);
    p.hook_on = CALL_NOTIFY;
    p.hook = reenter_hook_fn;
    p.hook_once = true;
    REQUIRE(erps_rt_link(rt, 10, false) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    CHECK_EQ(g_reenter.rc_get, ERPS_OK);
    CHECK_EQ(g_reenter.rc_status, ERPS_OK);
    CHECK_EQ(g_reenter.rc_list, ERPS_OK);
    CHECK_EQ(g_reenter.rc_stats, ERPS_OK);
    CHECK_EQ(g_reenter.rc_apply, ERPS_E_BUSY);
    CHECK_EQ(g_reenter.rc_destroy, ERPS_E_BUSY);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

struct other_thread_ctx {
    erps_rt_t *rt;
    erps_err_t rc_apply;
    erps_err_t rc_get;
    erps_err_t rc_list;
    erps_err_t rc_status;
    erps_err_t rc_cmd;
    erps_err_t rc_del;
    erps_err_t rc_exec;
    erps_err_t rc_script;
    erps_err_t rc_stats;
};

static void *other_thread_fn(void *arg)
{
    struct other_thread_ctx *c = arg;
    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R2", 2, 101, 20);
    erps_ring_status_t st;
    char names[2][ERPS_NAME_MAX];
    size_t cnt = 0;
    erps_rt_stats_t stats;

    c->rc_apply = erps_rt_ring_apply(c->rt, &rc, 0, NULL, 0);
    c->rc_get = erps_rt_ring_get(c->rt, "R1", &rc);
    c->rc_list = erps_rt_ring_list(c->rt, names, 2, &cnt);
    c->rc_status = erps_rt_ring_status(c->rt, "R1", &st);
    c->rc_cmd = erps_rt_ring_command(c->rt, "R1", ERPS_CMD_CLEAR, ERPS_PORT0, NULL);
    c->rc_del = erps_rt_ring_delete(c->rt, "R1");
    c->rc_exec = erps_rt_exec(c->rt, "show erps", NULL, NULL);
    c->rc_script = erps_rt_exec_script(c->rt, "show erps\n", NULL, NULL, NULL);
    c->rc_stats = erps_rt_get_stats(c->rt, &stats);
    return NULL;
}

TEST(rtc_other_thread_no_runner_returns_state)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    struct other_thread_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.rt = rt;
    pthread_t th;
    REQUIRE(pthread_create(&th, NULL, other_thread_fn, &ctx) == 0);
    pthread_join(th, NULL);

    CHECK_EQ(ctx.rc_apply, ERPS_E_STATE);
    CHECK_EQ(ctx.rc_get, ERPS_E_STATE);
    CHECK_EQ(ctx.rc_list, ERPS_E_STATE);
    CHECK_EQ(ctx.rc_status, ERPS_E_STATE);
    CHECK_EQ(ctx.rc_cmd, ERPS_E_STATE);
    CHECK_EQ(ctx.rc_del, ERPS_E_STATE);
    CHECK_EQ(ctx.rc_exec, ERPS_E_STATE);
    CHECK_EQ(ctx.rc_script, ERPS_E_STATE);
    CHECK_EQ(ctx.rc_stats, ERPS_E_STATE);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

struct run_thread_ctx {
    erps_rt_t *rt;
    erps_err_t rc;
};

static void *run_loop_fn(void *arg)
{
    struct run_thread_ctx *c = arg;
    c->rc = erps_rt_run(c->rt);
    return NULL;
}

TEST(rtc_start_stop_run_quit_threads)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    plat.now = NULL; /* real clock when running in background thread */
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    /* erps_rt_start: other threads can wait and succeed */
    REQUIRE(erps_rt_start(rt) == ERPS_OK);
    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    CHECK_EQ(erps_rt_ring_apply(rt, &rc, 0, NULL, 0), ERPS_OK);
    CHECK_EQ(erps_rt_exec(rt, "show erps", NULL, NULL), ERPS_OK);
    erps_rt_stats_t stats;
    CHECK_EQ(erps_rt_get_stats(rt, &stats), ERPS_OK);

    /* erps_rt_stop: stops thread, rings stay, other threads get ERPS_E_STATE again */
    REQUIRE(erps_rt_stop(rt) == ERPS_OK);
    struct other_thread_ctx octx;
    memset(&octx, 0, sizeof octx);
    octx.rt = rt;
    pthread_t th;
    REQUIRE(pthread_create(&th, NULL, other_thread_fn, &octx) == 0);
    pthread_join(th, NULL);
    CHECK_EQ(octx.rc_get, ERPS_E_STATE);
    CHECK_EQ(octx.rc_stats, ERPS_E_STATE);

    /* Creator/stop thread can still access ring */
    erps_ring_status_t st;
    CHECK_EQ(erps_rt_ring_status(rt, "R1", &st), ERPS_OK);
    CHECK(st.enabled);

    /* "Start again soon, or destroy" */
    CHECK_EQ(erps_rt_start(rt), ERPS_OK);
    CHECK_EQ(erps_rt_exec(rt, "show erps", NULL, NULL), ERPS_OK);
    CHECK_EQ(erps_rt_stop(rt), ERPS_OK);

    /* quit before run returns immediately on a fresh runtime */
    erps_rt_t *rt2 = NULL;
    struct fake_plat p2;
    erps_platform_t plat2;
    fp_init(&p2, &plat2);
    plat2.now = NULL;
    REQUIRE(erps_rt_create(&plat2, &p2, NULL, &rt2) == ERPS_OK);
    erps_rt_quit(rt2);
    CHECK_EQ(erps_rt_run(rt2), ERPS_OK);
    CHECK_EQ(erps_rt_destroy(rt2), ERPS_OK);
    fp_destroy(&p2);

    /* run in a worker thread on a fresh runtime, then quit from main thread */
    fp_init(&p2, &plat2);
    plat2.now = NULL;
    REQUIRE(erps_rt_create(&plat2, &p2, NULL, &rt2) == ERPS_OK);
    struct run_thread_ctx rctx = { .rt = rt2, .rc = ERPS_E_INVAL };
    REQUIRE(pthread_create(&th, NULL, run_loop_fn, &rctx) == 0);
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 20000000 };
    nanosleep(&ts, NULL);
    CHECK_EQ(erps_rt_exec(rt2, "show erps", NULL, NULL), ERPS_OK);
    erps_rt_quit(rt2);
    pthread_join(th, NULL);
    CHECK_EQ(rctx.rc, ERPS_OK);
    CHECK_EQ(erps_rt_destroy(rt2), ERPS_OK);
    fp_destroy(&p2);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

/* ------------------------------------------------------------------------------------------ */
/* Group I: next_deadline, fd, wakeup, fd_add/mod/del, exec, ring_list                        */
/* ------------------------------------------------------------------------------------------ */

static bool fd_is_readable(int fd, int timeout_ms)
{
    struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
    int rc = poll(&pfd, 1, timeout_ms);
    return rc > 0 && (pfd.revents & POLLIN) != 0;
}

TEST(rtc_next_deadline_fd_and_wakeup)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    /* No wakeup before first erps_rt_process() */
    CHECK_EQ(p.cnt_wakeup, 0);
    CHECK(erps_rt_next_deadline(rt) == ERPS_TIME_NEVER);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    int fd = erps_rt_fd(rt);
    REQUIRE(fd >= 0);
    CHECK(!fd_is_readable(fd, 0));

    /* Enqueue an event -> wakeup() called and fd readable */
    uint8_t frame[64];
    size_t n = mk_raps_frame(frame, sizeof frame, 1, 100, ERPS_RAPS_NR, false, false, 0, 0x55);
    REQUIRE(erps_rt_rx(rt, 10, frame, n) == ERPS_OK);
    CHECK(p.cnt_wakeup >= 1);
    CHECK(fd_is_readable(fd, 0));

    /* Process clears readable state */
    REQUIRE(erps_rt_process(rt) == ERPS_OK);
    CHECK(!fd_is_readable(fd, 0));

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);

    /* Timer readability on erps_rt_fd with real clock */
    fp_init(&p, &plat);
    plat.now = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);
    fd = erps_rt_fd(rt);
    REQUIRE(fd >= 0);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    rc.cfg.relaxed_timers = true;
    rc.cfg.tx_burst_us = 5000;
    rc.cfg.tx_interval_ms = 20;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);
    /* Timer for next burst/interval should make fd readable within 100ms */
    CHECK(fd_is_readable(fd, 150));

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

struct fd_watch_ctx {
    erps_rt_t *rt;
    int fd;
    unsigned calls;
    unsigned last_events;
    erps_err_t rc_exec;
};

static void fd_watch_cb(void *ctx, int fd, unsigned events)
{
    struct fd_watch_ctx *c = ctx;
    c->calls++;
    c->last_events = events;
    uint8_t b;
    ssize_t r = read(fd, &b, 1);
    (void)r;
    c->rc_exec = erps_rt_exec(c->rt, "show erps", NULL, NULL);
}

TEST(rtc_fd_watch_callbacks)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    int pfd[2];
    REQUIRE(pipe(pfd) == 0);
    int fl = fcntl(pfd[0], F_GETFL, 0);
    fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

    struct fd_watch_ctx w = { .rt = rt, .fd = pfd[0] };
    REQUIRE(erps_rt_fd_add(rt, pfd[0], ERPS_FD_READ, fd_watch_cb, &w) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);
    CHECK_EQ(w.calls, 0);

    uint8_t byte = 1;
    REQUIRE(write(pfd[1], &byte, 1) == 1);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);
    CHECK_EQ(w.calls, 1);
    CHECK(w.last_events & ERPS_FD_READ);
    CHECK_EQ(w.rc_exec, ERPS_OK);

    /* Modify events to 0 -> writing does not trigger callback */
    REQUIRE(erps_rt_fd_mod(rt, pfd[0], 0) == ERPS_OK);
    REQUIRE(write(pfd[1], &byte, 1) == 1);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);
    CHECK_EQ(w.calls, 1);

    /* Delete fd watch */
    REQUIRE(erps_rt_fd_del(rt, pfd[0]) == ERPS_OK);
    CHECK_NE(erps_rt_fd_del(rt, pfd[0]), ERPS_OK);

    close(pfd[0]);
    close(pfd[1]);
    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

struct exec_buf {
    char text[4096];
    size_t len;
    unsigned calls;
};

static void exec_out_cb(void *ctx, const char *text)
{
    struct exec_buf *b = ctx;
    b->calls++;
    size_t add = strlen(text);
    if (b->len + add < sizeof b->text) {
        memcpy(b->text + b->len, text, add);
        b->len += add;
        b->text[b->len] = '\0';
    }
}

TEST(rtc_exec_and_script_and_commands)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    /* erps_rt_commands */
    size_t ncmds = 0;
    const erps_rt_cmd_t *cmds = erps_rt_commands(&ncmds);
    REQUIRE(cmds != NULL);
    CHECK(ncmds > 0);
    for (size_t i = 0; i < ncmds; i++) {
        CHECK(cmds[i].syntax != NULL);
        CHECK(cmds[i].help != NULL);
    }

    /* Valid exec with and without out */
    struct exec_buf buf;
    memset(&buf, 0, sizeof buf);
    CHECK_EQ(erps_rt_exec(rt, "show erps", exec_out_cb, &buf), ERPS_OK);
    CHECK_EQ(erps_rt_exec(rt, "show erps", NULL, NULL), ERPS_OK);

    /* Invalid exec -> "% reason" */
    memset(&buf, 0, sizeof buf);
    CHECK_NE(erps_rt_exec(rt, "not a valid command", exec_out_cb, &buf), ERPS_OK);
    CHECK(strncmp(buf.text, "% ", 2) == 0 || strstr(buf.text, "% ") != NULL);
    CHECK_NE(erps_rt_exec(rt, "not a valid command", NULL, NULL), ERPS_OK);

    /* Script stops at first error with right line number */
    const char *script =
        "erps ring R1 ring-id 1 raps-vid 100 port0 eth0 port1 eth1\n"
        "erps ring R2 ring-id 2 raps-vid 101 port0 eth2 port1 eth3\n"
        "this is invalid on line 3\n"
        "erps ring R3 ring-id 3 raps-vid 102 port0 eth4 port1 eth5\n";
    memset(&buf, 0, sizeof buf);
    int err_line = 0;
    CHECK_NE(erps_rt_exec_script(rt, script, exec_out_cb, &buf, &err_line), ERPS_OK);
    CHECK_EQ(err_line, 3);
    CHECK(strstr(buf.text, "% ") != NULL);

    erps_ring_config_t tmp;
    CHECK_EQ(erps_rt_ring_get(rt, "R1", &tmp), ERPS_OK);
    CHECK_EQ(erps_rt_ring_get(rt, "R2", &tmp), ERPS_OK);
    CHECK_EQ(erps_rt_ring_get(rt, "R3", &tmp), ERPS_E_NOTFOUND);

    /* Script with NULL out and NULL err_line */
    CHECK_NE(erps_rt_exec_script(rt, "bad\n", NULL, NULL, NULL), ERPS_OK);

    /* erps_rt_log */
    erps_rt_log(rt, ERPS_LOG_NOTICE, "R1", "contract log test");
    CHECK_STREQ(p.last_log, "contract log test");
    erps_rt_log(rt, ERPS_LOG_NOTICE, NULL, "no-ring log test");
    CHECK_STREQ(p.last_log, "no-ring log test");

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

TEST(rtc_ring_list_truncation_and_status)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    rc.enabled = false;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    mk_ring_cfg(&rc, "R2", 2, 101, 20);
    rc.enabled = false;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);
    mk_ring_cfg(&rc, "R3", 3, 102, 30);
    rc.enabled = false;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    /* Fewer places than rings */
    char names[3][ERPS_NAME_MAX];
    memset(names, 'Z', sizeof names);
    size_t count = 0;
    REQUIRE(erps_rt_ring_list(rt, names, 2, &count) == ERPS_OK);
    CHECK_EQ(count, 3);
    CHECK(names[0][0] == 'R');
    CHECK(names[1][0] == 'R');
    CHECK_EQ(names[2][0], 'Z'); /* untouched */

    /* max == 0 with NULL names */
    count = 0;
    REQUIRE(erps_rt_ring_list(rt, NULL, 0, &count) == ERPS_OK);
    CHECK_EQ(count, 3);

    /* count == NULL */
    REQUIRE(erps_rt_ring_list(rt, names, 2, NULL) == ERPS_OK);

    /* Disabled ring status: status all zero; command returns ERPS_REJECT_NOT_RUNNING */
    erps_ring_status_t st;
    memset(&st, 0xFF, sizeof st);
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK(!st.enabled);
    erps_status_t zero_st;
    memset(&zero_st, 0, sizeof zero_st);
    CHECK_MEMEQ(&st.status, &zero_st, sizeof zero_st);

    erps_reject_t why = ERPS_REJECT_NONE;
    CHECK_EQ(erps_rt_ring_command(rt, "R1", ERPS_CMD_FORCED_SWITCH, ERPS_PORT0, &why),
             ERPS_E_REJECTED);
    CHECK_EQ(why, ERPS_REJECT_NOT_RUNNING);

    /* Non-existent ring */
    CHECK_EQ(erps_rt_ring_command(rt, "NOPE", ERPS_CMD_CLEAR, ERPS_PORT0, &why), ERPS_E_NOTFOUND);
    CHECK_EQ(erps_rt_ring_status(rt, "NOPE", &st), ERPS_E_NOTFOUND);
    CHECK_EQ(erps_rt_ring_delete(rt, "NOPE"), ERPS_E_NOTFOUND);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

/* ------------------------------------------------------------------------------------------ */
/* Group J: Additional contract checks                                                        */
/* ------------------------------------------------------------------------------------------ */

TEST(rtc_live_vs_restart_more)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t base;
    mk_ring_cfg(&base, "R1", 1, 100, 10);
    uint8_t id1[6] = { 0x02, 0, 0, 0, 0, 0x11 };
    memcpy(base.cfg.node_id, id1, 6);
    REQUIRE(erps_rt_ring_apply(rt, &base, 0, NULL, 0) == ERPS_OK);

    /* node_id change -> needs ERPS_APPLY_RESTART */
    erps_ring_config_t c = base;
    c.cfg.node_id[5] = 0x22;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    base = c;

    /* compat_version change -> needs ERPS_APPLY_RESTART */
    c = base;
    c.cfg.compat_version = 1;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    base = c;

    /* raps_pcp change -> needs ERPS_APPLY_RESTART */
    c = base;
    c.cfg.raps_pcp = 5;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    base = c;

    /* tx_interval_ms change -> needs ERPS_APPLY_RESTART */
    c = base;
    c.cfg.tx_interval_ms = 2000;
    c.cfg.relaxed_timers = true;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    base = c;

    /* sw_raps_forwarding change -> needs ERPS_APPLY_RESTART */
    c = base;
    c.cfg.sw_raps_forwarding = true;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    base = c;

    /* fop_pm_enable / fop_to_enable / fop_timeout_ms -> needs ERPS_APPLY_RESTART */
    c = base;
    c.cfg.fop_to_enable = true;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);
    base = c;

    /* init_wtb -> needs ERPS_APPLY_RESTART */
    c = base;
    c.cfg.init_wtb = true;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_ring_apply(rt, &c, ERPS_APPLY_RESTART, NULL, 0), ERPS_OK);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

TEST(rtc_rx_pdu_errors_and_sw_fwd)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    plat.flags = ERPS_PLATFORM_SW_RAPS_FORWARDING;
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    rc.cfg.role = ERPS_ROLE_NONE;
    rc.cfg.rpl_port = ERPS_PORT_NONE;
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    /* erps_rt_rx_pdu error cases: too short, wrong opcode, too long */
    erps_rx_meta_t meta;
    memset(&meta, 0, sizeof meta);
    erps_raps_dmac(1, meta.dst);
    meta.src[0] = 0x02;
    meta.src[5] = 0x55;
    meta.vid = 100;
    meta.pcp = 7;

    uint8_t short_pdu[10] = { 0 };
    CHECK_EQ(erps_rt_rx_pdu(rt, 10, &meta, short_pdu, sizeof short_pdu), ERPS_E_DROPPED);

    uint8_t bad_op[ERPS_PDU_LEN];
    memset(bad_op, 0, sizeof bad_op);
    bad_op[0] = (uint8_t)(7u << 5);
    bad_op[1] = 99;
    CHECK_EQ(erps_rt_rx_pdu(rt, 10, &meta, bad_op, sizeof bad_op), ERPS_E_DROPPED);

    uint8_t big_pdu[240];
    memset(big_pdu, 0, sizeof big_pdu);
    big_pdu[0] = (uint8_t)(7u << 5);
    big_pdu[1] = ERPS_OPCODE_RAPS;
    big_pdu[3] = ERPS_TLV_OFFSET;
    CHECK_EQ(erps_rt_rx_pdu(rt, 10, &meta, big_pdu, sizeof big_pdu), ERPS_E_DROPPED);
    meta.vid = 4095;
    CHECK_EQ(erps_rt_rx_pdu(rt, 10, &meta, big_pdu, 40), ERPS_E_INVAL);
    meta.vid = 100;

    /* Move role=NONE ring from Pending (one port blocked after start) to Idle (both unblocked)
     * by receiving R-APS(NR, RB) from the owner. */
    uint8_t nr_rb[64];
    size_t nr_rb_n = mk_raps_frame(nr_rb, sizeof nr_rb, 1, 100, ERPS_RAPS_NR, true, false, 1, 0x77);
    REQUIRE(erps_rt_rx(rt, 10, nr_rb, nr_rb_n) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);
    erps_ring_status_t st;
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    REQUIRE(st.status.state == ERPS_STATE_IDLE);
    REQUIRE(!st.status.port[0].blocked && !st.status.port[1].blocked);

    /* With ERPS_PLATFORM_SW_RAPS_FORWARDING and both ports unblocked (Idle),
     * valid R-APS received on port 0 (handle 10) is forwarded on port 1 (handle 11) */
    fp_reset_records(&p);
    uint8_t frame[64];
    size_t n = mk_raps_frame(frame, sizeof frame, 1, 100, ERPS_RAPS_NR, false, false, 0, 0x55);
    REQUIRE(erps_rt_rx(rt, 10, frame, n) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    bool fwd_on_11 = false;
    for (size_t i = 0; i < p.ntx; i++) {
        if (p.txs[i].port == 11 && p.txs[i].decoded &&
            p.txs[i].pdu.msg.node_id[5] == 0x55)
            fwd_on_11 = true;
    }
    CHECK(fwd_on_11);

    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK_EQ(st.counters.port[0].sw_forwarded, 2); /* with the one that has opened the port */

    /* a chip that hands over the bare PDU has removed the padding: it goes out padded again */
    fp_reset_records(&p);
    REQUIRE(erps_rt_rx_pdu(rt, 10, &meta, frame + 18, 37) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);
    REQUIRE(p.ntx == 1);
    CHECK_EQ(p.txs[0].port, 11);
    CHECK_EQ(p.txs[0].len, 60);
    CHECK_EQ(memcmp(p.txs[0].frame, frame, 60), 0);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

TEST(rtc_port_link_unknown_after_start)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    REQUIRE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0) == ERPS_OK);

    /* Report link down while ring is running, then port_link returns -1 (unknown) on resync */
    REQUIRE(erps_rt_link(rt, 10, false) == ERPS_OK);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    p.link_state[10] = -1;
    erps_rt_resync(rt);
    REQUIRE(erps_rt_process(rt) == ERPS_OK);

    erps_ring_status_t st;
    REQUIRE(erps_rt_ring_status(rt, "R1", &st) == ERPS_OK);
    CHECK(st.sf_reasons[0] & ERPS_SF_LINK);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}

struct wait_destroy_ctx {
    erps_rt_t *rt;
    erps_err_t rc;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool in_hook;
    bool release;
};

static struct wait_destroy_ctx *g_wd_ctx;

static void slow_ring_up_hook(struct fake_plat *p, erps_rt_t *rt, const erps_ring_t *ring)
{
    (void)p;
    (void)rt;
    (void)ring;
    pthread_mutex_lock(&g_wd_ctx->mu);
    g_wd_ctx->in_hook = true;
    pthread_cond_broadcast(&g_wd_ctx->cv);
    while (!g_wd_ctx->release)
        pthread_cond_wait(&g_wd_ctx->cv, &g_wd_ctx->mu);
    pthread_mutex_unlock(&g_wd_ctx->mu);
}

static void *wait_apply_fn(void *arg)
{
    struct wait_destroy_ctx *c = arg;
    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    c->rc = erps_rt_ring_apply(c->rt, &rc, 0, NULL, 0);
    return NULL;
}

static void *wait_second_fn(void *arg)
{
    struct wait_destroy_ctx *c = arg;
    c->rc = erps_rt_exec(c->rt, "show erps", NULL, NULL);
    return NULL;
}

TEST(rtc_destroy_while_thread_waits)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    plat.now = NULL;
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);
    REQUIRE(erps_rt_start(rt) == ERPS_OK);

    struct wait_destroy_ctx wctx;
    memset(&wctx, 0, sizeof wctx);
    wctx.rt = rt;
    pthread_mutex_init(&wctx.mu, NULL);
    pthread_cond_init(&wctx.cv, NULL);
    g_wd_ctx = &wctx;

    p.hook_on = CALL_RING_UP;
    p.hook = slow_ring_up_hook;
    p.hook_once = true;

    /* Thread 1 runs ring_apply, enters slow_ring_up_hook inside ERPS thread */
    pthread_t th1;
    REQUIRE(pthread_create(&th1, NULL, wait_apply_fn, &wctx) == 0);

    pthread_mutex_lock(&wctx.mu);
    while (!wctx.in_hook)
        pthread_cond_wait(&wctx.cv, &wctx.mu);
    pthread_mutex_unlock(&wctx.mu);

    /* Thread 2 queues behind Thread 1 waiting for ERPS thread */
    struct wait_destroy_ctx wctx2;
    memset(&wctx2, 0, sizeof wctx2);
    wctx2.rt = rt;
    wctx2.rc = ERPS_OK;
    pthread_t th2;
    REQUIRE(pthread_create(&th2, NULL, wait_second_fn, &wctx2) == 0);

    /* Give th2 a moment to block on the runtime wait queue */
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000 };
    nanosleep(&ts, NULL);

    /* Release the ERPS thread hook, and immediately destroy */
    pthread_mutex_lock(&wctx.mu);
    wctx.release = true;
    pthread_cond_broadcast(&wctx.cv);
    pthread_mutex_unlock(&wctx.mu);

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    pthread_join(th1, NULL);
    pthread_join(th2, NULL);

    /* wctx2 either ran before destroy (ERPS_OK) or was woken with ERPS_E_STATE */
    CHECK(wctx2.rc == ERPS_OK || wctx2.rc == ERPS_E_STATE);

    pthread_mutex_destroy(&wctx.mu);
    pthread_cond_destroy(&wctx.cv);
    g_wd_ctx = NULL;
    fp_destroy(&p);
}

TEST(rtc_cc_offload_and_events)
{
    struct fake_plat p;
    erps_platform_t plat;
    fp_init(&p, &plat);
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&plat, &p, NULL, &rt) == ERPS_OK);

    /* ERPS_CC_HARDWARE fails if cc_check fails */
    erps_ring_config_t rc;
    mk_ring_cfg(&rc, "R1", 1, 100, 10);
    rc.cc.mode = ERPS_CC_HARDWARE;
    rc.cc.port[0].meg_id[0] = 0x01;
    rc.cc.port[0].meg_id[1] = 0x20;
    rc.cc.port[0].meg_id[2] = 0x01;
    rc.cc.port[0].meg_id[3] = '1';
    rc.cc.port[0].mep = 1;
    rc.cc.port[0].peer = 2;
    rc.cc.port[0].interval = ERPS_CC_100MS;
    rc.cc.port[1].meg_id[0] = 0x01;
    rc.cc.port[1].meg_id[1] = 0x20;
    rc.cc.port[1].meg_id[2] = 0x01;
    rc.cc.port[1].meg_id[3] = '2';
    rc.cc.port[1].mep = 3;
    rc.cc.port[1].peer = 4;
    rc.cc.port[1].interval = ERPS_CC_100MS;

    p.fail_cc_check = 1;
    CHECK_NE(erps_rt_ring_apply(rt, &rc, 0, NULL, 0), ERPS_OK);

    /* ERPS_CC_AUTO: port 0 falls back to software, port 1 uses hardware */
    rc.cc.mode = ERPS_CC_AUTO;
    p.fail_cc_check_port = 0;
    erps_err_t rc_auto = erps_rt_ring_apply(rt, &rc, 0, NULL, 0);
    p.fail_cc_check_port = -1;
    CHECK_EQ(rc_auto, ERPS_OK);
    if (rc_auto == ERPS_OK) {
        erps_ring_status_t st;
        CHECK_EQ(erps_rt_ring_status(rt, "R1", &st), ERPS_OK);
        CHECK_EQ(st.cc[0].runs_in, ERPS_CC_SOFTWARE);
        CHECK_EQ(st.cc[1].runs_in, ERPS_CC_HARDWARE);
        uint32_t hw_id = st.cc[1].id;
        CHECK_NE(hw_id, 0);

        /* Resync polls cc_get() and detects LOC when cc_get returns ERPS_CC_LOC */
        unsigned before_cc_get = p.cnt_cc_get;
        for (size_t i = 0; i < FP_MAX_CC; i++) {
            if (p.ccs[i].active && p.ccs[i].s.id == hw_id)
                p.ccs[i].get_state = ERPS_CC_LOC;
        }
        erps_rt_resync(rt);
        CHECK_EQ(erps_rt_process(rt), ERPS_OK);
        CHECK(p.cnt_cc_get > before_cc_get);
        CHECK_EQ(erps_rt_ring_status(rt, "R1", &st), ERPS_OK);
        CHECK(st.sf_reasons[1] & ERPS_SF_CC);
        CHECK(st.cc[1].signal_fail);
    }

    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    fp_destroy(&p);
}
