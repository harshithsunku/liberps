/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The first thing to run after you have written your platform functions: connect two ports of your switch
 * with one cable, and the library finds out whether they do what it needs. No second switch, no ring.
 *
 * With erps_main() the same is built in: --self-test eth1,eth2
 */
#include "nos_platform.h"

#include <stdio.h>

static void print(void *ctx, const char *text)
{
    (void)ctx;
    (void)fputs(text, stdout);
}

int main(void)
{
    const erps_self_test_t test = {
        .port0 = "eth1", .port1 = "eth2", .raps_vid = 100, .vlan = 10, .interval = ERPS_CC_100MS
    };
    struct nos nos = { mock_switch_new(1, true), NULL }; /* yours: the SDK */
    erps_rt_t *rt;
    if (!nos.sw)
        return 1;
    mock_cable(nos.sw, 1, nos.sw, 2); /* yours: a real one */

    int failed = -1;
    if (erps_rt_create(&nos_platform, &nos, NULL, &rt) == ERPS_OK) {
        failed = erps_rt_self_test(rt, &test, print, NULL);
        (void)erps_rt_destroy(rt);
    }
    mock_switch_free(nos.sw);
    (void)printf("%s\n", failed == 0 ? "passed" : "failed");
    return failed != 0;
}
