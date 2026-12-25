/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* The runtime with real threads and the real clock. "make tsan" runs this under ThreadSanitizer. */
#include "cc/cc_internal.h"
#include "nos.h"

#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

static struct nos *real_time(void)
{
    erps_platform_t p = nos_platform();
    p.now = NULL;
    return nos_new(&p, NULL);
}

static void sleep_ms(long ms)
{
    struct timespec ts = { ms / 1000, ms % 1000 * 1000000 };
    nanosleep(&ts, NULL);
}

static uint64_t clock_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Wait up to 5 s until the ring is in this state. */
static bool reaches(struct nos *n, const char *ring, erps_state_t state)
{
    for (int i = 0; i < 1000; i++) {
        if (status(n, ring).status.state == state)
            return true;
        sleep_ms(5);
    }
    return false;
}

TEST(thread_start_stop)
{
    struct nos *n = real_time();
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    CHECK_EQ(erps_rt_stop(n->rt), ERPS_E_STATE);
    CHECK_EQ(erps_rt_start(NULL), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_stop(NULL), ERPS_E_INVAL);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK); /* here, before the thread runs */
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(erps_rt_start(n->rt), ERPS_OK);
        CHECK_EQ(erps_rt_start(n->rt), ERPS_E_STATE);
        CHECK_EQ(erps_rt_run(n->rt), ERPS_E_STATE);
        CHECK_EQ(erps_rt_process(n->rt), ERPS_E_STATE);
        CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
        CHECK(reaches(n, "R1", ERPS_STATE_PROTECTION));
        CHECK_EQ(erps_rt_link(n->rt, 1, true), ERPS_OK);
        CHECK(reaches(n, "R1", ERPS_STATE_PENDING));
        CHECK_EQ(run(n, "show erps"), ERPS_OK);
        CHECK(says(n, "R1"));
        CHECK_EQ(erps_rt_stop(n->rt), ERPS_OK);
        CHECK_EQ(status(n, "R1").enabled, true); /* this thread is the ERPS thread again */
    }
    CHECK_EQ(erps_rt_start(n->rt), ERPS_OK);
    nos_end(n); /* stops the thread */
}

/* The timers run without any input: R-APS go out every 5 s at rest, but the first three at once. */
TEST(thread_runs_timers)
{
    struct nos *n = real_time();
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    c.cfg.holdoff_ms = 100;
    CHECK_EQ(erps_rt_start(n->rt), ERPS_OK);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    uint64_t begin = clock_ms();
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    CHECK(reaches(n, "R1", ERPS_STATE_PROTECTION));
    uint64_t took = clock_ms() - begin;
    CHECK(took >= 99 && took < 3000);
    nos_end(n);
}

/* ---- many threads at once ------------------------------------------------------------------- */

struct shared {
    struct nos *n;
    int id;
    pthread_mutex_t lock;
    bool stop;          /* under lock */
    unsigned long done; /* own to one thread, read after the join */
    unsigned long refused;
};

static bool stopped(struct shared *s)
{
    pthread_mutex_lock(&s->lock);
    bool stop = s->stop;
    pthread_mutex_unlock(&s->lock);
    return stop;
}

static void *send_frames(void *arg)
{
    struct shared *s = arg;
    uint8_t frame[128];
    size_t len = raps_frame(frame, sizeof frame, 1, 100, ERPS_RAPS_NR, (uint8_t)(50 + s->id));
    while (!stopped(s)) {
        erps_err_t rc = erps_rt_rx(s->n->rt, 1u + (s->done & 1u), frame, len);
        CHECK(rc == ERPS_OK || rc == ERPS_E_NOSPACE);
        s->done++;
        s->refused += rc != ERPS_OK;
    }
    return NULL;
}

static void *change_links(void *arg)
{
    struct shared *s = arg;
    while (!stopped(s)) {
        CHECK_EQ(erps_rt_link(s->n->rt, 1u + (unsigned)s->id % 2u, s->done & 1u), ERPS_OK);
        CHECK_EQ(erps_rt_sf(s->n->rt, 2, s->done & 2u), ERPS_OK);
        if (s->done % 100 == 0)
            erps_rt_resync(s->n->rt);
        s->done++;
    }
    CHECK_EQ(erps_rt_link(s->n->rt, 1u + (unsigned)s->id % 2u, true), ERPS_OK);
    CHECK_EQ(erps_rt_sf(s->n->rt, 2, false), ERPS_OK);
    return NULL;
}

