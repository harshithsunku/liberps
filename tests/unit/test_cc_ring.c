/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A ring of four switches, each with its own runtime, joined by links that can lose frames in one direction
 * while the link state stays up. Only the continuity check can find that.
 *
 * The same story runs with CCM in software, in hardware, and mixed. The rings must do the same things at the
 * same times. The hardware here has its own CCM code, written from the figures in G.8013, so it also checks
 * the frames of the library.
 */
#include "nos.h"

#define NODES 4
#define STEPS 400

struct step {
    erps_time_t at;
    int node;
    erps_state_t state;
    bool blocked[2];
};

static struct ring_of_nodes {
    struct nos *node[NODES];
    erps_time_t now;
    /* frames from node i to node i+1 on link i, and back, are lost */
    bool lost_forward[NODES], lost_back[NODES];
    bool busy; /* a frame has been delivered: look again */
    struct step log[STEPS];
    unsigned steps;
    unsigned ccm_cpu; /* CCM that went through a CPU */
} ring;

/* ---- links -------------------------------------------------------------------------------------- */

static int index_of(const struct nos *n)
{
    int i = 0;
    while (ring.node[i] != n)
        REQUIRE(++i < NODES);
    return i;
}

static bool is_ccm(const uint8_t *f, size_t len)
{
    return len >= 89 && f[12] == 0x89 && f[13] == 0x02 && f[15] == 1;
}

/* ---- continuity check in the "ASIC" --------------------------------------------------------------- */

static struct nos_cc *asic_session(struct nos *n, uint32_t port)
{
    for (size_t i = 0; i < sizeof n->cc / sizeof n->cc[0]; i++)
        if (n->cc[i].active && n->cc[i].s.port == port)
            return &n->cc[i];
    return NULL;
}

static void asic_report(struct nos *n, struct nos_cc *c, unsigned state)
{
    if (c->state == state)
        return;
    c->state = state;
    CHECK_EQ(erps_rt_cc_event(n->rt, c->s.id, state, ERPS_CC_ALL), ERPS_OK);
}

/* True: the frame has been handled in hardware. */
static bool asic_rx(struct nos *n, uint32_t port, const uint8_t *f)
{
    struct nos_cc *c = asic_session(n, port);
    if (!c)
        return false;
    bool mine = (f[14] >> 5) == c->s.level && (f[16] & 7) == (int)c->s.interval &&
                ((f[22] << 8) | f[23]) == c->s.peer && memcmp(f + 24, c->s.meg_id, 48) == 0;
    CHECK(mine);
    c->loss_at = n->now + c->s.interval_us * 7u / 2u;
    asic_report(n, c, f[16] & 0x80 ? ERPS_CC_RDI : 0u);
    return true;
}

static void transmit(struct nos *n, uint32_t port, const uint8_t *f, size_t len)
{
    int i = index_of(n), to = port == 1 ? (i + 1) % NODES : (i + NODES - 1) % NODES;
    if (port == 1 ? ring.lost_forward[i] : ring.lost_back[to])
        return;
    struct nos *peer = ring.node[to];
    ring.busy = true;
    if (is_ccm(f, len) && asic_rx(peer, 1u - port, f))
        return;
    ring.ccm_cpu += is_ccm(f, len);
    CHECK_EQ(erps_rt_rx(peer->rt, 1u - port, f, len), ERPS_OK);
}

static void asic_tx(struct nos *n, const struct nos_cc *c)
{
    uint8_t f[89] = { 0 };
    memcpy(f, c->s.dst_mac, 6);
    memcpy(f + 6, c->s.src_mac, 6);
    f[12] = 0x89;
    f[13] = 0x02;
    f[14] = (uint8_t)(c->s.level << 5);
    f[15] = 1;
    f[16] = (uint8_t)((c->rdi ? 0x80 : 0) | (int)c->s.interval);
    f[17] = 70;
    f[22] = (uint8_t)(c->s.mep >> 8);
    f[23] = (uint8_t)c->s.mep;
    memcpy(f + 24, c->s.meg_id, 48);
    transmit(n, c->s.port, f, sizeof f);
}

