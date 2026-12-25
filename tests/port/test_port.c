/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The library built with another porting header (nos_port.h): every macro is really used, and
 * nothing goes around them. Also run with the library compiled as C++.
 */
#include "nos_port.h"
#include "erps/erps.h"
#include "erps/erps_mgr.h"
#include "harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    unsigned lines, worst_level, mallocs, frees, copies, sets, prints, panics;
    size_t longest;
    char ring[32];
    int fail_malloc_in; /* 0 = never */
} nos;

void nos_log(int level, unsigned cat, const char *ring, const char *text)
{
    nos.lines++;
    if ((unsigned)level > nos.worst_level)
        nos.worst_level = (unsigned)level;
    if (strlen(text) > nos.longest)
        nos.longest = strlen(text);
    snprintf(nos.ring, sizeof nos.ring, "%s", ring);
    CHECK(strcmp(erps_cat_str(cat), "?") != 0);
}

void nos_panic(const char *text)
{
    (void)text;
    nos.panics++;
}

void *nos_malloc(size_t size)
{
    if (nos.fail_malloc_in && --nos.fail_malloc_in == 0)
        return NULL;
    nos.mallocs++;
    void *p = malloc(size);
    if (p)
        memset(p, 0xA5, size); /* the library must not expect zeroed memory */
    return p;
}

void nos_free(void *p)
{
    nos.frees += p != NULL;
    free(p);
}

void *nos_memcpy(void *dst, const void *src, size_t n)
{
    nos.copies++;
    return memcpy(dst, src, n);
}

void *nos_memset(void *dst, int value, size_t n)
{
    nos.sets++;
    return memset(dst, value, n);
}

int nos_snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = nos_vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

int nos_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    nos.prints++;
    return vsnprintf(buf, size, fmt, ap);
}

static int tx(void *u, erps_port_t p, const uint8_t *f, size_t n)
{
    (void)u, (void)p, (void)f, (void)n;
    return 0;
}

static int set_port(void *u, erps_port_t p, unsigned mask)
{
    (void)u, (void)p, (void)mask;
    return 0;
}

static int flush(void *u)
{
    (void)u;
    return 0;
}

static const erps_ops_t ops = { .tx = tx, .set_port_state = set_port, .flush_fdb = flush };

static void ring_cfg(erps_config_t *c, unsigned n)
{
    erps_config_init(c);
    snprintf(c->name, sizeof c->name, "nos%u", n);
    c->raps_vid = (uint16_t)(100 + n);
    c->node_id[0] = 2;
    c->node_id[5] = 1;
    c->port[0].handle = 1;
    c->port[1].handle = 2;
    c->log_level = ERPS_LOG_TRACE;
}

TEST(port_macros_are_used)
{
    memset(&nos, 0, sizeof nos);
    erps_mgr_t *m = erps_mgr_create();
    REQUIRE(m);
    for (unsigned i = 0; i < 9; i++) { /* more than one growth of the table */
        erps_config_t c;
        erps_t *e = NULL;
        ring_cfg(&c, i);
        REQUIRE(erps_mgr_add(m, &c, &ops, NULL, &e) == ERPS_OK);
        CHECK_EQ(erps_start(e, 1000), ERPS_OK);
    }
    CHECK_EQ(erps_mgr_set_signal_fail(m, 1, true, 2000), ERPS_OK);
    CHECK(nos.lines >= 18);
    CHECK_STREQ(nos.ring, "nos8");
    CHECK_EQ(nos.worst_level, 3); /* ERPS_PORT_LOG_MAX wins over log_level */
    CHECK(nos.longest <= 40 + 8 + ERPS_NAME_MAX);
    CHECK(nos.copies && nos.sets && nos.prints);
    CHECK_EQ(nos.panics, 0);

    erps_trace_t h[16];
    erps_t *e = erps_mgr_find(m, "nos0");
    for (erps_time_t t = 1; t < 20; t++)
        erps_mgr_set_signal_fail(m, 1, t & 1, ERPS_SEC(t));
    CHECK_EQ(erps_get_history(e, h, 16), 8); /* ERPS_HISTORY_MAX */
    erps_mgr_destroy(m);
    CHECK_EQ(nos.mallocs, nos.frees);
}

/* Fail the first, second, third ... allocation: an error each time, and nothing is lost. */
TEST(port_out_of_memory)
{
    int succeeded = 0;
    for (int n = 1; n < 20 && !succeeded; n++) {
        memset(&nos, 0, sizeof nos);
        nos.fail_malloc_in = n;
        erps_mgr_t *m = erps_mgr_create();
        size_t added = 0;
        for (unsigned i = 0; m && i < 5; i++) {
            erps_config_t c;
            erps_t *e = NULL;
            ring_cfg(&c, i);
            erps_err_t rc = erps_mgr_add(m, &c, &ops, NULL, &e);
            CHECK(rc == ERPS_OK || rc == ERPS_E_NOMEM);
            added += rc == ERPS_OK;
        }
        CHECK_EQ(erps_mgr_count(m), added);
        succeeded = added == 5;
        erps_mgr_destroy(m);
        CHECK_EQ(nos.mallocs, nos.frees);
    }
    CHECK(succeeded);
}
