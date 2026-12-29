/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A small switch for tests of the runtime and of the commands: an erps_platform_t on arrays, with a clock
 * that the test moves, and failures on demand. Ports are eth0, eth1 ... with the handles 0, 1 ...
 */
#ifndef ERPS_TEST_NOS_H
#define ERPS_TEST_NOS_H

#include "erps/erps_pdu.h"
#include "erps/erps_rt.h"
#include "harness.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define NOS_PORTS 32
#define BOTH_BLOCKED (ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS)

struct nos {
    erps_time_t now;
    erps_rt_t *rt;

    /* what the switch is like */
    int link[NOS_PORTS];                /* 1 up, 0 down, -1 the platform cannot tell */
    uint32_t handle_shift;              /* ports were created again: other handles */
    uint8_t mac_shift;                  /* other MAC addresses */
    bool fail_tx, fail_state, fail_open_port, fail_flush, fail_up, fail_down, fail_vlans, fail_open, no_mac;

    /* what it was told */
    struct nos_hw {
        char ring[ERPS_NAME_MAX];
        uint32_t port;
        unsigned block;
    } hw[32];
    unsigned n_hw;
    unsigned txs, flushes, ups, downs, vlan_changes, opens, closes, notifies, link_asks, wakeups, logs;
    erps_vlans_t vlans; /* of the last ring_up() or ring_vlans() */
    uint8_t last_frame[128];
    size_t last_len;
    char calls[4096]; /* in order, e.g. "up(R1) link(1) state(1,3) " */

    /* its continuity check engine, for a platform with nos_add_asic() */
    struct nos_cc {
        erps_cc_session_t s;
        bool active, rdi;
        unsigned state;                  /* answer of cc_get() */
        erps_time_t tx_at, loss_at;      /* used by test_cc_ring.c */
    } cc[16];
    unsigned cc_creates, cc_deletes, cc_gets, cc_rdis;
    uint32_t cc_refuse_port;             /* + 1: cc_create() fails for this port; 99: for all */
    bool cc_check_says_no, fail_cc_get, fail_cc_rdi;

    const char *up_says; /* another reason for fail_up */
    /* called for every frame that the switch sends */
    void (*sent)(struct nos *n, uint32_t port, const uint8_t *frame, size_t len);
    /* called inside every function that has a ring */
    void (*hook)(struct nos *n, const char *where, const erps_ring_t *ring);
    /* called inside port_link(), after the state was read */
    void (*link_hook)(struct nos *n, uint32_t port);

    char out[400000]; /* output of the last command */
    size_t out_len;
};

static inline void nos_call(struct nos *n, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static inline void nos_call(struct nos *n, const char *fmt, ...)
{
    size_t len = strlen(n->calls);
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(n->calls + len, sizeof n->calls - len, fmt, ap);
    va_end(ap);
}

static inline void nos_hook(struct nos *n, const char *where, const erps_ring_t *ring)
{
    if (n->hook)
        n->hook(n, where, ring);
}

static inline int nos_tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    struct nos *n = ctx;
    (void)port;
    n->txs++;
    n->last_len = len < sizeof n->last_frame ? len : sizeof n->last_frame;
    memcpy(n->last_frame, frame, n->last_len);
    if (n->sent && !n->fail_tx)
        n->sent(n, port, frame, len);
    return n->fail_tx ? -1 : 0;
}

static inline int nos_set_port_state(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block)
{
    struct nos *n = ctx;
    const char *name = ring->config->cfg.name;
    nos_call(n, "state(%u,%u) ", (unsigned)port, block);
    nos_hook(n, "state", ring);
    /* ring->block is what the ring wants, already now */
    CHECK_EQ(ring->block[port == ring->config->cfg.port[0].handle ? 0 : 1], block);
    if (n->fail_state || (n->fail_open_port && !(block & ERPS_BLOCK_TRAFFIC)))
        return -5;
    unsigned i = 0;
    while (i < n->n_hw && (n->hw[i].port != port || strcmp(n->hw[i].ring, name) != 0))
        i++;
    REQUIRE(i < sizeof n->hw / sizeof n->hw[0]);
    if (i == n->n_hw)
        n->n_hw++;
    (void)snprintf(n->hw[i].ring, sizeof n->hw[i].ring, "%s", name);
    n->hw[i].port = port;
    n->hw[i].block = block;
    return 0;
}