static void discard(void *ctx, const char *text)
{
    *(size_t *)ctx += strlen(text);
}

static void *configure(void *arg)
{
    struct shared *s = arg;
    char name[ERPS_NAME_MAX];
    snprintf(name, sizeof name, "T%d", s->id);
    while (!stopped(s)) {
        erps_ring_config_t c = nos_ring(name, 10u + 2u * (unsigned)s->id, 11u + 2u * (unsigned)s->id);
        erps_ring_status_t st;
        erps_rt_stats_t stats;
        size_t len = 0;
        CHECK_EQ(erps_rt_ring_apply(s->n->rt, &c, 0, NULL, 0), ERPS_OK);
        CHECK_EQ(erps_rt_ring_status(s->n->rt, name, &st), ERPS_OK);
        CHECK(st.enabled);
        CHECK_EQ(erps_rt_exec(s->n->rt, "show erps tech-support", discard, &len), ERPS_OK);
        CHECK(len > 500);
        CHECK_EQ(erps_rt_get_stats(s->n->rt, &stats), ERPS_OK);
        CHECK_EQ(erps_rt_ring_delete(s->n->rt, name), ERPS_OK);
        s->done++;
    }
    return NULL;
}

TEST(thread_everything_at_once)
{
    enum { THREADS = 8 };
    void *(*const job[THREADS])(void *) = { send_frames, send_frames, send_frames, change_links,
                                            change_links, configure, configure, configure };
    struct nos *n = real_time();
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    REQUIRE(erps_rt_start(n->rt) == ERPS_OK);
    static struct shared s[THREADS];
    pthread_t t[THREADS];
    for (int i = 0; i < THREADS; i++) {
        memset(&s[i], 0, sizeof s[i]);
        s[i].n = n;
        s[i].id = i;
        pthread_mutex_init(&s[i].lock, NULL);
        REQUIRE(pthread_create(&t[i], NULL, job[i], &s[i]) == 0);
    }
    sleep_ms(400);
    unsigned long frames = 0, refused = 0;
    for (int i = 0; i < THREADS; i++) {
        pthread_mutex_lock(&s[i].lock);
        s[i].stop = true;
        pthread_mutex_unlock(&s[i].lock);
    }
    for (int i = 0; i < THREADS; i++) {
        pthread_join(t[i], NULL);
        CHECK(s[i].done > 0);
        if (job[i] == send_frames) {
            frames += s[i].done;
            refused += s[i].refused;
        }
        pthread_mutex_destroy(&s[i].lock);
    }
    /* The last word about the links has arrived, and no frame is missing in the books. */
    erps_ring_status_t st = status(n, "R1");
    for (int i = 0; i < 1000 && (st.sf_reasons[0] | st.sf_reasons[1]); i++) {
        sleep_ms(5);
        st = status(n, "R1");
    }
    CHECK_EQ(st.sf_reasons[0] | st.sf_reasons[1], 0);
    erps_rt_stats_t stats;
    CHECK_EQ(erps_rt_get_stats(n->rt, &stats), ERPS_OK);
    CHECK_EQ(stats.rx_raps + stats.rx_raps_full, frames);
    CHECK_EQ(stats.rx_raps_full, refused);
    CHECK_EQ(st.counters.internal_errors, 0);
    CHECK_EQ(st.counters.clock_backwards, 0);
    size_t count;
    CHECK_EQ(erps_rt_ring_list(n->rt, NULL, 0, &count), ERPS_OK);
    CHECK_EQ(count, 1);
    nos_end(n);
}

/* ---- calls while the runtime ends --------------------------------------------------------------- */

static void *ask_until_nobody_answers(void *arg)
{
    struct shared *s = arg;
    erps_err_t rc;
    do {
        erps_ring_status_t st;
        rc = erps_rt_ring_status(s->n->rt, "R1", &st);
        s->done++;
    } while (rc == ERPS_OK);
    CHECK_EQ(rc, ERPS_E_STATE);
    return NULL;
}

/* Events of the ASIC from other threads, for sessions that come and go. */
static void *cc_events(void *arg)
{
    struct shared *s = arg;
    while (!stopped(s)) {
        uint32_t id = 1u + (uint32_t)(s->done % 64u);
        erps_err_t rc = erps_rt_cc_event(s->n->rt, id, s->done & 1u ? ERPS_CC_LOC : 0u, ERPS_CC_ALL);
        CHECK(rc == ERPS_OK || rc == ERPS_E_NOTFOUND);
        s->refused += rc != ERPS_OK;
        s->done++;
    }
    return NULL;
}

