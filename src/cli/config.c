/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * "erps ring <name> ...": configuration and operator commands, and "show running-config".
 *
 * A configuration command changes a copy of the configuration and applies it as a whole. So a line with
 * several keywords takes effect completely or not at all.
 */
#include "cli.h"

enum key {
    KEY_TIMERS,
    KEY_RING_ID,
    KEY_RAPS_VID,
    KEY_MEL,
    KEY_PCP,
    KEY_COMPAT,
    KEY_PORT0,
    KEY_PORT1,
    KEY_NODE_ID,
    KEY_ROLE,
    KEY_RPL_PORT,
    KEY_REVERTIVE,
    KEY_NON_REVERTIVE,
    KEY_WTR,
    KEY_GUARD,
    KEY_HOLDOFF,
    KEY_VLANS,
    KEY_INIT_TIMER,
    KEY_SW_FORWARDING,
    KEY_FOP_PM,
    KEY_FOP_TO,
    KEY_FOP_TIMEOUT,
    KEY_RELAXED,
    KEY_SHUTDOWN,
    KEY_CC
};

enum value { NONE, NUMBER, DURATION, ONOFF, TEXT };

static const struct keyword {
    const char *word;
    enum key key;
    enum value value;
    uint32_t min, max; /* NUMBER */
} keywords[] = {
    { "timers", KEY_TIMERS, NONE, 0, 0 },
    { "ring-id", KEY_RING_ID, NUMBER, 1, 239 },
    { "raps-vid", KEY_RAPS_VID, NUMBER, 1, 4094 },
    { "mel", KEY_MEL, NUMBER, 0, 7 },
    { "pcp", KEY_PCP, NUMBER, 0, 7 },
    { "compat-version", KEY_COMPAT, NUMBER, 1, 2 },
    { "port0", KEY_PORT0, TEXT, 0, 0 },
    { "port1", KEY_PORT1, TEXT, 0, 0 },
    { "node-id", KEY_NODE_ID, TEXT, 0, 0 },
    { "role", KEY_ROLE, TEXT, 0, 0 },
    { "rpl-port", KEY_RPL_PORT, TEXT, 0, 0 },
    { "revertive", KEY_REVERTIVE, NONE, 0, 0 },
    { "non-revertive", KEY_NON_REVERTIVE, NONE, 0, 0 },
    { "wtr", KEY_WTR, DURATION, 0, 0 },
    { "guard", KEY_GUARD, DURATION, 0, 0 },
    { "holdoff", KEY_HOLDOFF, DURATION, 0, 0 },
    { "hold-off", KEY_HOLDOFF, DURATION, 0, 0 },
    { "protected-vlans", KEY_VLANS, TEXT, 0, 0 },
    { "init-timer", KEY_INIT_TIMER, TEXT, 0, 0 },
    { "sw-forwarding", KEY_SW_FORWARDING, ONOFF, 0, 0 },
    { "fop-pm", KEY_FOP_PM, ONOFF, 0, 0 },
    { "fop-to", KEY_FOP_TO, ONOFF, 0, 0 },
    { "fop-timeout", KEY_FOP_TIMEOUT, DURATION, 0, 0 },
    { "relaxed-timers", KEY_RELAXED, ONOFF, 0, 0 },
    { "shutdown-action", KEY_SHUTDOWN, TEXT, 0, 0 },
    { "continuity-check", KEY_CC, NONE, 0, 0 },
};

static const struct keyword *find_keyword(const char *word)
{
    for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++)
        if (erpsi_cli_is(word, keywords[i].word))
            return &keywords[i];
    return NULL;
}

/* ---- keywords whose value is a word ------------------------------------------------------------------ */

