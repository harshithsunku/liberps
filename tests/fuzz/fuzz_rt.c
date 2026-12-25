/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The runtime under any order of frames, link changes, configuration changes, delays and failures of the
 * switch. Besides "no crash", at every step:
 *   - a ring port opens only while the hardware has confirmed every block that the ring wants
 *   - when failures end, the hardware soon has what the ring wants
 *   - a ring that has ended with the setting "block" leaves both ports blocked, and so does every restart
 *   - every continuity check session in hardware is deleted once, and a silent peer is a signal fail
 */
#include "erps/erps_pdu.h"
#include "erps/erps_rt.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

enum { RINGS = 3, PORTS = 8 };

static struct {
    erps_time_t now;
    unsigned fail_state, fail_up, fail_other, fail_cc; /* the next calls */
    unsigned hw[RINGS][PORTS];                /* ERPS_BLOCK_* in the hardware */
    const erps_ring_t *ring[RINGS];           /* running */
    bool started[RINGS];                      /* and it has set a port: otherwise its start was given up */
    int link[PORTS];
    uint32_t cc[2 * RINGS]; /* sessions in hardware */
    uint32_t cc_last;
    unsigned cc_state;
    bool may_be_open; /* a ring that ends now need not leave its ports blocked */
    erps_rt_t *rt;
} f;

static bool fails(unsigned *count)
{
    if (!*count)
        return false;
    --*count;
    return true;
}

static int number_of(const erps_ring_t *ring)
{
    int i = ring->config->cfg.name[1] - '0';
    if (i < 0 || i >= RINGS)
        abort();
    return i;
}

static erps_time_t f_now(void *ctx)
{
    (void)ctx;
    return f.now;
}

static int f_tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    (void)ctx;
    if (port >= PORTS || len < ERPS_FRAME_MIN_LEN || !frame)
        abort();
    return fails(&f.fail_other) ? -1 : 0;
}

static int f_state(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block)
{
    (void)ctx;
    int r = number_of(ring);
    const erps_port_cfg_t *p = ring->config->cfg.port;
    int i = p[1].handle == port;
    erps_ring_status_t st;
    if (p[i].handle != port || ring->block[i] != block || !f.ring[r] ||
        erps_rt_ring_status(f.rt, ring->config->cfg.name, &st) != ERPS_OK)
        abort();
    if (!block && st.status.port[!i].blocked && !(f.hw[r][p[!i].handle] & ERPS_BLOCK_TRAFFIC))
        abort(); /* loop */
    f.started[r] = true;
    if (fails(&f.fail_state))
        return -1;
    f.hw[r][port] = block;
    return 0;
}

static int f_flush(void *ctx, const erps_ring_t *ring)
{
    (void)ctx, (void)ring;
    return fails(&f.fail_other) ? -1 : 0;
}

static int f_up(void *ctx, erps_ring_t *ring, char *err, size_t errlen)
{
    (void)ctx, (void)err, (void)errlen;
    int r = number_of(ring);
    if (f.ring[r])
        abort();
    if (fails(&f.fail_up))
        return -1;
    f.ring[r] = ring;
    f.started[r] = false;
    for (int i = 0; i < 2; i++) /* new ports: open, as a switch may have them */
        f.hw[r][ring->config->cfg.port[i].handle] = 0;
    return 0;
}

static int f_down(void *ctx, erps_ring_t *ring)
{
    (void)ctx;
    int r = number_of(ring);
    if (f.ring[r] != ring)
        abort();
    for (int i = 0; i < 2 && f.started[r] && !f.may_be_open; i++)
        if (!(f.hw[r][ring->config->cfg.port[i].handle] & ERPS_BLOCK_TRAFFIC))
            abort();
    f.ring[r] = NULL;
    return 0;
}

static int f_link(void *ctx, uint32_t port)
{
    (void)ctx;
    return f.link[port];
}

static void f_notify(void *ctx, const erps_ring_t *ring, const erps_event_t *ev)
{
    (void)ctx, (void)ev;
    erps_ring_status_t st;
    if (erps_rt_ring_status(f.rt, ring->config->cfg.name, &st) != ERPS_OK)
        abort();
    if (st.counters.internal_errors)
        abort();
}

