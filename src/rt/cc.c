/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Continuity check: one session for each pair of MEPs, in software (../cc/) or in hardware (cc_create() of
 * the platform). Both leave their state in s->in, from where it reaches the ERPS thread as an event, and
 * change() tells the rings about a signal fail.
 *
 * A session in hardware is in the list, and so accepts events, before cc_create() is called and until
 * cc_delete() is called. Its ID is never used again. So no event is lost or reaches the wrong session.
 */
#include "rt_internal.h"

#define GET_INTERVAL ERPS_SEC(1)
#define GET_TRIES 3u
#define PENDING_MIN ERPS_SEC(1)

/* ---- configuration ----------------------------------------------------------------------------------- */

/* A CCM in VLAN @c->vid must not be forwarded by ring @r between its ports. */
static erps_err_t check_vlan(const erps_cc_port_config_t *c, int p, const erps_ring_config_t *r, char *err,
                             size_t errlen)
{
    if (!c->vid)
        return ERPS_OK;
    if (erps_vlans_has(&r->vlans, c->vid))
        return refuse(err, errlen, ERPS_E_CONFIG, "port%d continuity check: VLAN %u is protected by ring %s", p,
                      c->vid, r->cfg.name);
    if (c->vid == r->cfg.raps_vid && c->level >= r->cfg.mel)
        return refuse(err, errlen, ERPS_E_CONFIG,
                      "port%d continuity check: in the R-APS VLAN the level must be lower than mel %u of ring %s",
                      p, r->cfg.mel, r->cfg.name);
    return ERPS_OK;
}

static erps_err_t check_port(const erps_ring_config_t *r, int p, bool all, char *err, size_t errlen)
{
    const erps_cc_port_config_t *c = &r->cc.port[p];
    bool meg = false;
    for (int i = 0; i < ERPS_MEG_ID_LEN; i++)
        meg = meg || c->meg_id[i];
    if (!erps_cc_interval_us(c->interval) || c->level > 7u || c->vid > 4094u || c->pcp > 7u)
        return refuse(err, errlen, ERPS_E_CONFIG,
                      "port%d continuity check: interval, level, vlan or priority is out of range", p);
    if (c->mep > 8191u || c->peer > 8191u)
        return refuse(err, errlen, ERPS_E_CONFIG, "port%d continuity check: a MEP ID is 1..8191", p);
    if (!all)
        return ERPS_OK;
    if (!meg || !c->mep || !c->peer)
        return refuse(err, errlen, ERPS_E_CONFIG, "port%d continuity check: %s is not set", p,
                      !meg     ? "meg-id"
                      : !c->mep ? "mep"
                                : "peer");
    if (c->mep == c->peer)
        return refuse(err, errlen, ERPS_E_CONFIG, "port%d continuity check: mep and peer are the same", p);
    return check_vlan(c, p, r, err, errlen);
}

erps_err_t erpsi_rt_cc_validate(const erps_rt_t *rt, const erps_ring_config_t *c, bool all, char *err,
                                size_t errlen)
{
    if ((unsigned)c->cc.mode > ERPS_CC_AUTO)
        return refuse(err, errlen, ERPS_E_CONFIG, "invalid continuity check mode");
    if (c->cc.mode == ERPS_CC_OFF)
        return ERPS_OK;
    if (c->cc.mode == ERPS_CC_HARDWARE && !rt->p.cc_create)
        return refuse(err, errlen, ERPS_E_UNSUPPORTED,
                      "this platform has no continuity check in hardware: use mode software or auto");
    erps_err_t rc = check_port(c, 0, all, err, errlen);
    return rc == ERPS_OK ? check_port(c, 1, all, err, errlen) : rc;
}

static bool same_mep(const erps_cc_port_config_t *a, const erps_cc_port_config_t *b)
{
    return memcmp(a->meg_id, b->meg_id, ERPS_MEG_ID_LEN) == 0 && a->mep == b->mep && a->peer == b->peer &&
           a->interval == b->interval && a->level == b->level && a->vid == b->vid && a->pcp == b->pcp;
}

