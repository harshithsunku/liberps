/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* Change of the protected VLANs of a running ring in a Linux bridge. The kernel here is an array, and each of
 * its functions can fail. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "harness.h"

#ifdef __linux__
#include "../../src/platform/linux/lnx_vlans.c"

#include <stdarg.h>
#include <stdio.h>

static struct {
    erps_vlans_t vlans[2]; /* of the ports with ifindex 1 and 2 */
    bool out[2];           /* has left the bridge */
    int calls, fail_at;    /* the call with this number fails, and changes only the first VLAN */
    int fail_more;         /* and so many after it */
    bool vanishes;         /* the port is out then */
    bool both_open;        /* a new VLAN was open at both ports, though not at both in the end */
    char log[512];
} kernel;

void lnx_log(lnx_t *l, erps_log_level_t level, const char *fmt, ...)
{
    size_t at = strlen(kernel.log);
    va_list ap;
    (void)l;
    va_start(ap, fmt);
    (void)snprintf(kernel.log + at, sizeof kernel.log - at, "%d ", (int)level);
    at = strlen(kernel.log);
    (void)vsnprintf(kernel.log + at, sizeof kernel.log - at, fmt, ap);
    va_end(ap);
}

static bool fails(void)
{
    int call = ++kernel.calls;
    return kernel.fail_at && call >= kernel.fail_at && call <= kernel.fail_at + kernel.fail_more;
}

int lnx_nl_port_vlans(lnx_t *l, int ifindex, lnx_link_info_t *info)
{
    (void)l;
    if (kernel.out[ifindex - 1])
        return -ENODEV;
    if (fails())
        return -ENOMEM;
    info->vlans = kernel.vlans[ifindex - 1];
    return 0;
}

int lnx_nl_vlan(lnx_t *l, int ifindex, const erps_vlans_t *vlans, bool add)
{
    erps_vlans_t *mine = &kernel.vlans[ifindex - 1];
    const bool fail = !kernel.out[ifindex - 1] && fails();
    (void)l;
    if (fail && kernel.vanishes) {
        memset(mine, 0, sizeof *mine);
        kernel.out[ifindex - 1] = true;
    }
    for (unsigned v = 1; v <= 4094 && !kernel.out[ifindex - 1]; v++) {
        if (!erps_vlans_has(vlans, v))
            continue;
        mine->bits[v / 8] = (uint8_t)(add ? mine->bits[v / 8] | 1u << v % 8 : mine->bits[v / 8] & ~(1u << v % 8));
        if (fail)
            break;
    }
    kernel.both_open = kernel.both_open || (erps_vlans_has(&kernel.vlans[0], 30) && erps_vlans_has(&kernel.vlans[1], 30));
    return kernel.out[ifindex - 1] ? -EOPNOTSUPP : fail ? -ENOMEM : 0;
}

static struct {
    erps_ring_config_t config;
    erps_ring_t ring;
    erps_vlans_t added, removed;
} t;

static void add_all(erps_vlans_t *s, const unsigned *v)
{
    for (; *v; v++)
        erps_vlans_add(s, *v);
}

/* The ring has VLANs 10 and 20; it gets 30 and 40 and loses 20. Somebody else has 1 on both ports, and 30. */
static void begin(erps_shutdown_t shutdown, unsigned block0, unsigned block1)
{
    memset(&kernel, 0, sizeof kernel);
    memset(&t, 0, sizeof t);
    t.config.shutdown = shutdown;
    for (unsigned p = 0; p < 2; p++) {
        t.config.cfg.port[p].handle = p + 1;
        (void)snprintf(t.config.cfg.port[p].name, sizeof t.config.cfg.port[p].name, "eth%u", p);
        add_all(&kernel.vlans[p], (p == 0 ? block0 : block1) ? (const unsigned[]){ 1, 30, 0 }
                                                             : (const unsigned[]){ 1, 30, 10, 20, 0 });
    }
    t.ring.config = &t.config;
    t.ring.block[0] = block0;
    t.ring.block[1] = block1;
    add_all(&t.config.vlans, (const unsigned[]){ 10, 20, 0 });
    add_all(&t.added, (const unsigned[]){ 30, 40, 0 });
    add_all(&t.removed, (const unsigned[]){ 20, 0 });
}

static int change(void)
{
    return lnx_change_vlans(NULL, &t.ring, &t.added, &t.removed);
}

static bool port_has(int p, const unsigned *v)
{
    erps_vlans_t want;
    memset(&want, 0, sizeof want);
    add_all(&want, v);
    return memcmp(&want, &kernel.vlans[p], sizeof want) == 0;
}

#define BLOCKED (ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS)

