/* SPDX-License-Identifier: Apache-2.0 */
#include "lnx_priv.h"

#include <arpa/inet.h>
#include <errno.h>
#include <linux/filter.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <linux/pkt_sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* The first five destination octets are 01:19:a7:00:00. */
static struct sock_filter raps_filter[] = {
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, 0),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0x0119a700u, 0, 3),
    BPF_STMT(BPF_LD | BPF_B | BPF_ABS, 4),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, 0xffffffffu),
    BPF_STMT(BPF_RET | BPF_K, 0)
};

/* The same, or type 0x8902 with OpCode 1: CCM. The kernel has taken out the VLAN tag before. */
static struct sock_filter raps_ccm_filter[] = {
    BPF_STMT(BPF_LD | BPF_H | BPF_ABS, 12), BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0x8902u, 0, 2),
    BPF_STMT(BPF_LD | BPF_B | BPF_ABS, 15), BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 1, 4, 0),
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, 0),  BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0x0119a700u, 0, 3),
    BPF_STMT(BPF_LD | BPF_B | BPF_ABS, 4),  BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, 0xffffffffu), BPF_STMT(BPF_RET | BPF_K, 0)
};

static int use_filter(int fd, struct sock_filter *filter, size_t instructions)
{
    struct sock_fprog prog = { .len = (unsigned short)instructions, .filter = filter };
    return setsockopt(fd, SOL_SOCKET, SO_ATTACH_FILTER, &prog, sizeof prog);
}

lnx_port_t *lnx_port_find(const lnx_t *l, int ifindex)
{
    lnx_port_t *p = l->ports;
    while (p && p->ifindex != ifindex)
        p = p->next;
    return p;
}

static void port_read(void *ctx, int fd, unsigned events);

int lnx_port_ref(lnx_t *l, int ifindex, int bridge)
{
    lnx_port_t *p = lnx_port_find(l, ifindex);
    if (p) {
        if (p->bridge != bridge) {
            p->bridge = bridge;
            p->out = true;
            /* The other rings on it do not know that it has moved, and may have been checked a moment too
             * early. The event that is still to come will look like old news. */
            for (lnx_ring_t *r = l->rings; r; r = r->next)
                r->checked = l->checks - 1u;
            l->check = true;
        }
        p->refs++;
        return 0;
    }
    p = calloc(1, sizeof *p);
    if (!p)
        return -ENOMEM;
    p->lnx = l;
    p->fd = -1;
    p->ifindex = ifindex;
    p->bridge = bridge;
    /* Protocol 0: the socket receives nothing until bind() below. Created with ETH_P_ALL it
     * would queue frames from every interface before the bind and filter take effect, and
     * those would be attributed to this ring port. */
    p->fd = socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (p->fd < 0)
        goto fail;
    int one = 1;
    if (setsockopt(p->fd, SOL_PACKET, PACKET_AUXDATA, &one, sizeof one) < 0)
        goto fail;
    /* Older kernels may lack this option. The receive path also checks pkttype. */
    if (setsockopt(p->fd, SOL_PACKET, PACKET_IGNORE_OUTGOING, &one, sizeof one) < 0 &&
        errno != ENOPROTOOPT && errno != EINVAL)
        goto fail;
    if (use_filter(p->fd, raps_filter, sizeof raps_filter / sizeof raps_filter[0]) < 0)
        goto fail;
    /* Before other traffic, if the queue of the interface knows priorities. It works without, too. */
    int control = TC_PRIO_CONTROL;
    (void)setsockopt(p->fd, SOL_SOCKET, SO_PRIORITY, &control, sizeof control);
    struct sockaddr_ll addr;
    memset(&addr, 0, sizeof addr);
    addr.sll_family = AF_PACKET;
    addr.sll_protocol = htons(ETH_P_ALL);
    addr.sll_ifindex = ifindex;
    if (bind(p->fd, (const struct sockaddr *)&addr, sizeof addr) < 0)
        goto fail;
    errno = ENOMEM;
    if (erps_rt_fd_add(l->rt, p->fd, ERPS_FD_READ, port_read, p) != ERPS_OK)
        goto fail;
    p->refs = 1;
    p->next = l->ports;
    l->ports = p;
    return 0;
fail: {
    int saved = errno;
    if (p->fd >= 0)
        close(p->fd);
    free(p);
    return -saved;
}
}