bool erpsi_rt_cc_same_config(const erps_cc_config_t *a, const erps_cc_config_t *b)
{
    return a->mode == b->mode &&
           (a->mode == ERPS_CC_OFF || (same_mep(&a->port[0], &b->port[0]) && same_mep(&a->port[1], &b->port[1])));
}

erps_err_t erpsi_rt_cc_check_shared(const erps_ring_config_t *a, int pa, const erps_ring_config_t *b, int pb,
                                    char *err, size_t errlen)
{
    const erps_cc_port_config_t *x = a->cc.mode != ERPS_CC_OFF ? &a->cc.port[pa] : NULL;
    const erps_cc_port_config_t *y = b->cc.mode != ERPS_CC_OFF ? &b->cc.port[pb] : NULL;
    erps_err_t rc = x ? check_vlan(x, pa, b, err, errlen) : ERPS_OK;
    if (rc == ERPS_OK && y)
        rc = check_vlan(y, pb, a, err, errlen);
    if (rc != ERPS_OK || !x || !y || x->vid != y->vid || x->level != y->level)
        return rc;
    /* the same place for a MEP: then it must be the same MEP */
    return same_mep(x, y) ? ERPS_OK
                          : refuse(err, errlen, ERPS_E_CONFIG,
                                   "port%d continuity check: ring %s has another one with the same VLAN and level "
                                   "on this port",
                                   pa, b->cfg.name);
}

/* ---- state --------------------------------------------------------------------------------------------- */

/* While the hardware has not decided, nothing changes for the rings. */
static void change(erps_rt_t *rt, struct rt_cc *s, unsigned state)
{
    if (state == s->state)
        return;
    bool fail = (state & ERPS_CC_SF_MASK) != 0u || ((state & ERPS_CC_PENDING) != 0u && s->signal_fail);
    s->failures += fail && !s->signal_fail;
    s->signal_fail = fail;
    s->state = state;
    s->since = rt->now;
    erpsi_rt_rings_cc_event(rt, s);
}

static void due_at(erps_rt_t *rt, erps_time_t t)
{
    if (t < rt->cc_at)
        rt->cc_at = t;
}

/* Ask the hardware at time @t, or earlier. */
static void ask_at(erps_rt_t *rt, erps_time_t t)
{
    if (t < rt->cc_get_at)
        rt->cc_get_at = t;
}

/* The hardware has some time to find out. At the end of it, it is asked once more. rt->now does not do: the
 * calls of the platform since then, and the creation of the session itself, may have taken long. */
static void start_pending(erps_rt_t *rt, struct rt_cc *s)
{
    erps_time_t limit = erpsi_cc_loss_time(s->cfg.interval_us);
    s->pending_until = erpsi_tadd(erpsi_rt_now(rt), limit > PENDING_MIN ? limit : PENDING_MIN);
    due_at(rt, s->pending_until);
    if (rt->p.cc_get)
        ask_at(rt, s->pending_until);
}

/* ---- hardware ------------------------------------------------------------------------------------------ */

static void push_rdi(erps_rt_t *rt, struct rt_cc *s)
{
    erps_time_t begin = erpsi_rt_now(rt);
    if (!rt->p.cc_set_rdi || rt->p.cc_set_rdi(rt->ctx, s->cfg.id, s->rdi) == 0)
        s->rdi_done = s->rdi;
    else
        ask_at(rt, erpsi_tadd(begin, GET_INTERVAL)); /* and then try again */
    erpsi_rt_call_end(rt, "cc_set_rdi", begin);
}

/* The hardware does not answer. Its last state stays valid: to call that a failure would cut off a working
 * node, since it hits both ring ports. If the session is really gone, so are our CCM, and the other end of
 * the link reports the failure. */
static void no_answer(erps_rt_t *rt, struct rt_cc *s)
{
    if (s->get_failures < GET_TRIES && ++s->get_failures == GET_TRIES)
        erpsi_rt_log(
            rt, ERPS_LOG_ERR, ERPS_CAT_CC, NULL,
            "port %s: the hardware does not tell the state of continuity check session %lu any more; "
            "the last one stays valid",
            erpsi_rt_port_name(rt, s->cfg.port), (unsigned long)s->cfg.id);
}

