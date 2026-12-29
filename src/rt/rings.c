/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The rings of a runtime: configuration, start, stop, signal fail, status.
 *
 * There is one way to change a ring, erpsi_rt_ring_apply(). Commands, erps_rt_ring_apply() and the start and
 * end of the runtime all use it, so they cannot behave differently.
 */
#include "rt_internal.h"

#define FIRST_RINGS 4u
#define START_AGAIN ERPS_SEC(1) /* after a restart has failed */
#define LAST_TRIES 5u           /* to set the ports of a ring that ends */
#define BLOCKED (ERPS_BLOCK_TRAFFIC | ERPS_BLOCK_RAPS)

/* ---- the platform as the core sees it ----------------------------------------------------------- */

static int op_tx(void *user, erps_port_t port, const uint8_t *frame, size_t len)
{
    struct rt_ring *r = (struct rt_ring *)user;
    erps_time_t begin = erpsi_rt_now(r->rt);
    int rc = r->rt->p.tx(r->rt->ctx, r->run.cfg.port[port].handle, frame, len);
    erpsi_rt_call_end(r->rt, "tx", begin);
    return rc;
}

static int op_set_port_state(void *user, erps_port_t port, unsigned block)
{
    struct rt_ring *r = (struct rt_ring *)user;
    r->pub.block[port] = block;
    erps_time_t begin = erpsi_rt_now(r->rt);
    int rc = r->rt->p.set_port_state(r->rt->ctx, &r->pub, r->run.cfg.port[port].handle, block);
    erpsi_rt_call_end(r->rt, "set_port_state", begin);
    r->refused = rc != 0 ? r->refused | 1u << port : r->refused & ~(1u << port);
    return rc;
}

static int op_flush_fdb(void *user)
{
    struct rt_ring *r = (struct rt_ring *)user;
    erps_time_t begin = erpsi_rt_now(r->rt);
    int rc = r->rt->p.flush_fdb(r->rt->ctx, &r->pub);
    erpsi_rt_call_end(r->rt, "flush_fdb", begin);
    return rc;
}

static void op_notify(void *user, const erps_event_t *ev)
{
    struct rt_ring *r = (struct rt_ring *)user;
    if (!r->rt->p.notify)
        return;
    erps_time_t begin = erpsi_rt_now(r->rt);
    r->rt->p.notify(r->rt->ctx, &r->pub, ev);
    erpsi_rt_call_end(r->rt, "notify", begin);
}

static void op_log_record(void *user, const erps_log_record_t *rec)
{
    erpsi_rt_log_write(((struct rt_ring *)user)->rt, rec);
}

static erps_ops_t core_ops(void)
{
    erps_ops_t ops;
    ERPS_PORT_MEMSET(&ops, 0, sizeof ops);
    ops.tx = op_tx;
    ops.set_port_state = op_set_port_state;
    ops.flush_fdb = op_flush_fdb;
    ops.notify = op_notify;
    ops.log_record = op_log_record;
    return ops;
}

/* ---- checks -------------------------------------------------------------------------------------- */

/* Lowest VLAN in both sets, or 0. */
static unsigned common_vlan(const erps_vlans_t *a, const erps_vlans_t *b)
{
    for (unsigned i = 0; i < sizeof a->bits; i++)
        for (unsigned v = i * 8u; (a->bits[i] & b->bits[i]) != 0 && v < i * 8u + 8u; v++)
            if (erps_vlans_has(a, v) && erps_vlans_has(b, v))
                return v;
    return 0;
}

static bool vlans_empty(const erps_vlans_t *s)
{
    for (unsigned i = 0; i < sizeof s->bits; i++)
        if (s->bits[i])
            return false;
    return true;
}

static int shared_ports(const erps_config_t *a, const erps_config_t *b)
{
    int n = 0;
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 2; j++)
            n += a->port[i].handle == b->port[j].handle;
    return n;
}

/* What every configuration must satisfy, also an incomplete one of a disabled ring. */
static erps_err_t check_basic(const erps_rt_t *rt, const erps_ring_config_t *c, char *err, size_t errlen)
{
    if (!erps_name_valid(c->cfg.name))
        return refuse(err, errlen, ERPS_E_INVAL,
                      "a ring name is 1..%d visible ASCII characters without quotes or backslashes",
                      ERPS_NAME_MAX - 1);
    for (int p = 0; p < 2; p++) {
        const char *name = c->cfg.port[p].name;
        if (name[0] && !erps_name_valid(name))
            return refuse(err, errlen, ERPS_E_INVAL,
                          "a port name is 1..%d visible ASCII characters without quotes or backslashes",
                          ERPS_PORT_NAME_MAX - 1);
    }
    if (erps_vlans_has(&c->vlans, 0) || erps_vlans_has(&c->vlans, 4095))
        return refuse(err, errlen, ERPS_E_CONFIG, "protected VLANs must be 1..4094");
    if ((unsigned)c->shutdown > ERPS_SHUTDOWN_FORWARD)
        return refuse(err, errlen, ERPS_E_CONFIG, "invalid shutdown action");
    erps_err_t rc = erpsi_rt_cc_validate(rt, c, false, err, errlen);
    if (rc != ERPS_OK)
        return rc;
    return erps_config_validate_timers(&c->cfg, err, errlen);
}

