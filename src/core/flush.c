/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Flush logic (§10.1.10) and FDB flush coalescing (§9.6).
 *
 * For each ring port the last (node ID, BPR) pair received is kept. A new pair received on a
 * port that differs from the pair stored for that port and from the pair stored for the other
 * port means the blocked link of the ring moved: the FDB must be flushed — unless the message
 * carries DNF or is our own. R-APS(NR) (without RB) deletes the stored pair of its port without
 * storing a new one. Blocking a ring port deletes both pairs.
 *
 * Several flush triggers during one input (e.g. a row's "Flush FDB" and the flush logic for the
 * same message) are coalesced into a single flush_fdb() call when the input completes, after all
 * port state changes have been applied.
 */
#include "erps_internal.h"

static bool pair_equal(const struct erps_port *pp, const erps_raps_msg_t *m)
{
    return pp->pair_valid && pp->pair_bpr == m->bpr && memcmp(pp->pair_node, m->node_id, 6) == 0;
}

void erpsi_flush_rx(erps_t *e, erps_port_t p, const erps_raps_msg_t *m)
{
    struct erps_port *pp = &e->port[p];
    struct erps_port *po = &e->port[erpsi_other(p)];

    if (m->req == ERPS_RAPS_NR && !m->rb) {
        pp->pair_valid = false; /* deleted, not replaced */
        return;
    }
    if (pair_equal(pp, m))
        return;

    pp->pair_valid = true;
    ERPS_PORT_MEMCPY(pp->pair_node, m->node_id, 6);
    pp->pair_bpr = m->bpr;

    if (pair_equal(po, m))
        return;
    if (m->dnf || memcmp(m->node_id, e->cfg.node_id, 6) == 0)
        return;

    if (ERPS_DBG_ON(e, FLUSH)) {
        char b[24];
        erpsi_fmt_mac(m->node_id, b, sizeof b);
        ERPS_DBG(e, FLUSH, "flush logic: new (%s, %u) on port %d", b, m->bpr, (int)p);
    }
    erpsi_flush_request(e);
}

void erpsi_flush_clear_pairs(erps_t *e)
{
    e->port[0].pair_valid = false;
    e->port[1].pair_valid = false;
}

void erpsi_flush_request(erps_t *e)
{
    e->ctr.flush_requests++;
    e->flush_pending = true;
}

void erpsi_flush_commit(erps_t *e)
{
    if (!e->flush_pending)
        return;
    e->flush_pending = false;
    int rc = e->ops.flush_fdb(e->user);
    if (rc) {
        /* A lost flush would leave stale FDB entries after a topology change: retry. */
        erpsi_platform_error(e, "flush_fdb", rc, ERPS_PORT_NONE);
        e->flush_retry = true;
        if (e->retry_deadline == ERPS_TIME_NEVER)
            e->retry_deadline = erpsi_tadd(e->now, ERPS_PLATFORM_RETRY_US);
        return;
    }
    e->ctr.flushes++;
    ERPS_LOG(e, INFO, FLUSH, "FDB flushed");
    erps_event_t ev = erpsi_event(ERPS_EV_FLUSH);
    erpsi_notify(e, &ev);
}