static erps_err_t set_port(struct cli *c, erps_port_cfg_t *port, const char *name)
{
    if (!erps_name_valid(name))
        return erpsi_cli_fail(c, ERPS_E_INVAL,
                              "a port name is 1..%d visible ASCII characters without quotes or backslashes",
                              ERPS_PORT_NAME_MAX - 1);
    ERPS_PORT_MEMSET(port, 0, sizeof *port);
    (void)ERPS_PORT_SNPRINTF(port->name, sizeof port->name, "%s", name);
    const erps_platform_t *p = &c->rt->p;
    uint32_t handle;
    uint8_t mac[6];
    if (p->port_lookup && p->port_lookup(c->rt->ctx, name, &handle, mac) != 0)
        erpsi_cli_out(c, "note: there is no port %s now; it must exist when the ring is enabled\n", name);
    return ERPS_OK;
}

static erps_err_t set_role(struct cli *c, erps_config_t *cfg, const char *v)
{
    if (erpsi_cli_is(v, "owner") || erpsi_cli_is(v, "rpl-owner"))
        cfg->role = ERPS_ROLE_RPL_OWNER;
    else if (erpsi_cli_is(v, "neighbour") || erpsi_cli_is(v, "neighbor") || erpsi_cli_is(v, "rpl-neighbour"))
        cfg->role = ERPS_ROLE_RPL_NEIGHBOUR;
    else if (erpsi_cli_is(v, "none"))
        cfg->role = ERPS_ROLE_NONE;
    else
        return erpsi_cli_fail(c, ERPS_E_INVAL, "role must be owner, neighbour or none");
    return ERPS_OK;
}

/* protected-vlans <list> replaces the set; add <list> and remove <list> change it. */
static erps_err_t set_vlans(struct cli *c, erps_vlans_t *set, const char *v, const char *list)
{
    bool add = erpsi_cli_is(v, "add"), edit = add || erpsi_cli_is(v, "remove");
    erps_vlans_t given;
    if (edit && !list)
        return erpsi_cli_fail(c, ERPS_E_INVAL, "protected-vlans %s: missing value", v);
    if (!erpsi_cli_parse_vlans(edit ? list : v, &given))
        return erpsi_cli_fail(c, ERPS_E_INVAL, "protected-vlans: bad list '%s' (e.g. 10-20,30)",
                              edit ? list : v);
    if (!edit) {
        *set = given;
        return ERPS_OK;
    }
    for (unsigned i = 0; i < sizeof set->bits; i++)
        set->bits[i] = (uint8_t)(add ? set->bits[i] | given.bits[i] : set->bits[i] & ~given.bits[i]);
    return ERPS_OK;
}

static erps_err_t set_text(struct cli *c, erps_ring_config_t *r, const struct keyword *k, const char *v)
{
    erps_config_t *cfg = &r->cfg;
    switch (k->key) {
    case KEY_PORT0:
    case KEY_PORT1:
        return set_port(c, &cfg->port[k->key == KEY_PORT1], v);
    case KEY_NODE_ID:
        if (erpsi_cli_is(v, "auto"))
            ERPS_PORT_MEMSET(cfg->node_id, 0, sizeof cfg->node_id);
        else if (!erpsi_cli_parse_mac(v, cfg->node_id))
            return erpsi_cli_fail(c, ERPS_E_INVAL, "node-id must be a MAC address or 'auto'");
        return ERPS_OK;
    case KEY_ROLE:
        return set_role(c, cfg, v);
    case KEY_RPL_PORT:
        return erpsi_cli_parse_port(v, &cfg->rpl_port)
                 ? ERPS_OK
                 : erpsi_cli_fail(c, ERPS_E_INVAL, "rpl-port must be 0 or 1");
    case KEY_INIT_TIMER:
        if (!erpsi_cli_is(v, "wtb") && !erpsi_cli_is(v, "wtr"))
            return erpsi_cli_fail(c, ERPS_E_INVAL, "init-timer must be wtr or wtb");
        cfg->init_wtb = erpsi_cli_is(v, "wtb");
        return ERPS_OK;
    default:
        return erpsi_cli_parse_shutdown(v, &r->shutdown)
                 ? ERPS_OK
                 : erpsi_cli_fail(c, ERPS_E_INVAL, "shutdown-action must be block, keep or forward");
    }
}

