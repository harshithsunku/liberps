/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* The platform table for Linux bridges. See lnx.h for the dataplane model. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "lnx_priv.h"

#include <errno.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void lnx_log(lnx_t *l, erps_log_level_t level, const char *fmt, ...)
{
    char text[256];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    erps_rt_log(l->rt, level, NULL, text);
}

/* ---- ports ---------------------------------------------------------------------------------- */

static int port_lookup(void *ctx, const char *name, uint32_t *port, uint8_t mac[6])
{
    lnx_t *l = ctx;
    lnx_link_info_t link;
    unsigned index = if_nametoindex(name);
    if (!index || lnx_nl_get_link(l, (int)index, &link) != 0 || link.arptype != ARPHRD_ETHER || !link.has_mac)
        return -1;
    memcpy(mac, link.mac, 6);
    *port = index;
    l->last_lookup = index;
    return 0;
}

static int port_link(void *ctx, uint32_t port)
{
    lnx_t *l = ctx;
    lnx_link_info_t link;
    lnx_port_t *p = lnx_port_find(l, (int)port);
    int rc = lnx_nl_get_link(l, (int)port, &link);
    if (rc == 0 && p)
        rc = lnx_watch_port(l, p, &link);
    if (rc >= 0)
        return rc && lnx_nl_link_up(link.flags);
    if (rc == -ENODEV)
        return 0;
    lnx_log(l, ERPS_LOG_ERR, "read link state of ifindex %u: %s", port, strerror(-rc));
    return -1;
}

/* The MAC address of the bridge of the ring ports, otherwise that of the first Ethernet interface. */
static int system_mac(void *ctx, uint8_t mac[6])
{
    lnx_t *l = ctx;
    lnx_link_info_t link, bridge;
    if (l->last_lookup && lnx_nl_get_link(l, (int)l->last_lookup, &link) == 0 && link.master &&
        lnx_nl_get_link(l, link.master, &bridge) == 0 && bridge.has_mac) {
        memcpy(mac, bridge.mac, 6);
        return 0;
    }
    struct if_nameindex *list = if_nameindex();
    if (!list)
        return -1;
    int rc = -1;
    for (const struct if_nameindex *i = list; i->if_index && rc != 0; i++) {
        if (lnx_nl_get_link(l, (int)i->if_index, &link) == 0 && !(link.flags & IFF_LOOPBACK) &&
            link.arptype == ARPHRD_ETHER && link.has_mac) {
            memcpy(mac, link.mac, 6);
            rc = 0;
        }
    }
    if_freenameindex(list);
    return rc;
}

/* ---- dataplane --------------------------------------------------------------------------------- */

static int tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    int rc = lnx_port_tx(ctx, (int)port, frame, len);
    /* R-APS is sent on both ring ports even when one has failed (§10.1.3, needed for unidirectional
     * failures). A port that is down, gone or momentarily out of buffers behaves like a lossy wire:
     * the frame is lost, which periodic retransmission covers. Only other errors are platform faults. */
    if (rc == -ENETDOWN || rc == -ENXIO || rc == -ENOBUFS || rc == -ENODEV || rc == -EAGAIN)
        return 0;
    if (rc < 0)
        lnx_log(ctx, ERPS_LOG_ERR, "send on ifindex %u: %s", port, strerror(-rc));
    return rc;
}

static int set_port_state(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block)
{
    lnx_t *l = ctx;
    bool blocked = block & ERPS_BLOCK_TRAFFIC;
    const lnx_port_t *p = lnx_port_find(l, (int)port);
    lnx_link_info_t link;
    if (!blocked && p && p->out) {
        /* It may have left the bridge of the ring. Open nothing in another one: lnx_watch_port() does it when
         * the port is back. But if it is there, do it now, because this may be the last call for a ring that
         * ends. */
        int lrc = lnx_nl_get_link(l, (int)port, &link);
        if (lrc == -ENODEV || (lrc == 0 && link.master != p->bridge))
            return 0;
        if (lrc < 0) {
            lnx_log(l, ERPS_LOG_ERR, "read state of ifindex %u: %s", port, strerror(-lrc));
            return lrc;
        }
    }
    int rc = lnx_nl_vlan(l, (int)port, &ring->config->vlans, !blocked);
    if (rc < 0 && blocked) {
        /* An interface that is gone or no longer in a bridge forwards nothing: it is blocked.
         * Reporting an error would keep the ring from advertising the failure. */
        int lrc = lnx_nl_get_link(l, (int)port, &link);
        if (lrc == -ENODEV || (lrc == 0 && !link.master))
            return 0;
    }
    if (rc < 0)
        lnx_log(l, ERPS_LOG_ERR, "VLAN membership of ifindex %u: %s", port, strerror(-rc));
    return rc;
}

static int flush_fdb(void *ctx, const erps_ring_t *ring)
{
    int rc = lnx_nl_flush(ctx, ring->config);
    if (rc < 0)
        lnx_log(ctx, ERPS_LOG_ERR, "FDB flush: %s", strerror(-rc));
    return rc;
}

/* ---- rings ---------------------------------------------------------------------------------------- */

/* The bridge forwards CCM like other multicast frames, and the neighbours would find wrong ones. */
static bool software_ccm(lnx_t *l, const erps_ring_config_t *c, int p, char *err, size_t errlen)
{
    const erps_port_cfg_t *port = &c->cfg.port[p];
    int rc = lnx_port_receive_ccm(l, (int)port->handle);
    if (rc < 0)
        snprintf(err, errlen, "packet filter on %s: %s", port->name, strerror(-rc));
    return rc == 0 && lnx_port_keeps_ccm(l, (int)port->handle, port->name, c->cc.port[p].vid, err, errlen);
}

