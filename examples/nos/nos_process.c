/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * liberps as a process of its own: erps_main() is a complete daemon with options, configuration file, control
 * socket for erpsctl, signals and readiness for systemd. Only the platform table is yours.
 *
 * Run: build/<cc>/nos_process -c examples/nos/nos_process.conf -s /tmp/nos.sock
 *      build/<cc>/erpsctl -s /tmp/nos.sock show erps
 */
#include "demo.h"

/* This process serves switch 1. The others are the neighbours in its ring; in your NOS they are real. */
static bool start_neighbour(struct demo *d, int i)
{
    const erps_ring_config_t ring = demo_ring(d, i);
    erps_rt_t *rt;
    return erps_rt_create(&nos_platform, &d->nos[i], NULL, &rt) == ERPS_OK && erps_rt_start(rt) == ERPS_OK &&
           erps_rt_ring_apply(rt, &ring, 0, NULL, 0) == ERPS_OK;
}

int main(int argc, char **argv)
{
    struct demo d;
    if (!demo_begin(&d, 1, argv))
        return 1;
    int rc = 1;
    if (start_neighbour(&d, 1) && start_neighbour(&d, 2))
        rc = erps_main(argc, argv, &nos_platform, &d.nos[0]); /* in your NOS: all of main() */
    for (int i = 1; i < DEMO_SWITCHES; i++)
        if (d.nos[i].rt)
            (void)erps_rt_destroy(d.nos[i].rt);
    demo_end(&d);
    return rc;
}
