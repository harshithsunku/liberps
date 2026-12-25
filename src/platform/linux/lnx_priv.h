/* SPDX-License-Identifier: Apache-2.0 */
#ifndef ERPS_LINUX_PRIVATE_H
#define ERPS_LINUX_PRIVATE_H

#include "lnx.h"

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

/* A packet socket, shared by all rings that use the interface. */
typedef struct lnx_port {
    struct lnx_port *next;
    lnx_t *lnx;
    int fd;
    int ifindex;
    unsigned refs;
} lnx_port_t;

struct lnx {
    erps_rt_t *rt;
    int nl_fd;   /* requests */
    int link_fd; /* link events */
    unsigned nl_seq;
    lnx_port_t *ports;
    unsigned last_lookup;
    bool links_stale; /* the kernel dropped link events: ignore the queued ones, read the state again */
};

void lnx_log(lnx_t *l, erps_log_level_t level, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/* 0, or a negative errno. */
int lnx_port_ref(lnx_t *l, int ifindex);
void lnx_port_unref(lnx_t *l, int ifindex);
int lnx_port_tx(lnx_t *l, int ifindex, const uint8_t *frame, size_t len);

typedef struct {
    int ifindex;
    int master;
    unsigned flags;
    unsigned short arptype;
    uint8_t mac[6];
    bool has_mac;
    bool is_bridge;          /* IFLA_INFO_KIND == "bridge" */
    int vlan_filtering;      /* IFLA_BR_VLAN_FILTERING: 0/1, -1 if not reported */
} lnx_link_info_t;

int lnx_nl_open(lnx_t *l);
void lnx_nl_close(lnx_t *l);
int lnx_nl_get_link(lnx_t *l, int ifindex, lnx_link_info_t *info);
bool lnx_nl_link_up(unsigned flags);
int lnx_nl_bridge_filtering(lnx_t *l, int master);
void lnx_nl_link_events(void *ctx, int fd, unsigned events);
int lnx_nl_vlan(lnx_t *l, int ifindex, const erps_vlans_t *vlans, bool add);
int lnx_nl_flush(lnx_t *l, const erps_ring_config_t *ring);

#endif
