/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Other protected VLANs for a ring that is running. The kernel changes one range of VLANs per request, so a
 * change can stop half way. Then all of it is taken back.
 */
#include "lnx_priv.h"

#include <errno.h>
#include <string.h>

/* An interface that is gone or has left its bridge forwards nothing. It gets its VLANs when it comes back. */
static int set_vlans(lnx_t *l, int ifindex, const erps_vlans_t *vlans, bool add)
{
    lnx_link_info_t now;
    int rc = lnx_nl_vlan(l, ifindex, vlans, add);
    return rc < 0 && lnx_nl_port_vlans(l, ifindex, &now) == -ENODEV ? 0 : rc;
}

/* First all that was closed before is closed again, on both ports, and only then the rest is opened.
 * Otherwise a VLAN could be on both ports for a moment. */
static void take_back(lnx_t *l, const erps_port_cfg_t port[2], const lnx_link_info_t before[2],
                      const erps_vlans_t *added, const erps_vlans_t *removed)
{
    bool closed = true;
    for (int open = 0; open < 2; open++) {
        for (int p = 0; p < 2; p++) {
            erps_vlans_t v;
            for (unsigned b = 0; b < sizeof v.bits; b++) {
                unsigned was = before[p].vlans.bits[b];
                v.bits[b] = (uint8_t)((added->bits[b] | removed->bits[b]) & (open ? was : ~was));
            }
            int rc = open && !closed ? -ECANCELED : set_vlans(l, (int)port[p].handle, &v, open);
            if (rc < 0 && open)
                lnx_log(l, ERPS_LOG_ERR, "%s has lost VLANs: %s", port[p].name, strerror(-rc));
            else if (rc < 0)
                lnx_log(l, ERPS_LOG_ERR,
                        "there may be a loop: %s still has VLANs that the ring does not protect: %s",
                        port[p].name, strerror(-rc));
            closed = closed && (open || rc == 0);
        }
    }
}

int lnx_change_vlans(lnx_t *l, const erps_ring_t *ring, const erps_vlans_t *added, const erps_vlans_t *removed)
{
    const erps_port_cfg_t *port = ring->config->cfg.port;
    lnx_link_info_t before[2];
    int rc = 0;
    for (int p = 0; p < 2; p++) {
        memset(&before[p], 0, sizeof before[p]);
        rc = lnx_nl_port_vlans(l, (int)port[p].handle, &before[p]);
        if (rc < 0 && rc != -ENODEV)
            return rc;
    }
    rc = 0;
    for (int open = 0; open < 2; open++) { /* first all that closes a way through this node */
        for (int p = 0; p < 2; p++) {
            const bool forwarding = !(ring->block[p] & ERPS_BLOCK_TRAFFIC);
            if (rc == 0 && forwarding == (bool)open)
                rc = set_vlans(l, (int)port[p].handle, added, open);
            if (rc == 0 && ring->config->shutdown == (open ? ERPS_SHUTDOWN_FORWARD : ERPS_SHUTDOWN_BLOCK))
                rc = set_vlans(l, (int)port[p].handle, removed, open);
        }
    }
    if (rc < 0)
        take_back(l, port, before, added, removed);
    return rc;
}
