/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* "show ...". */
#include "cli.h"

/* ---- one line per ring --------------------------------------------------------------------------------- */

/* Why a ring could not start again, or could not end. */
static const char *trouble(const struct rt_ring *r)
{
    return r->e ? "" : r->why;
}

static const char *state_str(const struct rt_ring *r, const erps_status_t *st)
{
    return r->e ? erps_state_str(st->state) : r->cfg.enabled ? "Not running" : "Disabled";
}

static void summary_json(struct cli *c, const erps_mgr_unmatched_t *um)
{
    const erps_rt_t *rt = c->rt;
    erpsi_cli_out(c, "{\"rings\":[");
    for (size_t i = 0; i < rt->n_rings; i++) {
        const struct rt_ring *r = rt->rings[i];
        const erps_config_t *cfg = r->e ? &r->run.cfg : &r->cfg.cfg;
        erps_status_t st;
        ERPS_PORT_MEMSET(&st, 0, sizeof st);
        if (r->e)
            (void)erps_get_status(r->e, &st);
        char top[112];
        (void)erps_req_format(&st.top, top, sizeof top);
        erpsi_cli_out(c,
                      "%s{\"name\":\"%s\",\"enabled\":%s,\"running\":%s,\"reason\":\"%s\",\"ring_id\":%u,"
                      "\"raps_vid\":%u,\"role\":\"%s\",\"state\":\"%s\",\"ports\":[",
                      i ? "," : "", cfg->name, r->cfg.enabled ? "true" : "false", r->e ? "true" : "false",
                      trouble(r), cfg->ring_id, cfg->raps_vid, erps_role_str(cfg->role), state_str(r, &st));
        for (int p = 0; p < 2; p++)
            erpsi_cli_out(c, "%s{\"name\":\"%s\",\"blocked\":%s,\"hw_pending\":%s,\"signal_fail\":%s}",
                          p ? "," : "", cfg->port[p].name, st.port[p].blocked ? "true" : "false",
                          st.port[p].hw_pending ? "true" : "false", r->reasons[p] ? "true" : "false");
        erpsi_cli_out(c, "],\"top_request\":\"%s\"}", top);
    }
    erpsi_cli_out(c, "]");
    if (um->count)
        erpsi_cli_out(c, ",\"unmatched_raps\":{\"count\":%llu,\"port\":\"%s\",\"vid\":%u,\"ring_id\":%u}",
                      (unsigned long long)um->count, erpsi_rt_port_name(rt, um->handle), um->vid,
                      um->ring_id);
    erpsi_cli_out(c, "}\n");
}

static void summary_text(struct cli *c, const erps_mgr_unmatched_t *um)
{
    const erps_rt_t *rt = c->rt;
    erpsi_cli_out(c, "%-12s %-4s %-5s %-13s %-14s %-18s %-18s %s\n", "Ring", "ID", "VID", "Role", "State",
                  "Port0", "Port1", "Top request");
    for (size_t i = 0; i < rt->n_rings; i++) {
        const struct rt_ring *r = rt->rings[i];
        const erps_config_t *cfg = r->e ? &r->run.cfg : &r->cfg.cfg;
        erps_status_t st;
        ERPS_PORT_MEMSET(&st, 0, sizeof st);
        char port[2][48], top[112] = "-";
        if (r->e) {
            (void)erps_get_status(r->e, &st);
            (void)erps_req_format(&st.top, top, sizeof top);
        }
        for (int p = 0; p < 2; p++)
            (void)ERPS_PORT_SNPRINTF(port[p], sizeof port[p], "%s:%s%s%s",
                                     cfg->port[p].name[0] ? cfg->port[p].name : "-",
                                     !r->e                ? "-"
                                     : st.port[p].blocked ? "B"
                                                          : "F",
                                     st.port[p].hw_pending ? "?" : "", r->reasons[p] ? "!" : "");
        erpsi_cli_out(c, "%-12s %-4u %-5u %-13s %-14s %-18s %-18s %s\n", cfg->name, cfg->ring_id,
                      cfg->raps_vid, erps_role_str(cfg->role), state_str(r, &st), port[0], port[1], top);
    }
    for (size_t i = 0; i < rt->n_rings; i++)
        if (trouble(rt->rings[i])[0])
            erpsi_cli_out(c, "%s cannot %s: %s; trying again\n", rt->rings[i]->cfg.cfg.name,
                          rt->rings[i]->ending ? "end" : "run", trouble(rt->rings[i]));
    if (!rt->n_rings)
        erpsi_cli_out(c, "(no rings configured)\n");
    else
        erpsi_cli_out(c, "B = blocked, F = forwarding, ? = not confirmed by the switch yet, ! = failed\n");
    if (um->count)
        erpsi_cli_out(
            c,
            "%llu R-APS frames belong to no ring here (last: port %s, VLAN %u, ring ID %u); check raps-vid "
            "and ring-id on both sides\n",
            (unsigned long long)um->count, erpsi_rt_port_name(rt, um->handle), um->vid, um->ring_id);
}