static void f_log(void *ctx, const erps_log_record_t *rec)
{
    (void)ctx, (void)rec;
}

static uint32_t *f_session(uint32_t id)
{
    for (int i = 0; i < 2 * RINGS; i++)
        if (f.cc[i] == id)
            return &f.cc[i];
    abort();
}

static int f_cc_create(void *ctx, const erps_cc_session_t *s)
{
    (void)ctx;
    if (s->id <= f.cc_last || s->port >= PORTS || !s->interval_us)
        abort();
    f.cc_last = s->id;
    if (erps_rt_cc_event(f.rt, s->id, f.cc_state, ERPS_CC_ALL) != ERPS_OK) /* before this function returns */
        abort();
    if (fails(&f.fail_cc))
        return -1;
    *f_session(0) = s->id;
    return 0;
}

static void f_cc_delete(void *ctx, uint32_t id)
{
    (void)ctx;
    *f_session(id) = 0;
    if (erps_rt_cc_event(f.rt, id, 0, ERPS_CC_ALL) != ERPS_E_NOTFOUND)
        abort();
}

static int f_cc_rdi(void *ctx, uint32_t id, bool rdi)
{
    (void)ctx, (void)rdi;
    (void)f_session(id);
    return fails(&f.fail_cc) ? -1 : 0;
}

static int f_cc_get(void *ctx, uint32_t id, unsigned *state)
{
    (void)ctx;
    (void)f_session(id);
    *state = f.cc_state;
    return fails(&f.fail_cc) ? -1 : 0;
}

/* Bytes of the input, 0 when it has ended. */
struct input {
    const uint8_t *p, *end;
};

static uint8_t next(struct input *in)
{
    return in->p < in->end ? *in->p++ : 0;
}

static void make_ring(struct input *in, erps_ring_config_t *c, int number)
{
    erps_ring_config_init(c);
    snprintf(c->cfg.name, sizeof c->cfg.name, "R%d", number);
    uint8_t a = next(in), b = next(in), d = next(in);
    c->cfg.port[0].handle = a % PORTS;
    c->cfg.port[1].handle = (a >> 4) % PORTS;
    c->cfg.ring_id = (uint8_t)(1 + number);
    c->cfg.raps_vid = (uint16_t)(100 + (b & 3));
    c->cfg.role = (erps_role_t)((b >> 2) % 3);
    c->cfg.rpl_port = (b >> 4) & 1 ? ERPS_PORT1 : ERPS_PORT0;
    c->cfg.revertive = (b >> 5) & 1;
    c->cfg.sw_raps_forwarding = (b >> 6) & 1;
    c->cfg.node_id[0] = 2;
    c->cfg.node_id[5] = 1;
    c->cfg.relaxed_timers = true;
    c->cfg.wtr_ms = 1000u + 100u * (d & 7u);
    c->cfg.guard_ms = 10u + 10u * ((d >> 3) & 3u);
    c->cfg.holdoff_ms = 20u * ((d >> 5) & 3u);
    c->shutdown = d >> 7 ? ERPS_SHUTDOWN_KEEP : ERPS_SHUTDOWN_BLOCK;
    c->enabled = b >> 7 == 0;
    erps_vlans_add(&c->vlans, 10u + (unsigned)number);
    uint8_t e = next(in);
    c->cc.mode = (erps_cc_mode_t)(e & 3);
    for (int p = 0; p < 2; p++) {
        c->cc.port[p].meg_id[0] = 1;
        c->cc.port[p].mep = 1;
        c->cc.port[p].peer = 2;
        c->cc.port[p].interval = (erps_cc_interval_t)(1 + ((e >> 2) & 3));
        c->cc.port[p].level = (e >> 4) & 1;
        c->cc.port[p].vid = e >> 7 ? 200 : 0;
    }
}

