/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The library built with another porting header (nos_port.h): every macro is really used, and
 * nothing goes around them. Also run with the library compiled as C++.
 */
#include "nos_port.h"
#include "erps/erps.h"
#include "erps/erps_mgr.h"
#include "erps/erps_rt.h"
#include "harness.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static struct {
    unsigned lines, worst_level, mallocs, frees, copies, sets, prints, panics;
    unsigned print_fails;   /* the call with this number, 0 = none */
    int os_objects;         /* mutexes, events and threads that exist */
    int fail_os_in;         /* 0 = never */
    unsigned mallocs_later; /* allocations while a ring only runs */
    bool running;
    size_t stack_used; /* most stack that a thread of the library has used */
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
    nos.mallocs_later += nos.running;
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
    if (nos.prints == nos.print_fails) {
        if (size)
            buf[0] = '\0';
        return -1;
    }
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

/* A print function may report an error. Nobody may take that for a length. */
TEST(port_print_fails)
{
    static const char *const before[] = { /* what came before the error */
        "", "loc", "loc,wrong-level", "loc,wrong-level,wrong-meg", "loc,wrong-level,wrong-meg,wrong-mep",
        "loc,wrong-level,wrong-meg,wrong-mep,wrong-interval",
        "loc,wrong-level,wrong-meg,wrong-mep,wrong-interval,wrong-priority",
        "loc,wrong-level,wrong-meg,wrong-mep,wrong-interval,wrong-priority,rdi",
        "", /* the last one, into the buffer of the caller */
        "loc,wrong-level,wrong-meg,wrong-mep,wrong-interval,wrong-priority,rdi,pending", /* no error */
    };
    for (unsigned at = 1; at <= sizeof before / sizeof before[0]; at++) {
        char text[96] = "?";
        nos.prints = 0;
        nos.print_fails = at;
        const int n = erps_cc_state_format(0xFF, text, sizeof text);
        nos.print_fails = 0;
        CHECK_STREQ(text, before[at - 1]);
        CHECK_EQ(n, at == 9 ? -1 : (int)strlen(text));
    }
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

/* ---- the runtime on the operating system of this NOS -------------------------------------------- */

static bool os_fails(void)
{
    return nos.fail_os_in && --nos.fail_os_in == 0;
}

int nos_mutex_init(nos_mutex_t *m)
{
    if (os_fails() || pthread_mutex_init(&m->m, NULL) != 0)
        return -1;
    nos.os_objects++;
    return 0;
}

void nos_mutex_lock(nos_mutex_t *m)
{
    pthread_mutex_lock(&m->m);
}

void nos_mutex_unlock(nos_mutex_t *m)
{
    pthread_mutex_unlock(&m->m);
}

void nos_mutex_destroy(nos_mutex_t *m)
{
    pthread_mutex_destroy(&m->m);
    nos.os_objects--;
}

int nos_event_init(nos_event_t *e)
{
    if (os_fails() || sem_init(&e->s, 0, 0) != 0)
        return -1;
    nos.os_objects++;
    return 0;
}

void nos_event_set(nos_event_t *e)
{
    sem_post(&e->s);
}

void nos_event_wait(nos_event_t *e, uint64_t us)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    uint64_t max = us < 60000000u ? us : 60000000u;
    t.tv_sec += (time_t)(max / 1000000u);
    t.tv_nsec += (long)(max % 1000000u) * 1000;
    if (t.tv_nsec >= 1000000000) {
        t.tv_nsec -= 1000000000;
        t.tv_sec++;
    }
    int rc;
    do {
        rc = us == UINT64_MAX ? sem_wait(&e->s) : sem_timedwait(&e->s, &t);
    } while (rc != 0 && errno == EINTR);
    while (sem_trywait(&e->s) == 0)
        ;
}

void nos_event_destroy(nos_event_t *e)
{
    sem_destroy(&e->s);
    nos.os_objects--;
}

enum { STACK = 256 * 1024 };
static _Alignas(4096) unsigned char stack[STACK];

static void *thread_main(void *arg)
{
    const nos_thread_t *t = (const nos_thread_t *)arg;
    t->fn(t->arg);
    return NULL;
}

int nos_thread_create(nos_thread_t *t, void (*fn)(void *), void *arg)
{
    t->fn = fn;
    t->arg = arg;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    memset(stack, 0x5A, sizeof stack);
    int rc = pthread_attr_setstack(&attr, stack, sizeof stack);
    if (rc == 0)
        rc = os_fails() ? -1 : pthread_create(&t->id, &attr, thread_main, t);
    pthread_attr_destroy(&attr);
    nos.os_objects += rc == 0;
    return rc == 0 ? 0 : -1;
}

