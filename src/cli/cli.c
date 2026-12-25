/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Commands: table, dispatch, output. The words are the same everywhere: in a configuration file, through
 * erpsctl, and in the CLI of a NOS that passes lines to erps_rt_exec().
 */
#include "cli.h"

#define MAX_LINE 2048u              /* longest command line */
#define MAX_WORDS 48
#define MAX_OUTPUT (4u * 1024u * 1024u) /* of one command; what is longer is cut */

/* ---- output ------------------------------------------------------------------------------------- */

bool erpsi_cli_is(const char *word, const char *what)
{
    return word && strcmp(word, what) == 0;
}

char *erpsi_cli_reserve(struct cli *c, size_t len)
{
    struct cli_text *t = c->out;
    if (t->failed != ERPS_OK)
        return NULL;
    if (len >= MAX_OUTPUT - t->len) {
        t->failed = ERPS_E_NOSPACE;
        return NULL;
    }
    size_t need = t->len + len + 1u;
    if (need > t->cap) {
        size_t cap = t->cap ? t->cap : 512u;
        while (cap < need)
            cap *= 2u;
        char *buf = (char *)ERPS_PORT_MALLOC(cap);
        if (!buf) {
            t->failed = ERPS_E_NOMEM;
            return NULL;
        }
        if (t->len)
            ERPS_PORT_MEMCPY(buf, t->buf, t->len);
        buf[t->len] = '\0';
        ERPS_PORT_FREE(t->buf);
        t->buf = buf;
        t->cap = cap;
    }
    return t->buf + t->len;
}

void erpsi_cli_text_free(struct cli_text *t)
{
    ERPS_PORT_FREE(t->buf);
    ERPS_PORT_MEMSET(t, 0, sizeof *t);
}

ERPS_PORT_PRINTF(2, 0) static void out_va(struct cli *c, const char *fmt, va_list ap)
{
    va_list again;
    va_copy(again, ap);
    char *p = erpsi_cli_reserve(c, 160u); /* enough for nearly every line */
    int n = p ? ERPS_PORT_VSNPRINTF(p, 161u, fmt, ap) : -1;
    if (n > 160) {
        *p = '\0'; /* nothing yet, should there be no memory for all of it */
        p = erpsi_cli_reserve(c, (size_t)n);
        if (p)
            (void)ERPS_PORT_VSNPRINTF(p, (size_t)n + 1u, fmt, again);
    }
    va_end(again);
    if (p && n > 0)
        c->out->len += (size_t)n;
}

void erpsi_cli_out(struct cli *c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    out_va(c, fmt, ap);
    va_end(ap);
}

erps_err_t erpsi_cli_fail(struct cli *c, erps_err_t rc, const char *fmt, ...)
{
    va_list ap;
    erpsi_cli_out(c, "%% ");
    va_start(ap, fmt);
    out_va(c, fmt, ap);
    va_end(ap);
    erpsi_cli_out(c, "\n");
    return rc;
}

/* ---- command table --------------------------------------------------------------------------------- */

