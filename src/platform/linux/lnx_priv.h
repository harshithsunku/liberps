/* SPDX-License-Identifier: Apache-2.0 */
#ifndef ERPS_LINUX_PRIVATE_H
#define ERPS_LINUX_PRIVATE_H

#include "lnx.h"

#include <linux/netlink.h>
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
    unsigned refs;
} lnx_port_t;

/* A running ring: erps_ring_t.user. */
typedef struct lnx_ring {
    struct lnx_ring *next;
    const erps_ring_t *ring;
    int bridge;
    unsigned checked; /* number of the last check, see lnx_watch.c */
} lnx_ring_t;

struct lnx {
    erps_rt_t *rt;
    int nl_fd;   /* requests */
    int link_fd; /* link events */
    unsigned nl_seq;
    lnx_port_t *ports;
    lnx_ring_t *rings;
    unsigned last_lookup;
    bool links_stale; /* the kernel dropped link events: ignore the queued ones, read the state again */
    bool check;       /* interfaces of a ring have come back: look at them when all events are read */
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
    erps_vlans_t vlans;      /* of a bridge port, in messages of the family AF_BRIDGE */
} lnx_link_info_t;

int lnx_nl_open(lnx_t *l);
void lnx_nl_close(lnx_t *l);
int lnx_nl_get_link(lnx_t *l, int ifindex, lnx_link_info_t *info);
bool lnx_nl_link_up(unsigned flags);
int lnx_nl_bridge_filtering(lnx_t *l, int master);
/* Add VLANs to a bridge port or remove them. Returns 1 if something has changed, 0 if not, or a negative
 * errno. */
int lnx_nl_vlan(lnx_t *l, int ifindex, const erps_vlans_t *vlans, bool add);
int lnx_nl_flush(lnx_t *l, const erps_ring_config_t *ring);
/* Receive one datagram; free(*data). */
int lnx_nl_receive(int fd, bool nonblock, uint8_t **data, size_t *length, struct sockaddr_nl *sender);
/* Octets from message @m to the next one; 0 if its length is bad. */
size_t lnx_nl_step(const struct nlmsghdr *m, size_t remain);
/* An RTM_NEWLINK or RTM_DELLINK message. */
int lnx_nl_parse_link(const struct nlmsghdr *m, lnx_link_info_t *info);

/* ---- lnx_watch.c: changes that others make ---- */
void lnx_watch_events(void *ctx, int fd, unsigned events);
/* The interface is a member of its bridge and has the VLANs that its rings want; program them if it has been
 * out. 1 yes, 0 it is not a member, negative errno. */
int lnx_watch_port(lnx_t *l, lnx_port_t *p, const lnx_link_info_t *now);

#endif