void lnx_port_unref(lnx_t *l, int ifindex)
{
    lnx_port_t *p = lnx_port_find(l, ifindex);
    if (!p || --p->refs)
        return;
    lnx_port_t **pp = &l->ports;
    while (*pp && *pp != p)
        pp = &(*pp)->next;
    if (*pp)
        *pp = p->next;
    (void)erps_rt_fd_del(l->rt, p->fd);
    if (close(p->fd) < 0)
        lnx_log(l, ERPS_LOG_WARN, "close packet socket: %s", strerror(errno));
    free(p);
}

int lnx_port_receive_ccm(lnx_t *l, int ifindex)
{
    lnx_port_t *p = lnx_port_find(l, ifindex);
    if (!p)
        return -ENODEV;
    if (!p->ccm && use_filter(p->fd, raps_ccm_filter, sizeof raps_ccm_filter / sizeof raps_ccm_filter[0]) < 0)
        return -errno;
    p->ccm = true;
    return 0;
}

bool lnx_port_keeps_ccm(lnx_t *l, int ifindex, const char *name, uint16_t vid, char *err, size_t errlen)
{
    lnx_link_info_t now;
    int rc = lnx_nl_port_vlans(l, ifindex, &now);
    if (rc < 0) {
        snprintf(err, errlen, "VLANs of %s: %s", name, strerror(-rc));
        return false;
    }
    unsigned found = vid ? (erps_vlans_has(&now.vlans, vid) ? vid : 0u) : now.pvid;
    if (!found)
        return true;
    snprintf(err, errlen,
             "the bridge would forward the CCM that arrive on %s, since the port is in VLAN %u%s: "
             "bridge vlan del dev %s vid %u",
             name, found, vid ? "" : " (PVID)", name, found);
    return false;
}

int lnx_port_tx(lnx_t *l, int ifindex, const uint8_t *frame, size_t len)
{
    const lnx_port_t *p = lnx_port_find(l, ifindex);
    if (!p || len < 14)
        return -EINVAL;
    struct sockaddr_ll addr;
    memset(&addr, 0, sizeof addr);
    addr.sll_family = AF_PACKET;
    memcpy(&addr.sll_protocol, frame + 12, 2); /* both in network byte order */
    addr.sll_ifindex = p->ifindex;
    addr.sll_halen = ETH_ALEN;
    memcpy(addr.sll_addr, frame, ETH_ALEN);
    ssize_t n;
    do {
        n = sendto(p->fd, frame, len, 0, (const struct sockaddr *)&addr, sizeof addr);
    } while (n < 0 && errno == EINTR);
    return n < 0 ? -errno : (size_t)n != len ? -EIO : 0;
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

static void port_read(void *ctx, int fd, unsigned events)
{
    const lnx_port_t *p = ctx;
    lnx_t *l = p->lnx;
    (void)events;
    for (unsigned count = 0; count < 64; count++) {
        uint8_t frame[4096 + 4];
        char control[CMSG_SPACE(sizeof(struct tpacket_auxdata))];
        struct sockaddr_ll from;
        struct iovec iov = { .iov_base = frame, .iov_len = sizeof frame - 4 };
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
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            if (errno == EINTR) {
                count--;
                continue;
            }
            /* Reported once when the link fails or the interface goes, which is handled there. */
            lnx_log(l, errno == ENETDOWN || errno == ENODEV ? ERPS_LOG_DEBUG : ERPS_LOG_ERR,
                    "packet receive ifindex %d: %s", p->ifindex, strerror(errno));
            return;
        }
        if ((msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) || n < 14 ||
            from.sll_pkttype == PACKET_OUTGOING)
            continue;
        size_t len = (size_t)n;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level != SOL_PACKET || c->cmsg_type != PACKET_AUXDATA ||
                c->cmsg_len < CMSG_LEN(sizeof(struct tpacket_auxdata)))
                continue;
            struct tpacket_auxdata aux;
            memcpy(&aux, CMSG_DATA(c), sizeof aux);
            if (aux.tp_status & TP_STATUS_VLAN_VALID)
                len = restore_vlan_tag(frame, len,
                                       (aux.tp_status & TP_STATUS_VLAN_TPID_VALID)
                                           ? aux.tp_vlan_tpid
                                           : ETH_P_8021Q,
                                       aux.tp_vlan_tci);
            break;
        }
        (void)erps_rt_rx(l->rt, (uint32_t)p->ifindex, frame, len);
    }
}