/* The peers of T1, which comes and goes: each CCM is handled in this thread. */
static void *send_ccm(void *arg)
{
    struct shared *s = arg;
    erps_ring_config_t c = nos_ring("T1", 10, 11);
    nos_ring_cc(&c, ERPS_CC_SOFTWARE);
    erps_cc_session_t peer;
    memset(&peer, 0, sizeof peer);
    memcpy(peer.meg_id, c.cc.port[0].meg_id, sizeof peer.meg_id);
    peer.interval = c.cc.port[0].interval;
    memcpy(peer.dst_mac, (const uint8_t[6]){ 0x01, 0x80, 0xC2, 0, 0, 0x30 }, 6);
    uint8_t frame[2][ERPS_CCM_FRAME_MAX];
    size_t len = 0;
    for (int p = 0; p < 2; p++) {
        peer.mep = c.cc.port[p].peer;
        len = erpsi_ccm_encode(&peer, p != 0, frame[p], sizeof frame[p]);
    }
    while (!stopped(s)) {
        CHECK_EQ(erps_rt_rx(s->n->rt, 10u + (s->done & 1u), frame[s->done >> 1 & 1u], len), ERPS_OK);
        s->done++;
    }
    return NULL;
}

static void *cc_configure(void *arg)
{
    struct shared *s = arg;
    while (!stopped(s)) {
        erps_ring_config_t c = nos_ring("T1", 10, 11);
        nos_ring_cc(&c, s->done & 1u ? ERPS_CC_AUTO : ERPS_CC_SOFTWARE);
        CHECK_EQ(erps_rt_ring_apply(s->n->rt, &c, 0, NULL, 0), ERPS_OK);
        CHECK_EQ(erps_rt_ring_delete(s->n->rt, "T1"), ERPS_OK);
        s->done++;
    }
    return NULL;
}

TEST(thread_continuity_check_events)
{
    enum { THREADS = 6 };
    void *(*const job[THREADS])(void *) = { cc_events,   cc_events, cc_configure,
                                            send_frames, send_ccm,  send_ccm };
    erps_platform_t p = nos_platform();
    nos_add_asic(&p);
    p.now = NULL;
    p.cc_get = NULL;
    struct nos *n = nos_new(&p, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    nos_ring_cc(&c, ERPS_CC_HARDWARE);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    REQUIRE(erps_rt_start(n->rt) == ERPS_OK);
    static struct shared s[THREADS];
    pthread_t t[THREADS];
    for (int i = 0; i < THREADS; i++) {
        memset(&s[i], 0, sizeof s[i]);
        s[i].n = n;
        s[i].id = i;
        pthread_mutex_init(&s[i].lock, NULL);
        REQUIRE(pthread_create(&t[i], NULL, job[i], &s[i]) == 0);
    }
    sleep_ms(300);
    for (int i = 0; i < THREADS; i++) {
        pthread_mutex_lock(&s[i].lock);
        s[i].stop = true;
        pthread_mutex_unlock(&s[i].lock);
    }
    for (int i = 0; i < THREADS; i++) {
        pthread_join(t[i], NULL);
        CHECK(s[i].done > 0);
        pthread_mutex_destroy(&s[i].lock);
    }
    /* the last word counts */
    erps_ring_status_t st = status(n, "R1");
    CHECK_EQ(erps_rt_cc_event(n->rt, st.cc[0].id, 0, ERPS_CC_ALL), ERPS_OK);
    CHECK_EQ(erps_rt_cc_event(n->rt, st.cc[1].id, ERPS_CC_LOC, ERPS_CC_ALL), ERPS_OK);
    for (int i = 0; i < 1000 && (st.cc[0].state != 0 || st.cc[1].state != ERPS_CC_LOC); i++) {
        sleep_ms(5);
        st = status(n, "R1");
    }
    CHECK_EQ(st.sf_reasons[0], 0);
    CHECK_EQ(st.sf_reasons[1], ERPS_SF_CC);
    nos_end(n);
}

TEST(thread_waiting_calls_end_with_the_runtime)
{
    for (int round = 0; round < 20; round++) {
        struct nos *n = real_time();
        erps_ring_config_t c = nos_ring("R1", 1, 2);
        REQUIRE(apply(n, &c, 0) == ERPS_OK);
        REQUIRE(erps_rt_start(n->rt) == ERPS_OK);
        struct shared s[4];
        pthread_t t[4];
        for (int i = 0; i < 4; i++) {
            memset(&s[i], 0, sizeof s[i]);
            s[i].n = n;
            REQUIRE(pthread_create(&t[i], NULL, ask_until_nobody_answers, &s[i]) == 0);
        }
        sleep_ms(2);
        CHECK_EQ(erps_rt_stop(n->rt), ERPS_OK);
        for (int i = 0; i < 4; i++) /* none of them hangs */
            pthread_join(t[i], NULL);
        nos_end(n);
    }
}

/* ---- a thread of the host ------------------------------------------------------------------------- */

static void *run_it(void *arg)
{
    struct nos *n = arg;
    CHECK_EQ(erps_rt_run(n->rt), ERPS_OK);
    return NULL;
}

TEST(thread_run_and_quit)
{
    struct nos *n = real_time();
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    erps_rt_quit(n->rt); /* came first: the next run ends at once, but only that one */
    CHECK_EQ(erps_rt_run(n->rt), ERPS_OK);
    CHECK_EQ(erps_rt_run(NULL), ERPS_E_INVAL);
    erps_rt_quit(NULL);

    pthread_t t;
    REQUIRE(pthread_create(&t, NULL, run_it, n) == 0);
    CHECK_EQ(status(n, "R1").enabled, true); /* it need not run yet */
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    CHECK(reaches(n, "R1", ERPS_STATE_PROTECTION));
    erps_rt_quit(n->rt);
    pthread_join(t, NULL);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PROTECTION); /* this thread is the owner again */
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
    nos_end(n);
}