/* ---- continuity-check ... ------------------------------------------------------------------------------ */

enum cc_key { CC_INTERVAL, CC_LEVEL, CC_VLAN, CC_PRIORITY, CC_MEP, CC_PEER, CC_MEG_ID, CC_KEYS };

static const struct {
    const char *word, *values;
} cc_words[CC_KEYS] = { { "interval", "3.33ms, 10ms, 100ms, 1s, 10s, 1min or 10min" },
                        { "level", "0..7" },
                        { "vlan", "1..4094 or untagged" },
                        { "priority", "0..7" },
                        { "mep", "1..8191" },
                        { "peer", "1..8191" },
                        { "meg-id",
                          "icc <1-13 letters or digits>, ieee [<domain>/]<name>, or hex <digits>" } };

/* The value t[0] of @key; a MEG ID has two words. */
static bool set_cc_value(erps_cc_port_config_t *p, enum cc_key key, char **t, int n)
{
    const char *text = n > 0 ? t[0] : NULL;
    uint32_t v = 0;
    switch (key) {
    case CC_INTERVAL:
        return erpsi_cli_parse_cc_interval(text, &p->interval);
    case CC_MEG_ID:
        return n > 1 && erpsi_cli_parse_meg_id(text, t[1], p->meg_id);
    case CC_VLAN:
        if (!erpsi_cli_is(text, "untagged") && !erpsi_cli_parse_uint(text, 1, 4094, &v))
            return false;
        p->vid = (uint16_t)v;
        return true;
    case CC_LEVEL:
    case CC_PRIORITY:
        if (!erpsi_cli_parse_uint(text, 0, 7, &v))
            return false;
        *(key == CC_LEVEL ? &p->level : &p->pcp) = (uint8_t)v;
        return true;
    default:
        if (!erpsi_cli_parse_uint(text, 1, 8191, &v))
            return false;
        *(key == CC_MEP ? &p->mep : &p->peer) = (uint16_t)v;
        return true;
    }
}

/* The words behind "continuity-check", up to the end of the line. Without "port <0|1>" a setting is for both
 * ports. */
static erps_err_t set_cc(struct cli *c, erps_cc_config_t *cc, char **t, int n)
{
    int first = 0, last = 1;
    bool wanted = true; /* a setting must follow */
    for (int i = 0; i < n;) {
        const char *v = i + 1 < n ? t[i + 1] : NULL;
        bool after_port = wanted && i != 0;
        erps_port_t port;
        wanted = false;
        if (erpsi_cli_is(t[i], "mode")) {
            if (after_port)
                return erpsi_cli_fail(c, ERPS_E_INVAL,
                                      "continuity-check mode: it is the same for both ports");
            if (!erpsi_cli_parse_cc_mode(v, &cc->mode))
                return erpsi_cli_fail(c, ERPS_E_INVAL,
                                      "continuity-check mode: expected off, software, hardware or auto");
            i += 2;
            continue;
        }
        if (erpsi_cli_is(t[i], "port")) {
            if (!erpsi_cli_parse_port(v, &port))
                return erpsi_cli_fail(c, ERPS_E_INVAL, "continuity-check port: expected 0 or 1");
            first = last = port == ERPS_PORT1;
            wanted = true;
            i += 2;
            continue;
        }
        unsigned key = 0;
        while (key < CC_KEYS && !erpsi_cli_is(t[i], cc_words[key].word))
            key++;
        if (key == CC_KEYS)
            return erpsi_cli_fail(c, ERPS_E_INVAL, "continuity-check: unknown keyword '%s' (try 'help')",
                                  t[i]);
        for (int p = first; p <= last; p++)
            if (!set_cc_value(&cc->port[p], (enum cc_key)key, t + i + 1, n - i - 1))
                return erpsi_cli_fail(c, ERPS_E_INVAL, "continuity-check %s: expected %s", cc_words[key].word,
                                      cc_words[key].values);
        i += key == CC_MEG_ID ? 3 : 2;
    }
    return wanted ? erpsi_cli_fail(c, ERPS_E_INVAL, "continuity-check: missing keyword (try 'help')")
                  : ERPS_OK;
}