TEST(lnx_vlans_follow_the_port_state_and_the_shutdown_setting)
{
    begin(ERPS_SHUTDOWN_BLOCK, 0, 0);
    CHECK_EQ(change(), 0);
    CHECK(port_has(0, (const unsigned[]){ 1, 10, 30, 40, 0 }));
    CHECK(port_has(1, (const unsigned[]){ 1, 10, 30, 40, 0 }));

    begin(ERPS_SHUTDOWN_BLOCK, BLOCKED, 0);
    CHECK_EQ(change(), 0);
    CHECK(port_has(0, (const unsigned[]){ 1, 0 }));
    CHECK(port_has(1, (const unsigned[]){ 1, 10, 30, 40, 0 }));

    begin(ERPS_SHUTDOWN_KEEP, 0, BLOCKED);
    CHECK_EQ(change(), 0);
    CHECK(port_has(0, (const unsigned[]){ 1, 10, 20, 30, 40, 0 }));
    CHECK(port_has(1, (const unsigned[]){ 1, 0 }));

    begin(ERPS_SHUTDOWN_FORWARD, 0, BLOCKED);
    CHECK_EQ(change(), 0);
    CHECK(port_has(0, (const unsigned[]){ 1, 10, 20, 30, 40, 0 }));
    CHECK(port_has(1, (const unsigned[]){ 1, 20, 0 }));
}

TEST(lnx_vlans_first_close_then_open)
{
    begin(ERPS_SHUTDOWN_BLOCK, 0, BLOCKED);
    memset(&kernel.vlans, 0, sizeof kernel.vlans);
    erps_vlans_add(&kernel.vlans[1], 30); /* on the blocked port */
    CHECK_EQ(change(), 0);
    CHECK(!kernel.both_open);
}

TEST(lnx_vlans_are_taken_back_after_an_error)
{
    static const unsigned blocks[3][2] = { { 0, 0 }, { BLOCKED, 0 }, { 0, BLOCKED } };
    for (int s = ERPS_SHUTDOWN_BLOCK; s <= ERPS_SHUTDOWN_FORWARD; s++)
        for (int b = 0; b < 3; b++) {
            int fail_at = 1;
            for (; fail_at < 20; fail_at++) {
                begin((erps_shutdown_t)s, blocks[b][0], blocks[b][1]);
                erps_vlans_t before[2];
                memcpy(before, kernel.vlans, sizeof before);
                kernel.fail_at = fail_at;
                if (change() == 0)
                    break;
                CHECK_MEMEQ(before, kernel.vlans, sizeof before);
                CHECK_STREQ(kernel.log, "");
            }
            /* each call has failed once: two that read, two for the new VLANs, two for the old ones */
            CHECK_EQ(fail_at, s == ERPS_SHUTDOWN_KEEP ? 5 : 7);
        }
}

/* Somebody has put VLAN 30 on the blocked port before. Taking the change back must not open it there while
 * the other port still has it. */
TEST(lnx_vlans_are_taken_back_without_a_loop)
{
    for (unsigned blocked = 0; blocked < 2; blocked++)
        for (int more = 0; more < 100; more += 99)
            for (int fail_at = 3; fail_at <= 6; fail_at++) {
                begin(ERPS_SHUTDOWN_BLOCK, blocked == 0 ? BLOCKED : 0, blocked == 1 ? BLOCKED : 0);
                kernel.vlans[1 - blocked].bits[30 / 8] &= (uint8_t)~(1u
                                                                     << 30 % 8); /* only on the blocked one */
                kernel.fail_at = fail_at;
                kernel.fail_more = more;
                if (change() < 0)
                    CHECK(!kernel.both_open);
            }
}

TEST(lnx_vlans_that_cannot_be_taken_back_are_an_error_in_the_log)
{
    begin(ERPS_SHUTDOWN_BLOCK, 0, 0);
    kernel.fail_at = 6;     /* adds 30 and 40 to eth1, stops after 30 */
    kernel.fail_more = 100; /* and so does all that follows */
    CHECK(change() < 0);
    CHECK(strstr(kernel.log, "0 there may be a loop: eth0 still has VLANs that the ring does not protect") != NULL);
}

TEST(lnx_vlans_of_a_port_that_is_not_in_the_bridge)
{
    begin(ERPS_SHUTDOWN_BLOCK, 0, 0);
    memset(&kernel.vlans[1], 0, sizeof kernel.vlans[1]);
    kernel.out[1] = true;
    CHECK_EQ(change(), 0);
    CHECK(port_has(0, (const unsigned[]){ 1, 10, 30, 40, 0 }));
    /* it leaves just now */
    for (int fail_at = 3; fail_at <= 6; fail_at++) {
        begin(ERPS_SHUTDOWN_BLOCK, 0, 0);
        kernel.fail_at = fail_at;
        kernel.vanishes = true;
        CHECK_EQ(change(), 0);
        CHECK(kernel.out[0] != kernel.out[1]);
        CHECK(port_has(kernel.out[0] ? 1 : 0, (const unsigned[]){ 1, 10, 30, 40, 0 }));
    }
    CHECK_STREQ(kernel.log, "");
}
#endif