/* On one port a VLAN has one owner. If two rings protected the same VLAN, one could open what the other
 * blocks; if a ring protected an R-APS VLAN, it could cut the protocol messages. */
static erps_err_t check_against(const erps_ring_config_t *a, const erps_ring_config_t *b, char *err,
                                size_t errlen)
{
    int shared = shared_ports(&a->cfg, &b->cfg);
    if (shared == 0)
        return ERPS_OK;
    unsigned v = common_vlan(&a->vlans, &b->vlans);
    if (v)
        return refuse(err, errlen, ERPS_E_CONFIG,
                      "VLAN %u is already protected by ring %s on a shared port", v, b->cfg.name);
    if (erps_vlans_has(&b->vlans, a->cfg.raps_vid))
        return refuse(err, errlen, ERPS_E_CONFIG, "R-APS VLAN %u is protected by ring %s",
                      a->cfg.raps_vid, b->cfg.name);
    if (erps_vlans_has(&a->vlans, b->cfg.raps_vid))
        return refuse(err, errlen, ERPS_E_CONFIG, "VLAN %u is the R-APS VLAN of ring %s",
                      b->cfg.raps_vid, b->cfg.name);
    /* §10.1.1: instances on the same physical ring need different R-APS VLANs, others a different
     * (ring ID, R-APS VLAN) */
    if (a->cfg.raps_vid == b->cfg.raps_vid && (shared == 2 || a->cfg.ring_id == b->cfg.ring_id))
        return refuse(err, errlen, ERPS_E_EXISTS, "R-APS VLAN %u is already used by ring %s%s",
                      a->cfg.raps_vid, b->cfg.name, shared == 2 ? "" : " with the same ring ID");
    for (int i = 0; i < 4; i++) {
        int pa = i / 2, pb = i % 2;
        if (a->cfg.port[pa].handle != b->cfg.port[pb].handle)
            continue;
        erps_err_t rc = erpsi_rt_cc_check_shared(a, pa, b, pb, err, errlen);
        if (rc != ERPS_OK)
            return rc;
    }
    return ERPS_OK;
}

static bool parse_handle(const char *s, uint32_t *out)
{
    uint64_t v = 0;
    for (; *s >= '0' && *s <= '9' && v <= UINT32_MAX; s++)
        v = v * 10u + (uint64_t)(*s - '0');
    *out = (uint32_t)v;
    return *s == '\0' && v <= UINT32_MAX;
}

static erps_err_t find_port(erps_rt_t *rt, erps_port_cfg_t *port, int index, char *err, size_t errlen)
{
    if (!port->name[0]) {
        if (rt->p.port_lookup)
            return refuse(err, errlen, ERPS_E_CONFIG, "port%d is not set", index);
        (void)ERPS_PORT_SNPRINTF(port->name, sizeof port->name, "%lu", (unsigned long)port->handle);
        return ERPS_OK;
    }
    if (rt->p.port_lookup) {
        ERPS_PORT_MEMSET(port->mac, 0, sizeof port->mac);
        if (rt->p.port_lookup(rt->ctx, port->name, &port->handle, port->mac) != 0)
            return refuse(err, errlen, ERPS_E_NOTFOUND, "there is no port %s", port->name);
    } else if (!parse_handle(port->name, &port->handle)) {
        return refuse(err, errlen, ERPS_E_INVAL, "port%d must be a number, not %s", index, port->name);
    }
    return ERPS_OK;
}

/* From the configuration @c to what the ring can run with, *out; and check all of it. @self is the ring
 * itself, which is not compared, or NULL. */
static erps_err_t resolve(erps_rt_t *rt, const struct rt_ring *self, const erps_ring_config_t *c,
                          erps_ring_config_t *out, char *err, size_t errlen)
{
    static const uint8_t none[6] = { 0 };
    *out = *c;
    erps_config_t *cfg = &out->cfg;
    for (int p = 0; p < 2; p++) {
        erps_err_t rc = find_port(rt, &cfg->port[p], p, err, errlen);
        if (rc != ERPS_OK)
            return rc;
    }
    if (cfg->port[0].handle == cfg->port[1].handle)
        return refuse(err, errlen, ERPS_E_CONFIG, "port0 and port1 are the same port");
    if (memcmp(cfg->node_id, none, 6) == 0 &&
        (!rt->p.system_mac || rt->p.system_mac(rt->ctx, cfg->node_id) != 0))
        return refuse(err, errlen, ERPS_E_CONFIG, "node-id is not set, and there is no system MAC address");
    if (rt->p.flags & ERPS_PLATFORM_SW_RAPS_FORWARDING)
        cfg->sw_raps_forwarding = true;
    erps_err_t rc = erps_config_validate(cfg, err, errlen);
    if (rc != ERPS_OK)
        return rc;
    if (vlans_empty(&out->vlans) && !(rt->p.flags & ERPS_PLATFORM_OWN_VLANS))
        return refuse(err, errlen, ERPS_E_CONFIG,
                      "protected-vlans is empty, so there is nothing to protect");
    if (erps_vlans_has(&out->vlans, cfg->raps_vid))
        return refuse(err, errlen, ERPS_E_CONFIG, "R-APS VLAN %u must not be a protected VLAN",
                      cfg->raps_vid);
    rc = erpsi_rt_cc_validate(rt, out, true, err, errlen);
    if (rc != ERPS_OK)
        return rc;
    for (size_t i = 0; i < rt->n_rings; i++) {
        const struct rt_ring *o = rt->rings[i];
        if (o != self && (o->e || o->ending) && (rc = check_against(out, &o->run, err, errlen)) != ERPS_OK)
            return rc;
    }
    return ERPS_OK;
}