/* Do what is due now. Returns the time of the next thing. */
static erps_time_t asic_run(struct nos *n)
{
    erps_time_t next = ERPS_TIME_NEVER;
    for (size_t i = 0; i < sizeof n->cc / sizeof n->cc[0]; i++) {
        struct nos_cc *c = &n->cc[i];
        if (!c->active)
            continue;
        if (c->tx_at <= n->now) {
            asic_tx(n, c);
            c->tx_at = (n->now / c->s.interval_us + 1u) * c->s.interval_us;
        }
        if (c->loss_at <= n->now) {
            asic_report(n, c, ERPS_CC_LOC);
            c->loss_at = ERPS_TIME_NEVER;
        }
        next = c->tx_at < next ? c->tx_at : next;
        next = c->loss_at < next ? c->loss_at : next;
    }
    return next;
}

/* ---- the ring --------------------------------------------------------------------------------------- */

static void note_changes(void)
{
    static struct step last[NODES];
    for (int i = 0; i < NODES; i++) {
        erps_ring_status_t s = status(ring.node[i], "R1");
        struct step now;
        memset(&now, 0, sizeof now);
        now.node = i;
        now.state = s.status.state;
        now.blocked[0] = s.status.port[0].blocked;
        now.blocked[1] = s.status.port[1].blocked;
        if (ring.steps >= NODES && now.state == last[i].state && now.blocked[0] == last[i].blocked[0] &&
            now.blocked[1] == last[i].blocked[1])
            continue;
        last[i] = now;
        now.at = ring.now;
        REQUIRE(ring.steps < STEPS);
        ring.log[ring.steps++] = now;
    }
    /* never a loop: somewhere a port is blocked, or nothing gets through */
    bool open = true;
    for (int i = 0; i < NODES; i++) {
        open = open && !ring.lost_forward[i] && !ring.lost_back[i];
        open = open && !(nos_block(ring.node[i], "R1", 0) & ERPS_BLOCK_TRAFFIC) &&
               !(nos_block(ring.node[i], "R1", 1) & ERPS_BLOCK_TRAFFIC);
    }
    CHECK(!open);
}

static void pass(erps_time_t us)
{
    const erps_time_t end = ring.now + us;
    for (;;) {
        erps_time_t next = ERPS_TIME_NEVER;
        do {
            ring.busy = false;
            next = ERPS_TIME_NEVER;
            for (int i = 0; i < NODES; i++) {
                struct nos *n = ring.node[i];
                n->now = ring.now;
                erps_time_t t = asic_run(n);
                CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
                next = t < next ? t : next;
                t = erps_rt_next_deadline(n->rt);
                next = t < next ? t : next;
            }
        } while (ring.busy || next <= ring.now);
        note_changes();
        if (next > end)
            break;
        ring.now = next;
    }
    ring.now = end;
}

/* Mode of the four switches: 'S' software, 'H' hardware, '-' no continuity check. */
static void ring_start(const char *modes)
{
    erps_platform_t p = nos_platform();
    nos_add_asic(&p);
    memset(&ring, 0, sizeof ring);
    ring.now = ERPS_SEC(100);
    for (int i = 0; i < NODES; i++) {
        ring.node[i] = nos_new(&p, NULL);
        ring.node[i]->sent = transmit;
    }
    for (int i = 0; i < NODES; i++) {
        erps_ring_config_t c = nos_ring("R1", 0, 1);
        nos_ring_cc(&c, modes[i] == 'S' ? ERPS_CC_SOFTWARE : modes[i] == 'H' ? ERPS_CC_HARDWARE : ERPS_CC_OFF);
        c.cfg.node_id[0] = 2;
        c.cfg.node_id[5] = (uint8_t)(i + 1);
        c.cfg.sw_raps_forwarding = true;
        c.cfg.wtr_ms = 60000;
        if (i == 0) { /* the RPL is the link between node 0 and node 3 */
            c.cfg.role = ERPS_ROLE_RPL_OWNER;
            c.cfg.rpl_port = ERPS_PORT0;
        }
        CHECK_EQ(apply(ring.node[i], &c, 0), ERPS_OK);
    }
}

static void ring_end(void)
{
    for (int i = 0; i < NODES; i++) {
        ring.node[i]->sent = NULL;
        nos_end(ring.node[i]);
        ring.node[i] = NULL;
    }
}

static bool blocked(int node, int port)
{
    return nos_block(ring.node[node], "R1", (uint32_t)port) == BOTH_BLOCKED;
}

