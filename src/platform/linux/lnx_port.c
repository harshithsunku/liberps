/* SPDX-License-Identifier: Apache-2.0 */
#include "lnx_packet.h"
#include "lnx_priv.h"

#include <errno.h>
#include <linux/filter.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define COUNT(array) (sizeof(array) / sizeof(array)[0])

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
    p->ifindex = ifindex;
    p->bridge = bridge;
    int rc = lnx_packet_open(ifindex, raps_filter, COUNT(raps_filter));
    if (rc >= 0) {
        p->fd = rc;
        rc = erps_rt_fd_add(l->rt, p->fd, ERPS_FD_READ, port_read, p) == ERPS_OK ? 0 : -ENOMEM;
        if (rc < 0)
            close(p->fd);
    }
    if (rc < 0) {
        free(p);
        return rc;
    }
    p->refs = 1;
    p->next = l->ports;
    l->ports = p;
    return 0;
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
    int rc = p->ccm ? 0 : lnx_packet_filter(p->fd, raps_ccm_filter, COUNT(raps_ccm_filter));
    p->ccm = p->ccm || rc == 0;
    return rc;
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
    return p ? lnx_packet_send(p->fd, ifindex, frame, len) : -EINVAL;
}

static void port_read(void *ctx, int fd, unsigned events)
{
    const lnx_port_t *p = ctx;
    uint8_t frame[4096];
    (void)events;
    for (unsigned count = 0; count < 64; count++) {
        ssize_t n = lnx_packet_read(fd, frame, sizeof frame);
        if (n > 0)
            (void)erps_rt_rx(p->lnx->rt, (uint32_t)p->ifindex, frame, (size_t)n);
        if (n >= 0)
            continue;
        /* A failure is reported once when the link fails or the interface goes, which is handled there. */
        if (n != -EAGAIN && n != -EWOULDBLOCK)
            lnx_log(p->lnx, n == -ENETDOWN || n == -ENODEV ? ERPS_LOG_DEBUG : ERPS_LOG_ERR,
                    "packet receive ifindex %d: %s", p->ifindex, strerror((int)-n));
        return;
    }
}