/* ---- start and stop ------------------------------------------------------------------------------- */

static void set_signal_fail(struct rt_ring *r, erps_port_t port)
{
    (void)erps_set_signal_fail(r->e, port, r->reasons[port] != 0u, r->rt->now);
    erpsi_rt_cc_set_rdi(r->rt, r->cc[port], r->reasons[port] != 0u);
}

static void release_ports(struct rt_ring *r, int n)
{
    for (int p = 0; p < 2; p++) {
        erpsi_rt_cc_release(r->rt, r->cc[p]);
        r->cc[p] = NULL;
    }
    for (int p = 0; p < n; p++) {
        erpsi_rt_port_release(r->rt, r->run.cfg.port[p].handle);
        r->reasons[p] = 0;
    }
}

static int platform_down(struct rt_ring *r)
{
    return r->rt->p.ring_down ? r->rt->p.ring_down(r->rt->ctx, &r->pub) : 0;
}

/* Start ring @r, which does not run, with the resolved configuration @n. */
static erps_err_t ring_start(struct rt_ring *r, const erps_ring_config_t *n, char *err, size_t errlen)
{
    erps_rt_t *rt = r->rt;
    r->run = *n;
    r->pub.config = &r->run;
    r->pub.user = NULL;
    r->pub.block[0] = r->pub.block[1] = BLOCKED;
    r->refused = 0;
    if (rt->p.ring_up) {
        char why[160] = "";
        if (rt->p.ring_up(rt->ctx, &r->pub, why, sizeof why) != 0)
            return refuse(err, errlen, ERPS_E_PLATFORM, "%s",
                          why[0] ? why : "the platform cannot run this ring");
    }
    int ports = 0;
    erps_err_t rc = ERPS_OK;
    while (ports < 2 && rc == ERPS_OK) {
        rc = erpsi_rt_port_use(rt, n->cfg.port[ports].handle, &r->reasons[ports]);
        ports += rc == ERPS_OK;
    }
    if (rc != ERPS_OK)
        (void)refuse(err, errlen, rc, "too many ports: see max_ports in erps_rt_opts_t");
    for (int p = 0; p < 2 && rc == ERPS_OK; p++)
        rc = erpsi_rt_cc_open(r, (erps_port_t)p, &r->cc[p], err, errlen);
    erps_ops_t ops = core_ops();
    if (rc == ERPS_OK && (rc = erps_mgr_add(rt->mgr, &r->run.cfg, &ops, r, &r->e)) != ERPS_OK)
        (void)refuse(err, errlen, rc, "%s", erps_strerror(rc));
    if (rc != ERPS_OK) {
        r->e = NULL;
        release_ports(r, ports);
        (void)platform_down(r);
        return rc;
    }
    for (int p = 0; p < 2; p++) {
        if (r->cc[p] && r->cc[p]->signal_fail) /* it is shared and runs already */
            r->reasons[p] |= ERPS_SF_CC;
        set_signal_fail(r, (erps_port_t)p);
    }
    (void)erps_start(r->e, rt->now); /* can only fail for a ring that runs already */
    return ERPS_OK;
}

/* Try again after @us, or earlier if a ring waits for that. */
static void retry_after(erps_rt_t *rt, erps_time_t us)
{
    const erps_time_t when = erpsi_tadd(erpsi_rt_now(rt), us);
    rt->retry_at = when < rt->retry_at ? when : rt->retry_at;
}

/* Set @ports (bit = ring port) of a ring that ends. Many a switch is busy for a moment, so this can be tried
 * a few times, with pauses of 1, 2, 4 ... ms. */
erps_err_t erpsi_rt_ring_set_ports(struct rt_ring *r, unsigned ports, unsigned block, unsigned tries)
{
    ERPS_PORT_EVENT_T pause;
    const bool can_wait = ERPS_PORT_EVENT_INIT(&pause) == 0;
    for (unsigned i = 0; ports != 0u && i < tries; i++) {
        if (i > 0u && can_wait)
            ERPS_PORT_EVENT_WAIT(&pause, ERPS_MSEC(1) << (i - 1u));
        for (int p = 0; p < 2; p++)
            if ((ports & (1u << p)) != 0u && op_set_port_state(r, (erps_port_t)p, block) == 0)
                ports &= ~(1u << p);
    }
    if (can_wait)
        ERPS_PORT_EVENT_DESTROY(&pause);
    return ports == 0u ? ERPS_OK : ERPS_E_PLATFORM;
}

/* The ring does not run any more. Its ports as @action says. */
static erps_err_t last_port_states(struct rt_ring *r, erps_shutdown_t action, unsigned tries)
{
    if (action == ERPS_SHUTDOWN_KEEP)
        return ERPS_OK;
    if (action == ERPS_SHUTDOWN_FORWARD)
        return erpsi_rt_ring_set_ports(r, 3u, 0, tries);
    return erpsi_rt_ring_set_ports(r, r->refused, BLOCKED, tries);
}

