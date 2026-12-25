/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Messages (log level, debug categories, the three outputs) and the reaction to an impossible
 * state: count, report, restart from row 1.
 */
#include "mock.h"

#include <fcntl.h>
#include <unistd.h>

struct sink {
    unsigned records, lines;
    unsigned by_cat[16];
    int worst_level;
    erps_time_t time;
    char ring[ERPS_NAME_MAX];
    char text[512];
    char errors[512];
};

static void rec_log(void *u, const erps_log_record_t *r)
{
    struct sink *s = u;
    s->records++;
    for (unsigned i = 0; i < 16; i++)
        s->by_cat[i] += r->category == 1u << i;
    if ((int)r->level > s->worst_level)
        s->worst_level = (int)r->level;
    s->time = r->time;
    snprintf(s->ring, sizeof s->ring, "%s", r->ring);
    snprintf(s->text, sizeof s->text, "%s", r->text);
    if (r->level == ERPS_LOG_ERR)
        snprintf(s->errors, sizeof s->errors, "%s", r->text);
}

static void line_log(void *u, erps_log_level_t lvl, const char *msg)
{
    struct sink *s = u;
    (void)lvl;
    s->lines++;
    snprintf(s->text, sizeof s->text, "%s", msg);
}

static int s_tx(void *u, erps_port_t p, const uint8_t *f, size_t n)
{
    (void)u, (void)p, (void)f, (void)n;
    return 0;
}

static int s_port(void *u, erps_port_t p, unsigned mask)
{
    (void)u, (void)p, (void)mask;
    return 0;
}

static int s_flush(void *u)
{
    (void)u;
    return 0;
}

static erps_t *ring_with(const erps_ops_t *ops, struct sink *s, erps_log_level_t level,
                         uint32_t debug)
{
    erps_config_t c;
    erps_t *e = NULL;
    memset(s, 0, sizeof *s);
    mock_cfg(&c, ERPS_ROLE_RPL_OWNER, ERPS_PORT1);
    c.log_level = level;
    c.debug = debug;
    REQUIRE(erps_create(&c, ops, s, &e) == ERPS_OK);
    return e;
}

static const erps_ops_t rec_ops = { .tx = s_tx, .set_port_state = s_port, .flush_fdb = s_flush,
                                    .log = line_log, .log_record = rec_log };
static const erps_ops_t line_ops = { .tx = s_tx, .set_port_state = s_port, .flush_fdb = s_flush,
                                     .log = line_log };
static const erps_ops_t bare_ops = { .tx = s_tx, .set_port_state = s_port, .flush_fdb = s_flush };

static unsigned cat_index(unsigned cat)
{
    unsigned i = 0;
    while (i < 15 && cat != 1u << i)
        i++;
    return i;
}
#define SEEN(s, cat) ((s).by_cat[cat_index(ERPS_CAT_##cat)])

TEST(log_record_has_the_parts)
{
    struct sink s;
    erps_t *e = ring_with(&rec_ops, &s, ERPS_LOG_NOTICE, 0);
    CHECK_EQ(erps_start(e, ERPS_SEC(5)), ERPS_OK);
    CHECK_EQ(s.records, 1);
    CHECK_EQ(s.lines, 0); /* log_record wins over log */
    CHECK_STREQ(s.ring, "T");
    CHECK(strncmp(s.text, "start: ring 1", 13) == 0);
    CHECK_EQ(s.time, ERPS_SEC(5));
    CHECK_EQ(SEEN(s, FSM), 1);
    erps_destroy(e);

    e = ring_with(&line_ops, &s, ERPS_LOG_NOTICE, 0);
    CHECK_EQ(erps_start(e, ERPS_SEC(5)), ERPS_OK);
    CHECK_EQ(s.lines, 1);
    CHECK(strncmp(s.text, "erps[T] start: ring 1", 21) == 0);
    erps_destroy(e);
}

