/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
#include "lnx_priv.h"

#include <errno.h>
#include <linux/if.h>
#include <linux/if_bridge.h>
#include <linux/if_link.h>
#include <linux/neighbour.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define NL_MAX_DGRAM (1024u * 1024u)
#define FDB_MAX_ENTRIES 8192u

static int nl_socket(unsigned groups, bool nonblock)
{
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | (nonblock ? SOCK_NONBLOCK : 0),
                    NETLINK_ROUTE);
    if (fd < 0)
        return -1;
    struct sockaddr_nl addr;
    memset(&addr, 0, sizeof addr);
    addr.nl_family = AF_NETLINK;
    addr.nl_groups = groups;
    if (bind(fd, (const struct sockaddr *)&addr, sizeof addr) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

int lnx_nl_open(lnx_t *l)
{
    l->nl_fd = nl_socket(0, false);
    if (l->nl_fd < 0)
        return -errno;
    l->link_fd = nl_socket(RTMGRP_LINK, true);
    if (l->link_fd < 0) {
        int saved = errno;
        close(l->nl_fd);
        l->nl_fd = -1;
        return -saved;
    }
    return 0;
}

void lnx_nl_close(lnx_t *l)
{
    if (l->nl_fd >= 0 && close(l->nl_fd) < 0)
        lnx_log(l, ERPS_LOG_WARN, "close netlink: %s", strerror(errno));
    if (l->link_fd >= 0 && close(l->link_fd) < 0)
        lnx_log(l, ERPS_LOG_WARN, "close link monitor: %s", strerror(errno));
    l->nl_fd = l->link_fd = -1;
}

/* Peek at the datagram length, then receive the entire message. */
int lnx_nl_receive(int fd, bool nonblock, uint8_t **data, size_t *length, struct sockaddr_nl *sender)
{
    uint8_t byte;
    struct iovec iov = { .iov_base = &byte, .iov_len = 1 };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    int flags = MSG_PEEK | MSG_TRUNC | (nonblock ? MSG_DONTWAIT : 0);
    ssize_t n;
    do {
        n = recvmsg(fd, &msg, flags);
    } while (n < 0 && errno == EINTR);
    if (n < 0)
        return -errno;
    if (n == 0)
        return -EIO;
    if ((size_t)n > NL_MAX_DGRAM) {
        do {
            n = recvmsg(fd, &msg, MSG_TRUNC | (nonblock ? MSG_DONTWAIT : 0));
        } while (n < 0 && errno == EINTR);
        return -EMSGSIZE;
    }
    uint8_t *buf = malloc((size_t)n);
    if (!buf)
        return -ENOMEM;
    iov.iov_base = buf;
    iov.iov_len = (size_t)n;
    memset(&msg, 0, sizeof msg);
    memset(sender, 0, sizeof *sender);
    msg.msg_name = sender;
    msg.msg_namelen = sizeof *sender;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    ssize_t got;
    do {
        got = recvmsg(fd, &msg, nonblock ? MSG_DONTWAIT : 0);
    } while (got < 0 && errno == EINTR);
    if (got < 0 || (msg.msg_flags & MSG_TRUNC) || got != n) {
        int saved = got < 0 ? errno : EMSGSIZE;
        free(buf);
        return -saved;
    }
    *data = buf;
    *length = (size_t)n;
    return 0;
}

bool lnx_nl_attr(struct nlmsghdr *h, size_t capacity, unsigned type, const void *value, size_t value_len)
{
    size_t off = NLMSG_ALIGN(h->nlmsg_len);
    size_t step = RTA_ALIGN(RTA_LENGTH(value_len));
    if (off > capacity || step > capacity - off || value_len > UINT16_MAX - RTA_LENGTH(0))
        return false;
    struct rtattr *a = (struct rtattr *)((uint8_t *)h + off);
    /* @h is the first member of a request of @capacity octets */
    a->rta_type = (unsigned short)type; // NOLINT(clang-analyzer-security.ArrayBound)
    a->rta_len = (unsigned short)RTA_LENGTH(value_len);
    if (value_len)
        memcpy(RTA_DATA(a), value, value_len);
    h->nlmsg_len = (uint32_t)(off + step);
    return true;
}

/* Octets from this message to the next one, 0 if its length is bad. The length is checked before
 * it is rounded up: rounding a huge value wraps to 0. */
size_t lnx_nl_step(const struct nlmsghdr *m, size_t remain)
{
    if (m->nlmsg_len < sizeof *m || m->nlmsg_len > remain || NLMSG_ALIGN(m->nlmsg_len) > remain)
        return 0;
    return NLMSG_ALIGN(m->nlmsg_len);
}

uint64_t lnx_now_us(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

/* What is known about the answer to a request. */
struct answer {
    enum lnx_nl_mode mode;
    lnx_nl_reply_fn callback;
    void *ctx;
    uint32_t seq;
    bool changed; /* what is listed has changed while the kernel was writing the list */
    int error;    /* the first one, of a callback or of one request of a batch: the answer goes on after it */
    int result;   /* of the request, when the answer is complete */
};

/* The answer ends here. */
static bool complete(struct answer *a, int result)
{
    a->result = result;
    return true;
}

/* @m is the last message of a list. It says whether the kernel could write all of it. */
static int list_result(const struct answer *a, const struct nlmsghdr *m)
{
    int error;
    if (m->nlmsg_len < NLMSG_LENGTH(sizeof error))
        return -EPROTO;
    memcpy(&error, (const uint8_t *)m + NLMSG_HDRLEN, sizeof error);
    if (a->changed)
        return -EINTR;
    if (a->error)
        return a->error;
    return error < 0 ? error : 0;
}

/* One message of the answer. True: it was the last one. */
static bool read_message(struct answer *a, const struct nlmsghdr *m)
{
    a->changed = a->changed || (m->nlmsg_flags & NLM_F_DUMP_INTR);
    if (m->nlmsg_type == NLMSG_ERROR) { /* also says "no error" */
        /* NLMSG_DATA() would cast away the const */
        const struct nlmsgerr *e = (const struct nlmsgerr *)(const void *)((const uint8_t *)m + NLMSG_HDRLEN);
        if (m->nlmsg_len < NLMSG_LENGTH(sizeof *e))
            return complete(a, -EPROTO);
        if (a->mode != NL_BATCH || (e->msg.nlmsg_flags & NLM_F_ACK))
            return complete(a, a->error ? a->error : e->error);
        /* one of many has failed; an interface that is gone has nothing to do */
        if (!a->error && e->error != -ENODEV)
            a->error = e->error;
        return false;
    }
    if (m->nlmsg_type == NLMSG_DONE)
        return complete(a, list_result(a, m));
    const int rc = a->callback && !a->error ? a->callback(m, a->ctx) : 0;
    if (rc < 0 && a->mode != NL_DUMP)
        return complete(a, rc);
    if (rc < 0)
        a->error = rc; /* read the rest: it would be in the way of the next answer */
    return a->mode == NL_SINGLE && complete(a, 0);
}

/* The messages of one datagram. True: the answer is complete, or cannot be understood. */
static bool read_datagram(struct answer *a, const uint8_t *data, size_t remain)
{
    while (remain >= sizeof(struct nlmsghdr)) {
        const struct nlmsghdr *m = (const struct nlmsghdr *)data;
        const size_t step = lnx_nl_step(m, remain);
        if (!step || m->nlmsg_seq != a->seq)
            return complete(a, -EPROTO);
        if (read_message(a, m))
            return true;
        data += step;
        remain -= step;
    }
    return remain != 0 && complete(a, -EPROTO);
}

/* Wait until there is something to read. 0, or a negative errno. */
static int wait_for_answer(int fd, uint64_t until)
{
    for (;;) {
        const uint64_t now = lnx_now_us();
        if (now >= until)
            return -ETIMEDOUT;
        struct pollfd p = { .fd = fd, .events = POLLIN };
        const int ready = poll(&p, 1, (int)((until - now + 999u) / 1000u));
        if (ready > 0)
            return p.revents & (POLLERR | POLLHUP | POLLNVAL) ? -EIO : 0;
        if (ready < 0 && errno != EINTR)
            return -errno;
    }
}

/* Send @len octets, one request, or many with NL_BATCH, and read the answer. */
static int request(lnx_t *l, struct nlmsghdr *h, size_t len, struct answer *a)
{
    a->seq = ++l->nl_seq;
    for (size_t at = 0; at < len;) {
        struct nlmsghdr *m = (struct nlmsghdr *)((uint8_t *)h + at);
        m->nlmsg_seq = a->seq;
        at += NLMSG_ALIGN(m->nlmsg_len);
    }
    struct sockaddr_nl addr;
    memset(&addr, 0, sizeof addr);
    addr.nl_family = AF_NETLINK;
    ssize_t sent;
    do {
        sent = sendto(l->nl_fd, h, len, 0, (const struct sockaddr *)&addr, sizeof addr);
    } while (sent < 0 && errno == EINTR);
    if (sent < 0)
        return -errno;
    if ((size_t)sent != len)
        return -EIO;
    const uint64_t until = lnx_now_us() + 5000000u;
    bool done = false;
    while (!done) {
        uint8_t *data = NULL;
        size_t length = 0;
        struct sockaddr_nl sender = { 0 };
        int rc = wait_for_answer(l->nl_fd, until);
        if (rc == 0)
            rc = lnx_nl_receive(l->nl_fd, false, &data, &length, &sender);
        if (rc < 0)
            return rc;
        /* only the kernel has the port number 0 */
        done = sender.nl_pid != 0 ? complete(a, -EPROTO) : read_datagram(a, data, length);
        free(data);
    }
    return a->result;
}

int lnx_nl_request(lnx_t *l, struct nlmsghdr *h, size_t len, enum lnx_nl_mode mode, lnx_nl_reply_fn callback,
                   void *ctx)
{
    struct answer a = { .mode = mode, .callback = callback, .ctx = ctx };
    int rc = request(l, h, len, &a);
    /* An answer that was not read to its end can leave old sequence numbers queued. */
    if (rc == -ETIMEDOUT || rc == -EPROTO || rc == -EMSGSIZE || rc == -EIO || rc == -EBADF ||
        rc == -ENOMEM || rc == -ENOBUFS) {
        if (l->nl_fd >= 0 && close(l->nl_fd) < 0)
            lnx_log(l, ERPS_LOG_WARN, "close failed netlink socket: %s", strerror(errno));
        l->nl_fd = nl_socket(0, false);
        if (l->nl_fd < 0)
            lnx_log(l, ERPS_LOG_ERR, "reopen netlink socket: %s", strerror(errno));
    }
    return rc;
}

bool lnx_nl_next(const uint8_t **cur, size_t *len, const struct rtattr **out)
{
    if (*len < sizeof(struct rtattr))
        return false;
    const struct rtattr *a = (const struct rtattr *)*cur;
    if (a->rta_len < sizeof *a || a->rta_len > *len)
        return false;
    size_t step = RTA_ALIGN(a->rta_len);
    if (step > *len)
        step = *len;
    *cur += step;
    *len -= step;
    *out = a;
    return true;
}

/* IFLA_LINKINFO { IFLA_INFO_KIND "bridge", IFLA_INFO_DATA { IFLA_BR_VLAN_FILTERING u8 } }.
 * Read from rtnetlink rather than sysfs: sysfs shows the network namespace it was mounted in,
 * not necessarily ours (containers, `unshare -n`). */
static void parse_linkinfo(const uint8_t *p, size_t len, lnx_link_info_t *info)
{
    const struct rtattr *a;
    const uint8_t *data = NULL;
    size_t data_len = 0;
    while (lnx_nl_next(&p, &len, &a)) {
        unsigned type = lnx_nl_type(a);
        const uint8_t *payload = (const uint8_t *)a + RTA_LENGTH(0);
        size_t plen = RTA_PAYLOAD(a);
        if (type == IFLA_INFO_KIND && plen >= 6 && memcmp(payload, "bridge", 6) == 0 &&
            (plen == 6 || payload[6] == '\0'))
            info->is_bridge = true;
        else if (type == IFLA_INFO_DATA) {
            data = payload;
            data_len = plen;
        }
    }
    if (!info->is_bridge || !data)
        return;
    while (lnx_nl_next(&data, &data_len, &a)) {
        if (lnx_nl_type(a) == IFLA_BR_VLAN_FILTERING && RTA_PAYLOAD(a) >= 1)
            info->vlan_filtering = *((const uint8_t *)a + RTA_LENGTH(0)) ? 1 : 0;
    }
}

/* IFLA_AF_SPEC { IFLA_BRIDGE_VLAN_INFO ... }: single VLANs, or pairs with the first and the last one. */
static void parse_vlans(const uint8_t *p, size_t len, lnx_link_info_t *info)
{
    const struct rtattr *a;
    unsigned first = 0;
    while (lnx_nl_next(&p, &len, &a)) {
        struct bridge_vlan_info v;
        if (lnx_nl_type(a) != IFLA_BRIDGE_VLAN_INFO || RTA_PAYLOAD(a) < sizeof v)
            continue;
        memcpy(&v, (const uint8_t *)a + RTA_LENGTH(0), sizeof v);
        if (v.flags & BRIDGE_VLAN_INFO_PVID)
            info->pvid = v.vid;
        if (v.flags & BRIDGE_VLAN_INFO_RANGE_BEGIN) {
            first = v.vid;
            continue;
        }
        if (!(v.flags & BRIDGE_VLAN_INFO_RANGE_END) || !first)
            first = v.vid;
        for (unsigned vid = first; vid <= v.vid; vid++)
            erps_vlans_add(&info->vlans, vid);
        first = 0;
    }
}

int lnx_nl_parse_link(const struct nlmsghdr *m, lnx_link_info_t *info)
{
    memset(info, 0, sizeof *info);
    if ((m->nlmsg_type != RTM_NEWLINK && m->nlmsg_type != RTM_DELLINK) ||
        m->nlmsg_len < NLMSG_LENGTH(sizeof(struct ifinfomsg)))
        return -EPROTO;
    const struct ifinfomsg *ifi = (const void *)((const uint8_t *)m + NLMSG_HDRLEN);
    info->ifindex = ifi->ifi_index;
    info->vlan_filtering = -1;
    info->flags = ifi->ifi_flags;
    info->arptype = ifi->ifi_type;
    size_t len = m->nlmsg_len - NLMSG_LENGTH(sizeof *ifi);
    const uint8_t *cursor = (const uint8_t *)ifi + NLMSG_ALIGN(sizeof *ifi);
    const struct rtattr *a;
    while (lnx_nl_next(&cursor, &len, &a)) {
        const uint8_t *payload = (const uint8_t *)a + RTA_LENGTH(0);
        size_t plen = RTA_PAYLOAD(a);
        switch (lnx_nl_type(a)) {
        case IFLA_IFNAME:
            memcpy(info->name, payload, plen < sizeof info->name ? plen : sizeof info->name - 1u);
            break;
        case IFLA_MASTER:
            if (plen >= sizeof info->master)
                memcpy(&info->master, payload, sizeof info->master);
            break;
        case IFLA_ADDRESS:
            info->has_mac = plen >= sizeof info->mac;
            if (info->has_mac)
                memcpy(info->mac, payload, sizeof info->mac);
            break;
        case IFLA_LINKINFO:
            parse_linkinfo(payload, plen, info);
            break;
        case IFLA_AF_SPEC: /* means something else in other families */
            if (ifi->ifi_family == AF_BRIDGE)
                parse_vlans(payload, plen, info);
            break;
        default:
            break;
        }
    }
    return len == 0 ? 0 : -EPROTO;
}

static int store_link(const struct nlmsghdr *m, void *ctx)
{
    return lnx_nl_parse_link(m, (lnx_link_info_t *)ctx);
}

int lnx_nl_get_link(lnx_t *l, int ifindex, lnx_link_info_t *info)
{
    struct {
        struct nlmsghdr n;
        struct ifinfomsg ifi;
    } req;
    memset(&req, 0, sizeof req);
    memset(info, 0, sizeof *info);
    req.n.nlmsg_len = NLMSG_LENGTH(sizeof req.ifi);
    req.n.nlmsg_type = RTM_GETLINK;
    req.n.nlmsg_flags = NLM_F_REQUEST;
    req.ifi.ifi_family = AF_UNSPEC;
    req.ifi.ifi_index = ifindex;
    int rc = lnx_nl_request(l, &req.n, req.n.nlmsg_len, NL_SINGLE, store_link, info);
    return rc == 0 && info->ifindex != ifindex ? -ENODEV : rc;
}

int lnx_nl_bridge_filtering(lnx_t *l, int master)
{
    lnx_link_info_t info;
    int rc = lnx_nl_get_link(l, master, &info);
    if (rc < 0)
        return rc;
    if (!info.is_bridge)
        return -ENOTSUP;
    if (info.vlan_filtering < 0)
        return -EOPNOTSUPP; /* kernel did not report it */
    return info.vlan_filtering ? 0 : -EINVAL;
}

bool lnx_nl_link_up(unsigned flags)
{
    return (flags & IFF_UP) && (flags & IFF_LOWER_UP);
}

static int vlan_run(lnx_t *l, int ifindex, unsigned first, unsigned last, bool add)
{
    struct {
        struct nlmsghdr n;
        struct ifinfomsg ifi;
        uint8_t attrs[64];
    } req;
    memset(&req, 0, sizeof req);
    req.n.nlmsg_len = NLMSG_LENGTH(sizeof req.ifi);
    req.n.nlmsg_type = add ? RTM_SETLINK : RTM_DELLINK;
    req.n.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
    req.ifi.ifi_family = AF_BRIDGE;
    req.ifi.ifi_index = ifindex;
    size_t nest_off = NLMSG_ALIGN(req.n.nlmsg_len);
    if (!lnx_nl_attr(&req.n, sizeof req, IFLA_AF_SPEC, NULL, 0))
        return -E2BIG;
    struct bridge_vlan_info v = { .flags = first == last ? 0 : BRIDGE_VLAN_INFO_RANGE_BEGIN,
                                  .vid = (uint16_t)first };
    if (!lnx_nl_attr(&req.n, sizeof req, IFLA_BRIDGE_VLAN_INFO, &v, sizeof v))
        return -E2BIG;
    if (first != last) {
        v.flags = BRIDGE_VLAN_INFO_RANGE_END;
        v.vid = (uint16_t)last;
        if (!lnx_nl_attr(&req.n, sizeof req, IFLA_BRIDGE_VLAN_INFO, &v, sizeof v))
            return -E2BIG;
    }
    struct rtattr *nest = (struct rtattr *)((uint8_t *)&req + nest_off);
    nest->rta_len = (unsigned short)(req.n.nlmsg_len - nest_off);
    return lnx_nl_request(l, &req.n, req.n.nlmsg_len, NL_ACK, NULL, NULL);
}

/* One request per run of consecutive VLANs. */
static int vlan_runs(lnx_t *l, int ifindex, const erps_vlans_t *vlans, bool add)
{
    unsigned vid = 1;
    while (vid <= 4094) {
        const unsigned first = vid;
        while (vid <= 4094 && erps_vlans_has(vlans, vid))
            vid++;
        const int rc = vid > first ? vlan_run(l, ifindex, first, vid - 1, add) : 0;
        if (rc < 0)
            return rc;
        vid++; /* the one that has ended the run is not in the set */
    }
    return 0;
}

struct port_vlans {
    int ifindex;
    bool found;
    lnx_link_info_t *info;
};

static int collect_vlans(const struct nlmsghdr *m, void *ctx)
{
    struct port_vlans *v = ctx;
    lnx_link_info_t info;
    int rc = lnx_nl_parse_link(m, &info);
    if (rc == 0 && info.ifindex == v->ifindex) {
        v->found = true;
        *v->info = info;
    }
    return rc;
}

/* The kernel can only list all bridge ports. */
int lnx_nl_port_vlans(lnx_t *l, int ifindex, lnx_link_info_t *info)
{
    struct port_vlans v = { ifindex, false, info };
    struct {
        struct nlmsghdr n;
        struct ifinfomsg ifi;
        uint8_t attrs[8];
    } req;
    memset(&req, 0, sizeof req);
    req.n.nlmsg_len = NLMSG_LENGTH(sizeof req.ifi);
    req.n.nlmsg_type = RTM_GETLINK;
    req.n.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    req.ifi.ifi_family = AF_BRIDGE;
    uint32_t mask = RTEXT_FILTER_BRVLAN_COMPRESSED;
    if (!lnx_nl_attr(&req.n, sizeof req, IFLA_EXT_MASK, &mask, sizeof mask))
        return -E2BIG;
    int rc = lnx_nl_request(l, &req.n, req.n.nlmsg_len, NL_DUMP, collect_vlans, &v);
    return rc == 0 && !v.found ? -ENODEV : rc;
}

int lnx_nl_vlan(lnx_t *l, int ifindex, const erps_vlans_t *vlans, bool add)
{
    int rc = vlan_runs(l, ifindex, vlans, add);
    /* The kernel stops at the first VLAN that is not there, or that is there already. Then find out what
     * is left to do. Again, if somebody else changes the VLANs just now. */
    for (int i = 0; i < 5 && (rc == -ENOENT || rc == -EEXIST || rc == -EINTR); i++) {
        lnx_link_info_t now;
        rc = lnx_nl_port_vlans(l, ifindex, &now);
        if (rc < 0)
            continue;
        for (unsigned b = 0; b < sizeof now.vlans.bits; b++)
            now.vlans.bits[b] = (uint8_t)(vlans->bits[b] & (add ? ~now.vlans.bits[b] : now.vlans.bits[b]));
        rc = vlan_runs(l, ifindex, &now.vlans, add);
    }
    return rc;
}

typedef struct {
    int ifindex;
    uint16_t vid;
    uint8_t mac[6];
} fdb_entry_t;

typedef struct {
    const erps_ring_config_t *ring;
    fdb_entry_t *entries;
    size_t count;
} fdb_dump_t;

static int collect_fdb(const struct nlmsghdr *m, void *arg)
{
    fdb_dump_t *d = arg;
    if (m->nlmsg_type != RTM_NEWNEIGH || m->nlmsg_len < NLMSG_LENGTH(sizeof(struct ndmsg)))
        return -EPROTO;
    const struct ndmsg *ndm = (const void *)((const uint8_t *)m + NLMSG_HDRLEN);
    if (ndm->ndm_family != AF_BRIDGE ||
        (ndm->ndm_state & (NUD_PERMANENT | NUD_NOARP)) ||
        (ndm->ndm_flags & (NTF_EXT_LEARNED | NTF_STICKY)) ||
        (ndm->ndm_ifindex != (int)d->ring->cfg.port[0].handle &&
         ndm->ndm_ifindex != (int)d->ring->cfg.port[1].handle))
        return 0;
    uint16_t vid = 0;
    uint8_t mac[6];
    bool has_mac = false;
    size_t len = m->nlmsg_len - NLMSG_LENGTH(sizeof *ndm);
    const uint8_t *cursor = (const uint8_t *)ndm + NLMSG_ALIGN(sizeof *ndm);
    while (len >= sizeof(struct rtattr)) {
        const struct rtattr *a = (const struct rtattr *)cursor;
        if (a->rta_len < sizeof *a || RTA_ALIGN(a->rta_len) > len)
            return -EPROTO;
        if (a->rta_type == NDA_VLAN && RTA_PAYLOAD(a) >= sizeof vid)
            memcpy(&vid, (const uint8_t *)a + RTA_LENGTH(0), sizeof vid);
        if (a->rta_type == NDA_LLADDR && RTA_PAYLOAD(a) >= sizeof mac) {
            memcpy(mac, (const uint8_t *)a + RTA_LENGTH(0), sizeof mac);
            has_mac = true;
        }
        size_t step = RTA_ALIGN(a->rta_len);
        cursor += step;
        len -= step;
    }
    if (len != 0)
        return -EPROTO;
    if (!has_mac || !erps_vlans_has(&d->ring->vlans, vid))
        return 0;
    if (d->count == FDB_MAX_ENTRIES)
        return -ENOSPC;
    fdb_entry_t *e = &d->entries[d->count++];
    e->ifindex = ndm->ndm_ifindex;
    e->vid = vid;
    memcpy(e->mac, mac, sizeof mac);
    return 0;
}

static int flush_fallback(lnx_t *l, const erps_ring_config_t *ring)
{
    fdb_dump_t d;
    memset(&d, 0, sizeof d);
    d.ring = ring;
    d.entries = calloc(FDB_MAX_ENTRIES, sizeof *d.entries);
    if (!d.entries)
        return -ENOMEM;
    struct {
        struct nlmsghdr n;
        struct ndmsg ndm;
    } req;
    memset(&req, 0, sizeof req);
    req.n.nlmsg_len = NLMSG_LENGTH(sizeof req.ndm);
    req.n.nlmsg_type = RTM_GETNEIGH;
    req.n.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    req.ndm.ndm_family = AF_BRIDGE;
    int first_error = lnx_nl_request(l, &req.n, req.n.nlmsg_len, NL_DUMP, collect_fdb, &d);
    /* One entry that cannot be deleted must not keep the others. */
    for (size_t i = 0; i < d.count; i++) {
        struct {
            struct nlmsghdr n;
            struct ndmsg ndm;
            uint8_t attrs[32];
        } del;
        memset(&del, 0, sizeof del);
        del.n.nlmsg_len = NLMSG_LENGTH(sizeof del.ndm);
        del.n.nlmsg_type = RTM_DELNEIGH;
        del.n.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
        del.ndm.ndm_family = AF_BRIDGE;
        del.ndm.ndm_ifindex = d.entries[i].ifindex;
        del.ndm.ndm_flags = NTF_MASTER;
        if (!lnx_nl_attr(&del.n, sizeof del, NDA_LLADDR, d.entries[i].mac, 6) ||
            !lnx_nl_attr(&del.n, sizeof del, NDA_VLAN, &d.entries[i].vid, sizeof(uint16_t))) {
            first_error = -E2BIG;
            break;
        }
        int rc = lnx_nl_request(l, &del.n, del.n.nlmsg_len, NL_ACK, NULL, NULL);
        if (rc < 0 && rc != -ENOENT && rc != -ENODEV && !first_error)
            first_error = rc;
    }
    free(d.entries);
    return first_error;
}

#define FLUSH_BATCH 64u

/* "Forget what was learned on this port in this VLAN". Many of them stand one after the other in a datagram,
 * so there must be no gap at the end. */
struct flush_request {
    struct nlmsghdr n;
    struct ndmsg ndm;
    uint8_t attrs[24];
};
_Static_assert(sizeof(struct flush_request) == NLMSG_ALIGN(sizeof(struct flush_request)), "gap");

static bool flush_request(struct flush_request *req, int ifindex, unsigned vid)
{
    const uint16_t vlan = (uint16_t)vid;
    const uint16_t state_mask = NUD_NOARP | NUD_PERMANENT;
    const uint8_t flags_mask = NTF_EXT_LEARNED | NTF_STICKY;
    memset(req, 0, sizeof *req);
    req->n.nlmsg_len = NLMSG_LENGTH(sizeof req->ndm);
    req->n.nlmsg_type = RTM_DELNEIGH;
    req->n.nlmsg_flags = NLM_F_REQUEST | NLM_F_BULK;
    req->ndm.ndm_family = AF_BRIDGE;
    req->ndm.ndm_ifindex = ifindex;
    req->ndm.ndm_flags = NTF_MASTER;
    return lnx_nl_attr(&req->n, sizeof *req, NDA_VLAN, &vlan, sizeof vlan) &&
           lnx_nl_attr(&req->n, sizeof *req, NDA_NDM_STATE_MASK, &state_mask, sizeof state_mask) &&
           lnx_nl_attr(&req->n, sizeof *req, NDA_NDM_FLAGS_MASK, &flags_mask, sizeof flags_mask) &&
           req->n.nlmsg_len == sizeof *req;
}

static void flush_send(lnx_t *l, struct flush_request *batch, unsigned *count, int *first_error)
{
    if (*count == 0)
        return;
    batch[*count - 1u].n.nlmsg_flags |= NLM_F_ACK;
    int rc = lnx_nl_request(l, &batch[0].n, *count * sizeof *batch, NL_BATCH, NULL, NULL);
    *count = 0;
    if (rc != -ENODEV && !*first_error) /* an interface that is gone has nothing to forget */
        *first_error = rc;
}

int lnx_nl_flush(lnx_t *l, const erps_ring_config_t *ring)
{
    struct flush_request batch[FLUSH_BATCH];
    unsigned count = 0;
    int first_error = 0;
    for (int p = 0; p < 2; p++) {
        for (unsigned vid = 1; vid <= 4094; vid++) {
            if (!erps_vlans_has(&ring->vlans, vid))
                continue;
            if (!flush_request(&batch[count++], (int)ring->cfg.port[p].handle, vid))
                return -E2BIG;
            if (count == FLUSH_BATCH)
                flush_send(l, batch, &count, &first_error);
        }
    }
    flush_send(l, batch, &count, &first_error);
    if (first_error != -EOPNOTSUPP && first_error != -EINVAL)
        return first_error;
    lnx_log(l, ERPS_LOG_INFO, "kernel bulk FDB delete unavailable; using dump fallback");
    return flush_fallback(l, ring);
}