void nos_thread_join(nos_thread_t *t)
{
    pthread_join(t->id, NULL);
    nos.os_objects--;
    size_t free_bytes = 0; /* stacks grow down on all CPUs that we test */
    while (free_bytes < sizeof stack && stack[free_bytes] == 0x5A)
        free_bytes++;
    nos.stack_used = sizeof stack - free_bytes;
}

unsigned long nos_thread_self(void)
{
    return (unsigned long)pthread_self();
}

uint64_t nos_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static int rt_tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    (void)ctx, (void)port, (void)frame, (void)len;
    return 0;
}

static int rt_port(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block)
{
    (void)ctx, (void)ring, (void)port, (void)block;
    return 0;
}

static int rt_flush(void *ctx, const erps_ring_t *ring)
{
    (void)ctx, (void)ring;
    return 0;
}

static erps_platform_t platform(void)
{
    erps_platform_t p;
    memset(&p, 0, sizeof p);
    p.abi = ERPS_PLATFORM_ABI;
    p.tx = rt_tx;
    p.set_port_state = rt_port;
    p.flush_fdb = rt_flush;
    return p;
}

enum { TEXT_MAX = 65536 };

static void add_text(void *ctx, const char *text)
{
    char *buf = (char *)ctx;
    strncat(buf, text, TEXT_MAX - 1 - strlen(buf));
}

static const char config[] = "erps ring R1 ring-id 1 raps-vid 100 port0 1 port1 2 protected-vlans 10\n"
                             "erps ring R1 node-id 02:00:00:00:00:01 enable\n";

/* The commands of a small configuration; "enable" is a command of its own. */
static erps_err_t configure(erps_rt_t *rt, unsigned rings)
{
    for (unsigned i = 0; i < rings; i++) {
        char line[256];
        snprintf(line, sizeof line,
                 "erps ring R%u raps-vid 100 port0 %u port1 %u protected-vlans 10 node-id 2:0:0:0:0:1 "
                 "continuity-check mode auto meg-id icc LINK mep 1 peer 2", i,
                 2 * i + 1, 2 * i + 2);
        erps_err_t rc = erps_rt_exec(rt, line, NULL, NULL);
        snprintf(line, sizeof line, "erps ring R%u enable", i);
        if (rc == ERPS_OK)
            rc = erps_rt_exec(rt, line, NULL, NULL);
        if (rc != ERPS_OK)
            return rc;
    }
    return ERPS_OK;
}

TEST(port_runtime_thread)
{
    memset(&nos, 0, sizeof nos);
    erps_platform_t p = platform();
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&p, NULL, NULL, &rt) == ERPS_OK);
    CHECK_EQ(erps_rt_start(rt), ERPS_OK);
    CHECK_EQ(erps_rt_exec_script(rt, config, NULL, NULL, NULL), ERPS_E_INVAL); /* "enable" stands alone */
    CHECK_EQ(configure(rt, 3), ERPS_OK);
    CHECK_EQ(erps_rt_link(rt, 1, false), ERPS_OK);
    erps_ring_status_t st;
    for (int i = 0; i < 1000; i++) {
        CHECK_EQ(erps_rt_ring_status(rt, "R0", &st), ERPS_OK);
        if (st.status.state == ERPS_STATE_PROTECTION)
            break;
        struct timespec ms = { 0, 1000000 };
        nanosleep(&ms, NULL);
    }
    CHECK_EQ(st.status.state, ERPS_STATE_PROTECTION);
    static char text[TEXT_MAX];
    text[0] = '\0';
    CHECK_EQ(erps_rt_exec(rt, "show erps", add_text, text), ERPS_OK);
    CHECK(strstr(text, "Protection") != NULL);
    CHECK_EQ(erps_rt_stop(rt), ERPS_OK);

    /* nothing of Linux is there */
    CHECK_EQ(erps_rt_fd(rt), -1);
    CHECK_EQ(erps_rt_fd_add(rt, 0, ERPS_FD_READ, NULL, NULL), ERPS_E_UNSUPPORTED);
    CHECK_EQ(erps_rt_fd_mod(rt, 0, ERPS_FD_READ), ERPS_E_UNSUPPORTED);
    CHECK_EQ(erps_rt_fd_del(rt, 0), ERPS_E_UNSUPPORTED);
    CHECK_EQ(erps_rt_listen(rt, "/tmp/x"), ERPS_E_UNSUPPORTED);

    /* a running ring allocates nothing */
    uint8_t frame[100];
    memset(frame, 0, sizeof frame);
    frame[12] = 0x89;
    frame[13] = 0x02;
    frame[17] = 70;
    nos.running = true;
    for (int i = 0; i < 100; i++) {
        frame[15] = i & 2 ? 40 : 1; /* R-APS, CCM */
        CHECK_EQ(erps_rt_rx(rt, 1, frame, sizeof frame), ERPS_OK);
        CHECK_EQ(erps_rt_link(rt, 1, i & 1), ERPS_OK);
        CHECK_EQ(erps_rt_process(rt), ERPS_OK);
    }
    nos.running = false;
    CHECK_EQ(nos.mallocs_later, 0);
    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    CHECK_EQ(nos.mallocs, nos.frees);
    CHECK_EQ(nos.os_objects, 0);
    CHECK_EQ(nos.panics, 0);
}