/* The thread has ended by itself. That is over with the stop, and does not end the next one too. */
TEST(thread_stop_after_quit)
{
    struct nos *n = real_time();
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    REQUIRE(erps_rt_start(n->rt) == ERPS_OK);
    erps_rt_quit(n->rt);
    for (int i = 0; i < 1000 && erps_rt_process(n->rt) == ERPS_E_STATE; i++) /* until it has ended */
        sleep_ms(5);
    CHECK_EQ(erps_rt_stop(n->rt), ERPS_OK);
    CHECK_EQ(erps_rt_start(n->rt), ERPS_OK);
    sleep_ms(20);
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    CHECK(reaches(n, "R1", ERPS_STATE_PROTECTION));
    CHECK_EQ(erps_rt_stop(n->rt), ERPS_OK);
    nos_end(n);
}

static void *ask_nobody(void *arg)
{
    struct nos *n = arg;
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    erps_ring_status_t st;
    CHECK_EQ(erps_rt_ring_status(n->rt, "R1", &st), ERPS_E_STATE);
    CHECK_EQ(run(n, "show erps"), ERPS_E_STATE);
    CHECK(says(n, "% nobody runs the ERPS runtime"));
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, 0, NULL, 0), ERPS_E_STATE);
    CHECK_EQ(erps_rt_get_stats(n->rt, &(erps_rt_stats_t){ 0 }), ERPS_E_STATE);
    return NULL;
}

/* While one thread runs the runtime, no other can. */
TEST(thread_only_one_runs_it)
{
    struct nos *n = real_time();
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    pthread_t t;
    REQUIRE(pthread_create(&t, NULL, ask_nobody, n) == 0);
    pthread_join(t, NULL);
    REQUIRE(pthread_create(&t, NULL, run_it, n) == 0);
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    erps_rt_stats_t s = { 0 };
    while (s.runs == 0) /* until the other thread is in its loop */
        CHECK_EQ(erps_rt_get_stats(n->rt, &s), ERPS_OK);
    CHECK_EQ(erps_rt_start(n->rt), ERPS_E_STATE);
    CHECK_EQ(erps_rt_run(n->rt), ERPS_E_STATE);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_E_STATE);
    CHECK_EQ(erps_rt_stop(n->rt), ERPS_E_STATE); /* it is not the thread of erps_rt_start() */
    CHECK_EQ(status(n, "R1").enabled, true);
    nos_end(n); /* ends erps_rt_run() */
    pthread_join(t, NULL);
}

/* ---- the end, while other threads are just leaving ------------------------------------------------ */

static atomic_uint in_wakeup;
static pthread_t destroyer;
static void slow_wakeup(void *ctx)
{
    (void)ctx;
    if (pthread_equal(pthread_self(), destroyer))
        return;
    atomic_fetch_add(&in_wakeup, 1);
    sleep_ms(5);
}

static void *quit_it(void *arg)
{
    erps_rt_quit(((struct nos *)arg)->rt);
    return NULL;
}

