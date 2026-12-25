/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The runtime under any order of frames, link changes, configuration changes, delays and failures of the
 * switch. Besides "no crash", at every step:
 *   - a ring port opens only while the hardware has confirmed every block that the ring wants
 *   - when failures end, the hardware soon has what the ring wants
 *   - a ring that has ended with the setting "block" leaves both ports blocked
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
    unsigned fail_state, fail_up, fail_other; /* the next calls */
    unsigned hw[RINGS][PORTS];                /* ERPS_BLOCK_* in the hardware */
    const erps_ring_t *ring[RINGS];           /* running */
    int link[PORTS];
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

/* The hardware has what the rings want, and never two open ports where the ring wants one blocked. */
static void check_hardware(void)
{
    for (int r = 0; r < RINGS; r++)
        for (int i = 0; f.ring[r] && i < 2; i++)
            if (f.hw[r][f.ring[r]->config->cfg.port[i].handle] != f.ring[r]->block[i])
                abort();
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const erps_platform_t p = { .abi = ERPS_PLATFORM_ABI, .tx = f_tx, .set_port_state = f_state,
                                       .flush_fdb = f_flush, .ring_up = f_up, .ring_down = f_down,
                                       .port_link = f_link, .notify = f_notify, .log = f_log, .now = f_now };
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
        switch (op % 12) {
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
            (void)erps_rt_ring_apply(f.rt, &c, (arg >> 4) & 3u, NULL, 0);
            break;
        case 6:
            (void)erps_rt_ring_delete(f.rt, name);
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
            f.fail_state = arg & 7u;
            f.fail_up = (arg >> 3) & 1u;
            f.fail_other = arg >> 4;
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
    f.fail_state = f.fail_up = f.fail_other = 0;
    for (int i = 0; i < 4; i++) {
        (void)erps_rt_process(f.rt);
        f.now += ERPS_MSEC(110);
    }
    check_hardware();
    erps_shutdown_t action[RINGS] = { ERPS_SHUTDOWN_KEEP, ERPS_SHUTDOWN_KEEP, ERPS_SHUTDOWN_KEEP };
    uint32_t port[RINGS][2] = { { 0 } };
    for (int r = 0; r < RINGS; r++) {
        if (!f.ring[r])
            continue;
        action[r] = f.ring[r]->config->shutdown;
        port[r][0] = f.ring[r]->config->cfg.port[0].handle;
        port[r][1] = f.ring[r]->config->cfg.port[1].handle;
    }
    if (erps_rt_destroy(f.rt) != ERPS_OK)
        abort();
    for (int r = 0; r < RINGS; r++)
        if (f.ring[r] ||
            (action[r] == ERPS_SHUTDOWN_BLOCK && !(f.hw[r][port[r][0]] & f.hw[r][port[r][1]] & ERPS_BLOCK_TRAFFIC)))
            abort();
    return 0;
}