/* The last step of the end; @ports is the result of last_port_states(). A port that is not blocked is still
 * in the hands of this ring, so the platform must not release it, and no other ring may take it: the ring is
 * "ending", and erpsi_rt_rings_retry() goes on. */
static erps_err_t let_go(struct rt_ring *r, erps_shutdown_t action, erps_err_t ports, char *err,
                         size_t errlen)
{
    const char *name = r->run.cfg.name;
    const bool before = r->ending;
    r->ending = ports != ERPS_OK && action == ERPS_SHUTDOWN_BLOCK;
    if (r->ending) {
        const char *why = "the switch did not confirm that the ring ports are blocked: there may be a loop";
        if (!before)
            erpsi_rt_log(r->rt, ERPS_LOG_ERR, ERPS_CAT_PORT, name, "stopped, but %s", why);
        erpsi_rt_copy_text(r->why, sizeof r->why, why);
        retry_after(r->rt, ERPS_PLATFORM_RETRY_US);
        return refuse(err, errlen, ERPS_E_PLATFORM, "%s", why);
    }
    if (before && action == ERPS_SHUTDOWN_BLOCK)
        erpsi_rt_log(r->rt, ERPS_LOG_NOTICE, ERPS_CAT_PORT, name, "the ring ports are blocked now");
    r->why[0] = '\0';
    const int down = platform_down(r);
    if (down != 0)
        erpsi_rt_log(r->rt, ERPS_LOG_ERR, ERPS_CAT_PLATFORM, name, "stopped, but ring_down() has failed");
    if (ports != ERPS_OK)
        return refuse(err, errlen, ERPS_E_PLATFORM,
                      "stopped, but the switch did not confirm that its ports are open");
    if (down != 0)
        return refuse(err, errlen, ERPS_E_PLATFORM,
                      "stopped, but the switch has not released everything that the ring used");
    return ERPS_OK;
}

/* The ring has ended when this returns; after an error see let_go(). */
static erps_err_t ring_stop(struct rt_ring *r, erps_shutdown_t action, char *err, size_t errlen)
{
    (void)erps_stop(r->e, r->rt->now, action == ERPS_SHUTDOWN_BLOCK);
    const erps_err_t ports = last_port_states(r, action, LAST_TRIES);
    (void)erps_mgr_remove(r->rt->mgr, r->e);
    r->e = NULL;
    release_ports(r, 2);
    return let_go(r, action, ports, err, errlen);
}

/* Go on with the end of a ring, if it has not come to an end. */
static erps_err_t ring_finish(struct rt_ring *r, erps_shutdown_t action, unsigned tries, char *err,
                              size_t errlen)
{
    return r->ending ? let_go(r, action, last_port_states(r, action, tries), err, errlen) : ERPS_OK;
}

/* Whatever the state of the ports is. */
static void ring_abandon(struct rt_ring *r)
{
    if (!r->ending)
        return;
    r->ending = false;
    if (platform_down(r) != 0)
        erpsi_rt_log(r->rt, ERPS_LOG_ERR, ERPS_CAT_PLATFORM, r->run.cfg.name, "ring_down() has failed");
}

/* ---- apply ------------------------------------------------------------------------------------------- */

/* Ring @r runs and shall have configuration @c, which is @n when resolved. The first setting that cannot
 * change while a ring runs, or NULL. The MAC addresses that the runtime found out itself do not count: the
 * ring keeps those it has started with. */
static const char *needs_restart(const struct rt_ring *r, const erps_ring_config_t *c,
                                 const erps_ring_config_t *n)
{
    const erps_config_t *x = &r->run.cfg, *y = &n->cfg;
    if (x->ring_id != y->ring_id)
        return "ring-id";
    if (x->raps_vid != y->raps_vid)
        return "raps-vid";
    if (x->mel != y->mel)
        return "mel";
    if (memcmp(x->node_id, y->node_id, 6) != 0 && memcmp(r->cfg.cfg.node_id, c->cfg.node_id, 6) != 0)
        return "node-id";
    for (int p = 0; p < 2; p++)
        if (x->port[p].handle != y->port[p].handle || strcmp(x->port[p].name, y->port[p].name) != 0)
            return p == 0 ? "port0" : "port1";
    if (x->role != y->role)
        return "role";
    if (x->role != ERPS_ROLE_NONE && x->rpl_port != y->rpl_port)
        return "rpl-port";
    if (x->init_wtb != y->init_wtb)
        return "init-timer";
    if (x->compat_version != y->compat_version)
        return "compat-version";
    if (x->relaxed_timers != y->relaxed_timers)
        return "relaxed-timers";
    if (x->raps_pcp != y->raps_pcp)
        return "pcp";
    if (x->tx_version != y->tx_version || x->tx_interval_ms != y->tx_interval_ms ||
        x->tx_burst_us != y->tx_burst_us)
        return "R-APS transmission";
    if (x->sw_raps_forwarding != y->sw_raps_forwarding)
        return "sw-forwarding";
    if (x->fop_pm_enable != y->fop_pm_enable || x->fop_to_enable != y->fop_to_enable ||
        x->fop_timeout_ms != y->fop_timeout_ms)
        return "failure of protocol";
    if (x->history_depth != y->history_depth)
        return "history";
    if (!erpsi_rt_cc_same_config(&r->run.cc, &n->cc))
        return "continuity-check";
    return NULL;
}