/* An event that arrives in the meantime may be newer than the answer, so it wins. */
static void read_state(erps_rt_t *rt, struct rt_cc *s)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    uint32_t reports = s->in.reports;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    unsigned state = 0;
    erps_time_t begin = erpsi_rt_now(rt);
    int rc = rt->p.cc_get(rt->ctx, s->cfg.id, &state);
    erpsi_rt_call_end(rt, "cc_get", begin);
    if (rc != 0 || (state & ~ERPS_CC_ALL) != 0u) {
        no_answer(rt, s);
        return;
    }
    s->get_failures = 0;
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    /* "No defect" may only mean that no CCM has arrived so far. If s->state is not pending, but s->in is, the
     * wait begins just now: see erpsi_rt_cc_event(). */
    if ((state & (ERPS_CC_LOC | ERPS_CC_RDI)) == 0u && (s->in.state & ERPS_CC_PENDING) != 0u &&
        ((s->state & ERPS_CC_PENDING) == 0u || begin < s->pending_until))
        state |= ERPS_CC_PENDING;
    if (s->in.reports == reports)
        (void)erpsi_rt_latch_set(rt, &s->in, state, ERPS_CC_SF_MASK, begin);
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
}

void erpsi_rt_cc_refresh(erps_rt_t *rt)
{
    rt->cc_get_at = ERPS_TIME_NEVER;
    for (struct rt_cc *s = rt->in.cc; s; s = s->next) {
        if (!s->hardware)
            continue;
        if (s->rdi != s->rdi_done)
            push_rdi(rt, s);
        if (!rt->p.cc_get)
            continue;
        erps_time_t asked = erpsi_rt_now(rt);
        read_state(rt, s);
        ask_at(rt, erpsi_tadd(erpsi_rt_now(rt), GET_INTERVAL));
        if ((s->state & ERPS_CC_PENDING) != 0u && asked < s->pending_until)
            ask_at(rt, s->pending_until); /* perhaps at once: the wait may have ended during the answer */
    }
}

/* ---- software ------------------------------------------------------------------------------------------ */

static void log_wrong(erps_rt_t *rt, const struct rt_cc *s, unsigned raised, const struct erps_ccm *c,
                      int pcp)
{
    char what[96], meg[112], priority[24] = "";
    (void)erps_cc_state_format(raised, what, sizeof what);
    (void)erps_meg_id_format(c->meg_id, meg, sizeof meg);
    if (pcp >= 0)
        (void)ERPS_PORT_SNPRINTF(priority, sizeof priority, ", priority %d", pcp);
    erpsi_rt_log(rt, ERPS_LOG_WARN, ERPS_CAT_CC, NULL,
                 "port %s: %s: CCM from MEP %u, level %u, interval %s%s, MEG ID %s",
                 erpsi_rt_port_name(rt, s->cfg.port), what, c->mep, c->level,
                 erps_cc_interval_str((erps_cc_interval_t)c->interval), priority, meg);
}

/* Handles are often numbers in a row, or differ in some of the upper bits only: multiply to use them all. */
static struct rt_cc **place_of(erps_rt_t *rt, uint32_t port)
{
    return &rt->in.cc_by_port[(port * 0x9E3779B1u) >> 16 & (RT_CC_PLACES - 1u)];
}

/* The MEP that gets a CCM of @level: the lowest one that is not below it. */
static struct rt_cc *find_receiver(erps_rt_t *rt, uint32_t port, uint16_t vid, uint8_t level)
{
    struct rt_cc *best = NULL;
    for (struct rt_cc *s = *place_of(rt, port); s; s = s->same_port)
        if (s->cfg.port == port && s->cfg.vid == vid && s->cfg.level >= level &&
            (!best || s->cfg.level < best->cfg.level))
            best = s;
    return best;
}

/* A CCM goes to a group address that contains its level, or to the MEP itself. */
static bool is_for(const erps_cc_session_t *c, const erps_eth_t *eth, uint8_t level)
{
    static const uint8_t group[5] = { 0x01, 0x80, 0xC2, 0x00, 0x00 };
    if (eth->tags > 1u || (eth->tagged && eth->tpid != c->tpid))
        return false; /* in a VLAN of somebody else */
    if (memcmp(eth->dst, group, sizeof group) == 0)
        return eth->dst[5] == (0x30u | level);
    return memcmp(eth->dst, c->src_mac, sizeof c->src_mac) == 0;
}

