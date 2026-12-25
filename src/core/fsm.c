/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * R-APS request processing — G.8032 §10.1.2, Table 10-2.
 *
 * The table below is a literal transcription of Table 10-2: one entry per (node state, top
 * priority request) with the spec's row number, an action function and the next node state.
 * Action functions are named after the action lists they implement and are shared by rows
 * with identical lists. Row numbers flow into the transition history and row-coverage
 * bitmap, so a trace line can be checked directly against the Recommendation.
 *
 * Action vocabulary (§10.1.2 a–r) is implemented by the small helpers in the next section.
 */
#include "erps_internal.h"

/* ------------------------------------------------------------------------------------------ */
/* Actions a)–r)                                                                               */
/* ------------------------------------------------------------------------------------------ */

static void block(erps_t *e, erps_port_t p)
{
    erpsi_port_set(e, p, true);
}

static void unblock(erps_t *e, erps_port_t p)
{
    erpsi_port_set(e, p, false);
}

/* a) Block requested ring port */
static void block_requested(erps_t *e, const erps_req_t *r)
{
    block(e, r->port);
}

/* b) Unblock non-requested ring port */
static void unblock_non_requested(erps_t *e, const erps_req_t *r)
{
    unblock(e, erpsi_other(r->port));
}

/* c) Block failed ring port (every port with a declared SF) */
static void block_failed(erps_t *e)
{
    for (int p = 0; p < 2; p++)
        if (e->port[p].sf)
            block(e, (erps_port_t)p);
}

/* d) Unblock non-failed ring port (every port without SF) */
static void unblock_non_failed(erps_t *e)
{
    for (int p = 0; p < 2; p++)
        if (!e->port[p].sf)
            unblock(e, (erps_port_t)p);
}

/* e) Block RPL port */
static void block_rpl(erps_t *e)
{
    block(e, e->cfg.rpl_port);
}

/* f) Unblock non-RPL port: every ring port that is not the RPL port. A node without an RPL
 *    role has no RPL port, so both of its ports are non-RPL ports. */
static void unblock_non_rpl(erps_t *e)
{
    for (int p = 0; p < 2; p++) {
        bool is_rpl = e->cfg.role != ERPS_ROLE_NONE && (erps_port_t)p == e->cfg.rpl_port;
        if (!is_rpl)
            unblock(e, (erps_port_t)p);
    }
}

/* g) Block one ring port / h) Unblock other ring port. Port 0 is "the one" (deterministic). */
static void block_one(erps_t *e)
{
    block(e, ERPS_PORT0);
}

static void unblock_other(erps_t *e)
{
    unblock(e, ERPS_PORT1);
}

/* i) Unblock ring ports */
static void unblock_ring_ports(erps_t *e)
{
    unblock(e, ERPS_PORT0);
    unblock(e, ERPS_PORT1);
}

/* j)–m) WTR / WTB: start does not restart a running timer; stop resets it, no Expires. */
static void start_wtr(erps_t *e)
{
    if (e->wtr_deadline == ERPS_TIME_NEVER) {
        e->wtr_deadline = erpsi_deadline_after(e, e->cfg.wtr_ms);
        erpsi_trace_action(e, ERPS_ACT_START_WTR);
    }
}

static void stop_wtr(erps_t *e)
{
    if (e->wtr_deadline != ERPS_TIME_NEVER) {
        e->wtr_deadline = ERPS_TIME_NEVER;
        erpsi_trace_action(e, ERPS_ACT_STOP_WTR);
    }
}

static void start_wtb(erps_t *e)
{
    if (e->wtb_deadline == ERPS_TIME_NEVER) {
        e->wtb_deadline = erpsi_deadline_after(e, (uint64_t)e->cfg.guard_ms + ERPS_WTB_EXTRA_MS);
        erpsi_trace_action(e, ERPS_ACT_START_WTB);
    }
}

