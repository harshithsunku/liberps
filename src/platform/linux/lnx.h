/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Linux platform for liberps (used by apps/erpsd).
 *
 * Dataplane model: each ring port is a netdev enslaved to a Linux bridge with vlan_filtering=1.
 *   - Traffic channel blocking (§9.4) = removing the ring's protected VIDs from the bridge port's VLAN
 *     membership (VID filtering); unblocking re-adds them as tagged members.
 *   - The R-APS VLAN is NOT configured on the bridge: R-APS frames are received on each ring port with an
 *     AF_PACKET socket (+ BPF filter, VLAN tag recovered from PACKET_AUXDATA) and forwarded between
 *     ring ports by the library (ERPS_PLATFORM_SW_RAPS_FORWARDING).
 *   - FDB flush (§9.6) = netlink bulk delete of dynamic entries per ring port and protected VID
 *     (RTM_DELNEIGH + NLM_F_BULK), with a dump-and-delete fallback for older kernels.
 *   - Link state = IFF_UP && IFF_LOWER_UP of the ring port, tracked via RTNLGRP_LINK.
 */
#ifndef ERPS_PLATFORM_LINUX_H
#define ERPS_PLATFORM_LINUX_H

#include "erps/erps_rt.h"

typedef struct lnx lnx_t;

/* Pass both to erps_main() or erps_rt_create(). One lnx_t serves one runtime. */
extern const erps_platform_t lnx_platform;
lnx_t *lnx_create(void);
/* After the runtime has ended. */
void lnx_destroy(lnx_t *l);

#endif /* ERPS_PLATFORM_LINUX_H */