static void expect_idle(void)
{
    for (int i = 0; i < NODES; i++) {
        erps_ring_status_t s = status(ring.node[i], "R1");
        CHECK_EQ(s.status.state, ERPS_STATE_IDLE);
        CHECK_EQ(s.sf_reasons[0] | s.sf_reasons[1], 0);
        for (int p = 0; p < 2; p++)
            CHECK_EQ(blocked(i, p), i == 0 && p == 0);
    }
}

static void story(const char *modes)
{
    ring_start(modes);
    pass(ERPS_SEC(70));
    expect_idle();

    /* link 1-2 is dead in both directions, though both ports are up */
    ring.lost_forward[1] = ring.lost_back[1] = true;
    pass(ERPS_MSEC(50));
    CHECK(blocked(1, 1) && blocked(2, 0));
    CHECK(!blocked(0, 0));
    CHECK_EQ(status(ring.node[1], "R1").sf_reasons[1], ERPS_SF_CC);
    CHECK_EQ(status(ring.node[2], "R1").sf_reasons[0], ERPS_SF_CC);
    ring.lost_forward[1] = ring.lost_back[1] = false;
    pass(ERPS_SEC(65));
    expect_idle();

    /* only one fibre is broken: node 2 does not hear node 3, node 3 hears node 2 */
    ring.lost_back[2] = true;
    pass(ERPS_MSEC(50));
    CHECK_EQ(status(ring.node[2], "R1").sf_reasons[1], ERPS_SF_CC);
    CHECK_EQ(status(ring.node[3], "R1").sf_reasons[0], 0);
    CHECK_EQ(status(ring.node[3], "R1").cc[0].state, ERPS_CC_RDI);
    CHECK(blocked(2, 1));
    CHECK(!blocked(0, 0));

    /* a second failure, then an operator's command on the healed ring */
    ring.lost_forward[0] = ring.lost_back[0] = true;
    pass(ERPS_SEC(10));
    ring.lost_forward[0] = ring.lost_back[0] = ring.lost_back[2] = false;
    pass(ERPS_SEC(65));
    expect_idle();
    CHECK_EQ(erps_rt_ring_command(ring.node[2]->rt, "R1", ERPS_CMD_FORCED_SWITCH, ERPS_PORT0, NULL), ERPS_OK);
    pass(ERPS_SEC(1));
    CHECK(blocked(2, 0));
    CHECK(!blocked(0, 0));
    CHECK_EQ(erps_rt_ring_command(ring.node[2]->rt, "R1", ERPS_CMD_CLEAR, ERPS_PORT0, NULL), ERPS_OK);
    pass(ERPS_SEC(10));
    expect_idle();
    ring_end();
}

TEST(cc_ring_software_hardware_and_mixed_behave_the_same)
{
    static struct step first[STEPS];
    static const char *const modes[] = { "SSSS", "HHHH", "SHSH", "HHSS" };
    unsigned steps = 0;
    for (size_t m = 0; m < sizeof modes / sizeof modes[0]; m++) {
        story(modes[m]);
        CHECK(m == 1 ? ring.ccm_cpu == 0 : ring.ccm_cpu > 1000);
        if (m == 0) {
            memcpy(first, ring.log, sizeof first);
            steps = ring.steps;
            CHECK(steps > 40);
            continue;
        }
        CHECK_EQ(ring.steps, steps);
        for (unsigned i = 0; i < steps && i < ring.steps; i++) {
            const struct step *a = &first[i], *b = &ring.log[i];
            erps_time_t apart = a->at > b->at ? a->at - b->at : b->at - a->at;
            CHECK_EQ(a->node, b->node);
            CHECK_EQ(a->state, b->state);
            CHECK(a->blocked[0] == b->blocked[0] && a->blocked[1] == b->blocked[1]);
            CHECK(apart <= 10000); /* one CCM interval */
        }
    }
}

/* Without the continuity check nobody notices, and traffic is lost. This is what it is for. */
TEST(cc_ring_without_continuity_check)
{
    ring_start("----");
    pass(ERPS_SEC(70));
    ring.lost_forward[1] = ring.lost_back[1] = true;
    pass(ERPS_SEC(5));
    CHECK(blocked(0, 0));
    CHECK_EQ(status(ring.node[1], "R1").status.state, ERPS_STATE_IDLE);
    ring_end();
}