static void stop_wtb(erps_t *e)
{
    if (e->wtb_deadline != ERPS_TIME_NEVER) {
        e->wtb_deadline = ERPS_TIME_NEVER;
        erpsi_trace_action(e, ERPS_ACT_STOP_WTB);
    }
}

/* n) Start guard timer — (re)starts it. o) Stop guard timer. */
static void start_guard(erps_t *e)
{
    e->guard_deadline = erpsi_deadline_after(e, e->cfg.guard_ms);
    erpsi_trace_action(e, ERPS_ACT_START_GUARD);
}

static void stop_guard(erps_t *e)
{
    if (e->guard_deadline != ERPS_TIME_NEVER) {
        e->guard_deadline = ERPS_TIME_NEVER;
        erpsi_trace_action(e, ERPS_ACT_STOP_GUARD);
    }
}

/* p) Stop Tx R-APS */
static void stop_tx(erps_t *e)
{
    erpsi_tx_stop(e);
}

/* r) Flush FDB */
static void flush(erps_t *e)
{
    erpsi_trace_action(e, ERPS_ACT_FLUSH);
    erpsi_flush_request(e);
}

/*
 * Blocked port reference to transmit (§10.3 h3): the port this row is about if it is blocked,
 * otherwise the only blocked port, otherwise 0 ("if two ring links are blocked, the encoded
 * value can be either value").
 */
static uint8_t bpr_for(const erps_t *e, erps_port_t subject)
{
    bool b0 = e->port[0].blocked, b1 = e->port[1].blocked;
    if (subject != ERPS_PORT_NONE && e->port[subject].blocked)
        return (uint8_t)subject;
    if (b1 && !b0)
        return 1;
    return 0;
}

/* q) Tx R-APS (msgtype, status_bits) */
static void tx(erps_t *e, uint8_t code, bool rb, bool dnf, erps_port_t subject)
{
    erps_raps_msg_t m;
    ERPS_PORT_MEMSET(&m, 0, sizeof m);
    m.req = code;
    m.rb = rb;
    m.dnf = dnf;
    m.bpr = bpr_for(e, subject);
    m.status = erps_status_octet(rb, dnf, m.bpr);
    ERPS_PORT_MEMCPY(m.node_id, e->cfg.node_id, 6);
    erpsi_tx_start(e, &m);
}

static bool any_port_blocked(const erps_t *e)
{
    return e->port[0].blocked || e->port[1].blocked;
}

static bool both_ports_unblocked(const erps_t *e)
{
    return !e->port[0].blocked && !e->port[1].blocked;
}

/* The "failed ring port" of a local SF request: all ports with SF; the subject for BPR is the
 * port named by the request (most recent failure) when it is still failed. */
static bool failed_ports_all_blocked(const erps_t *e)
{
    bool any = false;
    for (int p = 0; p < 2; p++) {
        if (e->port[p].sf) {
            any = true;
            if (!e->port[p].blocked)
                return false;
        }
    }
    return any;
}

static erps_port_t failed_subject(const erps_t *e, const erps_req_t *r)
{
    if (r->port != ERPS_PORT_NONE && e->port[r->port].sf)
        return r->port;
    if (e->port[0].sf)
        return ERPS_PORT0;
    if (e->port[1].sf)
        return ERPS_PORT1;
    return ERPS_PORT_NONE;
}

