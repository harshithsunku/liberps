/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* The Linux platform and changes that others make to its interfaces. The kernel here is one interface and a
 * socket with link events. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "harness.h"

#ifdef __linux__
/* test_lnx_vlans.c has functions with these names too */
#define lnx_log w_log
#define lnx_nl_vlan w_vlan
#define lnx_nl_port_vlans w_port_vlans
#define lnx_change_vlans w_change_vlans
#define erps_rt_resync w_resync
#include "../../src/platform/linux/lnx.c"
#include "../../src/platform/linux/lnx_watch.c"

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

static struct {
    int link_rc, master; /* of the interface with ifindex 1 */
    unsigned opened, blocked, news, resyncs;
} kernel;

void erps_rt_resync(erps_rt_t *rt)
{
    (void)rt;
    kernel.resyncs++;
}

int lnx_nl_open(lnx_t *l)
{
    (void)l;
    return -ENOSYS;
}

void lnx_nl_close(lnx_t *l)
{
    (void)l;
}

int lnx_nl_get_link(lnx_t *l, int ifindex, lnx_link_info_t *info)
{
    (void)l;
    memset(info, 0, sizeof *info);
    info->ifindex = ifindex;
    info->master = kernel.master;
    return kernel.link_rc;
}

bool lnx_nl_link_up(unsigned flags)
{
    (void)flags;
    return true;
}

int lnx_nl_bridge_filtering(lnx_t *l, int master)
{
    (void)l, (void)master;
    return 0;
}

int lnx_nl_vlan(lnx_t *l, int ifindex, const erps_vlans_t *vlans, bool add)
{
    (void)l, (void)ifindex, (void)vlans;
    kernel.opened += add;
    kernel.blocked += !add;
    return 0;
}

int lnx_nl_port_vlans(lnx_t *l, int ifindex, lnx_link_info_t *info)
{
    (void)l, (void)ifindex, (void)info;
    return -ENODEV;
}

int lnx_nl_flush(lnx_t *l, const erps_ring_config_t *ring)
{
    (void)l, (void)ring;
    return 0;
}

int lnx_nl_receive(int fd, bool nonblock, uint8_t **data, size_t *length, struct sockaddr_nl *sender)
{
    enum { ROOM = 256 };
    uint8_t *buf = malloc(ROOM);
    memset(sender, 0, sizeof *sender);
    ssize_t n = buf ? recv(fd, buf, ROOM, nonblock ? MSG_DONTWAIT : 0) : -1;
    if (n < 0) {
        free(buf);
        return -EAGAIN;
    }
    *data = buf;
    *length = (size_t)n;
    return 0;
}

size_t lnx_nl_step(const struct nlmsghdr *m, size_t remain)
{
    return m->nlmsg_len <= remain ? m->nlmsg_len : 0;
}

int lnx_nl_parse_link(const struct nlmsghdr *m, lnx_link_info_t *info)
{
    (void)m;
    memset(info, 0, sizeof *info);
    info->ifindex = 9;
    return 0;
}

int lnx_port_ref(lnx_t *l, int ifindex, int bridge)
{
    (void)l, (void)ifindex, (void)bridge;
    return 0;
}

lnx_port_t *lnx_port_find(const lnx_t *l, int ifindex)
{
    lnx_port_t *p = l->ports;
    while (p && p->ifindex != ifindex)
        p = p->next;
    return p;
}

void lnx_port_unref(lnx_t *l, int ifindex)
{
    (void)l, (void)ifindex;
}

int lnx_port_tx(lnx_t *l, int ifindex, const uint8_t *frame, size_t len)
{
    (void)l, (void)ifindex, (void)frame, (void)len;
    return 0;
}

int lnx_port_receive_ccm(lnx_t *l, int ifindex)
{
    (void)l, (void)ifindex;
    return 0;
}

bool lnx_port_keeps_ccm(lnx_t *l, int ifindex, const char *name, uint16_t vid, char *err, size_t errlen)
{
    (void)l, (void)ifindex, (void)name, (void)vid, (void)err, (void)errlen;
    return true;
}

