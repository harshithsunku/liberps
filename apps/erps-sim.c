/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * erps-sim — interactive / scriptable G.8032 ring simulator.
 *
 *   erps-sim                      interactive shell (reads stdin)
 *   erps-sim -f demo.erps         run a script, exit non-zero if an `expect` fails
 *   erps-sim -e 'sim create 4; run 6m; show'
 *
 * The rings of the nodes are named n0..n<N-1>. The operator and show commands of erpsd work on them too:
 *   show erps ring n3 detail [json], erps ring n2 force-switch port 1, ...
 * Type `help` for all commands.
 */
#include "erps/erps_sim.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct shell {
    erps_sim_t *sim;
    bool events;
    erps_log_level_t log_level;
    bool log_on;
    int failures;
    unsigned lineno;
    const char *src;
};

static const char *help_text =
    "Simulator commands:\n"
    "  sim create <nodes> [owner <n>] [no-neighbour] [non-revertive] [compat <1|2>]\n"
    "                     [wtr <dur>] [guard <dur>] [holdoff <dur>] [delay <us>] [jitter <us>]\n"
    "                     [loss <0..1>] [seed <n>] [id <n> <last-octet>]...\n"
    "                     ring of N nodes; link i joins node i port 1 and node i+1 port 0;\n"
    "                     owner defaults to N-1 (RPL = link N-1), neighbour = node 0\n"
    "  run <dur>          advance virtual time (e.g. 500ms, 6s, 5m)\n"
    "  link <i> down|up [cw|ccw]    fail / restore a link (one direction with cw/ccw)\n"
    "  node <i> down|up             node failure / recovery (restart)\n"
    "  node <i> fs <0|1> | ms <0|1> | clear   operator commands on node i\n"
    "  show | status                ring summary (A..E per node, [B-] = port0 blocked)\n"
    "  events on|off                print protocol events as they happen (default on)\n"
    "  log <error|warning|notice|info|debug|trace>|off   node logs (debug = every Table 10-2 row)\n"
    "  pcap <file>|off              capture all R-APS frames (open with Wireshark)\n"
    "  expect state <node> <A|B|C|D|E>    expect blocked <node> <0|1> yes|no\n"
    "  expect no-loops                    (scripts exit non-zero if an expectation fails)\n"
    "  echo <text>, help, quit\n"
    "Commands of erpsd (the rings are n0..n<N-1>):\n"
    "  show erps ring <name> [detail|status|config|counters|history] [json]\n"
    "  erps ring <name> force-switch|manual-switch port <0|1>, erps ring <name> clear\n"
    "  clear erps counters\n";

/* ---- helpers --------------------------------------------------------------------------------- */

static void print_time(const struct shell *sh)
{
    erps_time_t t = sh->sim ? erps_sim_now(sh->sim) : 0;
    printf("[%5llu.%06llu] ", (unsigned long long)(t / 1000000u), (unsigned long long)(t % 1000000u));
}

static void on_event(void *ctx, unsigned node, const erps_event_t *ev)
{
    struct shell *sh = ctx;
    if (!sh->events)
        return;
    switch (ev->type) {
    case ERPS_EV_STATE_CHANGE:
        print_time(sh);
        printf("n%u %s -> %s (row %u, %s)\n", node, erps_state_str(ev->u.state.from),
               erps_state_str(ev->u.state.to), ev->u.state.row, erps_req_type_str(ev->u.state.req));
        break;
    case ERPS_EV_PORT_STATE:
        print_time(sh);
        printf("n%u port %d %s\n", node, (int)ev->u.port.port,
               ev->u.port.blocked ? "blocked" : "unblocked");
        break;
    case ERPS_EV_SF:
        print_time(sh);
        printf("n%u port %d signal fail %s\n", node, (int)ev->u.sf.port,
               ev->u.sf.sf ? "declared" : "cleared");
        break;
    case ERPS_EV_FOP_PM:
    case ERPS_EV_FOP_TO:
        print_time(sh);
        printf("n%u %s %s\n", node, erps_event_str(ev->type), ev->u.fop.raised ? "RAISED" : "cleared");
        break;
    case ERPS_EV_CMD_REJECTED:
        print_time(sh);
        printf("n%u command %s rejected: %s\n", node, erps_cmd_str(ev->u.reject.cmd),
               erps_reject_str(ev->u.reject.reason));
        break;
    default:
        break;
    }
}