/* ---- keywords whose value is a number ------------------------------------------------------------------ */

static void set_value(erps_config_t *cfg, enum key key, uint32_t v)
{
    switch (key) {
    case KEY_RING_ID: cfg->ring_id = (uint8_t)v; break;
    case KEY_RAPS_VID: cfg->raps_vid = (uint16_t)v; break;
    case KEY_MEL: cfg->mel = (uint8_t)v; break;
    case KEY_PCP: cfg->raps_pcp = (uint8_t)v; break;
    case KEY_COMPAT: cfg->compat_version = (uint8_t)v; break;
    case KEY_REVERTIVE: cfg->revertive = true; break;
    case KEY_NON_REVERTIVE: cfg->revertive = false; break;
    case KEY_WTR: cfg->wtr_ms = v; break;
    case KEY_GUARD: cfg->guard_ms = v; break;
    case KEY_HOLDOFF: cfg->holdoff_ms = v; break;
    case KEY_SW_FORWARDING: cfg->sw_raps_forwarding = v != 0; break;
    case KEY_FOP_PM: cfg->fop_pm_enable = v != 0; break;
    case KEY_FOP_TO: cfg->fop_to_enable = v != 0; break;
    case KEY_FOP_TIMEOUT: cfg->fop_timeout_ms = v; break;
    case KEY_RELAXED: cfg->relaxed_timers = v != 0; break;
    default: break; /* "timers" is only there to be read */
    }
}

/* Read keywords and values from t[0..n-1] into @r. */
static erps_err_t set_words(struct cli *c, erps_ring_config_t *r, char **t, int n)
{
    int i = 0; /* the word that is read next */
    while (i < n) {
        const struct keyword *k = find_keyword(t[i++]);
        if (!k)
            return erpsi_cli_fail(c, ERPS_E_INVAL, "unknown keyword '%s' (try 'help')", t[i - 1]);
        if (k->key == KEY_CC)
            return set_cc(c, &r->cc, t + i, n - i);
        if (k->key == KEY_TIMERS) {
            const struct keyword *next = i < n ? find_keyword(t[i]) : NULL;
            if (!next || (next->key != KEY_WTR && next->key != KEY_GUARD && next->key != KEY_HOLDOFF))
                return erpsi_cli_fail(c, ERPS_E_INVAL, "timers: expected wtr, guard or holdoff");
        }
        const char *v = NULL;
        if (k->value != NONE) {
            if (i == n)
                return erpsi_cli_fail(c, ERPS_E_INVAL, "%s: missing value", k->word);
            v = t[i++];
        }
        uint32_t number = 0;
        bool on = false;
        erps_err_t rc = ERPS_OK;
        if (k->value == NUMBER && !erpsi_cli_parse_uint(v, k->min, k->max, &number))
            return erpsi_cli_fail(c, ERPS_E_INVAL, "%s must be %u..%u", k->word, (unsigned)k->min,
                                  (unsigned)k->max);
        if (k->value == DURATION && !erpsi_cli_parse_duration(v, &number))
            return erpsi_cli_fail(c, ERPS_E_INVAL, "%s: bad duration '%s' (e.g. 5m, 500ms, 2s)", k->word, v);
        if (k->value == ONOFF && !erpsi_cli_parse_onoff(v, &on))
            return erpsi_cli_fail(c, ERPS_E_INVAL, "%s: expected on|off", k->word);
        if (k->key == KEY_VLANS) {
            const char *list = i < n ? t[i] : NULL;
            rc = set_vlans(c, &r->vlans, v, list);
            i += erpsi_cli_is(v, "add") || erpsi_cli_is(v, "remove");
        } else if (k->value == TEXT) {
            rc = set_text(c, r, k, v);
        } else {
            set_value(&r->cfg, k->key, k->value == ONOFF ? on : number);
        }
        if (rc != ERPS_OK)
            return rc;
    }
    return ERPS_OK;
}