TEST(debug_selects_parts_of_the_library)
{
    struct sink s;
    erps_t *e = ring_with(&rec_ops, &s, ERPS_LOG_ERR, 0);
    CHECK_EQ(erps_start(e, ERPS_SEC(1)), ERPS_OK);
    CHECK_EQ(erps_set_signal_fail(e, ERPS_PORT0, true, ERPS_SEC(2)), ERPS_OK);
    CHECK_EQ(s.records, 0);

    erps_set_debug(e, ERPS_CAT_PORT | ERPS_CAT_FLUSH);
    CHECK_EQ(erps_get_config(e)->debug, ERPS_CAT_PORT | ERPS_CAT_FLUSH);
    CHECK_EQ(erps_set_signal_fail(e, ERPS_PORT0, false, ERPS_SEC(3)), ERPS_OK);
    CHECK_EQ(erps_set_signal_fail(e, ERPS_PORT0, true, ERPS_SEC(4)), ERPS_OK);
    CHECK(SEEN(s, PORT) > 0);
    CHECK_EQ(SEEN(s, FSM) + SEEN(s, TX) + SEEN(s, TIMER) + SEEN(s, PRIO), 0);
    CHECK(s.worst_level >= ERPS_LOG_DEBUG);

    memset(&s, 0, sizeof s);
    erps_set_debug(e, ERPS_CAT_ALL);
    CHECK_EQ(erps_set_signal_fail(e, ERPS_PORT0, false, ERPS_SEC(5)), ERPS_OK);
    CHECK(SEEN(s, FSM) && SEEN(s, TX) && SEEN(s, PORT));

    memset(&s, 0, sizeof s);
    erps_set_debug(e, 0);
    CHECK_EQ(erps_set_signal_fail(e, ERPS_PORT0, true, ERPS_SEC(6)), ERPS_OK);
    CHECK_EQ(s.records, 0);

    erps_set_debug(e, ~0u); /* unknown bits are dropped */
    CHECK_EQ(erps_get_config(e)->debug, ERPS_CAT_ALL);
    erps_set_debug(NULL, 1);
    erps_destroy(e);
}

static int g_evaluated;
static int evaluated(void)
{
    return ++g_evaluated;
}

TEST(log_arguments_are_not_evaluated_when_off)
{
    struct sink s;
    erps_t *e = ring_with(&rec_ops, &s, ERPS_LOG_NOTICE, ERPS_CAT_RX);
    g_evaluated = 0;
    ERPS_DBG(e, TX, "%d", evaluated());
    ERPS_LOG(e, INFO, FSM, "%d", evaluated());
    CHECK_EQ(g_evaluated, 0);
    ERPS_DBG(e, RX, "%d", evaluated());
    ERPS_LOG(e, WARN, FSM, "%d", evaluated());
    CHECK_EQ(g_evaluated, 2);
    CHECK_EQ(s.records, 2);
    erps_destroy(e);
}

TEST(category_names)
{
    static const char *const names[] = { "fsm",   "prio", "rx", "tx",       "timer",
                                         "flush", "port", "cc", "platform", "cli" };
    unsigned all = 0;
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        CHECK_STREQ(erps_cat_str(1u << i), names[i]);
        all |= 1u << i;
    }
    CHECK_EQ(all, ERPS_CAT_ALL);
    CHECK_STREQ(erps_cat_str(0), "?");
    CHECK_STREQ(erps_cat_str(3), "?");
    CHECK_STREQ(erps_cat_str(1u << 31), "?");
}

/* No callback at all: the default of ERPS_PORT_LOG writes to stderr. */
TEST(log_default_output_is_stderr)
{
    struct sink s;
    char path[] = "/tmp/erps-log-XXXXXX";
    char line[256] = "";
    int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    fflush(stderr);
    int saved = dup(STDERR_FILENO);
    REQUIRE(saved >= 0 && dup2(fd, STDERR_FILENO) >= 0);
    erps_t *e = ring_with(&bare_ops, &s, ERPS_LOG_NOTICE, 0);
    erps_err_t rc = erps_start(e, ERPS_SEC(1));
    fflush(stderr);
    dup2(saved, STDERR_FILENO);
    close(saved);
    CHECK_EQ(rc, ERPS_OK);
    ssize_t n = pread(fd, line, sizeof line - 1, 0);
    CHECK(n > 0 && strncmp(line, "notice  erps[T] fsm: start: ring 1", 34) == 0);
    close(fd);
    unlink(path);
    erps_destroy(e);
}

/* ---- internal errors ------------------------------------------------------------------------- */

