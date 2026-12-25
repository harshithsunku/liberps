/* SPDX-License-Identifier: Apache-2.0 */
/* "debug erps ...", "no debug erps ...", "show debugging erps" and "clear erps ...". */
#include "cli.h"

static void set_level(struct rt_ring *r, erps_log_level_t level)
{
    r->cfg.cfg.log_level = r->run.cfg.log_level = level;
    erps_set_log_level(r->e, level); /* accepts NULL */
}

static void set_debug(struct rt_ring *r, uint32_t categories, bool on)
{
    uint32_t now = r->cfg.cfg.debug;
    now = on ? now | categories : now & ~categories;
    r->cfg.cfg.debug = r->run.cfg.debug = now;
    erps_set_debug(r->e, now);
}

/* [no] debug erps [ring <name>] <category>|all
 * debug erps [ring <name>] level <level> */
erps_err_t cli_cmd_debug(struct cli *c, char **t, int n, bool on)
{
    static const char usage[] =
        "usage: [no] debug erps [ring <name>] fsm|prio|rx|tx|timer|flush|port|cc|platform|cli|all, or "
        "debug erps [ring <name>] level error|warning|notice|info|debug|trace";
    erps_rt_t *rt = c->rt;
    struct rt_ring *only = NULL;
    int i = 2;
    if (n >= 4 && cli_is(t[2], "ring")) {
        only = rt_ring_find(rt, t[3]);
        if (!only)
            return cli_fail(c, ERPS_E_NOTFOUND, "no ring %s", t[3]);
        i = 4;
    }
    erps_log_level_t level = ERPS_LOG_NOTICE;
    uint32_t categories = (uint32_t)ERPS_CAT_ALL; /* "no debug erps" alone: all */
    bool is_level = on && n == i + 2 && cli_is(t[i], "level");
    if (is_level ? !cli_parse_level(t[i + 1], &level)
                 : (n != i || on) && (n != i + 1 || !cli_parse_category(t[i], &categories)))
        return cli_fail(c, ERPS_E_INVAL, "%s", usage);
    if (!only && is_level)
        rt->log_level = level;
    else if (!only)
        rt->debug = on ? rt->debug | categories : rt->debug & ~categories;
    for (size_t k = 0; k < rt->n_rings; k++) {
        if (only && only != rt->rings[k])
            continue;
        if (is_level)
            set_level(rt->rings[k], level);
        else
            set_debug(rt->rings[k], categories, on);
    }
    return ERPS_OK;
}

static void debugging_line(struct cli *c, const char *name, erps_log_level_t level, uint32_t categories)
{
    cli_out(c, "%-16s %-8s", name, erps_log_level_str(level));
    for (uint32_t bit = 1; bit < (uint32_t)ERPS_CAT_ALL; bit <<= 1)
        if (categories & bit)
            cli_out(c, " %s", erps_cat_str(bit));
    cli_out(c, "%s\n", categories ? "" : " -");
}

void cli_show_debugging(struct cli *c)
{
    const erps_rt_t *rt = c->rt;
    cli_out(c, "%-16s %-8s %s\n", "Ring", "Level", "Debug");
    debugging_line(c, "(runtime)", rt->log_level, rt->debug);
    for (size_t i = 0; i < rt->n_rings; i++) {
        const erps_config_t *cfg = &rt->rings[i]->cfg.cfg;
        debugging_line(c, cfg->name, cfg->log_level, cfg->debug);
    }
}

void cli_debug_config(struct cli *c, const char *ring, erps_log_level_t level, uint32_t debug,
                      erps_log_level_t from_level, uint32_t from_debug)
{
    const char *word = ring ? " ring " : "", *name = ring ? ring : "";
    if (level != from_level)
        cli_out(c, "debug erps%s%s level %s\n", word, name, erps_log_level_str(level));
    for (uint32_t bit = 1; bit < (uint32_t)ERPS_CAT_ALL; bit <<= 1)
        if ((debug ^ from_debug) & bit)
            cli_out(c, "%sdebug erps%s%s %s\n", debug & bit ? "" : "no ", word, name, erps_cat_str(bit));
}

/* clear erps [ring <name>] counters|history
 * clear erps log */
erps_err_t cli_cmd_clear(struct cli *c, char **t, int n)
{
    erps_rt_t *rt = c->rt;
    const struct rt_ring *only = NULL;
    int i = 2;
    if (n >= 4 && cli_is(t[2], "ring")) {
        only = rt_ring_find(rt, t[3]);
        if (!only)
            return cli_fail(c, ERPS_E_NOTFOUND, "no ring %s", t[3]);
        i = 4;
    }
    const char *what = n == i + 1 ? t[i] : NULL;
    bool counters = cli_is(what, "counters"), history = cli_is(what, "history");
    if (!only && cli_is(what, "log")) {
        rt->log_next = 0;
        return ERPS_OK;
    }
    if (!counters && !history)
        return cli_fail(c, ERPS_E_INVAL, "usage: clear erps [ring <name>] counters|history, or clear erps log");
    for (size_t k = 0; k < rt->n_rings; k++) {
        erps_t *e = rt->rings[k]->e; /* both functions accept NULL */
        if (only && only != rt->rings[k])
            continue;
        if (counters) {
            erps_clear_counters(e);
            rt_cc_clear_counters(rt->rings[k]->cc[0]);
            rt_cc_clear_counters(rt->rings[k]->cc[1]);
        } else {
            erps_clear_history(e);
        }
    }
    if (counters && !only)
        rt_clear_stats(rt);
    return ERPS_OK;
}