/* Everything that a NOS does, with the first, second, third ... allocation failing. */
TEST(port_runtime_out_of_memory)
{
    static const char *const shows[] = { "show erps", "show erps ring R1 detail json", "show erps tech-support",
                                         "show running-config" };
    bool succeeded = false;
    int n = 1;
    for (; n < 200 && !succeeded; n++) {
        memset(&nos, 0, sizeof nos);
        nos.fail_malloc_in = n;
        erps_platform_t p = platform();
        erps_rt_t *rt = NULL;
        erps_err_t rc = erps_rt_create(&p, NULL, NULL, &rt);
        CHECK((rc == ERPS_OK) == (rt != NULL));
        CHECK(rc == ERPS_OK || rc == ERPS_E_NOMEM);
        succeeded = rc == ERPS_OK;
        if (rt) {
            rc = configure(rt, 6); /* the table grows */
            CHECK(rc == ERPS_OK || rc == ERPS_E_NOMEM);
            succeeded = rc == ERPS_OK;
            /* what is there works */
            erps_ring_status_t st;
            size_t count;
            CHECK_EQ(erps_rt_ring_list(rt, NULL, 0, &count), ERPS_OK);
            CHECK(succeeded ? count == 6 : count < 7);
            CHECK(erps_rt_ring_status(rt, "R0", &st) == ERPS_OK || !succeeded);
            for (size_t i = 0; i < sizeof shows / sizeof shows[0]; i++) {
                static char text[TEXT_MAX];
                text[0] = '\0';
                rc = erps_rt_exec(rt, shows[i], add_text, text);
                CHECK(rc == ERPS_OK || rc == ERPS_E_NOMEM || rc == ERPS_E_NOTFOUND);
                CHECK(rc != ERPS_E_NOMEM || strstr(text, "% out of memory") != NULL);
                succeeded = succeeded && rc == ERPS_OK;
            }
            CHECK_EQ(erps_rt_process(rt), ERPS_OK);
            CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
        }
        CHECK_EQ(nos.mallocs, nos.frees);
        CHECK_EQ(nos.os_objects, 0);
    }
    CHECK(succeeded);
    CHECK(n > 25);
}

/* The same for mutexes, events and threads. */
TEST(port_runtime_out_of_os_objects)
{
    bool succeeded = false;
    int n = 1;
    for (; n < 50 && !succeeded; n++) {
        memset(&nos, 0, sizeof nos);
        nos.fail_os_in = n;
        erps_platform_t p = platform();
        erps_rt_t *rt = NULL;
        if (erps_rt_create(&p, NULL, NULL, &rt) == ERPS_OK) {
            if (erps_rt_start(rt) == ERPS_OK) {
                size_t count;
                succeeded = erps_rt_ring_list(rt, NULL, 0, &count) == ERPS_OK;
            }
            CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
        }
        CHECK_EQ(nos.mallocs, nos.frees);
        CHECK_EQ(nos.os_objects, 0);
    }
    CHECK(succeeded);
    CHECK(n > 5);
}

/* erps_port.h says how much stack the ERPS thread needs. */
TEST(port_runtime_stack)
{
    static const char *const lines[] = {
        "show erps tech-support", "show erps ring R0 detail json", "show erps json", "show running-config",
        "erps ring R0 force-switch port 0", "erps ring R0 clear", "erps ring R0 wtr 3m", "clear erps counters",
        "erps ring R1 disable", "no erps ring R1", "erps ring R2 protected-vlans 5", "help", "nonsense",
    };
    memset(&nos, 0, sizeof nos);
    erps_platform_t p = platform();
    erps_rt_t *rt = NULL;
    REQUIRE(erps_rt_create(&p, NULL, NULL, &rt) == ERPS_OK);
    REQUIRE(erps_rt_start(rt) == ERPS_OK);
    CHECK_EQ(erps_rt_exec(rt, "debug erps all", NULL, NULL), ERPS_OK);
    CHECK_EQ(configure(rt, 3), ERPS_OK);
    for (int i = 0; i < 40; i++) {
        CHECK_EQ(erps_rt_link(rt, 1, i & 1), ERPS_OK);
        (void)erps_rt_exec(rt, lines[(size_t)i % (sizeof lines / sizeof lines[0])], NULL, NULL);
    }
    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    th_log("    %zu octets of stack\n", nos.stack_used);
    CHECK(nos.stack_used > 1000);
#if defined(__OPTIMIZE__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
    CHECK(nos.stack_used < 16 * 1024);
#endif
}
