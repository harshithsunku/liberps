/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* Words of a command to values, and values to words. All functions return false for anything unclear. */
#include "cli.h"

/* A decimal number at *s, which moves behind it. */
static bool number(const char **s, uint64_t max, uint64_t *out)
{
    const char *p = *s;
    uint64_t v = 0;
    if (*p < '0' || *p > '9')
        return false;
    for (; *p >= '0' && *p <= '9'; p++) {
        v = v * 10u + (uint64_t)(*p - '0');
        if (v > max)
            return false;
    }
    *s = p;
    *out = v;
    return true;
}

bool erpsi_cli_parse_uint(const char *s, uint32_t min, uint32_t max, uint32_t *out)
{
    uint64_t v;
    if (!s || !number(&s, max, &v) || *s || v < min)
        return false;
    *out = (uint32_t)v;
    return true;
}

bool erpsi_cli_parse_duration(const char *s, uint32_t *ms)
{
    static const struct {
        const char *unit;
        uint32_t ms;
    } units[] = { { "", 1 }, { "ms", 1 }, { "s", 1000 }, { "m", 60000 }, { "min", 60000 }, { "h", 3600000 } };
    uint64_t v;
    if (!s || !number(&s, UINT32_MAX, &v))
        return false;
    for (size_t i = 0; i < sizeof units / sizeof units[0]; i++) {
        if (strcmp(s, units[i].unit) != 0)
            continue;
        if (v > UINT32_MAX / units[i].ms)
            return false;
        *ms = (uint32_t)v * units[i].ms;
        return true;
    }
    return false;
}

void erpsi_cli_format_duration(uint32_t ms, char *buf, size_t len)
{
    static const struct {
        const char *unit;
        uint32_t ms;
    } units[] = { { "h", 3600000 }, { "m", 60000 }, { "s", 1000 } };
    for (size_t i = 0; ms && i < sizeof units / sizeof units[0]; i++) {
        if (ms % units[i].ms == 0) {
            (void)ERPS_PORT_SNPRINTF(buf, len, "%lu%s", (unsigned long)(ms / units[i].ms), units[i].unit);
            return;
        }
    }
    (void)ERPS_PORT_SNPRINTF(buf, len, "%lums", (unsigned long)ms);
}

static int hex_digit(char ch)
{
    return ch >= '0' && ch <= '9'   ? ch - '0'
           : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
           : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10
                                    : -1;
}

/* 00:11:22:33:44:55 or 00-11-22-33-44-55; a leading zero may be missing. */
bool erpsi_cli_parse_mac(const char *s, uint8_t mac[6])
{
    uint8_t v[6];
    char sep = '\0';
    for (int i = 0; i < 6; i++) {
        int hi = hex_digit(*s);
        if (hi < 0)
            return false;
        int lo = hex_digit(*++s);
        if (lo >= 0)
            s++;
        v[i] = (uint8_t)(lo >= 0 ? hi * 16 + lo : hi);
        if (i == 0 && (*s == ':' || *s == '-'))
            sep = *s;
        if (*s != (i < 5 ? sep : '\0') || (i < 5 && !sep))
            return false;
        s += i < 5;
    }
    ERPS_PORT_MEMCPY(mac, v, 6);
    return true;
}

/* "none", or numbers and ranges: 10-20,30 */
bool erpsi_cli_parse_vlans(const char *s, erps_vlans_t *out)
{
    erps_vlans_t set;
    ERPS_PORT_MEMSET(&set, 0, sizeof set);
    bool more = strcmp(s, "none") != 0;
    while (more) {
        uint64_t a, b;
        if (!number(&s, 4094, &a) || a == 0)
            return false;
        b = a;
        if (*s == '-') {
            s++;
            if (!number(&s, 4094, &b) || b < a)
                return false;
        }
        for (; a <= b; a++)
            erps_vlans_add(&set, (unsigned)a);
        more = *s != '\0';
        if (more && (*s++ != ',' || !*s)) /* a comma stands between two numbers */
            return false;
    }
    *out = set;
    return true;
}

void erpsi_cli_format_vlans(const erps_vlans_t *s, void (*emit)(void *ctx, const char *piece, bool first),
                            void *ctx)
{
    char piece[1024];
    size_t len = 0;
    bool first = true;
    unsigned next = 1;
    while (next <= 4094u) {
        const unsigned v = next++;
        if (!erps_vlans_has(s, v))
            continue;
        unsigned last = v;
        while (erps_vlans_has(s, last + 1u))
            last++;
        char range[16];
        (void)ERPS_PORT_SNPRINTF(range, sizeof range, last == v ? "%u" : "%u-%u", v, last);
        size_t n = strlen(range);
        if (len + n + 2u > sizeof piece) {
            emit(ctx, piece, first);
            first = false;
            len = 0;
        }
        if (len)
            piece[len++] = ',';
        ERPS_PORT_MEMCPY(piece + len, range, n + 1u);
        len += n;
        next = last + 1u;
    }
    if (len)
        emit(ctx, piece, first);
}