void erpsi_rt_cc_rx(erps_rt_t *rt, uint32_t port, const erps_eth_t *eth, const uint8_t *pdu, size_t len)
{
    struct erps_ccm c;
    bool valid = erpsi_ccm_decode(pdu, len, &c), signal = false;
    erps_time_t when = erpsi_rt_now(rt);
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    struct rt_cc *s = valid ? find_receiver(rt, port, eth->vid, c.level) : NULL; /* vid is 0 without a tag */
    rt->in.rx_ccm++;
    if (!s || !is_for(&s->cfg, eth, c.level)) {
        rt->in.ccm_unmatched++;
    } else if (!s->hardware) {
        erpsi_mep_rx(&s->mep, &c, eth->tagged ? eth->pcp : -1, when);
        signal = erpsi_rt_latch_set(rt, &s->in, s->mep.state, ERPS_CC_SF_MASK, when) && erpsi_rt_post(rt);
    }
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (signal)
        erpsi_rt_signal(rt);
}

void erpsi_rt_cc_check(erps_rt_t *rt, erps_time_t looked)
{
    if (looked < rt->cc_at)
        return;
    for (struct rt_cc *s = rt->in.cc; s; s = s->next) {
        if (s->hardware)
            continue;
        ERPS_PORT_MUTEX_LOCK(&rt->lock);
        erpsi_mep_check(&s->mep, looked);
        (void)erpsi_rt_latch_set(rt, &s->in, s->mep.state, ERPS_CC_SF_MASK, looked);
        ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    }
}

static void send_ccm(erps_rt_t *rt, struct rt_cc *s)
{
    erps_time_t begin = erpsi_rt_now(rt);
    if (rt->p.tx(rt->ctx, s->cfg.port, s->tx.frame, s->tx.len) == 0)
        s->sent++;
    else
        s->tx_errors++;
    erpsi_rt_call_end(rt, "tx", begin);
}

static erps_time_t receive_timer(erps_rt_t *rt, const struct rt_cc *s)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    erps_time_t t = erpsi_mep_next(&s->mep);
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    return t;
}

/* ---- both ---------------------------------------------------------------------------------------------- */

void erpsi_rt_cc_event(erps_rt_t *rt, struct rt_cc *s, unsigned state)
{
    if (!s->hardware) {
        ERPS_PORT_MUTEX_LOCK(&rt->lock);
        const struct erps_ccm wrong = s->mep.last_wrong;
        int pcp = (int)s->mep.last_wrong_pcp; /* -1: none */
        ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
        if (state & ~s->state & RT_CC_WRONG)
            log_wrong(rt, s, state & ~s->state & RT_CC_WRONG, &wrong, pcp);
    } else if ((state & ERPS_CC_PENDING) != 0u) {
        if ((s->state & ERPS_CC_PENDING) == 0u)
            start_pending(rt, s);
        else
            state |= s->state & ERPS_CC_LOC; /* it has waited long enough already */
    }
    change(rt, s, state);
}

void erpsi_rt_cc_run(erps_rt_t *rt, erps_time_t looked)
{
    if (rt->now < rt->cc_at)
        return;
    erps_time_t next = ERPS_TIME_NEVER;
    for (struct rt_cc *s = rt->in.cc; s; s = s->next) {
        erps_time_t t = ERPS_TIME_NEVER;
        if (!s->hardware) {
            if (erpsi_ccm_tx_due(&s->tx, rt->now))
                send_ccm(rt, s);
            t = receive_timer(rt, s); /* a CCM can only set one that is later than our next CCM */
            t = s->tx.at < t ? s->tx.at : t;
        } else if ((s->state & (ERPS_CC_PENDING | ERPS_CC_LOC)) == ERPS_CC_PENDING) {
            if (looked < s->pending_until)
                t = s->pending_until;
            else
                change(rt, s, s->state | ERPS_CC_LOC);
        }
        next = t < next ? t : next;
    }
    rt->cc_at = next;
}