/* ---- commands ------------------------------------------------------------------------------------------ */

static erps_err_t apply(struct cli *c, const erps_ring_config_t *cfg, unsigned flags)
{
    char why[256];
    erps_err_t rc = erpsi_rt_ring_apply(c->rt, cfg, flags, why, sizeof why);
    return rc == ERPS_OK ? rc : erpsi_cli_fail(c, rc, "ring %s: %s", cfg->cfg.name, why);
}

static erps_err_t operate(struct cli *c, const struct rt_ring *r, char **t, int n)
{
    const char *name = t[2], *k = t[3];
    bool forced = erpsi_cli_is(k, "force-switch"), manual = erpsi_cli_is(k, "manual-switch");
    erps_port_t port = ERPS_PORT_NONE;
    if (forced || manual) {
        const char *word = n == 6 && erpsi_cli_is(t[4], "port") ? t[5] : n == 5 ? t[4] : NULL;
        if (!erpsi_cli_parse_port(word, &port))
            return erpsi_cli_fail(c, ERPS_E_INVAL, "usage: erps ring %s %s port <0|1>", name, k);
    } else if (n != 4) {
        return erpsi_cli_fail(c, ERPS_E_INVAL, "usage: erps ring %s %s%s", name, k,
                              erpsi_cli_is(k, "clear") ? " (for counters: clear erps ring <name> counters)"
                                                       : "");
    }
    if (!r)
        return erpsi_cli_fail(c, ERPS_E_NOTFOUND, "no ring %s", name);
    if (!r->e && r->cfg.enabled)
        return erpsi_cli_fail(c, ERPS_E_STATE, "ring %s cannot run: %s", name, r->why);
    if (!r->e)
        return erpsi_cli_fail(c, ERPS_E_STATE, "ring %s is not enabled", name);
    if (erpsi_cli_is(k, "flush-event")) {
        erps_err_t rc = erps_send_flush_event(r->e, c->rt->now);
        return rc == ERPS_OK ? rc : erpsi_cli_fail(c, rc, "%s", erps_strerror(rc));
    }
    erps_cmd_t cmd = forced ? ERPS_CMD_FORCED_SWITCH : manual ? ERPS_CMD_MANUAL_SWITCH : ERPS_CMD_CLEAR;
    erps_reject_t why = ERPS_REJECT_NONE;
    erps_err_t rc = erps_command(r->e, cmd, port, c->rt->now, &why);
    if (rc == ERPS_E_REJECTED)
        return erpsi_cli_fail(c, rc, "%s rejected: %s", erps_cmd_str(cmd), erps_reject_str(why));
    return rc == ERPS_OK ? rc : erpsi_cli_fail(c, rc, "%s", erps_strerror(rc));
}

erps_err_t erpsi_cli_cmd_ring(struct cli *c, char **t, int n)
{
    if (n < 4)
        return erpsi_cli_fail(c, ERPS_E_INVAL, "usage: erps ring <name> <keyword> ...");
    const char *name = t[2], *k = t[3];
    if (!erps_name_valid(name))
        return erpsi_cli_fail(c, ERPS_E_INVAL,
                              "a ring name is 1..%d visible ASCII characters without quotes or backslashes",
                              ERPS_NAME_MAX - 1);
    const struct rt_ring *r = erpsi_rt_ring_find(c->rt, name);
    if (erpsi_cli_is(k, "force-switch") || erpsi_cli_is(k, "manual-switch") || erpsi_cli_is(k, "clear") ||
        erpsi_cli_is(k, "flush-event"))
        return operate(c, r, t, n);

    erps_ring_config_t cfg;
    if (r) {
        cfg = r->cfg;
    } else {
        erps_ring_config_init(&cfg);
        (void)ERPS_PORT_SNPRINTF(cfg.cfg.name, sizeof cfg.cfg.name, "%s", name);
        cfg.cfg.log_level = c->rt->log_level;
        cfg.cfg.debug = c->rt->debug;
    }
    bool restart = erpsi_cli_is(k, "restart");
    if (restart || erpsi_cli_is(k, "enable") || erpsi_cli_is(k, "disable")) {
        if (n != 4)
            return erpsi_cli_fail(c, ERPS_E_INVAL, "usage: erps ring %s %s", name, k);
        if (!r)
            return erpsi_cli_fail(c, ERPS_E_NOTFOUND, "no ring %s", name);
        if (restart && !r->cfg.enabled)
            return erpsi_cli_fail(c, ERPS_E_STATE, "ring %s is not enabled", name);
        cfg.enabled = !erpsi_cli_is(k, "disable");
        return apply(c, &cfg, restart ? ERPS_APPLY_RESTART_ALWAYS : 0u);
    }
    erps_err_t rc = set_words(c, &cfg, t + 3, n - 3);
    return rc == ERPS_OK ? apply(c, &cfg, 0) : rc;
}