static int cc_create(void *ctx, const erps_cc_session_t *s)
{
    lnx_t *l = ctx;
    char why[160];
    int rc = lnx_cfm_create(l, s);
    if (rc == 0)
        return 0;
    /* In mode auto the library does it now. Too late to refuse the ring. */
    for (const lnx_ring_t *r = l->rings; r; r = r->next)
        if (strcmp(r->ring->config->cfg.name, s->ring) == 0 && r->ring->config->cc.mode == ERPS_CC_AUTO &&
            !software_ccm(l, r->ring->config, (int)s->ring_port, why, sizeof why))
            lnx_log(l, ERPS_LOG_WARN, "%s: CCM: %s", s->ring, why);
    return rc;
}

static const char *ring_on(const lnx_t *l, uint32_t port)
{
    for (const lnx_ring_t *r = l->rings; r; r = r->next)
        if (r->ring->config->cfg.port[0].handle == port || r->ring->config->cfg.port[1].handle == port)
            return r->ring->config->cfg.name;
    return "?";
}

static int ring_up(void *ctx, erps_ring_t *ring, char *err, size_t errlen)
{
    lnx_t *l = ctx;
    const erps_port_cfg_t *port = ring->config->cfg.port;
    int master[2];
    for (int p = 0; p < 2; p++) {
        lnx_link_info_t link;
        int rc = lnx_nl_get_link(l, (int)port[p].handle, &link);
        if (rc < 0) {
            snprintf(err, errlen, "%s: %s", port[p].name, strerror(-rc));
            return -1;
        }
        master[p] = link.master;
    }
    if (!master[0] || master[0] != master[1]) {
        snprintf(err, errlen, "the ring ports must be ports of the same bridge");
        return -1;
    }
    int rc = lnx_nl_bridge_filtering(l, master[0]);
    if (rc < 0) {
        snprintf(err, errlen, "the bridge needs vlan_filtering 1: %s", strerror(-rc));
        return -1;
    }
    lnx_ring_t *r = calloc(1, sizeof *r);
    if (!r) {
        snprintf(err, errlen, "out of memory");
        return -1;
    }
    bool ok = true;
    int open = 0;
    for (; open < 2 && ok; open += ok) {
        rc = lnx_port_ref(l, (int)port[open].handle, master[0]);
        ok = rc == 0;
        if (rc == -EXDEV)
            snprintf(err, errlen, "%s is still used by ring %s in another bridge", port[open].name,
                     ring_on(l, port[open].handle));
        else if (!ok)
            snprintf(err, errlen, "packet socket on %s: %s", port[open].name, strerror(-rc));
    }
    for (int p = 0; p < 2 && ok && ring->config->cc.mode == ERPS_CC_SOFTWARE; p++)
        ok = software_ccm(l, ring->config, p, err, errlen);
    if (!ok) {
        while (open > 0)
            lnx_port_unref(l, (int)port[--open].handle);
        free(r);
        return -1;
    }
    r->ring = ring;
    r->bridge = master[0];
    r->checked = l->checks;
    r->next = l->rings;
    l->rings = r;
    ring->user = r;
    return 0;
}

static int ring_down(void *ctx, erps_ring_t *ring)
{
    lnx_t *l = ctx;
    lnx_ring_t **it = &l->rings;
    while (*it != ring->user)
        it = &(*it)->next;
    lnx_ring_t *r = *it;
    *it = r->next;
    free(r);
    for (int p = 0; p < 2; p++)
        lnx_port_unref(l, (int)ring->config->cfg.port[p].handle);
    return 0;
}

static int ring_vlans(void *ctx, erps_ring_t *ring, const erps_vlans_t *added, const erps_vlans_t *removed,
                      char *err, size_t errlen)
{
    int rc = lnx_change_vlans(ctx, ring, added, removed);
    if (rc < 0)
        snprintf(err, errlen, "VLANs of the ring ports: %s", strerror(-rc));
    return rc;
}

/* ---- lifecycle -------------------------------------------------------------------------------------- */

static int open_platform(void *ctx, erps_rt_t *rt)
{
    lnx_t *l = ctx;
    l->rt = rt;
    int rc = lnx_nl_open(l);
    if (rc == 0 && erps_rt_fd_add(rt, l->link_fd, ERPS_FD_READ, lnx_watch_events, l) != ERPS_OK) {
        lnx_nl_close(l);
        rc = -ENOMEM;
    }
    if (rc < 0)
        lnx_log(l, ERPS_LOG_ERR, "netlink: %s", strerror(-rc));
    return rc;
}

static void close_platform(void *ctx, erps_rt_t *rt)
{
    lnx_t *l = ctx;
    (void)erps_rt_fd_del(rt, l->link_fd);
    lnx_nl_close(l);
}

const erps_platform_t lnx_platform = {
    .abi = ERPS_PLATFORM_ABI,
    .flags = ERPS_PLATFORM_SW_RAPS_FORWARDING,
    .tx = tx,
    .set_port_state = set_port_state,
    .flush_fdb = flush_fdb,
    .ring_up = ring_up,
    .ring_down = ring_down,
    .ring_vlans = ring_vlans,
    .port_lookup = port_lookup,
    .port_link = port_link,
    .cc_create = cc_create,
    .cc_delete = lnx_cfm_delete,
    .cc_set_rdi = lnx_cfm_set_rdi,
    .cc_get = lnx_cfm_get,
    .system_mac = system_mac,
    .open = open_platform,
    .close = close_platform,
};

lnx_t *lnx_create(void)
{
    lnx_t *l = calloc(1, sizeof *l);
    if (l)
        l->nl_fd = l->link_fd = -1;
    return l;
}

void lnx_destroy(lnx_t *l)
{
    free(l);
}