void erpsi_rt_cc_set_rdi(erps_rt_t *rt, struct rt_cc *s, bool rdi)
{
    if (!s || s->rdi == rdi)
        return;
    s->rdi = rdi;
    if (s->hardware)
        push_rdi(rt, s);
    else
        erpsi_ccm_tx_set_rdi(&s->tx, &s->cfg, rdi);
}

static void describe(const struct rt_ring *r, erps_port_t p, erps_cc_session_t *out)
{
    static const uint8_t none[6] = { 0 }, dst[6] = { 0x01, 0x80, 0xC2, 0x00, 0x00, 0x30 };
    const erps_cc_port_config_t *c = &r->run.cc.port[p];
    const erps_port_cfg_t *port = &r->run.cfg.port[p];
    ERPS_PORT_MEMSET(out, 0, sizeof *out);
    out->ring = r->run.cfg.name;
    out->ring_port = p;
    out->port = port->handle;
    ERPS_PORT_MEMCPY(out->meg_id, c->meg_id, ERPS_MEG_ID_LEN);
    out->level = c->level;
    out->mep = c->mep;
    out->peer = c->peer;
    out->interval = c->interval;
    out->interval_us = erps_cc_interval_us(c->interval);
    out->vid = c->vid;
    out->tpid = ERPS_ETHERTYPE_VLAN;
    out->pcp = c->pcp;
    ERPS_PORT_MEMCPY(out->src_mac, memcmp(port->mac, none, 6) != 0 ? port->mac : r->run.cfg.node_id, 6);
    ERPS_PORT_MEMCPY(out->dst_mac, dst, 6);
    out->dst_mac[5] = (uint8_t)(dst[5] | c->level);
}

static void link_session(erps_rt_t *rt, struct rt_cc *s)
{
    struct rt_cc **place = place_of(rt, s->cfg.port);
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    s->next = rt->in.cc;
    rt->in.cc = s;
    s->same_port = *place;
    *place = s;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
}

static void unlink_session(erps_rt_t *rt, struct rt_cc *s)
{
    struct rt_cc **at = &rt->in.cc, **place = place_of(rt, s->cfg.port);
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    while (*at != s)
        at = &(*at)->next;
    *at = s->next;
    while (*place != s)
        place = &(*place)->same_port;
    *place = s->same_port;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
}

/* Session @s is in the list. False: the hardware does not take it. */
static bool start_hardware(erps_rt_t *rt, struct rt_cc *s, const erps_cc_session_t *c)
{
    if (!rt->p.cc_create || (rt->p.cc_check && rt->p.cc_check(rt->ctx, c) != 0))
        return false;
    erps_time_t begin = erpsi_rt_now(rt);
    int rc = rt->p.cc_create(rt->ctx, c);
    erpsi_rt_call_end(rt, "cc_create", begin);
    if (rc != 0)
        return false;
    start_pending(rt, s);
    if (rt->p.cc_get)
        ask_at(rt, erpsi_tadd(begin, GET_INTERVAL));
    return true;
}

