/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Changes that others make to the interfaces of a ring, from the link events of the kernel:
 *
 *   link up, link down      reported to the runtime
 *   leaves its bridge       the port forwards nothing, so this counts as link down
 *   comes back              the kernel has given it new VLANs. Program those that the rings want, and only
 *                           then report the link
 *   deleted, created again  another interface with the same name: the rings start again and use it. So they
 *                           do if both ports have moved to another bridge. As long as another ring still has
 *                           one of the ports in the old bridge, they wait
 *   VLANs on a blocked port somebody has added them: remove them again, there may be a loop
 */
#include "lnx_priv.h"

#include <errno.h>
#include <linux/rtnetlink.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>

/* ---- one interface ------------------------------------------------------------------------------- */

static int program(lnx_t *l, const lnx_port_t *p)
{
    for (const lnx_ring_t *r = l->rings; r; r = r->next) {
        for (int q = 0; q < 2; q++) {
            const erps_ring_config_t *c = r->ring->config;
            if (c->cfg.port[q].handle != (uint32_t)p->ifindex)
                continue;
            int rc = lnx_nl_vlan(l, p->ifindex, &c->vlans, !(r->ring->block[q] & ERPS_BLOCK_TRAFFIC));
            if (rc < 0)
                return rc;
        }
    }
    return 0;
}

/* A port that joins a bridge gets a PVID from the kernel, usually 1. */
static void warn_about_ccm(lnx_t *l, const lnx_port_t *p)
{
    char why[160];
    for (const lnx_ring_t *r = l->rings; r && p->ccm; r = r->next)
        for (int q = 0; q < 2; q++) {
            const erps_ring_config_t *c = r->ring->config;
            if (c->cfg.port[q].handle == (uint32_t)p->ifindex && c->cc.mode != ERPS_CC_OFF &&
                !lnx_port_keeps_ccm(l, p->ifindex, c->cfg.port[q].name, c->cc.port[q].vid, why, sizeof why))
                lnx_log(l, ERPS_LOG_WARN, "%s: CCM: %s", c->cfg.name, why);
        }
}

int lnx_watch_port(lnx_t *l, lnx_port_t *p, const lnx_link_info_t *now)
{
    if (now->master != p->bridge) {
        p->out = true;
        return 0;
    }
    if (p->out) {
        int rc = program(l, p);
        if (rc < 0)
            return rc;
        p->out = false;
        lnx_cfm_port_is_back(l, p->ifindex);
        warn_about_ccm(l, p);
    }
    return 1;
}

static bool overlap(const erps_vlans_t *a, const erps_vlans_t *b)
{
    for (unsigned i = 0; i < sizeof a->bits; i++)
        if (a->bits[i] & b->bits[i])
            return true;
    return false;
}

/* The VLANs of a port have changed to those in @event, maybe by ourselves. */
static void check_vlans(lnx_t *l, const lnx_link_info_t *event)
{
    for (const lnx_ring_t *r = l->rings; r; r = r->next) {
        const erps_ring_config_t *c = r->ring->config;
        for (int q = 0; q < 2; q++) {
            if (c->cfg.port[q].handle != (uint32_t)event->ifindex || r->bridge != event->master ||
                !(r->ring->block[q] & ERPS_BLOCK_TRAFFIC) || !overlap(&c->vlans, &event->vlans))
                continue;
            /* The event may be older than our last change. */
            lnx_link_info_t now;
            int rc = lnx_nl_port_vlans(l, event->ifindex, &now);
            if (rc == -ENODEV || (rc == 0 && !overlap(&c->vlans, &now.vlans)))
                continue;
            if (rc == 0)
                rc = lnx_nl_vlan(l, event->ifindex, &c->vlans, false);
            if (rc == 0)
                lnx_log(l, ERPS_LOG_WARN, "%s: protected VLANs were added to the blocked port %s: removed",
                        c->cfg.name, c->cfg.port[q].name);
            else
                lnx_log(l, ERPS_LOG_ERR, "%s: there may be a loop: VLANs were added to the blocked port %s: %s",
                        c->cfg.name, c->cfg.port[q].name, strerror(-rc));
        }
    }
}

/* ---- rings whose interfaces are others now --------------------------------------------------------- */

static bool named_in_a_ring(const lnx_t *l, const char *name)
{
    for (const lnx_ring_t *r = l->rings; r; r = r->next)
        for (int q = 0; q < 2; q++)
            if (strcmp(r->ring->config->cfg.port[q].name, name) == 0)
                return true;
    return false;
}

/* Both interfaces are there and in one bridge, but it is not what the ring runs with. */
static bool moved(lnx_t *l, const lnx_ring_t *r)
{
    lnx_link_info_t now[2];
    bool other = false;
    for (int q = 0; q < 2; q++) {
        const erps_port_cfg_t *port = &r->ring->config->cfg.port[q];
        unsigned index = if_nametoindex(port->name);
        if (!index || lnx_nl_get_link(l, (int)index, &now[q]) != 0)
            return false;
        other = other || index != port->handle || now[q].master != r->bridge;
    }
    return other && now[0].master && now[0].master == now[1].master;
}

