/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * liberps in a thread of its own, inside a process that exists already. The library makes the thread; it
 * receives, sends, runs the timers and the state machines. Everything else may be called from any thread.
 *
 * Run: build/<cc>/nos_thread [off | software | hardware | auto]
 */
#include "demo.h"

#include <stdio.h>
#include <time.h>

/* ---- integration: this is all ------------------------------------------------------------------------- */

static bool start_erps(struct nos *n, const erps_ring_config_t *ring)
{
    erps_rt_t *rt;
    char why[160] = "";
    if (erps_rt_create(&nos_platform, n, NULL, &rt) != ERPS_OK)
        return false;
    if (erps_rt_start(rt) == ERPS_OK && erps_rt_ring_apply(rt, ring, 0, why, sizeof why) == ERPS_OK)
        return true;
    fprintf(stderr, "cannot start: %s\n", why[0] ? why : "no thread");
    (void)erps_rt_destroy(rt);
    n->rt = NULL;
    return false;
}

static void stop_erps(struct nos *n)
{
    if (n->rt)
        (void)erps_rt_destroy(n->rt); /* ends its thread too */
}

/* ---- demonstration ------------------------------------------------------------------------------------- */

static void just_wait(void *ctx, unsigned ms)
{
    const struct timespec t = { ms / 1000u, (long)(ms % 1000u) * 1000000 };
    (void)ctx;
    (void)nanosleep(&t, NULL);
}

int main(int argc, char **argv)
{
    struct demo d;
    if (!demo_begin(&d, argc, argv))
        return 2;
    bool ok = true;
    for (int i = 0; i < DEMO_SWITCHES && ok; i++) {
        const erps_ring_config_t ring = demo_ring(&d, i);
        ok = start_erps(&d.nos[i], &ring);
    }
    int rc = ok ? demo_story(&d, just_wait, NULL) : 1;
    if (ok) {
        (void)erps_rt_exec(d.nos[1].rt, "show erps", demo_print, NULL);
        (void)erps_rt_exec(d.nos[1].rt, "show erps continuity-check", demo_print, NULL);
    }
    for (int i = 0; i < DEMO_SWITCHES; i++)
        stop_erps(&d.nos[i]);
    demo_end(&d);
    return rc;
}
