/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * liberps in the event loop of a process that has one: no extra thread. The runtime has one file descriptor.
 * When it is readable, call erps_rt_process(). That includes the timers.
 *
 * Here one loop runs three runtimes, one per switch. Yours has one, next to your own descriptors.
 *
 * Run: build/<cc>/nos_eventloop [off | software | hardware | auto]
 */
#include "demo.h"

#include <poll.h>
#include <stdio.h>
#include <time.h>

static long now_ms(void)
{
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---- integration: the event loop ----------------------------------------------------------------------- */

static void run_loop(void *demo, unsigned ms)
{
    struct demo *d = (struct demo *)demo;
    const long end = now_ms() + (long)ms;
    struct pollfd fds[DEMO_SWITCHES];
    for (int i = 0; i < DEMO_SWITCHES; i++) {
        fds[i].fd = erps_rt_fd(d->nos[i].rt);
        fds[i].events = POLLIN;
    }
    for (long left = (long)ms; left > 0; left = end - now_ms()) {
        if (poll(fds, DEMO_SWITCHES, (int)left) <= 0)
            continue;
        for (int i = 0; i < DEMO_SWITCHES; i++)
            if (fds[i].revents)
                (void)erps_rt_process(d->nos[i].rt);
    }
}

/* On a system without file descriptors: set wakeup() in the platform table; when it is called, or
 * erps_rt_next_deadline() is reached, call erps_rt_process(). */

/* ---- demonstration ------------------------------------------------------------------------------------- */

int main(int argc, char **argv)
{
    struct demo d;
    if (!demo_begin(&d, argc, argv))
        return 2;
    bool ok = true;
    for (int i = 0; i < DEMO_SWITCHES && ok; i++) {
        const erps_ring_config_t ring = demo_ring(&d, i);
        erps_rt_t *rt;
        char why[160] = "";
        ok = erps_rt_create(&nos_platform, &d.nos[i], NULL, &rt) == ERPS_OK &&
             erps_rt_ring_apply(rt, &ring, 0, why, sizeof why) == ERPS_OK;
        if (!ok)
            fprintf(stderr, "cannot start: %s\n", why);
    }
    int rc = ok ? demo_story(&d, run_loop, &d) : 1;
    if (ok)
        (void)erps_rt_exec(d.nos[1].rt, "show erps", demo_print, NULL);
    for (int i = 0; i < DEMO_SWITCHES; i++)
        if (d.nos[i].rt)
            (void)erps_rt_destroy(d.nos[i].rt);
    demo_end(&d);
    return rc;
}
