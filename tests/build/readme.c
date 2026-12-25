/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* The program and the commands that README.md shows. run.sh takes them out of it and makes three files: the
 * part of the program before the runtime is created, the rest, and the commands as strings. */
#include <stdio.h>
#include <string.h>

struct session;
struct my_ctx {
    int unused;
};

#include <erps/erps_rt.h>

static int nos_tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    (void)ctx, (void)port, (void)frame, (void)len;
    return 0;
}

static int nos_set_port_state(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block)
{
    (void)ctx, (void)ring, (void)port, (void)block;
    return 0;
}

static int nos_flush_fdb(void *ctx, const erps_ring_t *ring)
{
    (void)ctx, (void)ring;
    return 0;
}

static void print(void *session, const char *text)
{
    (void)session;
    (void)fputs(text, stdout);
}

#include "readme-table.h"

static int program(void)
{
    /* a type of its own, so that a wrong order of the arguments is an error */
    struct my_ctx context = { 0 }, *my_ctx = &context;
    struct session *session = NULL;
    const uint8_t frame[64] = { 0 };
    const size_t len = sizeof frame;
    const uint32_t port = 1;
    const bool up = true;
#include "readme-calls.h"
    return erps_rt_destroy(rt) == ERPS_OK ? 0 : 1;
}

static int lookup(void *ctx, const char *name, uint32_t *port, uint8_t mac[6])
{
    static const uint8_t address[6] = { 2, 0, 0, 0, 0, 1 };
    (void)ctx;
    *port = (uint32_t)name[strlen(name) - 1];
    memcpy(mac, address, sizeof address);
    return 0;
}

static int system_mac(void *ctx, uint8_t mac[6])
{
    uint32_t port;
    return lookup(ctx, "eth0", &port, mac);
}

static int commands(void)
{
    static const char *const line[] = {
#include "readme-commands.h"
    };
    erps_platform_t p = nos;
    erps_rt_t *rt = NULL;
    int failed = 0;
    p.port_lookup = lookup;
    p.system_mac = system_mac;
    if (erps_rt_create(&p, NULL, NULL, &rt) != ERPS_OK)
        return 1;
    for (size_t i = 0; i < sizeof line / sizeof line[0]; i++) {
        (void)printf("> %s\n", line[i]);
        failed += erps_rt_exec(rt, line[i], print, NULL) != ERPS_OK;
    }
    return erps_rt_destroy(rt) != ERPS_OK || failed;
}

int main(void)
{
    return program() || commands();
}