/* ERPS_BLOCK_* of the port in the hardware; 99 if it was never set. */
static inline unsigned nos_block(const struct nos *n, const char *ring, uint32_t port)
{
    for (unsigned i = 0; i < n->n_hw; i++)
        if (n->hw[i].port == port && strcmp(n->hw[i].ring, ring) == 0)
            return n->hw[i].block;
    return 99;
}

static inline int nos_flush(void *ctx, const erps_ring_t *ring)
{
    struct nos *n = ctx;
    n->flushes++;
    nos_hook(n, "flush", ring);
    return n->fail_flush ? -1 : 0;
}

static inline int nos_ring_up(void *ctx, erps_ring_t *ring, char *err, size_t errlen)
{
    struct nos *n = ctx;
    n->ups++;
    nos_call(n, "up(%s) ", ring->config->cfg.name);
    nos_hook(n, "up", ring);
    n->vlans = ring->config->vlans;
    ring->user = n;
    if (n->fail_up)
        (void)snprintf(err, errlen, "%s", n->up_says ? n->up_says : "no free spanning tree group");
    return n->fail_up ? -1 : 0;
}

static inline int nos_ring_down(void *ctx, erps_ring_t *ring)
{
    struct nos *n = ctx;
    n->downs++;
    nos_call(n, "down(%s) ", ring->config->cfg.name);
    nos_hook(n, "down", ring);
    CHECK(ring->user == n);
    return n->fail_down ? -1 : 0;
}

static inline int nos_ring_vlans(void *ctx, erps_ring_t *ring, const erps_vlans_t *added,
                                 const erps_vlans_t *removed, char *err, size_t errlen)
{
    struct nos *n = ctx;
    n->vlan_changes++;
    nos_hook(n, "vlans", ring);
    if (n->fail_vlans) {
        (void)snprintf(err, errlen, "table full");
        return -1;
    }
    for (unsigned v = 0; v < 4096; v++) {
        CHECK(!erps_vlans_has(added, v) || !erps_vlans_has(&ring->config->vlans, v));
        CHECK(!erps_vlans_has(removed, v) || erps_vlans_has(&ring->config->vlans, v));
    }
    for (unsigned i = 0; i < sizeof n->vlans.bits; i++)
        n->vlans.bits[i] = (uint8_t)((n->vlans.bits[i] | added->bits[i]) & ~removed->bits[i]);
    return 0;
}

static inline int nos_port_lookup(void *ctx, const char *name, uint32_t *port, uint8_t mac[6])
{
    const struct nos *n = ctx;
    char *end;
    if (strncmp(name, "eth", 3) != 0 || !name[3])
        return -1;
    unsigned long i = strtoul(name + 3, &end, 10);
    if (*end || i >= NOS_PORTS)
        return -1;
    *port = (uint32_t)i + n->handle_shift;
    mac[0] = 2;
    mac[4] = n->mac_shift;
    mac[5] = (uint8_t)i;
    return 0;
}

static inline int nos_port_link(void *ctx, uint32_t port)
{
    struct nos *n = ctx;
    n->link_asks++;
    nos_call(n, "link(%u) ", (unsigned)port);
    int up = n->link[port % NOS_PORTS];
    if (n->link_hook)
        n->link_hook(n, port);
    return up;
}

static inline int nos_system_mac(void *ctx, uint8_t mac[6])
{
    const struct nos *n = ctx;
    static const uint8_t m[6] = { 0x02, 0xaa, 0, 0, 0, 0x01 };
    memcpy(mac, m, 6);
    mac[4] = n->mac_shift;
    return n->no_mac ? -1 : 0;
}

static inline int nos_open(void *ctx, erps_rt_t *rt)
{
    struct nos *n = ctx;
    n->opens++;
    n->rt = rt;
    return n->fail_open ? -1 : 0;
}

static inline void nos_close(void *ctx, erps_rt_t *rt)
{
    struct nos *n = ctx;
    CHECK(rt == n->rt);
    n->closes++;
}

static inline void nos_notify(void *ctx, const erps_ring_t *ring, const erps_event_t *ev)
{
    struct nos *n = ctx;
    (void)ev;
    n->notifies++;
    nos_hook(n, "notify", ring);
}

static inline void nos_log(void *ctx, const erps_log_record_t *rec)
{
    ((struct nos *)ctx)->logs += rec->level <= ERPS_LOG_NOTICE;
    th_log("      %s %s %s: %s\n", erps_log_level_str(rec->level), erps_cat_str(rec->category), rec->ring,
           rec->text);
}