static void show_summary(struct cli *c, bool json)
{
    erps_mgr_unmatched_t um;
    erps_mgr_get_unmatched(c->rt->mgr, &um);
    if (json)
        summary_json(c, &um);
    else
        summary_text(c, &um);
}

/* ---- one ring ------------------------------------------------------------------------------------------ */

static void show_dump(struct cli *c, const struct rt_ring *r, unsigned what, erps_fmt_t fmt)
{
    int n = erps_dump(r->e, what, fmt, NULL, 0);
    char *p = n > 0 ? erpsi_cli_reserve(c, (size_t)n) : NULL;
    if (!p)
        return;
    (void)erps_dump(r->e, what, fmt, p, (size_t)n + 1u);
    c->out->len += (size_t)n;
    if (fmt == ERPS_FMT_JSON)
        erpsi_cli_out(c, "\n");
}

static void show_failures(struct cli *c, const struct rt_ring *r)
{
    static const char *const text[] = { "link down", "continuity check", "reported by the platform" };
    for (int p = 0; p < 2; p++) {
        const char *before = " has failed: ";
        if (r->reasons[p])
            erpsi_cli_out(c, "Port %d (%s)", p, r->run.cfg.port[p].name);
        for (unsigned i = 0; i < 3u; i++) {
            if (!(r->reasons[p] & (1u << i)))
                continue;
            erpsi_cli_out(c, "%s%s", before, text[i]);
            before = ", ";
        }
        if (r->reasons[p])
            erpsi_cli_out(c, "\n");
    }
}

/* ---- continuity check ---------------------------------------------------------------------------------- */

static void cc_port_json(struct cli *c, const struct rt_ring *r, int p, bool first)
{
    const erps_cc_port_config_t *cfg = &r->run.cc.port[p];
    erps_cc_status_t s;
    char state[96], meg[112];
    erpsi_rt_cc_get_status(r->rt, r->cc[p], &s);
    (void)erps_cc_state_format(s.state, state, sizeof state);
    (void)erps_meg_id_format(cfg->meg_id, meg, sizeof meg);
    erpsi_cli_out(
        c,
        "%s{\"ring\":\"%s\",\"port\":%d,\"name\":\"%s\",\"mode\":\"%s\",\"runs_in\":\"%s\",\"session\":%lu,"
        "\"state\":\"%s\",\"stale\":%s,\"signal_fail\":%s,\"tx_rdi\":%s,\"since_us\":%llu,\"mep\":%u,"
        "\"peer\":%u,"
        "\"interval\":\"%s\",\"level\":%u,\"vlan\":%u,\"priority\":%u,\"meg_id\":\"%s\",",
        first ? "" : ",", r->run.cfg.name, p, r->run.cfg.port[p].name, erps_cc_mode_str(r->run.cc.mode),
        erps_cc_mode_str(s.runs_in), (unsigned long)s.id, state, s.stale ? "true" : "false",
        s.signal_fail ? "true" : "false", s.tx_rdi ? "true" : "false", (unsigned long long)s.since, cfg->mep,
        cfg->peer, erps_cc_interval_str(cfg->interval), cfg->level, cfg->vid, cfg->pcp, meg);
    erpsi_cli_out(c,
                  "\"failures\":%llu,\"tx\":%llu,\"tx_errors\":%llu,\"tx_late\":%llu,\"rx\":%llu,"
                  "\"rx_wrong\":%llu}",
                  (unsigned long long)s.failures, (unsigned long long)s.tx, (unsigned long long)s.tx_errors,
                  (unsigned long long)s.late, (unsigned long long)s.rx, (unsigned long long)s.rx_wrong);
}