/* A CCM that is right or nearly so. */
static void send_ccm(struct input *in, uint8_t arg)
{
    uint8_t frame[93] = { 0 }, a = next(in);
    size_t n = 12;
    if (a >> 7) {
        frame[n] = 0x81;
        frame[n + 2] = 0xE0;
        frame[n + 3] = 200;
        n += 4;
    }
    frame[n] = 0x89;
    frame[n + 1] = 0x02;
    frame[n + 2] = (uint8_t)((a & 3) << 5);
    frame[n + 3] = 1;
    frame[n + 4] = (uint8_t)((a & 4) << 5 | (1 + ((a >> 3) & 3)));
    frame[n + 5] = 70;
    frame[n + 11] = a & 0x20 ? 1 : 2;
    frame[n + 12] = a & 0x40 ? 9 : 1;
    (void)erps_rt_rx(f.rt, arg % PORTS, frame, arg & 0x40 ? n + 77 : n + 30);
}

static void send_frame(struct input *in)
{
    uint8_t frame[ERPS_FRAME_MIN_LEN], a = next(in), b = next(in);
    erps_frame_params_t fp;
    erps_raps_msg_t msg;
    memset(&fp, 0, sizeof fp);
    memset(&msg, 0, sizeof msg);
    fp.ring_id = (uint8_t)(1 + (a & 3));
    fp.vid = (uint16_t)(100 + ((a >> 2) & 3));
    fp.mel = 7;
    fp.version = 1;
    fp.src[0] = msg.node_id[0] = 2;
    fp.src[5] = msg.node_id[5] = (uint8_t)(1 + (b & 3));
    msg.req = (uint8_t)(b >> 4);
    msg.rb = (b >> 2) & 1;
    msg.dnf = (b >> 3) & 1;
    msg.bpr = (a >> 7) & 1;
    size_t len = erps_frame_encode(&fp, &msg, frame, sizeof frame);
    if (len && next(in) == 1)
        frame[next(in) % sizeof frame] = next(in);
    (void)erps_rt_rx(f.rt, (a >> 4) % PORTS, frame, len);
}

/* The first time the setting for the end counts. Whoever asks again does not want to wait for the switch. */
static void delete_ring(int number)
{
    const char name[4] = { 'R', (char)('0' + number), '\0' };
    erps_ring_config_t c;
    if (erps_rt_ring_get(f.rt, name, &c) != ERPS_OK)
        return;
    f.may_be_open = c.shutdown != ERPS_SHUTDOWN_BLOCK || !c.enabled;
    if (erps_rt_ring_delete(f.rt, name) != ERPS_OK && !c.enabled)
        abort();
    f.may_be_open = false;
}

/* The hardware has what the rings want, and never two open ports where the ring wants one blocked. */
static void check_hardware(void)
{
    for (int r = 0; r < RINGS; r++)
        for (int i = 0; f.ring[r] && i < 2; i++)
            if (f.hw[r][f.ring[r]->config->cfg.port[i].handle] != f.ring[r]->block[i])
                abort();
}

