/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
#include "lnx_packet.h"

#include <arpa/inet.h>
#include <errno.h>
#include <linux/filter.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <linux/pkt_sched.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int lnx_packet_filter(int fd, struct sock_filter *filter, size_t instructions)
{
    struct sock_fprog prog = { .len = (unsigned short)instructions, .filter = filter };
    return setsockopt(fd, SOL_SOCKET, SO_ATTACH_FILTER, &prog, sizeof prog) < 0 ? -errno : 0;
}

static int set_up(int fd, int ifindex, struct sock_filter *filter, size_t instructions)
{
    int one = 1, control = TC_PRIO_CONTROL;
    if (setsockopt(fd, SOL_PACKET, PACKET_AUXDATA, &one, sizeof one) < 0)
        return -errno;
    /* Older kernels may lack this option. lnx_packet_read() also checks pkttype. */
    if (setsockopt(fd, SOL_PACKET, PACKET_IGNORE_OUTGOING, &one, sizeof one) < 0 && errno != ENOPROTOOPT &&
        errno != EINVAL)
        return -errno;
    /* Before other traffic, if the queue of the interface knows priorities. It works without, too. */
    (void)setsockopt(fd, SOL_SOCKET, SO_PRIORITY, &control, sizeof control);
    int rc = filter ? lnx_packet_filter(fd, filter, instructions) : 0;
    if (rc < 0)
        return rc;
    struct sockaddr_ll addr;
    memset(&addr, 0, sizeof addr);
    addr.sll_family = AF_PACKET;
    addr.sll_protocol = htons(ETH_P_ALL);
    addr.sll_ifindex = ifindex;
    return bind(fd, (const struct sockaddr *)&addr, sizeof addr) < 0 ? -errno : 0;
}

int lnx_packet_open(int ifindex, struct sock_filter *filter, size_t instructions)
{
    /* Protocol 0: the socket receives nothing until bind(). Created with ETH_P_ALL it would queue frames from
     * every interface before the bind and filter take effect, and those would be attributed to this port. */
    int fd = socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -errno;
    int rc = set_up(fd, ifindex, filter, instructions);
    if (rc < 0) {
        close(fd);
        return rc;
    }
    return fd;
}

/* The kernel takes the outermost VLAN tag out of the frame and reports it separately. Put it back,
 * also in front of another tag: the outermost tag says to which VLAN the frame belongs. The buffer
 * needs room for 4 more octets; returns the new length. */
static size_t restore_vlan_tag(uint8_t *frame, size_t len, uint16_t tpid, uint16_t tci)
{
    memmove(frame + 16, frame + 12, len - 12);
    frame[12] = (uint8_t)(tpid >> 8);
    frame[13] = (uint8_t)tpid;
    frame[14] = (uint8_t)(tci >> 8);
    frame[15] = (uint8_t)tci;
    return len + 4;
}

ssize_t lnx_packet_read(int fd, uint8_t *frame, size_t size)
{
    _Alignas(struct cmsghdr) char control[CMSG_SPACE(sizeof(struct tpacket_auxdata))];
    struct sockaddr_ll from;
    struct iovec iov = { .iov_base = frame, .iov_len = size - 4 };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    memset(&from, 0, sizeof from);
    msg.msg_name = &from;
    msg.msg_namelen = sizeof from;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    ssize_t n = recvmsg(fd, &msg, MSG_DONTWAIT);
    if (n < 0)
        return errno == EINTR ? 0 : -errno;
    if ((msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) || n < 14 || from.sll_pkttype == PACKET_OUTGOING)
        return 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        struct tpacket_auxdata aux;
        if (c->cmsg_level != SOL_PACKET || c->cmsg_type != PACKET_AUXDATA ||
            c->cmsg_len < CMSG_LEN(sizeof aux))
            continue;
        memcpy(&aux, CMSG_DATA(c), sizeof aux);
        if (aux.tp_status & TP_STATUS_VLAN_VALID)
            return (ssize_t)restore_vlan_tag(frame, (size_t)n,
                                             (aux.tp_status & TP_STATUS_VLAN_TPID_VALID) ? aux.tp_vlan_tpid
                                                                                         : ETH_P_8021Q,
                                             aux.tp_vlan_tci);
        break;
    }
    return n;
}

int lnx_packet_send(int fd, int ifindex, const uint8_t *frame, size_t len)
{
    struct sockaddr_ll addr;
    if (len < 14)
        return -EINVAL;
    memset(&addr, 0, sizeof addr);
    addr.sll_family = AF_PACKET;
    memcpy(&addr.sll_protocol, frame + 12, 2); /* both in network byte order */
    addr.sll_ifindex = ifindex;
    addr.sll_halen = ETH_ALEN;
    memcpy(addr.sll_addr, frame, ETH_ALEN);
    ssize_t n;
    do {
        n = sendto(fd, frame, len, 0, (const struct sockaddr *)&addr, sizeof addr);
    } while (n < 0 && errno == EINTR);
    return n < 0 ? -errno : (size_t)n != len ? -EIO : 0;
}