static bool same_vlans(const erps_vlans_t *a, const erps_vlans_t *b)
{
    return memcmp(a->bits, b->bits, sizeof a->bits) == 0;
}

/* Members of @a that are not in @b. */
static void vlans_minus(const erps_vlans_t *a, const erps_vlans_t *b, erps_vlans_t *out)
{
    for (unsigned i = 0; i < sizeof a->bits; i++)
        out->bits[i] = (uint8_t)(a->bits[i] & ~b->bits[i]);
}

static erps_err_t change_vlans(struct rt_ring *r, const erps_ring_config_t *n, char *err, size_t errlen)
{
    erps_status_t st;
    if (erps_get_status(r->e, &st) != ERPS_OK || st.port[0].hw_pending || st.port[1].hw_pending)
        return refuse(err, errlen, ERPS_E_STATE,
                      "the switch has not confirmed the port states yet: try again");
    erps_vlans_t added, removed;
    vlans_minus(&n->vlans, &r->run.vlans, &added);
    vlans_minus(&r->run.vlans, &n->vlans, &removed);
    char why[160] = "";
    r->run.shutdown = n->shutdown; /* decides what happens to the removed ones */
    if (r->rt->p.ring_vlans(r->rt->ctx, &r->pub, &added, &removed, why, sizeof why) != 0) {
        r->run.shutdown = r->cfg.shutdown;
        return refuse(err, errlen, ERPS_E_PLATFORM, "%s",
                      why[0] ? why : "the platform cannot change the VLANs");
    }
    r->run.vlans = n->vlans;
    return ERPS_OK;
}

/* Give the running ring @r the configuration @n, which differs only in what can change now. */
static erps_err_t change_running(struct rt_ring *r, const erps_ring_config_t *n, char *err,
                                 size_t errlen)
{
    if (!same_vlans(&n->vlans, &r->run.vlans)) {
        erps_err_t rc = change_vlans(r, n, err, errlen);
        if (rc != ERPS_OK)
            return rc;
    }
    const erps_config_t *c = &n->cfg;
    erps_config_t *run = &r->run.cfg;
    if (c->wtr_ms != run->wtr_ms || c->guard_ms != run->guard_ms || c->holdoff_ms != run->holdoff_ms)
        (void)erps_set_timers(r->e, c->wtr_ms, c->guard_ms, c->holdoff_ms); /* valid: see resolve() */
    if (c->revertive != run->revertive)
        (void)erps_set_revertive(r->e, c->revertive);
    erps_set_log_level(r->e, c->log_level);
    erps_set_debug(r->e, c->debug);
    run->wtr_ms = c->wtr_ms;
    run->guard_ms = c->guard_ms;
    run->holdoff_ms = c->holdoff_ms;
    run->revertive = c->revertive;
    run->log_level = c->log_level;
    run->debug = c->debug;
    r->run.shutdown = n->shutdown;
    r->run.cc = n->cc;
    return ERPS_OK;
}

static struct rt_ring *ring_add(erps_rt_t *rt)
{
    if (rt->n_rings == rt->max_rings) {
        size_t max = rt->max_rings ? rt->max_rings * 2u : FIRST_RINGS;
        struct rt_ring **p = (struct rt_ring **)ERPS_PORT_MALLOC(max * sizeof *p);
        if (!p)
            return NULL;
        if (rt->n_rings)
            ERPS_PORT_MEMCPY(p, rt->rings, rt->n_rings * sizeof *p);
        ERPS_PORT_FREE(rt->rings);
        rt->rings = p;
        rt->max_rings = max;
    }
    struct rt_ring *r = (struct rt_ring *)ERPS_PORT_MALLOC(sizeof *r);
    if (!r)
        return NULL;
    ERPS_PORT_MEMSET(r, 0, sizeof *r);
    r->rt = rt;
    rt->rings[rt->n_rings++] = r;
    return r;
}

static void ring_free(erps_rt_t *rt, struct rt_ring *r)
{
    size_t i = 0;
    while (rt->rings[i] != r)
        i++;
    rt->n_rings--;
    for (; i < rt->n_rings; i++)
        rt->rings[i] = rt->rings[i + 1u];
    ERPS_PORT_FREE(r);
}

struct rt_ring *erpsi_rt_ring_find(const erps_rt_t *rt, const char *name)
{
    for (size_t i = 0; i < rt->n_rings; i++)
        if (strcmp(rt->rings[i]->cfg.cfg.name, name) == 0)
            return rt->rings[i];
    return NULL;
}

/* Ring @r is enabled, but does not run: @why. The text may come from the platform and is shown in JSON
 * strings, so characters that would need an escape there are replaced. */
static void waits_because(struct rt_ring *r, const char *why)
{
    char text[sizeof r->why];
    erpsi_rt_copy_text(text, sizeof text, why);
    for (char *p = text; *p; p++)
        if (*p == '"')
            *p = '\'';
        else if (*p == '\\')
            *p = '/';
        else if ((unsigned char)*p < 0x20u || *p == 0x7F)
            *p = ' ';
    if (strcmp(text, r->why) == 0)
        return;
    ERPS_PORT_MEMCPY(r->why, text, sizeof text);
    r->why_logged = false;
}