static inline erps_time_t nos_now(void *ctx)
{
    return ((const struct nos *)ctx)->now;
}

static inline erps_platform_t nos_platform(void)
{
    erps_platform_t p;
    memset(&p, 0, sizeof p);
    p.abi = ERPS_PLATFORM_ABI;
    p.tx = nos_tx;
    p.set_port_state = nos_set_port_state;
    p.flush_fdb = nos_flush;
    p.ring_up = nos_ring_up;
    p.ring_down = nos_ring_down;
    p.port_lookup = nos_port_lookup;
    p.port_link = nos_port_link;
    p.system_mac = nos_system_mac;
    p.open = nos_open;
    p.close = nos_close;
    p.notify = nos_notify;
    p.log = nos_log;
    p.now = nos_now;
    return p;
}

static inline struct nos_cc *nos_cc(struct nos *n, uint32_t id)
{
    for (size_t i = 0; i < sizeof n->cc / sizeof n->cc[0]; i++)
        if (n->cc[i].active && n->cc[i].s.id == id)
            return &n->cc[i];
    return NULL;
}

static inline int nos_cc_check(void *ctx, const erps_cc_session_t *s)
{
    const struct nos *n = ctx;
    CHECK(s->id != 0 && s->ring != NULL);
    return n->cc_check_says_no ? -1 : 0;
}

static inline int nos_cc_create(void *ctx, const erps_cc_session_t *s)
{
    struct nos *n = ctx;
    nos_call(n, "cc+(%u) ", (unsigned)s->port);
    CHECK(nos_cc(n, s->id) == NULL);
    n->cc_creates++;
    if (n->cc_refuse_port == s->port + 1u || n->cc_refuse_port == 99u)
        return -1;
    size_t i = 0;
    while (n->cc[i].active)
        REQUIRE(++i < sizeof n->cc / sizeof n->cc[0]);
    memset(&n->cc[i], 0, sizeof n->cc[i]);
    n->cc[i].s = *s;
    n->cc[i].s.ring = NULL;
    n->cc[i].active = true;
    n->cc[i].state = ERPS_CC_PENDING;
    n->cc[i].tx_at = n->now;
    n->cc[i].loss_at = n->now + s->interval_us * 7u / 2u;
    return 0;
}

static inline void nos_cc_delete(void *ctx, uint32_t id)
{
    struct nos *n = ctx;
    struct nos_cc *c = nos_cc(n, id);
    REQUIRE(c != NULL);
    nos_call(n, "cc-(%u) ", (unsigned)c->s.port);
    /* an event that comes now is too late and does no harm */
    CHECK_EQ(erps_rt_cc_event(n->rt, id, ERPS_CC_LOC, ERPS_CC_ALL), ERPS_E_NOTFOUND);
    n->cc_deletes++;
    c->active = false;
}

static inline int nos_cc_set_rdi(void *ctx, uint32_t id, bool rdi)
{
    struct nos *n = ctx;
    struct nos_cc *c = nos_cc(n, id);
    REQUIRE(c != NULL);
    n->cc_rdis++;
    if (n->fail_cc_rdi)
        return -1;
    c->rdi = rdi;
    return 0;
}

static inline int nos_cc_get(void *ctx, uint32_t id, unsigned *state)
{
    struct nos *n = ctx;
    const struct nos_cc *c = nos_cc(n, id);
    REQUIRE(c != NULL);
    n->cc_gets++;
    *state = c->state;
    return n->fail_cc_get ? -1 : 0;
}

/* The switch can do the continuity check in hardware. */
static inline void nos_add_asic(erps_platform_t *p)
{
    p->cc_check = nos_cc_check;
    p->cc_create = nos_cc_create;
    p->cc_delete = nos_cc_delete;
    p->cc_set_rdi = nos_cc_set_rdi;
    p->cc_get = nos_cc_get;
}

/* A new runtime on a new switch. @p NULL: everything in nos_platform(). Free with nos_end(). */
static inline struct nos *nos_new(const erps_platform_t *p, const erps_rt_opts_t *opts)
{
    struct nos *n = calloc(1, sizeof *n);
    REQUIRE(n != NULL);
    n->now = ERPS_SEC(100);
    for (int i = 0; i < NOS_PORTS; i++)
        n->link[i] = 1;
    erps_platform_t all = nos_platform();
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(p ? p : &all, n, opts, &rt) == ERPS_OK);
    n->rt = rt;
    return n;
}