static void cc_port_text(struct cli *c, const struct rt_ring *r, int p)
{
    const erps_cc_port_config_t *cfg = &r->run.cc.port[p];
    erps_cc_status_t s;
    char text[112], priority[24] = "";
    erpsi_rt_cc_get_status(r->rt, r->cc[p], &s);
    (void)erps_cc_state_format(s.state, text, sizeof text);
    uint64_t age = c->rt->now > s.since ? (c->rt->now - s.since) / 1000u : 0u;
    erpsi_cli_out(c, "Ring %s port %d (%s): %s%s%s for %llu.%03u s, in %s%s\n", r->run.cfg.name, p,
                  r->run.cfg.port[p].name, text, s.signal_fail ? " (signal fail)" : "",
                  s.stale ? " (the hardware has stopped answering)" : "", (unsigned long long)(age / 1000u),
                  (unsigned)(age % 1000u), erps_cc_mode_str(s.runs_in),
                  r->run.cc.mode == ERPS_CC_AUTO ? " (auto)" : "");
    (void)erps_meg_id_format(cfg->meg_id, text, sizeof text);
    erpsi_cli_out(c, "  MEP %u, peer %u, interval %s, level %u, ", cfg->mep, cfg->peer,
                  erps_cc_interval_str(cfg->interval), cfg->level);
    if (cfg->vid)
        erpsi_cli_out(c, "VLAN %u priority %u, ", cfg->vid, cfg->pcp);
    else
        erpsi_cli_out(c, "untagged, ");
    erpsi_cli_out(c, "MEG ID %s\n", text);
    erpsi_cli_out(c, "  failures %llu%s\n", (unsigned long long)s.failures,
                  s.tx_rdi ? ", we tell the peer about a defect (RDI)" : "");
    if (s.runs_in != ERPS_CC_SOFTWARE)
        return;
    erpsi_cli_out(c, "  CCM sent %llu (%llu late, %llu errors), received %llu, wrong %llu\n",
                  (unsigned long long)s.tx, (unsigned long long)s.late, (unsigned long long)s.tx_errors,
                  (unsigned long long)s.rx, (unsigned long long)s.rx_wrong);
    if (!s.rx_wrong)
        return;
    (void)erps_meg_id_format(s.wrong_meg_id, text, sizeof text);
    if (s.wrong_priority >= 0)
        (void)ERPS_PORT_SNPRINTF(priority, sizeof priority, ", priority %d", s.wrong_priority);
    erpsi_cli_out(c, "  last wrong CCM: MEP %u, level %u, interval %s%s, MEG ID %s\n", s.wrong_mep,
                  s.wrong_level, erps_cc_interval_str((erps_cc_interval_t)s.wrong_interval), priority, text);
}

/* @only: one ring, or NULL for all. */
static void show_cc(struct cli *c, const struct rt_ring *only, bool json)
{
    bool first = true;
    if (json)
        erpsi_cli_out(c, "[");
    for (size_t i = 0; i < c->rt->n_rings; i++) {
        const struct rt_ring *r = c->rt->rings[i];
        if (only && only != r)
            continue;
        for (int p = 0; p < 2; p++) {
            if (!r->cc[p])
                continue;
            if (json)
                cc_port_json(c, r, p, first);
            else
                cc_port_text(c, r, p);
            first = false;
        }
    }
    if (json)
        erpsi_cli_out(c, "]\n");
    else if (first)
        erpsi_cli_out(c, "(no continuity check runs)\n");
}