/* @r exists and shall run with @c; @n is the resolved form of it. */
static erps_err_t apply_enabled(struct rt_ring *r, const erps_ring_config_t *c, const erps_ring_config_t *n,
                                unsigned flags, char *err, size_t errlen)
{
    char why[sizeof r->why] = "";
    if (!r->e) {
        erps_err_t rc = ring_finish(r, ERPS_SHUTDOWN_BLOCK, LAST_TRIES, why, sizeof why);
        if (rc == ERPS_OK)
            rc = ring_start(r, n, why, sizeof why);
        if (rc == ERPS_OK) {
            r->cfg = *c;
            r->why[0] = '\0';
            return rc;
        }
        if (r->cfg.enabled && !r->ending) {
            /* @c may be another configuration, so @why is only for the caller. Soon try the one that the ring has */
            if (!r->why[0])
                waits_because(r, "it has not been started again yet");
            retry_after(r->rt, ERPS_PLATFORM_RETRY_US);
        }
        return refuse(err, errlen, rc, "%s", why);
    }
    const char *what = needs_restart(r, c, n);
    if (!what && !same_vlans(&n->vlans, &r->run.vlans) && !r->rt->p.ring_vlans)
        what = "protected-vlans";
    if (!what && (flags & ERPS_APPLY_RESTART_ALWAYS))
        what = "nothing";
    if (!what) {
        erps_err_t rc = change_running(r, n, err, errlen);
        if (rc == ERPS_OK)
            r->cfg = *c;
        return rc;
    }
    if (!(flags & (ERPS_APPLY_RESTART | ERPS_APPLY_RESTART_ALWAYS)))
        return refuse(err, errlen, ERPS_E_STATE,
                      "%s cannot change while the ring is enabled: disable it first", what);
    erpsi_rt_log(r->rt, ERPS_LOG_NOTICE, ERPS_CAT_CLI, r->cfg.cfg.name, "restart: %s changes", what);
    erps_err_t rc = ring_stop(r, ERPS_SHUTDOWN_BLOCK, why, sizeof why);
    r->cfg = *c;
    if (rc == ERPS_OK)
        rc = ring_start(r, n, why, sizeof why);
    if (rc == ERPS_OK)
        return rc;
    waits_because(r, why);
    if (!r->ending)
        retry_after(r->rt, START_AGAIN);
    return refuse(err, errlen, rc, "%s", why);
}

void erpsi_rt_rings_retry(erps_rt_t *rt)
{
    rt->retry_at = ERPS_TIME_NEVER;
    for (size_t i = 0; i < rt->n_rings; i++) {
        struct rt_ring *r = rt->rings[i];
        if (r->e || !(r->cfg.enabled || r->ending))
            continue;
        char why[sizeof r->why] = "";
        erps_err_t rc = ring_finish(r, r->cfg.enabled ? ERPS_SHUTDOWN_BLOCK : r->cfg.shutdown, 1, why,
                                    sizeof why);
        if (r->ending || !r->cfg.enabled)
            continue;
        if (rc == ERPS_OK)
            rc = resolve(rt, r, &r->cfg, &rt->next, why, sizeof why);
        if (rc == ERPS_OK)
            rc = ring_start(r, &rt->next, why, sizeof why);
        if (rc == ERPS_OK) {
            r->why[0] = '\0';
            erpsi_rt_log(rt, ERPS_LOG_NOTICE, ERPS_CAT_PLATFORM, r->cfg.cfg.name, "the ring runs again");
            continue;
        }
        retry_after(rt, START_AGAIN);
        waits_because(r, why);
        if (!r->why_logged) /* each reason once */
            erpsi_rt_log(rt, ERPS_LOG_WARN, ERPS_CAT_PLATFORM, r->cfg.cfg.name, "the ring cannot run: %s",
                         why);
        r->why_logged = true;
    }
}

erps_err_t erpsi_rt_ring_apply(erps_rt_t *rt, const erps_ring_config_t *c, unsigned flags, char *err,
                               size_t errlen)
{
    if (err && errlen)
        err[0] = '\0';
    erps_err_t rc = check_basic(rt, c, err, errlen);
    if (rc != ERPS_OK)
        return rc;
    struct rt_ring *r = erpsi_rt_ring_find(rt, c->cfg.name);
    if (c->enabled && (rc = resolve(rt, r, c, &rt->next, err, errlen)) != ERPS_OK)
        return rc;
    if (r && !c->enabled) {
        r->cfg = *c;
        rc = r->e ? ring_stop(r, c->shutdown, err, errlen)
                  : ring_finish(r, c->shutdown, LAST_TRIES, err, errlen);
        if (!r->ending) /* it does not wait for a start any more */
            r->why[0] = '\0';
        return rc;
    }
    bool added = !r;
    if (added) {
        r = ring_add(rt);
        if (!r)
            return refuse(err, errlen, ERPS_E_NOMEM, "out of memory");
        r->cfg = *c;
        r->cfg.enabled = false;
    }
    if (c->enabled)
        rc = apply_enabled(r, c, &rt->next, flags, err, errlen);
    if (rc != ERPS_OK && added)
        ring_free(rt, r);
    return rc;
}

erps_err_t erpsi_rt_ring_remove(erps_rt_t *rt, struct rt_ring *r, char *err, size_t errlen)
{
    const bool again = r->ending && !r->cfg.enabled; /* whoever asks has heard already what is wrong */
    r->cfg.enabled = false; /* if it cannot be deleted it is only disabled, and does not start again */
    erps_err_t rc = r->e ? ring_stop(r, r->cfg.shutdown, err, errlen)
                         : ring_finish(r, r->cfg.shutdown, LAST_TRIES, err, errlen);
    if (rc != ERPS_OK && !again)
        return rc;
    ring_abandon(r);
    ring_free(rt, r);
    return ERPS_OK;
}