static bool parse_dur(const char *s, erps_time_t *out)
{
    if (!s || !isdigit((unsigned char)*s))
        return false;
    char *end;
    double v = strtod(s, &end);
    double mul;
    if (!*end || !strcmp(end, "s"))
        mul = 1e6;
    else if (!strcmp(end, "ms"))
        mul = 1e3;
    else if (!strcmp(end, "us"))
        mul = 1;
    else if (!strcmp(end, "m") || !strcmp(end, "min"))
        mul = 60e6;
    else if (!strcmp(end, "h"))
        mul = 3600e6;
    else
        return false;
    if (v < 0 || v * mul > 1e15)
        return false;
    *out = (erps_time_t)(v * mul);
    return true;
}

static int split(char *line, char **tok, int max)
{
    int n = 0;
    for (char *p = strtok(line, " \t\r\n"); p && n < max; p = strtok(NULL, " \t\r\n"))
        tok[n++] = p;
    return n;
}

__attribute__((format(printf, 2, 3))) static void err(struct shell *sh, const char *fmt, ...)
{
    if (sh->src)
        printf("%s:%u: ", sh->src, sh->lineno);
    printf("%% ");
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    sh->failures++;
}

static void show_ring(struct shell *sh)
{
    char b[1024];
    erps_sim_describe(sh->sim, b, sizeof b);
    printf("%s\n", b);
}

/* ---- sim create ---------------------------------------------------------------------------- */

/* The last octet of the node IDs that the user has chosen. */
struct node_ids {
    uint8_t octet[256];
    bool given[256];
};

/* The option that begins at t[0], of @n words that are left. Returns the number of its words, 0 if it is
 * none. */
static int create_option(erps_sim_cfg_t *c, struct node_ids *ids, char **t, int n)
{
    const char *k = t[0];
    if (!strcmp(k, "no-neighbour")) {
        c->neighbour = false;
        return 1;
    }
    if (!strcmp(k, "non-revertive")) {
        c->node_template.revertive = false;
        return 1;
    }
    if (n < 2)
        return 0;
    const char *v = t[1];
    if (!strcmp(k, "id")) {
        if (n < 3)
            return 0;
        const unsigned long node = strtoul(v, NULL, 10);
        if (node < 256) {
            ids->octet[node] = (uint8_t)strtoul(t[2], NULL, 0);
            ids->given[node] = true;
        }
        return 3;
    }
    erps_time_t d;
    if ((!strcmp(k, "wtr") || !strcmp(k, "guard") || !strcmp(k, "holdoff")) && parse_dur(v, &d)) {
        erps_config_t *node = &c->node_template;
        *(k[0] == 'w'   ? &node->wtr_ms
          : k[0] == 'g' ? &node->guard_ms
                        : &node->holdoff_ms) = (uint32_t)(d / 1000u);
        node->relaxed_timers = true;
    } else if (!strcmp(k, "owner")) {
        c->owner = (unsigned)strtoul(v, NULL, 10);
    } else if (!strcmp(k, "compat")) {
        c->node_template.compat_version = (uint8_t)strtoul(v, NULL, 10);
    } else if (!strcmp(k, "delay")) {
        c->link_delay = strtoull(v, NULL, 10);
    } else if (!strcmp(k, "jitter")) {
        c->link_jitter = strtoull(v, NULL, 10);
    } else if (!strcmp(k, "loss")) {
        c->loss = strtod(v, NULL);
    } else if (!strcmp(k, "seed")) {
        c->seed = strtoull(v, NULL, 10);
    } else {
        return 0;
    }
    return 2;
}

static void sim_create(struct shell *sh, char **t, int n)
{
    unsigned long nodes;
    if (n < 3 || !(nodes = strtoul(t[2], NULL, 10)) || nodes < 2 || nodes > 255) {
        err(sh, "usage: sim create <nodes 2..255> [options]");
        return;
    }
    erps_sim_cfg_t c;
    erps_sim_cfg_init(&c);
    c.nodes = (unsigned)nodes;
    c.owner = c.nodes - 1;
    struct node_ids ids;
    memset(&ids, 0, sizeof ids);
    for (int i = 3, words; i < n; i += words) {
        words = create_option(&c, &ids, t + i, n - i);
        if (!words) {
            err(sh, "sim create: bad option '%s'", t[i]);
            return;
        }
    }
    if (c.owner >= c.nodes) {
        err(sh, "sim create: owner out of range");
        return;
    }
    if (sh->sim)
        erps_sim_destroy(sh->sim);
    sh->sim = erps_sim_create(&c);
    if (!sh->sim) {
        err(sh, "sim create failed");
        return;
    }
    for (unsigned i = 0; i < c.nodes; i++)
        if (ids.given[i])
            erps_sim_node_config(sh->sim, i)->node_id[5] = ids.octet[i];
    erps_sim_set_event_hook(sh->sim, on_event, sh);
    if (sh->log_on)
        erps_sim_set_log(sh->sim, stdout, sh->log_level);
    if (erps_sim_start(sh->sim) != ERPS_OK) {
        err(sh, "sim start failed (invalid node configuration?)");
        return;
    }
    if (c.neighbour)
        printf("ring of %u nodes, RPL = link %u (owner n%u, neighbour n%u), %s\n", c.nodes,
               c.owner, c.owner, (c.owner + 1) % c.nodes,
               c.node_template.revertive ? "revertive" : "non-revertive");
    else
        printf("ring of %u nodes, RPL = link %u (owner n%u, no neighbour), %s\n", c.nodes, c.owner,
               c.owner, c.node_template.revertive ? "revertive" : "non-revertive");
}