static void restart(lnx_t *l, const char *ring)
{
    char name[ERPS_NAME_MAX], why[160] = "";
    memcpy(name, ring, sizeof name);
    lnx_log(l, ERPS_LOG_NOTICE, "%s: a ring port was created again or has moved to another bridge", name);
    erps_err_t rc = erps_rt_ring_get(l->rt, name, &l->config);
    if (rc == ERPS_OK)
        rc = erps_rt_ring_apply(l->rt, &l->config, ERPS_APPLY_RESTART_ALWAYS, why, sizeof why);
    if (rc != ERPS_OK)
        lnx_log(l, ERPS_LOG_WARN, "%s: waits to start again: %s", name, why[0] ? why : erps_strerror(rc));
}

static void check_rings(lnx_t *l)
{
    l->checks++;
    for (lnx_ring_t *r = l->rings; r;) {
        bool seen = r->checked == l->checks;
        r->checked = l->checks; /* a ring that starts gets it too: one try each */
        if (!seen && moved(l, r)) {
            restart(l, r->ring->config->cfg.name);
            r = l->rings; /* the list has changed */
        } else {
            r = r->next;
        }
    }
}

/* ---- events ---------------------------------------------------------------------------------------- */

static void link_message(lnx_t *l, const struct nlmsghdr *m)
{
    const struct ifinfomsg *ifi = (const void *)((const uint8_t *)m + NLMSG_HDRLEN);
    const bool gone = m->nlmsg_type == RTM_DELLINK;
    lnx_link_info_t now;
    if (lnx_nl_parse_link(m, &now) != 0)
        return;
    lnx_port_t *p = lnx_port_find(l, now.ifindex);
    /* For a bridge port the kernel sends messages of two families. RTM_DELLINK of AF_BRIDGE says that the
     * port has left the bridge, not that it is gone. The other family says so too. */
    if (ifi->ifi_family == AF_BRIDGE) {
        if (p && !gone)
            check_vlans(l, &now);
        l->ccm_news = l->ccm_news || !p; /* it may be about a bridge */
        return;
    }
    if (ifi->ifi_family != AF_UNSPEC)
        return;
    if (p) {
        p->out = p->out || gone || now.master != p->bridge;
        /* After it has been out, port_link() reports it. */
        if (p->out)
            l->check = l->check || (!gone && now.master);
        if (p->out || !lnx_nl_link_up(now.flags))
            (void)erps_rt_link(l->rt, (uint32_t)p->ifindex, false);
        else
            (void)erps_rt_link(l->rt, (uint32_t)p->ifindex, true);
    } else if (!gone && now.master && named_in_a_ring(l, now.name)) {
        l->check = true;
    }
    for (const lnx_ring_t *r = l->rings; r && now.is_bridge && now.vlan_filtering == 0; r = r->next)
        if (r->bridge == now.ifindex)
            lnx_log(l, ERPS_LOG_ERR, "%s: there may be a loop: vlan_filtering of bridge %s is off, so the "
                    "ring ports are not blocked", r->ring->config->cfg.name, now.name);
}

/* All events are read: act on the state that is left. */
static void settle(lnx_t *l)
{
    if (l->links_stale) /* a port may have been out without our knowledge */
        for (lnx_port_t *p = l->ports; p; p = p->next)
            p->out = true;
    if (l->links_stale || l->check) {
        erps_rt_resync(l->rt);
        check_rings(l);
    }
    if (l->links_stale || l->ccm_news)
        lnx_cfm_news(l);
    l->links_stale = l->check = l->ccm_news = false;
}

void lnx_watch_events(void *ctx, int fd, unsigned events)
{
    lnx_t *l = ctx;
    (void)events;
    for (unsigned batch = 0; batch < 64; batch++) {
        uint8_t *data = NULL;
        size_t remain = 0;
        struct sockaddr_nl sender;
        int rc = lnx_nl_receive(fd, true, &data, &remain, &sender);
        if (rc == -EAGAIN || rc == -EWOULDBLOCK) {
            settle(l); /* only now: events that were still queued are older than what is read then */
            return;
        }
        if (rc < 0) {
            lnx_log(l, ERPS_LOG_WARN, "lost link events (%s): reading the link state again", strerror(-rc));
            l->links_stale = true; /* do not act on the queued events: they may be outdated */
            if (rc == -ENOBUFS || rc == -EMSGSIZE || rc == -ENOMEM)
                continue;
            settle(l); /* an error that may stay */
            return;
        }
        for (const uint8_t *cursor = data; sender.nl_pid == 0 && remain >= sizeof(struct nlmsghdr);) {
            const struct nlmsghdr *m = (const struct nlmsghdr *)cursor;
            size_t step = lnx_nl_step(m, remain);
            if (!step)
                break;
            cursor += step;
            remain -= step;
            if (!l->links_stale)
                link_message(l, m);
        }
        if (sender.nl_pid == 0 && remain != 0) {
            lnx_log(l, ERPS_LOG_WARN, "malformed link netlink datagram");
            l->links_stale = true;
        }
        free(data);
    }
    /* Enough for one round. The runtime calls again if there is more, but not if that was all. */
    struct pollfd more = { .fd = fd, .events = POLLIN };
    if (poll(&more, 1, 0) == 0)
        settle(l);
}
