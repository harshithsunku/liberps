/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Command lines. Besides "no crash":
 *   - output is printable ASCII, whatever the input is
 *   - "show running-config" is a script that gives exactly the same configuration again
 */
#include "erps/erps_rt.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static erps_time_t now;

static erps_time_t f_now(void *ctx)
{
    (void)ctx;
    return now;
}

static int f_tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    (void)ctx, (void)port, (void)frame, (void)len;
    return 0;
}

static int f_state(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block)
{
    (void)ctx, (void)ring, (void)port, (void)block;
    return 0;
}

static int f_flush(void *ctx, const erps_ring_t *ring)
{
    (void)ctx, (void)ring;
    return 0;
}

static int f_lookup(void *ctx, const char *name, uint32_t *port, uint8_t mac[6])
{
    (void)ctx;
    if (strncmp(name, "eth", 3) != 0 || name[3] < '0' || name[3] > '9' || name[4])
        return -1;
    *port = (uint32_t)(name[3] - '0');
    mac[0] = 2;
    mac[5] = (uint8_t)*port;
    return 0;
}

static int f_mac(void *ctx, uint8_t mac[6])
{
    (void)ctx;
    mac[0] = 2;
    mac[5] = 1;
    return 0;
}

static void f_log(void *ctx, const erps_log_record_t *rec)
{
    (void)ctx;
    for (const char *p = rec->text; *p; p++)
        if (*p < ' ' || *p > '~')
            abort();
}

static erps_rt_t *new_runtime(void)
{
    static const erps_platform_t p = { .abi = ERPS_PLATFORM_ABI, .tx = f_tx, .set_port_state = f_state,
                                       .flush_fdb = f_flush, .port_lookup = f_lookup, .system_mac = f_mac,
                                       .log = f_log, .now = f_now };
    static const erps_rt_opts_t o = { .rx_frames = 2, .max_ports = 16, .log_entries = 4 };
    erps_rt_t *rt = NULL;
    if (erps_rt_create(&p, NULL, &o, &rt) != ERPS_OK)
        abort();
    return rt;
}

static void printable(void *ctx, const char *text)
{
    (void)ctx;
    for (const char *p = text; *p; p++)
        if (*p != '\n' && (*p < ' ' || *p > '~'))
            abort();
}

struct text {
    char buf[1 << 18];
    size_t len;
};

static void keep(void *ctx, const char *text)
{
    struct text *t = ctx;
    size_t n = strlen(text);
    if (t->len + n >= sizeof t->buf)
        abort();
    memcpy(t->buf + t->len, text, n + 1);
    t->len += n;
}

static void replay(erps_rt_t *rt)
{
    static struct text a, b;
    a.len = b.len = 0;
    a.buf[0] = b.buf[0] = '\0';
    if (erps_rt_exec(rt, "show running-config", keep, &a) != ERPS_OK)
        abort();
    erps_rt_t *copy = new_runtime();
    int line = 0;
    if (erps_rt_exec_script(copy, a.buf, printable, NULL, &line) != ERPS_OK) {
        fprintf(stderr, "line %d of:\n%s", line, a.buf);
        abort();
    }
    if (erps_rt_exec(copy, "show running-config", keep, &b) != ERPS_OK || strcmp(a.buf, b.buf) != 0)
        abort();
    (void)erps_rt_destroy(copy);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const char *const prefixes[] = {
        "", "erps ring R1 ", "erps ring R2 ", "show erps ", "show erps ring R1 ", "show ", "no ",
        "clear erps ", "debug erps ", "erps ring R1 protected-vlans ",
        "erps ring R1 raps-vid 100 port0 eth1 port1 eth2 protected-vlans 10 ", "erps ring R1 enable",
    };
    if (size > 4096)
        return 0;
    now = ERPS_SEC(100);
    erps_rt_t *rt = new_runtime();
    /* each line begins with a byte that chooses the prefix */
    for (size_t i = 0; i < size;) {
        char line[4300];
        const char *prefix = prefixes[data[i++] % (sizeof prefixes / sizeof prefixes[0])];
        size_t len = strlen(prefix);
        memcpy(line, prefix, len);
        while (i < size && data[i] != '\n')
            line[len++] = data[i] ? (char)data[i] : ' ', i++;
        i++;
        line[len] = '\0';
        (void)erps_rt_exec(rt, line, printable, NULL);
        now += ERPS_MSEC(10);
        (void)erps_rt_process(rt);
    }
    if (erps_rt_exec(rt, "show erps tech-support", printable, NULL) != ERPS_OK)
        abort();
    replay(rt);
    (void)erps_rt_destroy(rt);
    return 0;
}
