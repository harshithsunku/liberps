/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The switch of a node. A ring port forwards the VLANs that a ring has opened on it and nothing else, so
 * there can be no loop in a VLAN that no ring protects; a host port forwards all VLANs. A frame without a tag
 * belongs to VLAN 1. R-APS and CCM go to the library or to the ASIC; other frames to 01-80-C2-00-00-0x end
 * here.
 */
#include "node.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define AGE ERPS_SEC(300)

static bool chance(unsigned percent)
{
    static _Thread_local unsigned state;
    if (percent == 0u)
        return false;
    if (!state)
        state = (unsigned)node_now() | 1u;
    return (unsigned)rand_r(&state) % 100u < percent;
}

int node_port_send(struct node_port *p, const uint8_t *frame, size_t len)
{
    if (atomic_load(&p->cut) || chance(atomic_load(&p->loss_tx))) {
        atomic_fetch_add(&p->lost, 1u);
        return 0;
    }
    atomic_fetch_add(&p->tx, 1u);
    node_capture_frame(p, frame, len, true);
    return p->link->send(p, frame, len);
}

void node_port_receive(struct node_port *p, const uint8_t *frame, size_t len)
{
    if (len < 18u)
        return;
    if (atomic_load(&p->cut) || chance(atomic_load(&p->loss_rx))) {
        atomic_fetch_add(&p->lost, 1u);
        return;
    }
    atomic_fetch_add(&p->rx, 1u);
    node_capture_frame(p, frame, len, false);
    node_switch_rx(p->node, p, frame, len);
}

void node_port_link(struct node_port *p, bool up)
{
    up = up && !atomic_load(&p->cut);
    if (up == p->up)
        return;
    p->up = up;
    if (p->node->rt)
        (void)erps_rt_link(p->node->rt, p->number, up);
}

/* ---- MAC addresses ------------------------------------------------------------------------------- */

static unsigned place(uint16_t vid, const uint8_t *mac)
{
    unsigned h = vid;
    for (int i = 0; i < 6; i++)
        h = h * 31u + mac[i];
    return h % 4096u;
}

static void learn(struct node *n, uint16_t vid, const uint8_t *mac, unsigned port, erps_time_t now)
{
    unsigned i = place(vid, mac);
    n->sw.fdb[i].seen = now;
    n->sw.fdb[i].vid = vid;
    memcpy(n->sw.fdb[i].mac, mac, 6);
    n->sw.fdb[i].port = (uint8_t)port;
}

/* The port behind which @mac is, or NULL. */
static struct node_port *find(struct node *n, uint16_t vid, const uint8_t *mac, erps_time_t now)
{
    unsigned i = place(vid, mac);
    bool known = n->sw.fdb[i].seen != 0u && now - n->sw.fdb[i].seen < AGE && n->sw.fdb[i].vid == vid &&
                 memcmp(n->sw.fdb[i].mac, mac, 6) == 0;
    return known ? node_port(n, n->sw.fdb[i].port) : NULL;
}

void node_switch_flush(struct node *n, const struct node_port *p, const erps_vlans_t *vlans)
{
    for (unsigned i = 0; i < 4096u; i++)
        if (n->sw.fdb[i].port == p->number && erps_vlans_has(vlans, n->sw.fdb[i].vid))
            n->sw.fdb[i].seen = 0;
}

void node_switch_set(struct node_port *p, const erps_vlans_t *vlans, bool open)
{
    for (unsigned i = 0; i < sizeof vlans->bits; i++)
        p->open.bits[i] = (uint8_t)(open ? p->open.bits[i] | vlans->bits[i]
                                         : p->open.bits[i] & ~vlans->bits[i]);
}

/* ---- frames ------------------------------------------------------------------------------------------ */

static bool forwards(const struct node_port *p, uint16_t vid)
{
    return p->host || erps_vlans_has(&p->open, vid);
}

/* Is it for the library or the ASIC? *flood: the switch forwards it all the same. */
static bool is_control(struct node *n, struct node_port *p, const uint8_t *frame, size_t len, unsigned type,
                       bool *flood)
{
    static const uint8_t raps[5] = { 0x01, 0x19, 0xA7, 0x00, 0x00 },
                         group[5] = { 0x01, 0x80, 0xC2, 0x00, 0x00 };
    *flood = false;
    if (memcmp(frame, group, 5) == 0 && frame[5] < 0x10u)
        return true; /* spanning tree, LLDP: never forwarded */
    if (type != 0x8902u || !p)
        return false;
    if (memcmp(frame, raps, 5) == 0) {
        *flood = n->hw_raps;
        (void)erps_rt_rx(n->rt, p->number, frame, len);
        return true;
    }
    if (memcmp(frame, group, 5) != 0 && memcmp(frame, p->mac, 6) != 0)
        return false;
    if (n->asic)
        node_asic_rx(n, p, frame, len);
    (void)erps_rt_rx(n->rt, p->number, frame, len);
    return true;
}

void node_switch_rx(struct node *n, struct node_port *p, const uint8_t *frame, size_t len)
{
    erps_time_t now = node_now();
    size_t header;
    unsigned type;
    bool raps = false;
    uint16_t vid = node_frame_vlan(frame, &type, &header);
    if (is_control(n, p, frame, len, type, &raps) && !raps)
        return;
    if (vid == 0u)
        vid = 1u;
    if (p && !forwards(p, vid)) {
        n->sw.blocked++;
        return;
    }
    if (p && !(frame[6] & 1u))
        learn(n, vid, frame + 6, p->number, now);
    struct node_port *to = frame[0] & 1u ? NULL : find(n, vid, frame, now);
    if (to) {
        if (to != p && forwards(to, vid)) {
            n->sw.forwarded++;
            (void)node_port_send(to, frame, len);
        }
        return;
    }
    if (n->sw.budget == 0u) {
        if (n->sw.dropped++ % 100000u == 0u)
            node_log(n, ERPS_LOG_WARN, "too many frames to flood in VLAN %u: is there a loop?", vid);
        return;
    }
    n->sw.budget--;
    n->sw.flooded++;
    for (unsigned i = 0; i < n->n_ports; i++)
        if (&n->port[i] != p && forwards(&n->port[i], vid) && !(raps && n->port[i].host))
            (void)node_port_send(&n->port[i], frame, len);
    if (p && !raps)
        node_probe_rx(n, frame, len, vid);
}
