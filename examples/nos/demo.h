/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What the examples have in common, apart from liberps: three switches in a ring, and a story in which cables
 * break. Port eth2 of each switch leads to eth1 of the next one. The cable between switch 3 and switch 1 is
 * the ring protection link.
 */
#ifndef DEMO_H
#define DEMO_H

#include "nos_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DEMO_SWITCHES 3

struct demo {
    struct nos nos[DEMO_SWITCHES]; /* the program connects each to a runtime */
    erps_cc_mode_t mode;           /* continuity check: argument of the program, else software */
};

/* Create the switches and connect them. false: wrong arguments, or no memory. */
bool demo_begin(struct demo *d, int argc, char **argv);
void demo_end(struct demo *d);

/* The configuration of the ring for switch 0, 1 or 2. */
erps_ring_config_t demo_ring(const struct demo *d, int i);

/* Break and repair cables; the hosts in VLAN 10 must reach each other all the time, except for a moment, and
 * there must never be a loop. run() lets some time pass. Returns the exit code of the program. */
int demo_story(struct demo *d, void (*run)(void *ctx, unsigned ms), void *ctx);

/* For erps_rt_exec(). */
void demo_print(void *ctx, const char *text);

#ifdef __cplusplus
}
#endif

#endif