static inline void nos_end(struct nos *n)
{
    CHECK_EQ(erps_rt_destroy(n->rt), ERPS_OK);
    CHECK_EQ(n->closes, n->opens);
    CHECK_EQ(n->ups, n->downs);
    for (size_t i = 0; i < sizeof n->cc / sizeof n->cc[0]; i++)
        CHECK(!n->cc[i].active);
    free(n);
}

static inline void nos_print(void *ctx, const char *text)
{
    struct nos *n = ctx;
    size_t len = strlen(text);
    REQUIRE(n->out_len + len < sizeof n->out);
    memcpy(n->out + n->out_len, text, len + 1);
    n->out_len += len;
}

/* Run a command; its output is in n->out. */
static inline erps_err_t run(struct nos *n, const char *line)
{
    n->out_len = 0;
    n->out[0] = '\0';
    erps_err_t rc = erps_rt_exec(n->rt, line, nos_print, n);
    th_log("    > %s\n%s", line, n->out);
    return rc;
}

static inline bool says(const struct nos *n, const char *text)
{
    return strstr(n->out, text) != NULL;
}

/* Let @us microseconds pass, in steps in which every timer runs. */
static inline void nos_pass(struct nos *n, erps_time_t us)
{
    const erps_time_t end = n->now + us;
    for (;;) {
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
        erps_time_t next = erps_rt_next_deadline(n->rt);
        if (next > end)
            break;
        if (next > n->now)
            n->now = next;
    }
    n->now = end;
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
}

/* Configuration of ring @name on eth<a> and eth<b>, enabled, protecting VLAN 10 and 11. */
static inline erps_ring_config_t nos_ring(const char *name, unsigned a, unsigned b)
{
    erps_ring_config_t c;
    erps_ring_config_init(&c);
    (void)snprintf(c.cfg.name, sizeof c.cfg.name, "%s", name);
    (void)snprintf(c.cfg.port[0].name, sizeof c.cfg.port[0].name, "eth%u", a);
    (void)snprintf(c.cfg.port[1].name, sizeof c.cfg.port[1].name, "eth%u", b);
    c.cfg.raps_vid = 100;
    erps_vlans_add(&c.vlans, 10);
    erps_vlans_add(&c.vlans, 11);
    c.enabled = true;
    return c;
}

/* Continuity check for both ports of @c. We are MEP 1 and the peer is MEP 2 on port 0, and the other way
 * round on port 1, so that nodes can be put next to each other. */
static inline void nos_ring_cc(erps_ring_config_t *c, erps_cc_mode_t mode)
{
    c->cc.mode = mode;
    for (int p = 0; p < 2; p++) {
        CHECK_EQ(erps_meg_id_icc("LINK", c->cc.port[p].meg_id), ERPS_OK);
        c->cc.port[p].mep = (uint16_t)(1 + p);
        c->cc.port[p].peer = (uint16_t)(2 - p);
    }
}

static inline erps_err_t apply(struct nos *n, const erps_ring_config_t *c, unsigned flags)
{
    return erps_rt_ring_apply(n->rt, c, flags, NULL, 0);
}

static inline erps_ring_status_t status(struct nos *n, const char *ring)
{
    erps_ring_status_t s;
    memset(&s, 0, sizeof s);
    CHECK_EQ(erps_rt_ring_status(n->rt, ring, &s), ERPS_OK);
    return s;
}

/* An R-APS frame of the node 02:00:00:00:00:<node>. */
static inline size_t raps_frame(uint8_t *buf, size_t size, uint8_t ring_id, uint16_t vid, uint8_t request,
                                uint8_t node)
{
    erps_frame_params_t fp;
    erps_raps_msg_t msg;
    memset(&fp, 0, sizeof fp);
    memset(&msg, 0, sizeof msg);
    fp.ring_id = ring_id;
    fp.vid = vid;
    fp.mel = 7;
    fp.version = 1;
    fp.src[0] = msg.node_id[0] = 2;
    fp.src[5] = msg.node_id[5] = node;
    msg.req = request;
    size_t len = erps_frame_encode(&fp, &msg, buf, size);
    REQUIRE(len > 0);
    return len;
}

#endif