static void *ask_once(void *arg)
{
    erps_rt_stats_t s;
    erps_err_t rc = erps_rt_get_stats(((struct nos *)arg)->rt, &s);
    CHECK(rc == ERPS_OK || rc == ERPS_E_STATE);
    return NULL;
}

/* A thread that calls quit(), or waits for an answer, has woken the runtime but is not back yet when this
 * is destroyed: it must not touch what has been freed. The sanitizers check that. */
TEST(thread_destroy_waits_for_others)
{
    erps_platform_t p = nos_platform();
    p.now = NULL;
    p.wakeup = slow_wakeup;
    destroyer = pthread_self();
    for (int round = 0; round < 10; round++) {
        struct nos *n = nos_new(&p, NULL);
        erps_ring_config_t c = nos_ring("R1", 1, 2);
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
        REQUIRE(apply(n, &c, 0) == ERPS_OK);
        pthread_t quit, ask;
        atomic_store(&in_wakeup, 0);
        REQUIRE(pthread_create(&ask, NULL, ask_once, n) == 0);
        while (atomic_load(&in_wakeup) == 0)
            sleep_ms(1);
        REQUIRE(pthread_create(&quit, NULL, quit_it, n) == 0);
        CHECK_EQ(erps_rt_run(n->rt), ERPS_OK);
        erps_rt_t *rt = n->rt;
        CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
        pthread_join(ask, NULL);
        pthread_join(quit, NULL);
        free(n);
    }
}

/* The most natural way to use the library: create it, create a thread for it, and configure rings without
 * waiting for the thread. Every call is carried out by one of the two threads, and never by both at once. */
TEST(thread_configure_while_the_other_thread_takes_over)
{
    for (int round = 0; round < 50; round++) {
        struct nos *n = real_time();
        pthread_t t;
        REQUIRE(pthread_create(&t, NULL, run_it, n) == 0);
        for (unsigned i = 0; i < 6; i++) {
            char name[ERPS_NAME_MAX];
            snprintf(name, sizeof name, "R%u", i);
            erps_ring_config_t c = nos_ring(name, 2 * i, 2 * i + 1);
            CHECK_EQ(erps_rt_ring_apply(n->rt, &c, 0, NULL, 0), ERPS_OK);
            CHECK_EQ(status(n, name).enabled, true);
        }
        erps_rt_quit(n->rt);
        pthread_join(t, NULL);
        nos_end(n);
    }
}

/* A thread cannot wait for its own end. */
static void stop_inside(struct nos *n, const char *where, const erps_ring_t *ring)
{
    (void)where, (void)ring;
    CHECK_EQ(erps_rt_start(n->rt), ERPS_E_BUSY);
    CHECK_EQ(erps_rt_run(n->rt), ERPS_E_BUSY);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_E_BUSY);
    CHECK_EQ(erps_rt_stop(n->rt), ERPS_E_BUSY);
    CHECK_EQ(erps_rt_destroy(n->rt), ERPS_E_BUSY);
}

TEST(thread_stop_inside_a_platform_function)
{
    struct nos *n = real_time();
    REQUIRE(erps_rt_start(n->rt) == ERPS_OK);
    n->hook = stop_inside;
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(erps_rt_stop(n->rt), ERPS_OK);
    n->hook = NULL;
    nos_end(n);
}

/* ---- event loop of the host -------------------------------------------------------------------------- */

static bool readable(int fd, int ms)
{
    struct pollfd p = { .fd = fd, .events = POLLIN };
    return poll(&p, 1, ms) == 1;
}

static void *link_down_soon(void *arg)
{
    struct nos *n = arg;
    sleep_ms(20);
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    return NULL;
}

TEST(thread_host_event_loop)
{
    struct nos *n = real_time();
    int fd = erps_rt_fd(n->rt);
    CHECK_EQ(erps_rt_fd(NULL), -1);
    REQUIRE(fd >= 0);
    CHECK(readable(fd, 0)); /* the first round is due */
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK(!readable(fd, 0));

    /* a change made here moves the timer behind the descriptor */
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK(readable(fd, 1000));
    for (int i = 0; i < 10 && readable(fd, 50); i++) /* the first R-APS */
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK(n->txs >= 6);
    CHECK(!readable(fd, 0));

    pthread_t t;
    REQUIRE(pthread_create(&t, NULL, link_down_soon, n) == 0);
    CHECK(readable(fd, 5000));
    pthread_join(t, NULL);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PROTECTION);
    erps_rt_resync(n->rt); /* from this thread: also readable */
    CHECK(readable(fd, 0));
    nos_end(n);
}
