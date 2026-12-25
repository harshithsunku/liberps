/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
#ifndef ERPS_LINUX_PRIVATE_H
#define ERPS_LINUX_PRIVATE_H

#include "lnx.h"

#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

/* An interface with its packet socket, shared by all rings that use it. */
typedef struct lnx_port {
    struct lnx_port *next;
    lnx_t *lnx;
    int fd;
    int ifindex;
    int bridge; /* it belongs to this one ... */
    bool out;   /* ... but it has left it, or may have: its VLANs are not as the rings need them */
    bool ccm;   /* the socket receives CCM too, for a continuity check in software */
    unsigned refs;
} lnx_port_t;

/* A running ring: erps_ring_t.user. */
typedef struct lnx_ring {
    struct lnx_ring *next;
    const erps_ring_t *ring;
    int bridge;
    unsigned checked; /* number of the last check, see lnx_watch.c */
} lnx_ring_t;

/* A continuity check that runs in the kernel, see lnx_cfm.c. */
typedef struct lnx_mep {
    struct lnx_mep *next;
    erps_cc_session_t cc;
    bool present;          /* the kernel has listed it the last time */
    bool told_loss;        /* what the runtime knows: loss of continuity */
    bool rdi;              /* what we want to send */
    uint64_t sure_from;    /* time from which on "no defect" is true */
    unsigned state;        /* ERPS_CC_* */
    uint64_t sending_from; /* time of the last request to send CCM */
} lnx_mep_t;

struct lnx {
    erps_rt_t *rt;
    int nl_fd;   /* requests */
    int link_fd; /* link events */
    unsigned nl_seq;
    lnx_port_t *ports;
    lnx_ring_t *rings;
    lnx_mep_t *meps;
    uint64_t meps_read; /* time */
    unsigned last_lookup;
    bool links_stale; /* the kernel dropped link events: ignore the queued ones, read the state again */
    bool check;       /* interfaces of a ring have come back: look at them when all events are read */
    bool ccm_news;    /* there may be news about lnx_mep_t: the same */
    unsigned checks;
    erps_ring_config_t config; /* of the ring that starts again: too big for the stack */
};

void lnx_log(lnx_t *l, erps_log_level_t level, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/* 0, or a negative errno. */
int lnx_port_ref(lnx_t *l, int ifindex, int bridge);
lnx_port_t *lnx_port_find(const lnx_t *l, int ifindex);
void lnx_port_unref(lnx_t *l, int ifindex);
int lnx_port_tx(lnx_t *l, int ifindex, const uint8_t *frame, size_t len);
/* The library runs a continuity check on this port: receive CCM. */
int lnx_port_receive_ccm(lnx_t *l, int ifindex);
/* False, with a reason: the bridge would forward CCM in VLAN @vid, 0 = without a tag, to its other ports. */
bool lnx_port_keeps_ccm(lnx_t *l, int ifindex, const char *name, uint16_t vid, char *err, size_t errlen);

typedef struct {
    int ifindex;
    char name[IFNAMSIZ];
    int master;
    unsigned flags;
    unsigned short arptype;
    uint8_t mac[6];
    bool has_mac;
    bool is_bridge;          /* IFLA_INFO_KIND == "bridge" */
    int vlan_filtering;      /* IFLA_BR_VLAN_FILTERING: 0/1, -1 if not reported */
    /* of a bridge port, in messages of the family AF_BRIDGE */
    erps_vlans_t vlans;
    uint16_t pvid; /* VLAN of frames without a tag, 0 = they are dropped */
} lnx_link_info_t;

uint64_t lnx_now_us(void);

int lnx_nl_open(lnx_t *l);
void lnx_nl_close(lnx_t *l);
int lnx_nl_get_link(lnx_t *l, int ifindex, lnx_link_info_t *info);
bool lnx_nl_link_up(unsigned flags);
int lnx_nl_bridge_filtering(lnx_t *l, int master);
/* Add VLANs to a bridge port or remove them, those that are not yet as wanted. */
int lnx_nl_vlan(lnx_t *l, int ifindex, const erps_vlans_t *vlans, bool add);
/* State of a bridge port with its VLANs. */
int lnx_nl_port_vlans(lnx_t *l, int ifindex, lnx_link_info_t *info);
int lnx_nl_flush(lnx_t *l, const erps_ring_config_t *ring);
/* Receive one datagram; free(*data). */
int lnx_nl_receive(int fd, bool nonblock, uint8_t **data, size_t *length, struct sockaddr_nl *sender);
/* Octets from message @m to the next one; 0 if its length is bad. */
size_t lnx_nl_step(const struct nlmsghdr *m, size_t remain);
/* An RTM_NEWLINK or RTM_DELLINK message. */
int lnx_nl_parse_link(const struct nlmsghdr *m, lnx_link_info_t *info);

typedef int (*lnx_nl_reply_fn)(const struct nlmsghdr *, void *);
/* What answers a request: an acknowledgement; one message; many messages; or, for many requests in one
 * datagram, one acknowledgement for the last and an error for each that failed. */
enum lnx_nl_mode { NL_ACK, NL_SINGLE, NL_DUMP, NL_BATCH };
int lnx_nl_request(lnx_t *l, struct nlmsghdr *h, size_t len, enum lnx_nl_mode mode, lnx_nl_reply_fn callback,
                   void *ctx);
/* Append an attribute to message @h, which is in a buffer of @capacity octets. False: it does not fit. */
bool lnx_nl_attr(struct nlmsghdr *h, size_t capacity, unsigned type, const void *value, size_t value_len);
/* The next one of the attributes that are in *cur, *len; false at the end, or if it is malformed: then *len
 * is not 0. */
bool lnx_nl_next(const uint8_t **cur, size_t *len, const struct rtattr **out);
/* Without the flag bits NLA_F_NESTED and NLA_F_NET_BYTEORDER. (NLA_TYPE_MASK is negative.) */
static inline unsigned lnx_nl_type(const struct rtattr *a)
{
    return a->rta_type & 0x3FFFu;
}

/* ---- lnx_cfm.c: continuity check in the kernel. The first four are cc_create() and so on ---- */
int lnx_cfm_create(void *ctx, const erps_cc_session_t *s);
void lnx_cfm_delete(void *ctx, uint32_t id);
int lnx_cfm_set_rdi(void *ctx, uint32_t id, bool rdi);
int lnx_cfm_get(void *ctx, uint32_t id, unsigned *state);
/* The interface is a member of its bridge again; the kernel has forgotten its sessions. */
void lnx_cfm_port_is_back(lnx_t *l, int ifindex);
/* The kernel has told that something has changed about a bridge, maybe about sessions: read them. */
void lnx_cfm_news(lnx_t *l);

/* ---- lnx_vlans.c ---- */
/* As ring_vlans() of the platform. On error everything is as before. */
int lnx_change_vlans(lnx_t *l, const erps_ring_t *ring, const erps_vlans_t *added,
                     const erps_vlans_t *removed);

/* ---- lnx_watch.c: changes that others make ---- */
void lnx_watch_events(void *ctx, int fd, unsigned events);
/* The interface is a member of its bridge and has the VLANs that its rings want; program them if it has been
 * out. 1 yes, 0 it is not a member, negative errno. */
int lnx_watch_port(lnx_t *l, lnx_port_t *p, const lnx_link_info_t *now);

#endif