static int node_id_higher_than_own(const erps_t *e, const erps_req_t *r)
{
    return erps_node_id_cmp(r->raps.node_id, e->cfg.node_id) > 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Row action lists                                                                            */
/* ------------------------------------------------------------------------------------------ */

typedef erps_state_t (*fsm_fn)(erps_t *e, const erps_req_t *r, erps_state_t next);

static erps_state_t no_action(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    (void)e;
    (void)r;
    return next;
}

/* Rows 3, 17, 31 (FS) and 9 (MS): operator switch on a requested port. */
static void switch_to_requested(erps_t *e, const erps_req_t *r, uint8_t code)
{
    if (e->port[r->port].blocked) {
        tx(e, code, false, true, r->port);
        unblock_non_requested(e, r);
    } else {
        block_requested(e, r);
        tx(e, code, false, false, r->port);
        unblock_non_requested(e, r);
        flush(e);
    }
}

/* Rows 3, 17, 31 */
static erps_state_t fs_switch(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    switch_to_requested(e, r, ERPS_RAPS_FS);
    return next;
}

/* Row 9 */
static erps_state_t ms_switch(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    switch_to_requested(e, r, ERPS_RAPS_MS);
    return next;
}

/* Row 59: as row 3, then if owner stop WTR/WTB */
static erps_state_t fs_switch_from_pending(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    switch_to_requested(e, r, ERPS_RAPS_FS);
    if (erpsi_is_owner(e)) {
        stop_wtr(e);
        stop_wtb(e);
    }
    return next;
}

/* Row 65: if owner stop WTR/WTB, then as row 9 */
static erps_state_t ms_switch_from_pending(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    if (erpsi_is_owner(e)) {
        stop_wtr(e);
        stop_wtb(e);
    }
    switch_to_requested(e, r, ERPS_RAPS_MS);
    return next;
}

/* Row 45: additional FS on a node already in FS state */
static erps_state_t fs_in_fs(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    block_requested(e, r);
    tx(e, ERPS_RAPS_FS, false, false, r->port);
    flush(e);
    return next;
}

/* Rows 4, 18, 32: R-APS(FS) */
static erps_state_t raps_fs(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    (void)r;
    unblock_ring_ports(e);
    stop_tx(e);
    return next;
}

/* Row 60 */
static erps_state_t raps_fs_from_pending(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    raps_fs(e, r, next);
    if (erpsi_is_owner(e)) {
        stop_wtr(e);
        stop_wtb(e);
    }
    return next;
}

/* Rows 5, 19, 33: local SF */
static void local_sf_actions(erps_t *e, const erps_req_t *r)
{
    erps_port_t subject = failed_subject(e, r);
    if (failed_ports_all_blocked(e)) {
        tx(e, ERPS_RAPS_SF, false, true, subject);
        unblock_non_failed(e);
    } else {
        block_failed(e);
        tx(e, ERPS_RAPS_SF, false, false, subject);
        unblock_non_failed(e);
        flush(e);
    }
}

static erps_state_t local_sf(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    local_sf_actions(e, r);
    return next;
}

/* Row 61 */
static erps_state_t local_sf_from_pending(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    local_sf_actions(e, r);
    if (erpsi_is_owner(e)) {
        stop_wtr(e);
        stop_wtb(e);
    }
    return next;
}

/* Rows 7, 8, 35: R-APS(SF) / R-APS(MS) accepted */
static erps_state_t unblock_non_failed_stop_tx(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    (void)r;
    unblock_non_failed(e);
    stop_tx(e);
    return next;
}

/* Rows 63, 64 */
static erps_state_t unblock_non_failed_stop_tx_from_pending(erps_t *e, const erps_req_t *r,
                                                            erps_state_t next)
{
    unblock_non_failed_stop_tx(e, r, next);
    if (erpsi_is_owner(e)) {
        stop_wtr(e);
        stop_wtb(e);
    }
    return next;
}

/* Row 14: R-APS(NR,RB) in Idle */
static erps_state_t raps_nr_rb_idle(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    (void)r;
    unblock_non_rpl(e);
    if (!erpsi_is_owner(e))
        stop_tx(e);
    return next;
}

/* Row 15: R-APS(NR) in Idle */
static erps_state_t raps_nr_idle(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    if (e->cfg.role == ERPS_ROLE_NONE && node_id_higher_than_own(e, r)) {
        unblock_non_failed(e);
        stop_tx(e);
    }
    return next;
}

/* Row 20: local clear SF in Protection */
static erps_state_t clear_sf_protection(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    start_guard(e);
    tx(e, ERPS_RAPS_NR, false, false, r->port);
    if (erpsi_is_owner(e) && erpsi_revertive(e))
        start_wtr(e);
    return next;
}

/* Row 29: R-APS(NR) in Protection */
static erps_state_t owner_start_wtr(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    (void)r;
    if (erpsi_is_owner(e) && erpsi_revertive(e))
        start_wtr(e);
    return next;
}

/* Rows 43, 57: R-APS(NR) in MS / FS */
static erps_state_t owner_start_wtb(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    (void)r;
    if (erpsi_is_owner(e) && erpsi_revertive(e))
        start_wtb(e);
    return next;
}

/* Rows 30, 44: Clear in MS / FS (the node keeps its port blocked, §10.2.3.1 / §10.2.4.1) */
static erps_state_t clear_command(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    (void)r;
    if (any_port_blocked(e)) {
        start_guard(e);
        tx(e, ERPS_RAPS_NR, false, false, ERPS_PORT_NONE);
        if (erpsi_is_owner(e) && erpsi_revertive(e))
            start_wtb(e);
    }
    return next;
}

/* Row 36: R-APS(MS) in MS. Footnote a): if both ring ports are unblocked, stay in C. */
static erps_state_t raps_ms_in_ms(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    if (both_ports_unblocked(e))
        return ERPS_STATE_MANUAL_SWITCH;
    return clear_command(e, r, next);
}

/* Reversion by the RPL owner (rows 58, 66, 68): block the RPL and announce (NR,RB). */
static void owner_revert(erps_t *e)
{
    if (e->port[e->cfg.rpl_port].blocked) {
        tx(e, ERPS_RAPS_NR, true, true, e->cfg.rpl_port);
        unblock_non_rpl(e);
    } else {
        block_rpl(e);
        tx(e, ERPS_RAPS_NR, true, false, e->cfg.rpl_port);
        unblock_non_rpl(e);
        flush(e);
    }
}

/* Row 58: Clear in Pending (owner only — the local priority logic admits no other Clear) */
static erps_state_t clear_pending(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    (void)r;
    if (erpsi_is_owner(e)) {
        stop_wtr(e);
        stop_wtb(e);
        owner_revert(e);
    }
    return next;
}

/* Row 66: WTR Expires */
static erps_state_t wtr_expires(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    (void)r;
    if (erpsi_is_owner(e)) {
        stop_wtb(e);
        owner_revert(e);
    }
    return next;
}

/* Row 68: WTB Expires */
static erps_state_t wtb_expires(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    (void)r;
    if (erpsi_is_owner(e)) {
        stop_wtr(e);
        owner_revert(e);
    }
    return next;
}

/* Row 70: R-APS(NR,RB) in Pending */
static erps_state_t raps_nr_rb_pending(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    (void)r;
    if (erpsi_is_owner(e)) {
        stop_wtr(e);
        stop_wtb(e);
    }
    if (e->cfg.role == ERPS_ROLE_NONE) {
        unblock_ring_ports(e);
        stop_tx(e);
    }
    if (erpsi_is_neighbour(e)) {
        block_rpl(e);
        unblock_non_rpl(e);
        stop_tx(e);
    }
    return next;
}

/* Row 71: R-APS(NR) in Pending */
static erps_state_t raps_nr_pending(erps_t *e, const erps_req_t *r, erps_state_t next)
{
    if (node_id_higher_than_own(e, r)) {
        unblock_non_failed(e);
        stop_tx(e);
    }
    return next;
}

/* ------------------------------------------------------------------------------------------ */
/* Table 10-2                                                                                  */
/* ------------------------------------------------------------------------------------------ */

struct fsm_row {
    uint8_t row;            /* row number in Table 10-2 */
    erps_state_t state;
    erps_req_type_t req;
    fsm_fn fn;
    erps_state_t next;
};

#define A ERPS_STATE_IDLE
#define B ERPS_STATE_PROTECTION
#define C ERPS_STATE_MANUAL_SWITCH
#define D ERPS_STATE_FORCED_SWITCH
#define E ERPS_STATE_PENDING

/* Rows 2..71 in the order of the Recommendation: per state, the requests by falling priority. That is
 * also the order of erps_req_type_t, so the row of a (state, request) pair is found by arithmetic. */
#define FSM_REQS 14
#define FSM_FIRST_ROW 2

static const struct fsm_row fsm_table[5 * FSM_REQS] = {
    {  2, A, ERPS_REQ_CLEAR,          no_action,                               A },
    {  3, A, ERPS_REQ_FS,             fs_switch,                               D },
    {  4, A, ERPS_REQ_RAPS_FS,        raps_fs,                                 D },
    {  5, A, ERPS_REQ_LOCAL_SF,       local_sf,                                B },
    {  6, A, ERPS_REQ_LOCAL_CLEAR_SF, no_action,                               A },
    {  7, A, ERPS_REQ_RAPS_SF,        unblock_non_failed_stop_tx,              B },
    {  8, A, ERPS_REQ_RAPS_MS,        unblock_non_failed_stop_tx,              C },
    {  9, A, ERPS_REQ_MS,             ms_switch,                               C },
    { 10, A, ERPS_REQ_WTR_EXPIRES,    no_action,                               A },
    { 11, A, ERPS_REQ_WTR_RUNNING,    no_action,                               A },
    { 12, A, ERPS_REQ_WTB_EXPIRES,    no_action,                               A },
    { 13, A, ERPS_REQ_WTB_RUNNING,    no_action,                               A },
    { 14, A, ERPS_REQ_RAPS_NR_RB,     raps_nr_rb_idle,                         A },
    { 15, A, ERPS_REQ_RAPS_NR,        raps_nr_idle,                            A },

    { 16, B, ERPS_REQ_CLEAR,          no_action,                               B },
    { 17, B, ERPS_REQ_FS,             fs_switch,                               D },
    { 18, B, ERPS_REQ_RAPS_FS,        raps_fs,                                 D },
    { 19, B, ERPS_REQ_LOCAL_SF,       local_sf,                                B },
    { 20, B, ERPS_REQ_LOCAL_CLEAR_SF, clear_sf_protection,                     E },
    { 21, B, ERPS_REQ_RAPS_SF,        no_action,                               B },
    { 22, B, ERPS_REQ_RAPS_MS,        no_action,                               B },
    { 23, B, ERPS_REQ_MS,             no_action,                               B },
    { 24, B, ERPS_REQ_WTR_EXPIRES,    no_action,                               B },
    { 25, B, ERPS_REQ_WTR_RUNNING,    no_action,                               B },
    { 26, B, ERPS_REQ_WTB_EXPIRES,    no_action,                               B },
    { 27, B, ERPS_REQ_WTB_RUNNING,    no_action,                               B },
    { 28, B, ERPS_REQ_RAPS_NR_RB,     no_action,                               E },
    { 29, B, ERPS_REQ_RAPS_NR,        owner_start_wtr,                         E },

    { 30, C, ERPS_REQ_CLEAR,          clear_command,                           E },
    { 31, C, ERPS_REQ_FS,             fs_switch,                               D },
    { 32, C, ERPS_REQ_RAPS_FS,        raps_fs,                                 D },
    { 33, C, ERPS_REQ_LOCAL_SF,       local_sf,                                B },
    { 34, C, ERPS_REQ_LOCAL_CLEAR_SF, no_action,                               C },
    { 35, C, ERPS_REQ_RAPS_SF,        unblock_non_failed_stop_tx,              B },
    { 36, C, ERPS_REQ_RAPS_MS,        raps_ms_in_ms,                           E },
    { 37, C, ERPS_REQ_MS,             no_action,                               C },
    { 38, C, ERPS_REQ_WTR_EXPIRES,    no_action,                               C },
    { 39, C, ERPS_REQ_WTR_RUNNING,    no_action,                               C },
    { 40, C, ERPS_REQ_WTB_EXPIRES,    no_action,                               C },
    { 41, C, ERPS_REQ_WTB_RUNNING,    no_action,                               C },
    { 42, C, ERPS_REQ_RAPS_NR_RB,     no_action,                               E },
    { 43, C, ERPS_REQ_RAPS_NR,        owner_start_wtb,                         E },

    { 44, D, ERPS_REQ_CLEAR,          clear_command,                           E },
    { 45, D, ERPS_REQ_FS,             fs_in_fs,                                D },
    { 46, D, ERPS_REQ_RAPS_FS,        no_action,                               D },
    { 47, D, ERPS_REQ_LOCAL_SF,       no_action,                               D },
    { 48, D, ERPS_REQ_LOCAL_CLEAR_SF, no_action,                               D },
    { 49, D, ERPS_REQ_RAPS_SF,        no_action,                               D },
    { 50, D, ERPS_REQ_RAPS_MS,        no_action,                               D },
    { 51, D, ERPS_REQ_MS,             no_action,                               D },
    { 52, D, ERPS_REQ_WTR_EXPIRES,    no_action,                               D },
    { 53, D, ERPS_REQ_WTR_RUNNING,    no_action,                               D },
    { 54, D, ERPS_REQ_WTB_EXPIRES,    no_action,                               D },
    { 55, D, ERPS_REQ_WTB_RUNNING,    no_action,                               D },
    { 56, D, ERPS_REQ_RAPS_NR_RB,     no_action,                               E },
    { 57, D, ERPS_REQ_RAPS_NR,        owner_start_wtb,                         E },

    { 58, E, ERPS_REQ_CLEAR,          clear_pending,                           A },
    { 59, E, ERPS_REQ_FS,             fs_switch_from_pending,                  D },
    { 60, E, ERPS_REQ_RAPS_FS,        raps_fs_from_pending,                    D },
    { 61, E, ERPS_REQ_LOCAL_SF,       local_sf_from_pending,                   B },
    { 62, E, ERPS_REQ_LOCAL_CLEAR_SF, no_action,                               E },
    { 63, E, ERPS_REQ_RAPS_SF,        unblock_non_failed_stop_tx_from_pending, B },
    { 64, E, ERPS_REQ_RAPS_MS,        unblock_non_failed_stop_tx_from_pending, C },
    { 65, E, ERPS_REQ_MS,             ms_switch_from_pending,                  C },
    { 66, E, ERPS_REQ_WTR_EXPIRES,    wtr_expires,                             A },
    { 67, E, ERPS_REQ_WTR_RUNNING,    no_action,                               E },
    { 68, E, ERPS_REQ_WTB_EXPIRES,    wtb_expires,                             A },
    { 69, E, ERPS_REQ_WTB_RUNNING,    no_action,                               E },
    { 70, E, ERPS_REQ_RAPS_NR_RB,     raps_nr_rb_pending,                      A },
    { 71, E, ERPS_REQ_RAPS_NR,        raps_nr_pending,                         E },
};

#undef A
#undef B
#undef C
#undef D
#undef E

static_assert(ERPS_REQ_CLEAR - ERPS_REQ_RAPS_NR + 1 == FSM_REQS, "Table 10-2 has 14 requests");
static_assert(ERPS_STATE_PENDING - ERPS_STATE_IDLE + 1 == 5, "Table 10-2 has 5 states");
static_assert(FSM_FIRST_ROW + 5 * FSM_REQS - 1 == ERPS_ROWS, "Table 10-2 ends with row 71");

static const struct fsm_row *row_for(erps_state_t s, erps_req_type_t t)
{
    if (!erpsi_state_valid(s) || (int)t < (int)ERPS_REQ_RAPS_NR || (int)t > (int)ERPS_REQ_CLEAR)
        return NULL;
    const struct fsm_row *row =
        &fsm_table[((int)s - ERPS_STATE_IDLE) * FSM_REQS + (ERPS_REQ_CLEAR - (int)t)];
    return row->state == s && row->req == t ? row : NULL;
}

uint8_t erpsi_fsm_row(erps_state_t s, erps_req_type_t t)
{
    const struct fsm_row *row = row_for(s, t);
    return row ? row->row : 0;
}

bool erpsi_fsm_row_is_noop(erps_state_t s, erps_req_type_t t)
{
    const struct fsm_row *row = row_for(s, t);
    return !row || (row->fn == no_action && row->next == s);
}

/* ------------------------------------------------------------------------------------------ */
/* Execution                                                                                   */
/* ------------------------------------------------------------------------------------------ */

static void mark_row(erps_t *e, uint8_t row)
{
    if (row >= 1 && row <= ERPS_ROWS)
        e->rows_hit[row / 8] = (uint8_t)(e->rows_hit[row / 8] | (1u << (row % 8)));
}

static void set_state(erps_t *e, erps_state_t to, uint8_t row, erps_req_type_t req)
{
    erps_state_t from = e->state;
    if (from == to)
        return;
    e->state = to;
    e->state_changed = true;
    e->last_change = e->now;
    e->ctr.state_changes++;

    /* §10.1.9: a local command overridden by a higher top-priority request is forgotten. The
     * latch lives exactly as long as the node stays in the state the command created. */
    if (from == ERPS_STATE_MANUAL_SWITCH)
        e->ms_active = false;
    if (from == ERPS_STATE_FORCED_SWITCH)
        e->fs_active = false;

    ERPS_LOG(e, INFO, FSM, "state %s -> %s (row %u, %s)", erps_state_str(from),
              erps_state_str(to), row, erps_req_type_str(req));
    erps_event_t ev = erpsi_event(ERPS_EV_STATE_CHANGE);
    ev.u.state.from = from;
    ev.u.state.to = to;
    ev.u.state.row = row;
    ev.u.state.req = req;
    erpsi_notify(e, &ev);
}

void erpsi_fsm_init(erps_t *e)
{
    erps_req_t req;
    ERPS_PORT_MEMSET(&req, 0, sizeof req);
    req.type = ERPS_REQ_INIT;
    req.port = ERPS_PORT_NONE;
    erpsi_trace_begin(e, &req, 1);

    /* Row 1 */
    stop_guard(e);
    stop_wtr(e);
    stop_wtb(e);
    if (erpsi_is_owner(e)) {
        block_rpl(e);
        unblock_non_rpl(e);
        tx(e, ERPS_RAPS_NR, false, false, e->cfg.rpl_port);
        if (erpsi_revertive(e)) {
            if (e->cfg.init_wtb)
                start_wtb(e); /* App. VIII Table VIII.1 row 1 (opt-in) */
            else
                start_wtr(e);
        }
    } else if (erpsi_is_neighbour(e)) {
        block_rpl(e);
        unblock_non_rpl(e);
        tx(e, ERPS_RAPS_NR, false, false, e->cfg.rpl_port);
    } else {
        block_one(e);
        unblock_other(e);
        tx(e, ERPS_RAPS_NR, false, false, ERPS_PORT0);
    }

    e->state = ERPS_STATE_INIT;
    set_state(e, ERPS_STATE_PENDING, 1, ERPS_REQ_INIT);
    e->top = req;
    e->last_row = 1;
    mark_row(e, 1);
    e->ctr.fsm_runs++;
    erpsi_trace_end(e);
}

void erpsi_fsm_run(erps_t *e, const erps_req_t *req)
{
    const struct fsm_row *row = row_for(e->state, req->type);
    if (!row) {
        /* Every (state, request) pair of Table 10-2 is defined, so one of the two is damaged. */
        erpsi_internal_error(e, "no row of Table 10-2 for this state and request");
        return;
    }

    erpsi_trace_begin(e, req, row->row);
    erps_state_t next = row->fn(e, req, row->next);
    set_state(e, next, row->row, req->type);
    e->top = *req;
    e->last_row = row->row;
    mark_row(e, row->row);
    e->ctr.fsm_runs++;
    erpsi_trace_end(e);
}

void erpsi_test_set_state(erps_t *e, erps_state_t s)
{
    e->state = s;
}