/* ---- commands of erpsd ------------------------------------------------------------------ */

/* "n3" -> 3, or -1 */
static int node_of(const struct shell *sh, const char *name)
{
    char *end;
    if (name[0] != 'n' || !isdigit((unsigned char)name[1]))
        return -1;
    unsigned long v = strtoul(name + 1, &end, 10);
    return *end || v >= erps_sim_nodes(sh->sim) ? -1 : (int)v;
}

static void operate(struct shell *sh, unsigned node, erps_cmd_t cmd, erps_port_t port)
{
    erps_reject_t why = ERPS_REJECT_NONE;
    if (erps_sim_command(sh->sim, node, cmd, port, &why) == ERPS_E_REJECTED)
        printf("%% rejected: %s\n", erps_reject_str(why));
}

static void show_node(struct shell *sh, int node, const char *view, bool json)
{
    static const struct {
        const char *word;
        unsigned what;
    } views[] = { { "detail", ERPS_DUMP_ALL },          { "status", ERPS_DUMP_STATUS },
                  { "config", ERPS_DUMP_CONFIG },       { "counters", ERPS_DUMP_COUNTERS },
                  { "history", ERPS_DUMP_HISTORY } };
    unsigned what = view ? 0 : ERPS_DUMP_CONFIG | ERPS_DUMP_STATUS;
    for (size_t i = 0; view && i < sizeof views / sizeof views[0]; i++)
        if (!strcmp(view, views[i].word))
            what = views[i].what;
    if (!what) {
        err(sh, "unknown view '%s'", view);
        return;
    }
    const erps_t *e = erps_sim_node(sh->sim, (unsigned)node);
    erps_fmt_t fmt = json ? ERPS_FMT_JSON : ERPS_FMT_TEXT;
    int len = erps_dump(e, what, fmt, NULL, 0);
    char *text = len > 0 ? malloc((size_t)len + 1) : NULL;
    if (!text)
        return;
    erps_dump(e, what, fmt, text, (size_t)len + 1);
    printf("%s%s", text, json ? "\n" : "");
    free(text);
}

/* show erps ring <name> [view] [json], erps ring <name> ..., clear erps counters */
static bool ring_command(struct shell *sh, char **t, int n)
{
    if (n == 3 && !strcmp(t[0], "clear") && !strcmp(t[1], "erps") && !strcmp(t[2], "counters")) {
        for (unsigned i = 0; i < erps_sim_nodes(sh->sim); i++)
            erps_clear_counters(erps_sim_node(sh->sim, i));
        return true;
    }
    bool show = !strcmp(t[0], "show");
    char **w = t + show; /* erps ring <name> ... */
    n -= show;
    if (n < 3 || strcmp(w[0], "erps") != 0 || strcmp(w[1], "ring") != 0)
        return false;
    int node = node_of(sh, w[2]);
    if (node < 0) {
        err(sh, "no ring %s", w[2]);
        return true;
    }
    if (show) {
        // NOLINTNEXTLINE(clang-analyzer-security.ArrayBound): split() fills t with n words
        bool json = !strcmp(w[n - 1], "json");
        n -= json;
        if (n > 4)
            return false;
        show_node(sh, node, n == 4 ? w[3] : NULL, json);
        return true;
    }
    if (n == 4 && !strcmp(w[3], "clear")) {
        operate(sh, (unsigned)node, ERPS_CMD_CLEAR, ERPS_PORT_NONE);
        return true;
    }
    bool forced = n > 3 && !strcmp(w[3], "force-switch");
    if (n != 6 || (!forced && strcmp(w[3], "manual-switch") != 0) || strcmp(w[4], "port") != 0 ||
        (strcmp(w[5], "0") != 0 && strcmp(w[5], "1") != 0))
        return false;
    operate(sh, (unsigned)node, forced ? ERPS_CMD_FORCED_SWITCH : ERPS_CMD_MANUAL_SWITCH,
            w[5][0] == '1' ? ERPS_PORT1 : ERPS_PORT0);
    return true;
}