static erps_err_t show_ring(struct cli *c, const char *name, const char *view, bool json)
{
    static const struct {
        const char *word;
        unsigned what;
    } views[] = { { "detail", ERPS_DUMP_ALL },
                  { "status", ERPS_DUMP_STATUS },
                  { "config", ERPS_DUMP_CONFIG },
                  { "counters", ERPS_DUMP_COUNTERS },
                  { "history", ERPS_DUMP_HISTORY } };
    const struct rt_ring *r = erpsi_rt_ring_find(c->rt, name);
    if (!r)
        return erpsi_cli_fail(c, ERPS_E_NOTFOUND, "no ring %s", name);
    if (erpsi_cli_is(view, "continuity-check")) {
        show_cc(c, r, json);
        return ERPS_OK;
    }
    unsigned what = view ? 0u : ERPS_DUMP_CONFIG | ERPS_DUMP_STATUS;
    for (size_t i = 0; i < sizeof views / sizeof views[0]; i++)
        if (erpsi_cli_is(view, views[i].word))
            what = views[i].what;
    if (!what)
        return erpsi_cli_fail(c, ERPS_E_INVAL, "unknown view '%s'", view);
    if (r->e) {
        show_dump(c, r, what, json ? ERPS_FMT_JSON : ERPS_FMT_TEXT);
        if (!json && (what & ERPS_DUMP_STATUS))
            show_failures(c, r);
    } else if (json) {
        erpsi_cli_out(c, "{\"name\":\"%s\",\"enabled\":%s,\"running\":false,\"reason\":\"%s\"}\n",
                      r->cfg.cfg.name, r->cfg.enabled ? "true" : "false", trouble(r));
    } else {
        erpsi_cli_out(c, "ERP instance %s: %s", r->cfg.cfg.name, r->cfg.enabled ? "enabled" : "disabled");
        if (trouble(r)[0])
            erpsi_cli_out(c, ", but it cannot %s: %s; trying again", r->ending ? "end" : "run", trouble(r));
        erpsi_cli_out(c, "\n");
        erpsi_cli_running_config(c, r);
    }
    return ERPS_OK;
}

/* ---- the runtime --------------------------------------------------------------------------------------- */

static void show_runtime(struct cli *c, bool json)
{
    erps_rt_stats_t s;
    erpsi_rt_get_stats(c->rt, &s);
    const struct {
        const char *name, *text;
        uint64_t value;
    } rows[] = {
        { "rx_raps", "R-APS received", s.rx_raps },
        { "rx_ccm", "CCM received", s.rx_ccm },
        { "rx_other", "other frames received, ignored", s.rx_other },
        { "rx_too_long", "R-APS lost: too long", s.rx_too_long },
        { "rx_raps_full", "R-APS lost: queue full", s.rx_raps_full },
        { "rx_raps_peak", "most R-APS waiting", s.rx_raps_peak },
        { "raps_unmatched", "R-APS that belong to no ring", s.raps_unmatched },
        { "ccm_unmatched", "CCM that belong to no session", s.ccm_unmatched },
        { "stale_cc_events", "events of deleted CC sessions", s.stale_cc_events },
        { "resyncs", "states read again", s.resyncs },
        { "runs", "rounds of the ERPS thread", s.runs },
        { "late_max_us", "longest delay of a timer, us", s.late_max_us },
        { "call_max_us", "longest platform call, us", s.call_max_us },
    };
    if (json)
        erpsi_cli_out(c, "{");
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        if (json)
            erpsi_cli_out(c, "\"%s\":%llu,", rows[i].name, (unsigned long long)rows[i].value);
        else
            erpsi_cli_out(c, "%-34s %llu\n", rows[i].text, (unsigned long long)rows[i].value);
    }
    if (json)
        erpsi_cli_out(c, "\"call_max_name\":\"%s\"}\n", s.call_max_name);
    else if (s.call_max_name[0])
        erpsi_cli_out(c, "%-34s %s\n", "  which was", s.call_max_name);
}

static void show_log(struct cli *c, uint32_t count)
{
    uint32_t n = erpsi_rt_log_count(c->rt);
    for (uint32_t i = count < n ? n - count : 0u; i < n; i++) {
        const struct rt_log_entry *en = erpsi_rt_log_at(c->rt, i);
        erpsi_cli_out(c, "%6llu.%06llu %-7s %-8s %s: %s\n", (unsigned long long)(en->time / 1000000u),
                      (unsigned long long)(en->time % 1000000u),
                      erps_log_level_str((erps_log_level_t)en->level), erps_cat_str(en->cat), en->ring,
                      en->text);
    }
}