erps_err_t erpsi_rt_cc_open(struct rt_ring *r, erps_port_t p, struct rt_cc **out, char *err, size_t errlen)
{
    erps_rt_t *rt = r->rt;
    erps_cc_mode_t mode = r->run.cc.mode;
    *out = NULL;
    if (mode == ERPS_CC_OFF)
        return ERPS_OK;
    erps_cc_session_t c;
    describe(r, p, &c);
    struct rt_cc *s = find_receiver(rt, c.port, c.vid, c.level);
    if (s && s->cfg.level == c.level) { /* the same MEP of another ring: see erpsi_rt_cc_check_shared() */
        if (mode != ERPS_CC_AUTO && s->hardware != (mode == ERPS_CC_HARDWARE))
            return refuse(err, errlen, ERPS_E_CONFIG,
                          "port%d continuity check: another ring already runs it in %s", (int)p,
                          s->hardware ? "hardware" : "software");
        s->users++;
        *out = s;
        return ERPS_OK;
    }

    s = (struct rt_cc *)ERPS_PORT_MALLOC(sizeof *s);
    if (!s)
        return refuse(err, errlen, ERPS_E_NOMEM, "out of memory");
    ERPS_PORT_MEMSET(s, 0, sizeof *s);
    rt->last_cc_id += rt->last_cc_id == UINT32_MAX ? 2u : 1u; /* never 0 */
    c.id = rt->last_cc_id;
    s->cfg = c;
    s->cfg.ring = NULL; /* that ring may end before the session does */
    erpsi_mep_start(&s->mep, &s->cfg, erpsi_rt_now(rt));
    s->hardware = mode != ERPS_CC_SOFTWARE;
    s->users = 1;
    s->state = ERPS_CC_PENDING;
    s->in.state = ERPS_CC_PENDING;
    s->since = rt->now;
    link_session(rt, s);

    if (s->hardware && !start_hardware(rt, s, &c)) {
        if (mode == ERPS_CC_HARDWARE) {
            unlink_session(rt, s);
            ERPS_PORT_FREE(s);
            return refuse(err, errlen, ERPS_E_PLATFORM,
                          "port%d continuity check: the hardware does not take this session (mode auto would run "
                          "it in software)",
                          (int)p);
        }
        erpsi_rt_log(rt, ERPS_LOG_NOTICE, ERPS_CAT_CC, r->run.cfg.name,
                     "port %d: the hardware does not take the continuity check: it runs in software", (int)p);
        ERPS_PORT_MUTEX_LOCK(&rt->lock);
        s->hardware = false;
        erpsi_mep_start(&s->mep, &s->cfg, erpsi_rt_now(rt)); /* the hardware may have taken its time */
        ERPS_PORT_MEMSET(&s->in, 0, sizeof s->in); /* the hardware may have reported something */
        s->in.state = ERPS_CC_PENDING;
        ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    }
    if (!s->hardware) {
        erpsi_ccm_tx_start(&s->tx, &s->cfg, erpsi_rt_now(rt));
        due_at(rt, rt->now);
    }
    *out = s;
    return ERPS_OK;
}

void erpsi_rt_cc_release(erps_rt_t *rt, struct rt_cc *s)
{
    if (!s || --s->users != 0u)
        return;
    unlink_session(rt, s);
    if (s->hardware) {
        erps_time_t begin = erpsi_rt_now(rt);
        rt->p.cc_delete(rt->ctx, s->cfg.id);
        erpsi_rt_call_end(rt, "cc_delete", begin);
    }
    ERPS_PORT_FREE(s);
}

void erpsi_rt_cc_get_status(erps_rt_t *rt, const struct rt_cc *s, erps_cc_status_t *out)
{
    ERPS_PORT_MEMSET(out, 0, sizeof *out);
    if (!s)
        return;
    out->runs_in = s->hardware ? ERPS_CC_HARDWARE : ERPS_CC_SOFTWARE;
    out->id = s->cfg.id;
    out->known = s->state != ERPS_CC_PENDING;
    out->stale = s->get_failures == GET_TRIES;
    out->state = s->state;
    out->signal_fail = s->signal_fail;
    out->tx_rdi = s->rdi;
    out->since = s->since;
    out->failures = s->failures;
    if (s->hardware)
        return;
    out->tx = s->sent;
    out->tx_errors = s->tx_errors;
    out->late = s->tx.late;
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    out->rx = s->mep.rx;
    out->rx_wrong = s->mep.rx_wrong;
    const struct erps_ccm wrong = s->mep.last_wrong;
    out->wrong_priority = s->mep.last_wrong_pcp;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    ERPS_PORT_MEMCPY(out->wrong_meg_id, wrong.meg_id, ERPS_MEG_ID_LEN);
    out->wrong_mep = wrong.mep;
    out->wrong_level = wrong.level;
    out->wrong_interval = wrong.interval;
}

void erpsi_rt_cc_clear_counters(erps_rt_t *rt, struct rt_cc *s)
{
    if (!s)
        return;
    s->failures = s->sent = s->tx_errors = s->tx.late = 0;
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    s->mep.rx = s->mep.rx_wrong = 0;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
}