erps_err_t erpsi_rt_rings_close(erps_rt_t *rt)
{
    erps_err_t rc = ERPS_OK;
    while (rt->n_rings) {
        struct rt_ring *r = rt->rings[rt->n_rings - 1u];
        const erps_shutdown_t action = rt->keep_ports ? ERPS_SHUTDOWN_KEEP : r->cfg.shutdown;
        if ((r->e ? ring_stop(r, action, NULL, 0) : ring_finish(r, action, LAST_TRIES, NULL, 0)) != ERPS_OK)
            rc = ERPS_E_PLATFORM;
        ring_abandon(r);
        ring_free(rt, r);
    }
    ERPS_PORT_FREE(rt->rings);
    rt->rings = NULL;
    rt->max_rings = 0;
    return rc;
}

/* ---- signal fail ------------------------------------------------------------------------------------- */

void erpsi_rt_rings_port_event(erps_rt_t *rt, const struct rt_event *ev)
{
    for (size_t i = 0; i < rt->n_rings; i++) {
        struct rt_ring *r = rt->rings[i];
        for (int p = 0; r->e && p < 2; p++) {
            if (r->run.cfg.port[p].handle != ev->port)
                continue;
            r->reasons[p] = (r->reasons[p] & ERPS_SF_CC) | ev->state;
            set_signal_fail(r, (erps_port_t)p);
        }
    }
}

static void cc_event(struct rt_ring *r, erps_port_t p, const struct rt_cc *s)
{
    bool before = (r->reasons[p] & ERPS_SF_CC) != 0u;
    r->reasons[p] = (r->reasons[p] & ~ERPS_SF_CC) | (s->signal_fail ? ERPS_SF_CC : 0u);
    set_signal_fail(r, p);
    char text[96];
    (void)erps_cc_state_format(s->state, text, sizeof text);
    erpsi_rt_log(r->rt, before == s->signal_fail ? ERPS_LOG_INFO : ERPS_LOG_NOTICE, ERPS_CAT_CC,
                 r->run.cfg.name, "port %d: continuity check: %s%s", (int)p, text,
                 s->signal_fail ? " (signal fail)" : "");
    erps_event_t ev = erpsi_event(ERPS_EV_CC);
    ev.time = r->rt->now;
    ev.u.cc.port = p;
    ev.u.cc.state = s->state;
    ev.u.cc.signal_fail = s->signal_fail;
    op_notify(r, &ev);
}

void erpsi_rt_rings_cc_event(erps_rt_t *rt, const struct rt_cc *s)
{
    for (size_t i = 0; i < rt->n_rings; i++)
        for (int p = 0; rt->rings[i]->e && p < 2; p++)
            if (rt->rings[i]->cc[p] == s)
                cc_event(rt->rings[i], (erps_port_t)p, s);
}

/* ---- status -------------------------------------------------------------------------------------------- */

void erpsi_rt_ring_get_status(const struct rt_ring *r, erps_ring_status_t *out)
{
    ERPS_PORT_MEMSET(out, 0, sizeof *out);
    out->enabled = r->cfg.enabled;
    if (!r->e)
        erpsi_rt_copy_text(out->why, sizeof out->why, r->why);
    if (!r->e)
        return;
    out->running = true;
    (void)erps_get_status(r->e, &out->status);
    (void)erps_get_counters(r->e, &out->counters);
    out->sf_reasons[0] = r->reasons[0];
    out->sf_reasons[1] = r->reasons[1];
    erpsi_rt_cc_get_status(r->rt, r->cc[0], &out->cc[0]);
    erpsi_rt_cc_get_status(r->rt, r->cc[1], &out->cc[1]);
}

const char *erpsi_rt_port_name(const erps_rt_t *rt, uint32_t port)
{
    for (size_t i = 0; i < rt->n_rings; i++)
        for (int p = 0; rt->rings[i]->e && p < 2; p++)
            if (rt->rings[i]->run.cfg.port[p].handle == port)
                return rt->rings[i]->run.cfg.port[p].name;
    return "?";
}

/* ---- public functions: each runs in the ERPS thread ---------------------------------------------------- */

struct ring_call {
    const char *name;
    const erps_ring_config_t *config;
    unsigned flags;
    char *err;
    size_t errlen;
    erps_cmd_t cmd;
    erps_port_t port;
    erps_reject_t why;
    erps_ring_config_t *config_out;
    erps_ring_status_t *status_out;
    char (*names)[ERPS_NAME_MAX];
    size_t max, count;
    erps_err_t rc;
};

static struct ring_call new_call(const char *name)
{
    struct ring_call c;
    ERPS_PORT_MEMSET(&c, 0, sizeof c);
    c.name = name;
    return c;
}

void erps_ring_config_init(erps_ring_config_t *c)
{
    if (!c)
        return;
    ERPS_PORT_MEMSET(c, 0, sizeof *c);
    erps_config_init(&c->cfg);
    for (int p = 0; p < 2; p++) {
        c->cc.port[p].interval = ERPS_CC_10MS;
        c->cc.port[p].pcp = 7;
    }
}

