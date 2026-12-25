/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Internal definitions of the command layer. Not installed.
 *
 *   cli.c      command table, dispatch, output buffer, erps_rt_exec() and erps_rt_exec_script()
 *   parse.c    words to values and back
 *   config.c   "erps ring ...": configuration, operator commands, "show running-config"
 *   show.c     "show ..."
 *   debug.c    "debug ...", "clear ..."
 *
 * Commands run in the ERPS thread and collect their output; the caller gets it in its own thread.
 */
#ifndef ERPS_CLI_INTERNAL_H
#define ERPS_CLI_INTERNAL_H

#include "rt/rt_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Output of a command, growing as needed. */
struct cli_text {
    char *buf; /* NULL while empty */
    size_t len, cap;
    erps_err_t failed; /* ERPS_E_NOMEM or ERPS_E_NOSPACE: the rest is missing */
};

/* A command being carried out. */
struct cli {
    erps_rt_t *rt;
    struct cli_text *out;
};

/* ---- cli.c ---- */
ERPS_PORT_PRINTF(2, 3) void cli_out(struct cli *c, const char *fmt, ...);
/* Write "% reason" and return @rc. */
ERPS_PORT_PRINTF(3, 4) erps_err_t cli_fail(struct cli *c, erps_err_t rc, const char *fmt, ...);
/* Room for @len more characters and a NUL at the end of the output, or NULL. */
char *cli_reserve(struct cli *c, size_t len);
void cli_text_free(struct cli_text *t);
bool cli_is(const char *word, const char *what); /* word may be NULL */
void cli_help(struct cli *c);

/* ---- parse.c ---- */
bool cli_parse_uint(const char *s, uint32_t min, uint32_t max, uint32_t *out);
/* "5m", "300s", "500ms", "1h"; a bare number is milliseconds. */
bool cli_parse_duration(const char *s, uint32_t *ms);
void cli_format_duration(uint32_t ms, char *buf, size_t len);
bool cli_parse_mac(const char *s, uint8_t mac[6]);
bool cli_parse_vlans(const char *s, erps_vlans_t *out);
/* The set as ranges in pieces that fit into a command line. */
void cli_format_vlans(const erps_vlans_t *s, void (*emit)(void *ctx, const char *piece, bool first), void *ctx);
bool cli_parse_onoff(const char *s, bool *out);
bool cli_parse_port(const char *s, erps_port_t *out);
bool cli_parse_level(const char *s, erps_log_level_t *out);
bool cli_parse_category(const char *s, uint32_t *out);
bool cli_parse_cc_mode(const char *s, erps_cc_mode_t *out);
bool cli_parse_cc_interval(const char *s, erps_cc_interval_t *out);
/* icc <text>, ieee [<domain>/]<name>, hex <digits>: what erps_meg_id_format() writes. */
bool cli_parse_meg_id(const char *format, const char *text, uint8_t out[ERPS_MEG_ID_LEN]);
const char *cli_shutdown_str(erps_shutdown_t a);
bool cli_parse_shutdown(const char *s, erps_shutdown_t *out);

/* ---- commands: t[0..n-1] are the words of the line ---- */
erps_err_t cli_cmd_ring(struct cli *c, char **t, int n);   /* erps ring ... */
erps_err_t cli_cmd_no_ring(struct cli *c, char **t, int n); /* no erps ring ... */
void cli_running_config(struct cli *c, const struct rt_ring *only); /* NULL: all rings */
erps_err_t cli_cmd_show(struct cli *c, char **t, int n);
erps_err_t cli_cmd_debug(struct cli *c, char **t, int n, bool on); /* [no] debug erps ... */
void cli_show_debugging(struct cli *c);
/* The commands that lead from the settings @from to @level and @debug; ring NULL: of the runtime. */
void cli_debug_config(struct cli *c, const char *ring, erps_log_level_t level, uint32_t debug,
                      erps_log_level_t from_level, uint32_t from_debug);
erps_err_t cli_cmd_clear(struct cli *c, char **t, int n);

#ifdef __cplusplus
}
#endif

#endif /* ERPS_CLI_INTERNAL_H */