/* All peers have been silent for longer than any session here waits. */
static void check_silence(void)
{
    for (int r = 0; r < RINGS; r++) {
        erps_ring_status_t st;
        if (!f.ring[r])
            continue;
        if (erps_rt_ring_status(f.rt, f.ring[r]->config->cfg.name, &st) != ERPS_OK)
            abort();
        for (int p = 0; p < 2; p++) {
            bool runs = st.cc[p].runs_in != ERPS_CC_OFF, failed = (st.sf_reasons[p] & ERPS_SF_CC) != 0;
            if (failed != runs || st.cc[p].signal_fail != failed)
                abort();
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const erps_platform_t p = { .abi = ERPS_PLATFORM_ABI, .tx = f_tx, .set_port_state = f_state,
                                       .flush_fdb = f_flush, .ring_up = f_up, .ring_down = f_down,
                                       .port_link = f_link, .cc_create = f_cc_create,
                                       .cc_delete = f_cc_delete, .cc_set_rdi = f_cc_rdi, .cc_get = f_cc_get,
                                       .notify = f_notify, .log = f_log, .now = f_now };
    static const erps_rt_opts_t o = { .rx_frames = 4, .max_ports = 6, .log_entries = 4 };
    struct input in = { data, data + size };
    memset(&f, 0, sizeof f);
    f.now = ERPS_SEC(1);
    for (int i = 0; i < PORTS; i++)
        f.link[i] = 1;
    if (erps_rt_create(&p, NULL, &o, &f.rt) != ERPS_OK)
        abort();
    while (in.p < in.end) {
        uint8_t op = next(&in), arg = next(&in);
        char name[4] = { 'R', (char)('0' + arg % RINGS), '\0' };
        erps_ring_config_t c;
        switch (op % 16) {
        case 0:
        case 1:
            send_frame(&in);
            break;
        case 2:
        case 3:
            f.link[arg % PORTS] = arg >> 7;
            (void)erps_rt_link(f.rt, arg % PORTS, arg >> 7);
            break;
        case 4:
            (void)erps_rt_sf(f.rt, arg % PORTS, arg >> 7);
            break;
        case 5:
            make_ring(&in, &c, arg % RINGS);
            f.may_be_open = !c.enabled && c.shutdown != ERPS_SHUTDOWN_BLOCK;
            (void)erps_rt_ring_apply(f.rt, &c, (arg >> 4) & 3u, NULL, 0);
            f.may_be_open = false;
            break;
        case 6:
            delete_ring(arg % RINGS);
            break;
        case 7:
            (void)erps_rt_ring_command(f.rt, name, (erps_cmd_t)((arg >> 4) % 3),
                                       arg >> 7 ? ERPS_PORT1 : ERPS_PORT0, NULL);
            break;
        case 8:
            f.now += (erps_time_t)arg * 1000u;
            break;
        case 9:
            f.now += (erps_time_t)arg * 100000u;
            break;
        case 10:
            f.fail_state = (arg & 7u) == 7u ? 40u
                                            : arg & 7u; /* also for longer than a ring tries when it ends */
            f.fail_up = (arg >> 3) & 1u;
            f.fail_other = arg >> 4;
            break;
        case 11:
        case 12:
            send_ccm(&in, arg);
            break;
        case 13:
            f.cc_state = arg;
            f.fail_cc = next(&in) & 3u;
            break;
        case 14:
            (void)erps_rt_cc_event(f.rt, f.cc[arg % (2 * RINGS)], next(&in), next(&in));
            break;
        default:
            f.link[arg % PORTS] = (int)(arg >> 6) - 1;
            erps_rt_resync(f.rt);
            break;
        }
        if (op & 0x80)
            continue; /* let some more inputs come together */
        if (erps_rt_process(f.rt) != ERPS_OK)
            abort();
    }
    f.fail_state = f.fail_up = f.fail_other = f.fail_cc = 0;
    f.cc_state = ERPS_CC_PENDING; /* no peer says anything any more */
    for (int i = 0; i < 80; i++) {
        (void)erps_rt_process(f.rt);
        f.now += ERPS_MSEC(110);
    }
    check_hardware();
    check_silence();
    erps_shutdown_t action[RINGS] = { ERPS_SHUTDOWN_KEEP, ERPS_SHUTDOWN_KEEP, ERPS_SHUTDOWN_KEEP };
    uint32_t port[RINGS][2] = { { 0 } };
    for (int r = 0; r < RINGS; r++) {
        if (!f.ring[r])
            continue;
        action[r] = f.ring[r]->config->shutdown;
        port[r][0] = f.ring[r]->config->cfg.port[0].handle;
        port[r][1] = f.ring[r]->config->cfg.port[1].handle;
    }
    f.may_be_open = true; /* checked below */
    if (erps_rt_destroy(f.rt) != ERPS_OK)
        abort();
    for (int i = 0; i < 2 * RINGS; i++)
        if (f.cc[i])
            abort();
    for (int r = 0; r < RINGS; r++)
        if (f.ring[r] ||
            (action[r] == ERPS_SHUTDOWN_BLOCK && !(f.hw[r][port[r][0]] & f.hw[r][port[r][1]] & ERPS_BLOCK_TRAFFIC)))
            abort();
    return 0;
}