static void show_tech_support(struct cli *c)
{
    erps_rt_t *rt = c->rt;
    erpsi_cli_out(c, "==== version\nliberps %s\n==== time\n%llu us\n==== running-config\n", erps_version(),
                  (unsigned long long)rt->now);
    erpsi_cli_running_config(c, NULL);
    erpsi_cli_out(c, "==== summary\n");
    show_summary(c, false);
    for (size_t i = 0; i < rt->n_rings; i++) {
        erpsi_cli_out(c, "==== ring %s\n", rt->rings[i]->cfg.cfg.name);
        (void)show_ring(c, rt->rings[i]->cfg.cfg.name, "detail", false);
    }
    erpsi_cli_out(c, "==== continuity-check\n");
    show_cc(c, NULL, false);
    erpsi_cli_out(c, "==== runtime\n");
    show_runtime(c, false);
    erpsi_cli_out(c, "==== debugging\n");
    erpsi_cli_show_debugging(c);
    erpsi_cli_out(c, "==== log\n");
    show_log(c, UINT32_MAX);
    erpsi_cli_out(c, "==== end\n");
}

/* ---- dispatch ------------------------------------------------------------------------------------------ */

erps_err_t erpsi_cli_cmd_show(struct cli *c, char **t, int n)
{
    static const char usage[] = "usage: show erps [summary] | show erps ring <name> [view] | show erps log "
                                "[<count>] | continuity-check | runtime | tech-support | running-config";
    if (n == 2 && erpsi_cli_is(t[1], "version")) {
        erpsi_cli_out(c, "liberps %s\n", erps_version());
        return ERPS_OK;
    }
    if ((n == 2 || (n == 3 && erpsi_cli_is(t[2], "erps"))) && erpsi_cli_is(t[1], "running-config")) {
        erpsi_cli_running_config(c, NULL);
        return ERPS_OK;
    }
    if ((n == 2 || (n == 3 && erpsi_cli_is(t[2], "erps"))) && erpsi_cli_is(t[1], "debugging")) {
        erpsi_cli_show_debugging(c);
        return ERPS_OK;
    }
    if (n == 5 && erpsi_cli_is(t[1], "running-config") && erpsi_cli_is(t[2], "erps") &&
        erpsi_cli_is(t[3], "ring")) {
        const struct rt_ring *r = erpsi_rt_ring_find(c->rt, t[4]);
        if (!r)
            return erpsi_cli_fail(c, ERPS_E_NOTFOUND, "no ring %s", t[4]);
        erpsi_cli_running_config(c, r);
        return ERPS_OK;
    }
    if (n < 2 || !erpsi_cli_is(t[1], "erps"))
        return erpsi_cli_fail(c, ERPS_E_INVAL, "%s", usage);
    if (n == 3 && erpsi_cli_is(t[2], "running-config")) {
        erpsi_cli_running_config(c, NULL);
        return ERPS_OK;
    }
    if (n == 3 && erpsi_cli_is(t[2], "tech-support")) {
        show_tech_support(c);
        return ERPS_OK;
    }
    uint32_t count = UINT32_MAX;
    if (n >= 3 && erpsi_cli_is(t[2], "log") &&
        (n == 3 || (n == 4 && erpsi_cli_parse_uint(t[3], 1, UINT32_MAX, &count)))) {
        show_log(c, count);
        return ERPS_OK;
    }
    bool json = n > 2 && erpsi_cli_is(t[n - 1], "json");
    if (json)
        n--;
    if (n == 2 || (n == 3 && erpsi_cli_is(t[2], "summary"))) {
        show_summary(c, json);
        return ERPS_OK;
    }
    if (n == 3 && erpsi_cli_is(t[2], "continuity-check")) {
        show_cc(c, NULL, json);
        return ERPS_OK;
    }
    if (n == 3 && erpsi_cli_is(t[2], "runtime")) {
        show_runtime(c, json);
        return ERPS_OK;
    }
    if ((n == 4 || n == 5) && erpsi_cli_is(t[2], "ring"))
        return show_ring(c, t[3], n == 5 ? t[4] : NULL, json);
    return erpsi_cli_fail(c, ERPS_E_INVAL, "%s", usage);
}
