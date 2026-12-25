/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
#include "demo.h"

#include <stdio.h>
#include <string.h>

bool demo_begin(struct demo *d, int argc, char **argv)
{
    static const erps_cc_mode_t modes[] = { ERPS_CC_OFF, ERPS_CC_SOFTWARE, ERPS_CC_HARDWARE, ERPS_CC_AUTO };
    bool known = argc < 2;
    memset(d, 0, sizeof *d);
    d->mode = ERPS_CC_SOFTWARE;
    for (size_t i = 0; argc == 2 && i < sizeof modes / sizeof modes[0]; i++) {
        if (strcmp(argv[1], erps_cc_mode_str(modes[i])) == 0) {
            d->mode = modes[i];
            known = true;
        }
    }
    if (!known) {
        fprintf(stderr, "usage: %s [off | software | hardware | auto]\n", argv[0]);
        return false;
    }
    for (int i = 0; i < DEMO_SWITCHES; i++) {
        d->nos[i].sw = mock_switch_new((unsigned)i + 1u, true);
        if (!d->nos[i].sw) {
            demo_end(d);
            return false;
        }
    }
    for (int i = 0; i < DEMO_SWITCHES; i++)
        mock_cable(d->nos[i].sw, 2, d->nos[(i + 1) % DEMO_SWITCHES].sw, 1);
    return true;
}

void demo_end(struct demo *d)
{
    for (int i = 0; i < DEMO_SWITCHES; i++)
        mock_switch_free(d->nos[i].sw);
}

erps_ring_config_t demo_ring(const struct demo *d, int i)
{
    erps_ring_config_t c;
    erps_ring_config_init(&c); /* defaults for everything that is not set below */
    c.cfg.ring_id = 1;
    c.cfg.raps_vid = 100;
    (void)snprintf(c.cfg.name, sizeof c.cfg.name, "R1");
    (void)snprintf(c.cfg.port[0].name, sizeof c.cfg.port[0].name, "eth1");
    (void)snprintf(c.cfg.port[1].name, sizeof c.cfg.port[1].name, "eth2");
    erps_vlans_add(&c.vlans, 10); /* protected VLANs */
    erps_vlans_add(&c.vlans, 20);
    if (i == 0) {
        c.cfg.role = ERPS_ROLE_RPL_OWNER; /* blocks the ring protection link while all is well */
        c.cfg.rpl_port = ERPS_PORT0;
    } else if (i == DEMO_SWITCHES - 1) {
        c.cfg.role = ERPS_ROLE_RPL_NEIGHBOUR;
        c.cfg.rpl_port = ERPS_PORT1;
    }
    c.cfg.relaxed_timers = true; /* a real ring waits 5 minutes before it goes back */
    c.cfg.wtr_ms = 300;
    c.cfg.guard_ms = 50;

    c.cc.mode = d->mode;
    for (int p = 0; p < 2; p++) {
        /* one maintenance entity group per cable; eth2 is MEP 1 and eth1 at the other end is MEP 2 */
        char link[8];
        (void)snprintf(link, sizeof link, "LINK%d", p == 0 ? (i + DEMO_SWITCHES - 1) % DEMO_SWITCHES : i);
        (void)erps_meg_id_icc(link, c.cc.port[p].meg_id);
        c.cc.port[p].mep = p == 0 ? 2 : 1;
        c.cc.port[p].peer = p == 0 ? 1 : 2;
        c.cc.port[p].interval = ERPS_CC_100MS;
    }
    c.enabled = true;
    return c;
}

/* ---- the story ----------------------------------------------------------------------------------------- */

static bool all_idle(struct demo *d)
{
    for (int i = 0; i < DEMO_SWITCHES; i++) {
        erps_ring_status_t s;
        if (erps_rt_ring_status(d->nos[i].rt, "R1", &s) != ERPS_OK || !s.running ||
            s.status.state != ERPS_STATE_IDLE)
            return false;
    }
    return true;
}

static bool all_connected(struct demo *d)
{
    return mock_reaches(d->nos[0].sw, d->nos[1].sw, 10) && mock_reaches(d->nos[1].sw, d->nos[2].sw, 10) &&
           mock_reaches(d->nos[2].sw, d->nos[0].sw, 10);
}

static bool wait_for(struct demo *d, const char *what, bool (*done)(struct demo *d),
                     void (*run)(void *ctx, unsigned ms), void *ctx)
{
    unsigned ms = 0;
    for (; !done(d); ms += 5) {
        if (ms > 20000) {
            printf("%-38s not after 20 s\n", what);
            return false;
        }
        run(ctx, 5);
        if (mock_loops(d->nos[0].sw, 10)) {
            printf("%-38s there is a loop\n", what);
            return false;
        }
    }
    printf("%-38s %4u ms\n", what, ms);
    return true;
}

int demo_story(struct demo *d, void (*run)(void *ctx, unsigned ms), void *ctx)
{
    mock_switch_t *second = d->nos[1].sw;
    if (!wait_for(d, "start, until Idle:", all_idle, run, ctx) || !all_connected(d))
        return 1;
    mock_cable_pull(second, 1);
    if (!wait_for(d, "cable 1-2 pulled out, traffic back:", all_connected, run, ctx))
        return 1;
    mock_cable_plug(second, 1);
    if (!wait_for(d, "cable back, until Idle:", all_idle, run, ctx) || !all_connected(d))
        return 1;
    if (d->mode == ERPS_CC_OFF)
        return 0; /* nobody would notice the next failure */
    mock_cable_silent(second, 2, true);
    if (!wait_for(d, "cable 2-3 loses all, traffic back:", all_connected, run, ctx))
        return 1;
    mock_cable_silent(second, 2, false);
    return wait_for(d, "cable works again, until Idle:", all_idle, run, ctx) && all_connected(d) ? 0 : 1;
}

void demo_print(void *ctx, const char *text)
{
    (void)ctx;
    fputs(text, stdout);
}