TEST(internal_error_restarts_the_ring)
{
    struct sink s;
    erps_t *e = ring_with(&rec_ops, &s, ERPS_LOG_ERR, 0);
    erps_status_t st;
    erps_counters_t ct;
    CHECK_EQ(erps_start(e, ERPS_SEC(1)), ERPS_OK);
    erpsi_test_set_state(e, (erps_state_t)99);
    CHECK_EQ(erps_poll(e, ERPS_SEC(2)), ERPS_OK);
    CHECK(strstr(s.errors, "internal error") != NULL);
    CHECK_EQ(erps_get_counters(e, &ct), ERPS_OK);
    CHECK_EQ(ct.internal_errors, 1);
    CHECK_EQ(erps_get_status(e, &st), ERPS_OK);
    CHECK_EQ(st.state, ERPS_STATE_PENDING); /* row 1: the RPL owner blocks the RPL */
    CHECK(st.port[1].blocked && !st.port[0].blocked);
    CHECK(erps_next_deadline(e) != ERPS_TIME_NEVER);
    /* and it works again: WTR runs, then Idle */
    for (erps_time_t t = erps_next_deadline(e); t < ERPS_SEC(400); t = erps_next_deadline(e))
        CHECK_EQ(erps_poll(e, t), ERPS_OK);
    CHECK_EQ(erps_get_status(e, &st), ERPS_OK);
    CHECK_EQ(st.state, ERPS_STATE_IDLE);
    CHECK_EQ(erps_get_counters(e, &ct), ERPS_OK);
    CHECK_EQ(ct.internal_errors, 1);
    erps_destroy(e);
}

/* What still holds is applied again after the restart: signal fail, a latched command. */
TEST(internal_error_keeps_active_requests)
{
    struct sink s;
    erps_status_t st;
    erps_t *e = ring_with(&rec_ops, &s, ERPS_LOG_ERR, 0);
    CHECK_EQ(erps_start(e, ERPS_SEC(1)), ERPS_OK);
    CHECK_EQ(erps_set_signal_fail(e, ERPS_PORT0, true, ERPS_SEC(2)), ERPS_OK);
    erpsi_test_set_state(e, ERPS_STATE_INIT); /* not a state of a running ring either */
    CHECK_EQ(erps_poll(e, ERPS_SEC(3)), ERPS_OK);
    CHECK_EQ(erps_get_status(e, &st), ERPS_OK);
    CHECK_EQ(st.state, ERPS_STATE_PROTECTION);
    CHECK(st.port[0].blocked);
    erps_destroy(e);

    e = ring_with(&rec_ops, &s, ERPS_LOG_ERR, 0);
    CHECK_EQ(erps_start(e, ERPS_SEC(1)), ERPS_OK);
    CHECK_EQ(erps_command(e, ERPS_CMD_FORCED_SWITCH, ERPS_PORT0, ERPS_SEC(2), NULL), ERPS_OK);
    erpsi_test_set_state(e, (erps_state_t)99);
    CHECK_EQ(erps_set_signal_fail(e, ERPS_PORT1, true, ERPS_SEC(3)), ERPS_OK);
    CHECK_EQ(erps_get_status(e, &st), ERPS_OK);
    CHECK_EQ(st.state, ERPS_STATE_FORCED_SWITCH);
    CHECK(st.fs_active && st.port[0].blocked);
    erps_destroy(e);
}

/* A request that Table 10-2 does not know, and a panic hook that returns. */
TEST(internal_error_unknown_request)
{
    struct sink s;
    erps_status_t st;
    erps_counters_t ct;
    erps_req_t req;
    erps_t *e = ring_with(&rec_ops, &s, ERPS_LOG_ERR, 0);
    CHECK_EQ(erps_start(e, ERPS_SEC(1)), ERPS_OK);
    static const int bad[] = { ERPS_REQ_NONE, ERPS_REQ_INIT, ERPS_REQ_COUNT, 1000, -1 };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        memset(&req, 0, sizeof req);
        req.type = (erps_req_type_t)bad[i];
        erpsi_test_fsm_run(e, &req, ERPS_SEC(2));
        CHECK_EQ(erps_get_counters(e, &ct), ERPS_OK);
        CHECK_EQ(ct.internal_errors, i + 1);
        CHECK_EQ(erps_get_status(e, &st), ERPS_OK);
        CHECK_EQ(st.state, ERPS_STATE_PENDING);
    }
    erps_destroy(e);
}