static const erps_rt_cmd_t commands[] = {
    { "erps ring <name> ring-id <1-239> raps-vid <1-4094> port0 <port> port1 <port>",
      "create / configure a ring (keywords may be combined on one line)" },
    { "erps ring <name> role owner|neighbour|none [rpl-port <0|1>]", "RPL role of this node" },
    { "erps ring <name> node-id <mac>|auto", "node ID (default: system MAC)" },
    { "erps ring <name> mel <0-7>", "ring MEG level (default 7)" },
    { "erps ring <name> revertive|non-revertive", "reversion mode (default revertive)" },
    { "erps ring <name> compat-version <1|2>", "G.8032v1 interworking (default 2)" },
    { "erps ring <name> timers [wtr <dur>] [guard <dur>] [holdoff <dur>]",
      "WTR 1-12 min, guard 10ms-2s, hold-off 0-10s" },
    { "erps ring <name> protected-vlans [add|remove] <list>",
      "VLANs protected by the ring, e.g. 10-20,30" },
    { "erps ring <name> init-timer wtr|wtb",
      "owner timer at start-up: wtr (Table 10-2) or wtb (App. VIII, faster cold start)" },
    { "erps ring <name> pcp <0-7>", "802.1Q priority of transmitted R-APS" },
    { "erps ring <name> sw-forwarding on|off", "forward R-APS between ring ports in software" },
    { "erps ring <name> fop-pm on|off | fop-to on|off | fop-timeout <dur>",
      "failure-of-protocol alarms" },
    { "erps ring <name> relaxed-timers on|off", "allow out-of-range timer values (lab use)" },
    { "erps ring <name> shutdown-action block|keep|forward",
      "ring ports after disable, delete and exit (default block)" },
    { "erps ring <name> continuity-check mode off|software|hardware|auto",
      "watch the ring links with CCM (Y.1731), sent by the CPU or by the ASIC" },
    { "erps ring <name> continuity-check [port <0|1>] meg-id icc <text>|ieee [<domain>/]<name>|hex <digits>",
      "name of the link, the same at both ends" },
    { "erps ring <name> continuity-check port <0|1> mep <1-8191> peer <1-8191>",
      "our ID on this link and the ID of the other end" },
    { "erps ring <name> continuity-check [port <0|1>] interval 3.33ms|10ms|100ms|1s|10s|1min|10min",
      "the same at both ends (default 10ms); a loss is found after 3.5 intervals" },
    { "erps ring <name> continuity-check [port <0|1>] level <0-7> | vlan <1-4094|untagged> | priority <0-7>",
      "MEG level and tag of the CCM (default 0, untagged, 7)" },
    { "erps ring <name> enable|disable", "start / stop the ring" },
    { "erps ring <name> restart", "stop and start it, to program the switch again" },
    { "no erps ring <name>", "delete a ring" },
    { "erps ring <name> force-switch port <0|1>", "operator forced switch" },
    { "erps ring <name> manual-switch port <0|1>", "operator manual switch" },
    { "erps ring <name> clear", "clear FS/MS, or revert at the RPL owner" },
    { "erps ring <name> flush-event", "send an R-APS flush event burst" },
    { "show erps [summary] [json]", "one line per ring" },
    { "show erps ring <name> [detail|status|config|counters|history|continuity-check] [json]",
      "ring details" },
    { "show erps continuity-check [json]", "CCM sessions: state, counters, the last wrong CCM" },
    { "show erps log [<count>]", "the last messages, whatever the log goes to" },
    { "show erps runtime [json]", "queues, lost frames, delays" },
    { "show erps tech-support", "everything, to send to somebody who can help" },
    { "show debugging erps", "log levels and debug categories that are on" },
    { "show running-config erps [ring <name>]", "configuration as commands" },
    { "show version", "version of the library" },
    { "clear erps [ring <name>] counters|history", "reset counters, forget the history" },
    { "clear erps log", "forget the kept messages" },
    { "debug erps [ring <name>] fsm|prio|rx|tx|timer|flush|port|cc|platform|cli|all",
      "debug messages of one part, whatever the level is" },
    { "no debug erps [ring <name>] [<category>|all]", "stop them" },
    { "debug erps [ring <name>] level error|warning|notice|info|debug|trace",
      "log level (default notice)" },
    { "help", "this list" },
};

const erps_rt_cmd_t *erps_rt_commands(size_t *count)
{
    if (count)
        *count = sizeof commands / sizeof commands[0];
    return commands;
}

void erpsi_cli_help(struct cli *c)
{
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++)
        erpsi_cli_out(c, "  %-80s %s\n", commands[i].syntax, commands[i].help);
}

/* ---- dispatch ---------------------------------------------------------------------------------------- */

static bool is_blank(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f';
}

/* Split @line in place. Returns the number of words, or -1 if there are more than @max. */
static int split(char *line, char **word, int max)
{
    int n = 0;
    for (char *p = line; *p;) {
        if (is_blank(*p)) {
            *p++ = '\0';
            continue;
        }
        if (n == max)
            return -1;
        word[n++] = p;
        while (*p && !is_blank(*p))
            p++;
    }
    return n;
}

static void write_text(void *ctx, const char *text)
{
    erpsi_cli_out((struct cli *)ctx, "%s", text);
}

static erps_err_t ask_platform(struct cli *c, char **t, int n)
{
    if (!c->rt->p.command)
        return ERPS_E_NOTFOUND;
    erps_time_t begin = erpsi_rt_now(c->rt);
    erps_err_t rc = c->rt->p.command(c->rt->ctx, n, t, write_text, c);
    erpsi_rt_call_end(c->rt, "command", begin);
    return rc;
}

static bool is_our_show(char **t, int n)
{
    return erpsi_cli_is(t[0], "show") &&
           (n == 1 || erpsi_cli_is(t[1], "erps") || erpsi_cli_is(t[1], "version") ||
            erpsi_cli_is(t[1], "running-config") || erpsi_cli_is(t[1], "debugging"));
}