erps_err_t erpsi_cli_cmd_no_ring(struct cli *c, char **t, int n)
{
    if (n != 4 || !erpsi_cli_is(t[2], "ring"))
        return erpsi_cli_fail(c, ERPS_E_INVAL, "usage: no erps ring <name>");
    struct rt_ring *r = erpsi_rt_ring_find(c->rt, t[3]);
    if (!r)
        return erpsi_cli_fail(c, ERPS_E_NOTFOUND, "no ring %s", t[3]);
    char why[256];
    erps_err_t rc = erpsi_rt_ring_remove(c->rt, r, why, sizeof why);
    return rc == ERPS_OK ? rc : erpsi_cli_fail(c, rc, "ring %s: %s", t[3], why);
}

/* ---- running configuration ----------------------------------------------------------------------------- */

struct vlan_lines {
    struct cli *c;
    const char *ring;
};

static void vlan_line(void *ctx, const char *piece, bool first)
{
    const struct vlan_lines *v = (const struct vlan_lines *)ctx;
    erpsi_cli_out(v->c, "erps ring %s protected-vlans %s%s\n", v->ring, first ? "" : "add ", piece);
}

static void cc_config(struct cli *c, const char *ring, const erps_cc_config_t *cc)
{
    erps_ring_config_t standard;
    erps_ring_config_init(&standard);
    for (int i = 0; i < 2; i++) {
        const erps_cc_port_config_t *p = &cc->port[i], *s = &standard.cc.port[i];
        bool meg = memcmp(p->meg_id, s->meg_id, ERPS_MEG_ID_LEN) != 0;
        if (!meg && !p->mep && !p->peer && p->interval == s->interval && p->level == s->level && !p->vid &&
            p->pcp == s->pcp)
            continue;
        erpsi_cli_out(c, "erps ring %s continuity-check port %d interval %s level %u", ring, i,
                      erps_cc_interval_str(p->interval), p->level);
        if (p->vid)
            erpsi_cli_out(c, " vlan %u", p->vid);
        if (p->pcp != s->pcp)
            erpsi_cli_out(c, " priority %u", p->pcp);
        if (meg) {
            char id[112];
            (void)erps_meg_id_format(p->meg_id, id, sizeof id);
            erpsi_cli_out(c, " meg-id %s", id);
        }
        if (p->mep)
            erpsi_cli_out(c, " mep %u", p->mep);
        if (p->peer)
            erpsi_cli_out(c, " peer %u", p->peer);
        erpsi_cli_out(c, "\n");
    }
    if (cc->mode != ERPS_CC_OFF)
        erpsi_cli_out(c, "erps ring %s continuity-check mode %s\n", ring, erps_cc_mode_str(cc->mode));
}