/* ---- dispatcher ------------------------------------------------------------------------- */

static void set_log(struct shell *sh, const char *word)
{
    static const char *const levels[] = { "error", "warning", "notice", "info", "debug", "trace" };
    sh->log_on = strcmp(word, "off") != 0;
    for (int i = 0; i < 6; i++)
        if (!strcmp(word, levels[i]))
            sh->log_level = (erps_log_level_t)i;
    if (sh->sim)
        erps_sim_set_log(sh->sim, sh->log_on ? stdout : NULL, sh->log_level);
}

/* link <number> up|down [cw|ccw] */
static void link_command(struct shell *sh, char **t, int n)
{
    const unsigned link = (unsigned)strtoul(t[1], NULL, 10);
    erps_sim_dir_t dir = ERPS_SIM_BOTH;
    if (n >= 4)
        dir = !strcmp(t[3], "cw") ? ERPS_SIM_CW : !strcmp(t[3], "ccw") ? ERPS_SIM_CCW : ERPS_SIM_BOTH;
    if (link >= erps_sim_nodes(sh->sim))
        err(sh, "link: no link %s", t[1]);
    else
        erps_sim_link_set(sh->sim, link, dir, !strcmp(t[2], "up"));
}

/* node <number> up|down|clear, node <number> fs|ms 0|1 */
static void node_command(struct shell *sh, char **t, int n)
{
    const unsigned node = (unsigned)strtoul(t[1], NULL, 10);
    if (node >= erps_sim_nodes(sh->sim))
        err(sh, "node: no node %s", t[1]);
    else if (!strcmp(t[2], "down") || !strcmp(t[2], "up"))
        erps_sim_node_set_up(sh->sim, node, t[2][0] == 'u');
    else if ((!strcmp(t[2], "fs") || !strcmp(t[2], "ms")) && n == 4)
        operate(sh, node, t[2][0] == 'f' ? ERPS_CMD_FORCED_SWITCH : ERPS_CMD_MANUAL_SWITCH,
                t[3][0] == '1' ? ERPS_PORT1 : ERPS_PORT0);
    else if (!strcmp(t[2], "clear"))
        operate(sh, node, ERPS_CMD_CLEAR, ERPS_PORT_NONE);
    else
        err(sh, "node: unknown action '%s'", t[2]);
}

/* expect no-loops, expect state <node> <letter>, expect blocked <node> <port> yes|no: for scripts */
static void expect_command(struct shell *sh, char **t, int n)
{
    if (!strcmp(t[1], "no-loops") && n == 2) {
        if (erps_sim_loop_violations(sh->sim))
            err(sh, "expect no-loops FAILED: %s", erps_sim_first_violation(sh->sim));
        return;
    }
    bool as_expected;
    if (!strcmp(t[1], "state") && n == 4) {
        const unsigned node = (unsigned)strtoul(t[2], NULL, 10);
        as_expected = erps_state_letter(erps_sim_node_state(sh->sim, node)) ==
                      (char)toupper((unsigned char)t[3][0]);
    } else if (!strcmp(t[1], "blocked") && n == 5) {
        const unsigned node = (unsigned)strtoul(t[2], NULL, 10);
        const erps_port_t port = t[3][0] == '1' ? ERPS_PORT1 : ERPS_PORT0;
        as_expected = erps_sim_port_blocked(sh->sim, node, port) == !strcmp(t[4], "yes");
    } else {
        err(sh, "expect: bad arguments");
        return;
    }
    if (!as_expected) {
        char ring[1024];
        erps_sim_describe(sh->sim, ring, sizeof ring);
        err(sh, "expect %s FAILED: %s", t[1], ring);
    }
}

