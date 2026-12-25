/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* A program of somebody who uses the library: does it compile, link and start? C and C++. */
#ifdef ONEFILE
#include "liberps.h"
#else
#include <erps/erps_pdu.h>
#include <erps/erps_rt.h>
#endif

#include <stdio.h>
#include <string.h>

static int tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    (void)ctx, (void)port, (void)frame, (void)len;
    return 0;
}

static int set_port_state(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block)
{
    (void)ctx, (void)ring, (void)port, (void)block;
    return 0;
}

static int flush_fdb(void *ctx, const erps_ring_t *ring)
{
    (void)ctx, (void)ring;
    return 0;
}

static void print(void *ctx, const char *text)
{
    (void)strncat((char *)ctx, text, 255 - strlen((char *)ctx));
}

int main(void)
{
    erps_platform_t p;
    erps_rt_t *rt = NULL;
    char out[256] = "";
    memset(&p, 0, sizeof p);
    p.abi = ERPS_PLATFORM_ABI;
    p.tx = tx;
    p.set_port_state = set_port_state;
    p.flush_fdb = flush_fdb;
    bool ok = erps_rt_create(&p, NULL, NULL, &rt) == ERPS_OK && erps_rt_start(rt) == ERPS_OK &&
              erps_rt_exec(rt, "show version", print, out) == ERPS_OK && strstr(out, erps_version()) != NULL;
    ok = erps_rt_destroy(rt) == ERPS_OK && ok;
    (void)printf("%s: %s", ok ? "ok" : "FAILED", out);
    return ok ? 0 : 1;
}
