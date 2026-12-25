/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * if:<interface>: a real or virtual network interface, all frames. It must not be in a bridge, and nobody
 * else should use it. Receive offload would glue frames together: "ethtool -K <interface> gro off lro off".
 */
#include "../linux/lnx_packet.h"
#include "node.h"

#include <errno.h>
#include <linux/if_packet.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int get_flags(const struct node_port *p, struct ifreq *r)
{
    memset(r, 0, sizeof *r);
    if (!if_indextoname((unsigned)p->ifindex, r->ifr_name) || ioctl(p->fd, SIOCGIFFLAGS, r) < 0)
        return -errno;
    return 0;
}

static void check(struct node_port *p)
{
    struct ifreq r;
    node_port_link(p, get_flags(p, &r) == 0 && (r.ifr_flags & IFF_UP) && (r.ifr_flags & IFF_RUNNING));
}

/* Any link message: look at the interface. Which one it was about, and whether some were lost, does not
 * matter. */
static void link_event(void *port, int fd, unsigned events)
{
    char buf[8192];
    (void)events;
    while (recv(fd, buf, sizeof buf, MSG_DONTWAIT) >= 0 || errno == ENOBUFS || errno == EINTR)
        ;
    check(port);
}

static int open_events(void)
{
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_ROUTE);
    struct sockaddr_nl local;
    memset(&local, 0, sizeof local);
    local.nl_family = AF_NETLINK;
    local.nl_groups = RTMGRP_LINK;
    if (fd >= 0 && bind(fd, (const struct sockaddr *)&local, sizeof local) < 0) {
        close(fd);
        fd = -1;
    }
    return fd;
}

static int packet_open(struct node_port *p, const char *spec, char *err, size_t errlen)
{
    struct ifreq r;
    struct packet_mreq all;
    p->ifindex = (int)if_nametoindex(spec);
    p->fd = p->ifindex ? lnx_packet_open(p->ifindex, NULL, 0) : -ENODEV;
    if (p->fd < 0) {
        snprintf(err, errlen, "%s: %s", spec, strerror(-p->fd));
        return -1;
    }
    /* receive frames for all addresses, like a switch, until the socket is closed */
    memset(&all, 0, sizeof all);
    all.mr_ifindex = p->ifindex;
    all.mr_type = PACKET_MR_PROMISC;
    memset(&r, 0, sizeof r);
    if (setsockopt(p->fd, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &all, sizeof all) < 0 ||
        !if_indextoname((unsigned)p->ifindex, r.ifr_name) || ioctl(p->fd, SIOCGIFHWADDR, &r) < 0 ||
        (p->event_fd = open_events()) < 0) {
        snprintf(err, errlen, "%s: %s", spec, strerror(errno));
        return -1;
    }
    if (erps_rt_fd_add(p->node->rt, p->event_fd, ERPS_FD_READ, link_event, p) != ERPS_OK)
        return -1;
    memcpy(p->mac, r.ifr_hwaddr.sa_data, 6);
    check(p);
    return 0;
}

static int packet_send(struct node_port *p, const uint8_t *frame, size_t len)
{
    int rc = lnx_packet_send(p->fd, p->ifindex, frame, len);
    /* without a link the frame is lost */
    return rc == -ENETDOWN || rc == -ENXIO || rc == -ENOBUFS || rc == -ENODEV || rc == -EAGAIN ? 0 : rc;
}

static void packet_read(void *port, int fd, unsigned events)
{
    static uint8_t frame[NODE_FRAME];
    struct node_port *p = port;
    (void)events;
    for (unsigned count = 0; count < 64; count++) {
        ssize_t n = lnx_packet_read(fd, frame, sizeof frame);
        if (n < 0)
            return;
        if (n > 0)
            node_port_receive(p, frame, (size_t)n);
    }
}

/* Switch the interface off: with most hardware the other side loses its link too. */
static void packet_cut(struct node_port *p)
{
    struct ifreq r;
    int rc = get_flags(p, &r);
    if (rc == 0) {
        r.ifr_flags = (short)(atomic_load(&p->cut) ? r.ifr_flags & ~IFF_UP : r.ifr_flags | IFF_UP);
        rc = ioctl(p->fd, SIOCSIFFLAGS, &r) < 0 ? -errno : 0;
    }
    if (rc < 0)
        node_log(p->node, ERPS_LOG_WARN, "%s: cannot switch the interface: %s", p->name, strerror(-rc));
    check(p);
}

const struct node_link node_link_packet = { "if:", packet_open, packet_send, packet_read, packet_cut, NULL };