bool erpsi_cli_parse_onoff(const char *s, bool *out)
{
    *out = erpsi_cli_is(s, "on") || erpsi_cli_is(s, "enable") || erpsi_cli_is(s, "true");
    return *out || erpsi_cli_is(s, "off") || erpsi_cli_is(s, "disable") || erpsi_cli_is(s, "false");
}

bool erpsi_cli_parse_port(const char *s, erps_port_t *out)
{
    *out = erpsi_cli_is(s, "1") || erpsi_cli_is(s, "port1") ? ERPS_PORT1 : ERPS_PORT0;
    return *out == ERPS_PORT1 || erpsi_cli_is(s, "0") || erpsi_cli_is(s, "port0");
}

bool erpsi_cli_parse_level(const char *s, erps_log_level_t *out)
{
    if (erpsi_cli_is(s, "err"))
        s = "error";
    else if (erpsi_cli_is(s, "warn"))
        s = "warning";
    for (int i = ERPS_LOG_ERR; i <= ERPS_LOG_TRACE; i++) {
        if (erpsi_cli_is(s, erps_log_level_str((erps_log_level_t)i))) {
            *out = (erps_log_level_t)i;
            return true;
        }
    }
    return false;
}

bool erpsi_cli_parse_category(const char *s, uint32_t *out)
{
    if (erpsi_cli_is(s, "all")) {
        *out = (uint32_t)ERPS_CAT_ALL;
        return true;
    }
    for (uint32_t bit = 1; bit < (uint32_t)ERPS_CAT_ALL; bit <<= 1) {
        if (erpsi_cli_is(s, erps_cat_str(bit))) {
            *out = bit;
            return true;
        }
    }
    return false;
}

const char *erpsi_cli_shutdown_str(erps_shutdown_t a)
{
    return a == ERPS_SHUTDOWN_KEEP ? "keep" : a == ERPS_SHUTDOWN_FORWARD ? "forward" : "block";
}

bool erpsi_cli_parse_shutdown(const char *s, erps_shutdown_t *out)
{
    for (int i = ERPS_SHUTDOWN_BLOCK; i <= ERPS_SHUTDOWN_FORWARD; i++) {
        if (erpsi_cli_is(s, erpsi_cli_shutdown_str((erps_shutdown_t)i))) {
            *out = (erps_shutdown_t)i;
            return true;
        }
    }
    return false;
}

bool erpsi_cli_parse_cc_mode(const char *s, erps_cc_mode_t *out)
{
    for (int i = ERPS_CC_OFF; i <= ERPS_CC_AUTO; i++) {
        if (erpsi_cli_is(s, erps_cc_mode_str((erps_cc_mode_t)i))) {
            *out = (erps_cc_mode_t)i;
            return true;
        }
    }
    return false;
}

bool erpsi_cli_parse_cc_interval(const char *s, erps_cc_interval_t *out)
{
    for (int i = ERPS_CC_3_33MS; i <= ERPS_CC_10MIN; i++) {
        if (erpsi_cli_is(s, erps_cc_interval_str((erps_cc_interval_t)i))) {
            *out = (erps_cc_interval_t)i;
            return true;
        }
    }
    return false;
}

static bool parse_hex_id(const char *s, uint8_t out[ERPS_MEG_ID_LEN])
{
    size_t n = 0;
    ERPS_PORT_MEMSET(out, 0, ERPS_MEG_ID_LEN);
    for (; *s; s += 2, n++) {
        int hi = hex_digit(s[0]), lo = hi < 0 ? -1 : hex_digit(s[1]);
        if (lo < 0 || n == ERPS_MEG_ID_LEN)
            return false;
        out[n] = (uint8_t)(hi * 16 + lo);
    }
    return n != 0;
}

bool erpsi_cli_parse_meg_id(const char *format, const char *text, uint8_t out[ERPS_MEG_ID_LEN])
{
    if (erpsi_cli_is(format, "icc"))
        return erps_meg_id_icc(text, out) == ERPS_OK;
    if (erpsi_cli_is(format, "hex"))
        return parse_hex_id(text, out);
    if (!erpsi_cli_is(format, "ieee"))
        return false;
    char domain[ERPS_MEG_ID_LEN] = "";
    const char *slash = strchr(text, '/');
    if (!slash)
        return erps_meg_id_ieee(NULL, text, out) == ERPS_OK;
    size_t n = (size_t)(slash - text);
    if (n == 0 || n >= sizeof domain)
        return false;
    ERPS_PORT_MEMCPY(domain, text, n);
    return erps_meg_id_ieee(domain, slash + 1, out) == ERPS_OK;
}