int lnx_change_vlans(lnx_t *l, const erps_ring_t *ring, const erps_vlans_t *added,
                     const erps_vlans_t *removed)
{
    (void)l, (void)ring, (void)added, (void)removed;
    return 0;
}

int lnx_cfm_create(void *ctx, const erps_cc_session_t *s)
{
    (void)ctx, (void)s;
    return -ENOSYS;
}

void lnx_cfm_delete(void *ctx, uint32_t id)
{
    (void)ctx, (void)id;
}

int lnx_cfm_set_rdi(void *ctx, uint32_t id, bool rdi)
{
    (void)ctx, (void)id, (void)rdi;
    return 0;
}

int lnx_cfm_get(void *ctx, uint32_t id, unsigned *state)
{
    (void)ctx, (void)id, (void)state;
    return -ENOSYS;
}

void lnx_cfm_port_is_back(lnx_t *l, int ifindex)
{
    (void)l, (void)ifindex;
}

void lnx_cfm_news(lnx_t *l)
{
    (void)l;
    kernel.news++;
}

/* One round reads a limited number of events. If the socket is empty then, nothing calls again. */
TEST(lnx_watch_acts_when_the_last_event_is_read)
{
    static const unsigned events[] = { 1, 63, 64, 65, 128, 129 };
    struct {
        struct nlmsghdr h;
        struct ifinfomsg i;
    } m;
    memset(&m, 0, sizeof m);
    m.h.nlmsg_len = sizeof m;
    m.h.nlmsg_type = RTM_NEWLINK;
    m.i.ifi_family = AF_BRIDGE;
    lnx_t *l = lnx_create();
    int s[2];
    REQUIRE(l && socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0, s) == 0);
    for (size_t i = 0; i < sizeof events / sizeof events[0]; i++) {
        struct pollfd p = { .fd = s[0], .events = POLLIN };
        memset(&kernel, 0, sizeof kernel);
        for (unsigned sent = 0; sent < events[i]; sent++)
            REQUIRE(send(s[1], &m, sizeof m, 0) == (ssize_t)sizeof m);
        while (poll(&p, 1, 0) > 0) {  /* as the runtime does it */
            CHECK_EQ(kernel.news, 0); /* not while there are more: what is read then is newer than they are */
            lnx_watch_events(l, s[0], ERPS_FD_READ);
        }
        CHECK_EQ(kernel.news, 1);
        CHECK(!l->ccm_news);
    }
    close(s[0]);
    close(s[1]);
    lnx_destroy(l);
}

/* "Out" may only mean that events were lost. A ring that ends with shutdown-action forward opens its ports
 * now or never. */
TEST(lnx_opens_a_port_that_was_only_maybe_out)
{
    lnx_port_t port = { .ifindex = 1, .bridge = 5, .out = true };
    erps_ring_config_t *config = calloc(1, sizeof *config);
    REQUIRE(config);
    const erps_ring_t ring = { .config = config };
    lnx_t *l = lnx_create();
    REQUIRE(l);
    l->ports = &port;

    memset(&kernel, 0, sizeof kernel);
    kernel.master = 5;
    CHECK_EQ(lnx_platform.set_port_state(l, &ring, 1, 0), 0);
    CHECK_EQ(kernel.opened, 1);
    CHECK(port.out); /* the resync still looks at it */

    kernel.opened = 0;
    kernel.master = 6; /* the VLANs of another bridge are not ours */
    CHECK_EQ(lnx_platform.set_port_state(l, &ring, 1, 0), 0);
    kernel.master = 0;
    CHECK_EQ(lnx_platform.set_port_state(l, &ring, 1, 0), 0);
    kernel.link_rc = -ENODEV;
    CHECK_EQ(lnx_platform.set_port_state(l, &ring, 1, 0), 0);
    CHECK_EQ(kernel.opened, 0);
    kernel.link_rc = -ENOMEM; /* unknown: the caller tries again */
    CHECK(lnx_platform.set_port_state(l, &ring, 1, 0) != 0);
    CHECK_EQ(kernel.opened, 0);

    CHECK_EQ(lnx_platform.set_port_state(l, &ring, 1, ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS), 0);
    CHECK_EQ(kernel.blocked, 1);
    lnx_destroy(l);
    free(config);
}
#endif