/* Commands that need a ring. @line is the whole one. */
static void sim_command(struct shell *sh, const char *line, char **t, int n)
{
    erps_time_t d;
    if (!strcmp(t[0], "run") && n == 2) {
        if (parse_dur(t[1], &d))
            erps_sim_run_for(sh->sim, d);
        else
            err(sh, "run: bad duration '%s'", t[1]);
    } else if (!strcmp(t[0], "status") ||
               (!strcmp(t[0], "show") && (n == 1 || (n == 2 && !strcmp(t[1], "erps"))))) {
        show_ring(sh);
    } else if (!strcmp(t[0], "link") && n >= 3) {
        link_command(sh, t, n);
    } else if (!strcmp(t[0], "node") && n >= 3) {
        node_command(sh, t, n);
    } else if (!strcmp(t[0], "pcap") && n == 2) {
        if (!strcmp(t[1], "off"))
            erps_sim_pcap_close(sh->sim);
        else if (erps_sim_pcap_open(sh->sim, t[1]) != 0)
            err(sh, "pcap: cannot open %s", t[1]);
    } else if (!strcmp(t[0], "expect") && n >= 2) {
        expect_command(sh, t, n);
    } else if (!ring_command(sh, t, n)) {
        err(sh, "unknown command '%s' (try 'help')", line);
    }
}

/* Carry out one line. 1: the user wants to leave. */
static int exec_line(struct shell *sh, const char *raw)
{
    char line[2048], copy[2048], *t[64];
    snprintf(line, sizeof line, "%s", raw);
    char *comment = strchr(line, '#');
    if (comment)
        *comment = '\0';
    snprintf(copy, sizeof copy, "%s", line);
    const int n = split(line, t, 64); /* writes into the line */
    if (n == 0)
        return 0;
    if (!strcmp(t[0], "quit") || !strcmp(t[0], "exit"))
        return 1;
    if (!strcmp(t[0], "help") || !strcmp(t[0], "?")) {
        fputs(help_text, stdout);
    } else if (!strcmp(t[0], "echo")) {
        const char *text = strstr(copy, "echo") + 4;
        printf("%s\n", text + strspn(text, " "));
    } else if (!strcmp(t[0], "sim") && n >= 2 && !strcmp(t[1], "create")) {
        sim_create(sh, t, n);
    } else if (!strcmp(t[0], "events") && n == 2) {
        sh->events = !strcmp(t[1], "on");
    } else if (!strcmp(t[0], "log") && n == 2) {
        set_log(sh, t[1]);
    } else if (!sh->sim) {
        err(sh, "no ring yet: use 'sim create <nodes>'");
    } else {
        sim_command(sh, copy, t, n);
    }
    return 0;
}

static int run_stream(struct shell *sh, FILE *in, bool interactive)
{
    char line[2048];
    for (;;) {
        if (interactive) {
            printf("erps-sim> ");
            fflush(stdout);
        }
        if (!fgets(line, sizeof line, in))
            break;
        sh->lineno++;
        if (exec_line(sh, line))
            return 1;
        fflush(stdout);
    }
    return 0;
}

static void usage(void)
{
    fputs("usage: erps-sim [-f script] [-e 'cmd; cmd; ...'] [-q]\n"
          "  -f FILE   run commands from FILE ('-' = stdin), then exit\n"
          "  -e CMDS   run ';'-separated commands, then exit\n"
          "  -q        do not print protocol events\n"
          "Without -f/-e: interactive shell. Type 'help'.\n",
          stderr);
}

int main(int argc, char **argv)
{
    struct shell sh;
    memset(&sh, 0, sizeof sh);
    sh.events = true;
    sh.log_level = ERPS_LOG_DEBUG;
    const char *script = NULL, *cmds = NULL;
    int opt;
    while ((opt = getopt(argc, argv, "f:e:qh")) != -1) {
        switch (opt) {
        case 'f':
            script = optarg;
            break;
        case 'e':
            cmds = optarg;
            break;
        case 'q':
            sh.events = false;
            break;
        default:
            usage();
            return opt == 'h' ? 0 : 2;
        }
    }
    if (cmds) {
        char *dup = strdup(cmds);
        for (char *save = NULL, *c = strtok_r(dup, ";", &save); c; c = strtok_r(NULL, ";", &save))
            if (exec_line(&sh, c))
                break;
        free(dup);
    } else if (script) {
        const bool file = strcmp(script, "-") != 0;
        FILE *f = file ? fopen(script, "r") : stdin;
        if (!f) {
            perror(script);
            return 2;
        }
        sh.src = script;
        run_stream(&sh, f, false);
        if (file)
            fclose(f);
    } else {
        printf("liberps %s ring simulator. Type 'help'.\n", erps_version());
        run_stream(&sh, stdin, isatty(0));
    }
    if (sh.sim)
        erps_sim_destroy(sh.sim);
    if (sh.failures && (script || cmds)) {
        fprintf(stderr, "erps-sim: %d failure(s)\n", sh.failures);
        return 1;
    }
    return 0;
}