static void ring_config(struct cli *c, const struct rt_ring *r)
{
    const erps_config_t *cfg = &r->cfg.cfg;
    const char *name = cfg->name;
    char a[16], b[16], d[16];
    erpsi_cli_out(c, "erps ring %s ring-id %u", name, cfg->ring_id);
    if (cfg->raps_vid)
        erpsi_cli_out(c, " raps-vid %u", cfg->raps_vid);
    erpsi_cli_out(c, " mel %u", cfg->mel);
    for (int p = 0; p < 2; p++)
        if (cfg->port[p].name[0])
            erpsi_cli_out(c, " port%d %s", p, cfg->port[p].name);
    erpsi_cli_out(c, "\n");
    const uint8_t *id = cfg->node_id;
    if (id[0] | id[1] | id[2] | id[3] | id[4] | id[5])
        erpsi_cli_out(c, "erps ring %s node-id %02x:%02x:%02x:%02x:%02x:%02x\n", name, id[0], id[1], id[2],
                      id[3], id[4], id[5]);
    if (cfg->role != ERPS_ROLE_NONE)
        erpsi_cli_out(c, "erps ring %s role %s rpl-port %d\n", name,
                      cfg->role == ERPS_ROLE_RPL_OWNER ? "owner" : "neighbour", (int)cfg->rpl_port);
    else if (cfg->rpl_port == ERPS_PORT1)
        erpsi_cli_out(c, "erps ring %s rpl-port 1\n", name);
    if (cfg->relaxed_timers)
        erpsi_cli_out(c, "erps ring %s relaxed-timers on\n", name);
    erpsi_cli_format_duration(cfg->wtr_ms, a, sizeof a);
    erpsi_cli_format_duration(cfg->guard_ms, b, sizeof b);
    erpsi_cli_format_duration(cfg->holdoff_ms, d, sizeof d);
    erpsi_cli_out(c, "erps ring %s timers wtr %s guard %s holdoff %s\n", name, a, b, d);
    if (!cfg->revertive)
        erpsi_cli_out(c, "erps ring %s non-revertive\n", name);
    if (cfg->init_wtb)
        erpsi_cli_out(c, "erps ring %s init-timer wtb\n", name);
    if (cfg->compat_version != 2)
        erpsi_cli_out(c, "erps ring %s compat-version %u\n", name, cfg->compat_version);
    if (cfg->raps_pcp != 7)
        erpsi_cli_out(c, "erps ring %s pcp %u\n", name, cfg->raps_pcp);
    struct vlan_lines lines = { c, name };
    erpsi_cli_format_vlans(&r->cfg.vlans, vlan_line, &lines);
    if (cfg->sw_raps_forwarding)
        erpsi_cli_out(c, "erps ring %s sw-forwarding on\n", name);
    if (!cfg->fop_pm_enable)
        erpsi_cli_out(c, "erps ring %s fop-pm off\n", name);
    if (cfg->fop_to_enable)
        erpsi_cli_out(c, "erps ring %s fop-to on\n", name);
    if (cfg->fop_timeout_ms != 17500) {
        erpsi_cli_format_duration(cfg->fop_timeout_ms, a, sizeof a);
        erpsi_cli_out(c, "erps ring %s fop-timeout %s\n", name, a);
    }
    if (r->cfg.shutdown != ERPS_SHUTDOWN_BLOCK)
        erpsi_cli_out(c, "erps ring %s shutdown-action %s\n", name, erpsi_cli_shutdown_str(r->cfg.shutdown));
    cc_config(c, name, &r->cfg.cc);
    erpsi_cli_debug_config(c, name, cfg->log_level, cfg->debug, c->rt->log_level, c->rt->debug);
    if (r->cfg.enabled)
        erpsi_cli_out(c, "erps ring %s enable\n", name);
    erpsi_cli_out(c, "!\n");
}

void erpsi_cli_running_config(struct cli *c, const struct rt_ring *only)
{
    if (!only) /* first, since new rings start with these */
        erpsi_cli_debug_config(c, NULL, c->rt->log_level, c->rt->debug, ERPS_LOG_NOTICE, 0);
    for (size_t i = 0; i < c->rt->n_rings; i++)
        if (!only || only == c->rt->rings[i])
            ring_config(c, c->rt->rings[i]);
}