const char *erpsi_rt_strerror(erps_err_t rc)
{
    switch (rc) {
    case ERPS_E_STATE:
        return "nobody runs the ERPS runtime";
    case ERPS_E_BUSY:
        return "not possible inside a platform function";
    default:
        return erps_strerror(rc);
    }
}

static void do_apply(erps_rt_t *rt, void *arg)
{
    struct ring_call *c = (struct ring_call *)arg;
    c->rc = erpsi_rt_ring_apply(rt, c->config, c->flags, c->err, c->errlen);
}

erps_err_t erps_rt_ring_apply(erps_rt_t *rt, const erps_ring_config_t *config, unsigned flags, char *err,
                              size_t errlen)
{
    if (err && errlen)
        err[0] = '\0';
    if (!rt || !config || (flags & ~(ERPS_APPLY_RESTART | ERPS_APPLY_RESTART_ALWAYS)) != 0u)
        return refuse(err, errlen, ERPS_E_INVAL, "invalid argument");
    struct ring_call c = new_call(NULL);
    c.config = config;
    c.flags = flags;
    c.err = err;
    c.errlen = errlen;
    erps_err_t rc = erpsi_rt_call(rt, do_apply, &c);
    return rc == ERPS_OK ? c.rc : refuse(err, errlen, rc, "%s", erpsi_rt_strerror(rc));
}

static void do_delete(erps_rt_t *rt, void *arg)
{
    struct ring_call *c = (struct ring_call *)arg;
    struct rt_ring *r = erpsi_rt_ring_find(rt, c->name);
    c->rc = r ? erpsi_rt_ring_remove(rt, r, NULL, 0) : ERPS_E_NOTFOUND;
}

erps_err_t erps_rt_ring_delete(erps_rt_t *rt, const char *name)
{
    if (!rt || !name)
        return ERPS_E_INVAL;
    struct ring_call c = new_call(name);
    erps_err_t rc = erpsi_rt_call(rt, do_delete, &c);
    return rc == ERPS_OK ? c.rc : rc;
}

static void do_get(erps_rt_t *rt, void *arg)
{
    struct ring_call *c = (struct ring_call *)arg;
    const struct rt_ring *r = erpsi_rt_ring_find(rt, c->name);
    c->rc = r ? ERPS_OK : ERPS_E_NOTFOUND;
    if (r && c->config_out)
        *c->config_out = r->cfg;
    if (r && c->status_out)
        erpsi_rt_ring_get_status(r, c->status_out);
}

erps_err_t erps_rt_ring_get(erps_rt_t *rt, const char *name, erps_ring_config_t *out)
{
    if (!rt || !name || !out)
        return ERPS_E_INVAL;
    struct ring_call c = new_call(name);
    c.config_out = out;
    erps_err_t rc = erpsi_rt_call_read(rt, do_get, &c);
    return rc == ERPS_OK ? c.rc : rc;
}

erps_err_t erps_rt_ring_status(erps_rt_t *rt, const char *name, erps_ring_status_t *out)
{
    if (!rt || !name || !out)
        return ERPS_E_INVAL;
    struct ring_call c = new_call(name);
    c.status_out = out;
    erps_err_t rc = erpsi_rt_call_read(rt, do_get, &c);
    return rc == ERPS_OK ? c.rc : rc;
}

static void do_list(erps_rt_t *rt, void *arg)
{
    struct ring_call *c = (struct ring_call *)arg;
    c->count = rt->n_rings;
    for (size_t i = 0; i < rt->n_rings && i < c->max; i++)
        erpsi_rt_copy_text(c->names[i], ERPS_NAME_MAX, rt->rings[i]->cfg.cfg.name);
}

erps_err_t erps_rt_ring_list(erps_rt_t *rt, char (*names)[ERPS_NAME_MAX], size_t max, size_t *count)
{
    if (count)
        *count = 0;
    if (!rt || (max && !names))
        return ERPS_E_INVAL;
    struct ring_call c = new_call(NULL);
    c.names = names;
    c.max = max;
    erps_err_t rc = erpsi_rt_call_read(rt, do_list, &c);
    if (rc == ERPS_OK && count)
        *count = c.count;
    return rc;
}

static void do_command(erps_rt_t *rt, void *arg)
{
    struct ring_call *c = (struct ring_call *)arg;
    const struct rt_ring *r = erpsi_rt_ring_find(rt, c->name);
    if (!r) {
        c->rc = ERPS_E_NOTFOUND;
    } else if (!r->e) {
        c->rc = ERPS_E_REJECTED;
        c->why = ERPS_REJECT_NOT_RUNNING;
    } else {
        c->rc = erps_command(r->e, c->cmd, c->port, rt->now, &c->why);
    }
}

erps_err_t erps_rt_ring_command(erps_rt_t *rt, const char *name, erps_cmd_t cmd, erps_port_t ring_port,
                                erps_reject_t *why)
{
    if (why)
        *why = ERPS_REJECT_NONE;
    if (!rt || !name)
        return ERPS_E_INVAL;
    struct ring_call c = new_call(name);
    c.cmd = cmd;
    c.port = ring_port;
    erps_err_t rc = erpsi_rt_call(rt, do_command, &c);
    if (rc != ERPS_OK)
        return rc;
    if (why)
        *why = c.why;
    return c.rc;
}