static erps_err_t dispatch(struct cli *c, char **t, int n)
{
    /* Messages repeat parts of the command: keep control characters out of them. */
    for (int i = 0; i < n; i++)
        for (const char *p = t[i]; *p; p++)
            if (*p < '!' || *p > '~')
                return erpsi_cli_fail(c, ERPS_E_INVAL, "invalid character in word %d", i + 1);

    bool erps1 = n >= 2 && erpsi_cli_is(t[1], "erps");
    bool erps2 = n >= 3 && erpsi_cli_is(t[2], "erps");
    if (n == 1 && (erpsi_cli_is(t[0], "help") || erpsi_cli_is(t[0], "?"))) {
        erpsi_cli_help(c);
        (void)ask_platform(c, t, n);
        return ERPS_OK;
    }
    if (is_our_show(t, n))
        return erpsi_cli_cmd_show(c, t, n);
    if (erpsi_cli_is(t[0], "erps") && n >= 2 && erpsi_cli_is(t[1], "ring"))
        return erpsi_cli_cmd_ring(c, t, n);
    if (erpsi_cli_is(t[0], "clear") && erps1)
        return erpsi_cli_cmd_clear(c, t, n);
    if (erpsi_cli_is(t[0], "debug") && erps1)
        return erpsi_cli_cmd_debug(c, t, n, true);
    if (erpsi_cli_is(t[0], "no") && erps2 && erpsi_cli_is(t[1], "debug"))
        return erpsi_cli_cmd_debug(c, t + 1, n - 1, false);
    if (erpsi_cli_is(t[0], "no") && erps1)
        return erpsi_cli_cmd_no_ring(c, t, n);
    erps_err_t rc = ask_platform(c, t, n);
    return rc != ERPS_E_NOTFOUND ? rc
                                 : erpsi_cli_fail(c, ERPS_E_INVAL, "unknown command '%s%s%s' (try 'help')",
                                                  t[0], n > 1 ? " " : "", n > 1 ? t[1] : "");
}

/* @line is split in place. */
static erps_err_t exec_words(erps_rt_t *rt, char *line, struct cli_text *out)
{
    struct cli c = { rt, out };
    char *word[MAX_WORDS];
    int n = split(line, word, MAX_WORDS);
    if (n < 0)
        return erpsi_cli_fail(&c, ERPS_E_INVAL, "too many words");
    if (n == 0 || word[0][0] == '#' || word[0][0] == '!')
        return ERPS_OK;
    erps_err_t rc = dispatch(&c, word, n);
    if (rc != ERPS_OK)
        erpsi_rt_log(rt, ERPS_LOG_INFO, ERPS_CAT_CLI, NULL, "command '%s %s ...' failed: %s", word[0],
                     n > 1 ? word[1] : "", erps_strerror(rc));
    return rc != ERPS_OK ? rc : out->failed;
}

struct exec_call {
    char *line;
    struct cli_text *out;
    erps_err_t rc;
};

static void do_exec(erps_rt_t *rt, void *arg)
{
    struct exec_call *x = (struct exec_call *)arg;
    x->rc = exec_words(rt, x->line, x->out);
}

/* Run the command of @len characters at @line, which need not end with a NUL. */
static erps_err_t exec(erps_rt_t *rt, const char *line, size_t len, erps_rt_out_fn out, void *out_ctx)
{
    struct cli_text text;
    ERPS_PORT_MEMSET(&text, 0, sizeof text);
    struct cli c = { rt, &text };
    struct exec_call x = { NULL, &text, ERPS_OK };
    if (len >= MAX_LINE) {
        x.rc = erpsi_cli_fail(&c, ERPS_E_INVAL, "line too long");
    } else if (!(x.line = (char *)ERPS_PORT_MALLOC(len + 1u))) {
        x.rc = ERPS_E_NOMEM;
    } else {
        ERPS_PORT_MEMCPY(x.line, line, len);
        x.line[len] = '\0';
        erps_err_t rc = erpsi_rt_call(rt, do_exec, &x);
        if (rc != ERPS_OK)
            x.rc = erpsi_cli_fail(&c, rc, "%s", erpsi_rt_strerror(rc));
        ERPS_PORT_FREE(x.line);
    }
    if (out) {
        if (text.len)
            out(out_ctx, text.buf);
        if (x.rc == ERPS_E_NOMEM || text.failed == ERPS_E_NOMEM)
            out(out_ctx, "% out of memory\n");
        else if (text.failed != ERPS_OK)
            out(out_ctx, "\n% output truncated\n");
    }
    erpsi_cli_text_free(&text);
    return x.rc;
}

erps_err_t erps_rt_exec(erps_rt_t *rt, const char *line, erps_rt_out_fn out, void *out_ctx)
{
    return rt && line ? exec(rt, line, strlen(line), out, out_ctx) : ERPS_E_INVAL;
}

erps_err_t erps_rt_exec_script(erps_rt_t *rt, const char *text, erps_rt_out_fn out, void *out_ctx,
                               int *err_line)
{
    if (err_line)
        *err_line = 0;
    if (!rt || !text)
        return ERPS_E_INVAL;
    for (int line = 1; *text; line++) {
        size_t len = strcspn(text, "\n");
        erps_err_t rc = exec(rt, text, len, out, out_ctx);
        if (rc != ERPS_OK) {
            if (err_line)
                *err_line = line;
            return rc;
        }
        text += len;
        text += *text == '\n';
    }
    return ERPS_OK;
}
