/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* The runtime in one thread, with a clock that the test moves. Threads: test_rt_thread.c. */
#include "nos.h"

#include <poll.h>

/* ---- life of a ring -------------------------------------------------------------------------- */

TEST(rt_create_checks_the_platform)
{
    struct nos n;
    memset(&n, 0, sizeof n);
    erps_platform_t p = nos_platform();
    erps_rt_t *rt = (erps_rt_t *)&n;
    CHECK_EQ(erps_rt_create(&p, &n, NULL, NULL), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_create(NULL, &n, NULL, &rt), ERPS_E_INVAL);
    CHECK(rt == NULL);
    p.abi++;
    CHECK_EQ(erps_rt_create(&p, &n, NULL, &rt), ERPS_E_INVAL);
    p = nos_platform();
    p.tx = NULL;
    CHECK_EQ(erps_rt_create(&p, &n, NULL, &rt), ERPS_E_INVAL);
    p = nos_platform();
    n.fail_open = true;
    CHECK_EQ(erps_rt_create(&p, &n, NULL, &rt), ERPS_E_PLATFORM);
    CHECK(rt == NULL);
    CHECK_EQ(n.closes, 0);

    /* three functions are enough */
    memset(&n, 0, sizeof n);
    erps_platform_t small;
    memset(&small, 0, sizeof small);
    small.abi = ERPS_PLATFORM_ABI;
    small.flags = ERPS_PLATFORM_OWN_VLANS;
    small.tx = nos_tx;
    small.set_port_state = nos_set_port_state;
    small.flush_fdb = nos_flush;
    REQUIRE(erps_rt_create(&small, &n, NULL, &rt) == ERPS_OK);
    erps_ring_config_t c;
    erps_ring_config_init(&c);
    snprintf(c.cfg.name, sizeof c.cfg.name, "R1");
    c.cfg.raps_vid = 100;
    c.cfg.node_id[0] = 2;
    c.cfg.port[0].handle = 7;
    c.cfg.port[1].handle = 8;
    c.enabled = true;
    CHECK_EQ(erps_rt_ring_apply(rt, &c, 0, NULL, 0), ERPS_OK);
    CHECK_EQ(nos_block(&n, "R1", 7), BOTH_BLOCKED); /* row 1: one port is blocked */
    CHECK_EQ(nos_block(&n, "R1", 8), 0);
    CHECK_EQ(erps_rt_process(rt), ERPS_OK);
    CHECK(n.txs > 0);
    CHECK_EQ(erps_rt_destroy(rt), ERPS_OK);
    CHECK_EQ(nos_block(&n, "R1", 8), BOTH_BLOCKED);
}

TEST(rt_order_of_platform_calls)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_STREQ(n->calls, "up(R1) link(1) link(2) state(1,3) state(2,0) "); /* blocks come first */
    n->calls[0] = '\0';
    c.cfg.ring_id = 2;
    CHECK_EQ(apply(n, &c, 0), ERPS_E_STATE);
    CHECK_STREQ(n->calls, "");
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART), ERPS_OK);
    CHECK_STREQ(n->calls, "state(2,3) down(R1) up(R1) link(1) link(2) state(1,3) state(2,0) ");
    n->calls[0] = '\0';
    c.enabled = false;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_STREQ(n->calls, "state(2,3) down(R1) ");
    nos_end(n);
}

/* A port that was created again has lost its blocking, but nothing in the configuration is different. */
TEST(rt_restart_always)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART), ERPS_OK); /* no reason to */
    CHECK_EQ(n->ups, 1);
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART_ALWAYS), ERPS_OK);
    CHECK_EQ(n->ups, 2);
    n->handle_shift = 4;
    CHECK_EQ(apply(n, &c, 0), ERPS_E_STATE);
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART), ERPS_OK);
    CHECK_EQ(n->ups, 3);
    CHECK_EQ(nos_block(n, "R1", 5), BOTH_BLOCKED);
    CHECK_EQ(nos_block(n, "R1", 6), 0);
    CHECK_EQ(apply(n, &c, 0x80), ERPS_E_INVAL);
    nos_end(n);
}

TEST(rt_shutdown_settings)
{
    static const struct {
        erps_shutdown_t action;
        bool keep_ports;
        unsigned port1, port2;
    } cases[] = {
        { ERPS_SHUTDOWN_BLOCK, false, BOTH_BLOCKED, BOTH_BLOCKED },
        { ERPS_SHUTDOWN_KEEP, false, BOTH_BLOCKED, 0 },
        { ERPS_SHUTDOWN_FORWARD, false, 0, 0 },
        { ERPS_SHUTDOWN_BLOCK, true, BOTH_BLOCKED, 0 },
        { ERPS_SHUTDOWN_FORWARD, true, BOTH_BLOCKED, 0 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        /* disabled, deleted, or the end of the runtime */
        for (int how = cases[i].keep_ports ? 2 : 0; how < 3; how++) {
            erps_rt_opts_t o = { .keep_ports = cases[i].keep_ports };
            struct nos *n = nos_new(NULL, &o);
            erps_ring_config_t c = nos_ring("R1", 1, 2);
            c.shutdown = cases[i].action;
            REQUIRE(apply(n, &c, 0) == ERPS_OK);
            CHECK_EQ(nos_block(n, "R1", 2), 0);
            c.enabled = false;
            if (how == 0)
                CHECK_EQ(apply(n, &c, 0), ERPS_OK);
            else if (how == 1)
                CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
            else
                CHECK_EQ(erps_rt_destroy(n->rt), ERPS_OK);
            CHECK_EQ(nos_block(n, "R1", 1), cases[i].port1);
            CHECK_EQ(nos_block(n, "R1", 2), cases[i].port2);
            if (how == 2)
                free(n);
            else
                nos_end(n);
        }
    }
}

/* While a ring restarts its ports are blocked, whatever the setting for its end is. */
TEST(rt_restart_blocks_first)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    c.shutdown = ERPS_SHUTDOWN_FORWARD;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->calls[0] = '\0';
    c.cfg.mel = 3;
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART), ERPS_OK);
    CHECK_STREQ(n->calls, "state(2,3) down(R1) up(R1) link(1) link(2) state(1,3) state(2,0) ");

    /* no new start on ports that may still forward */
    n->fail_state = true;
    c.cfg.mel = 4;
    char why[128];
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, ERPS_APPLY_RESTART, why, sizeof why), ERPS_E_PLATFORM);
    CHECK(strstr(why, "not confirm") != NULL);
    n->fail_state = false;
    erps_ring_config_t now;
    CHECK_EQ(erps_rt_ring_get(n->rt, "R1", &now), ERPS_OK);
    CHECK(now.enabled && !status(n, "R1").running);
    CHECK_EQ(now.cfg.mel, 4);

    /* the new start fails: blocked and not running, with the new configuration */
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->fail_up = true;
    c.cfg.mel = 5;
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, ERPS_APPLY_RESTART, why, sizeof why), ERPS_E_PLATFORM);
    CHECK_STREQ(why, "no free spanning tree group");
    n->ups--;
    CHECK_EQ(erps_rt_ring_get(n->rt, "R1", &now), ERPS_OK);
    CHECK(now.enabled);
    CHECK_EQ(now.cfg.mel, 5);
    CHECK_EQ(nos_block(n, "R1", 1), BOTH_BLOCKED);
    CHECK_EQ(nos_block(n, "R1", 2), BOTH_BLOCKED);
    CHECK(status(n, "R1").enabled && !status(n, "R1").running);
    nos_end(n);
}

static void busy_twice(struct nos *n, const char *where, const erps_ring_t *ring)
{
    static int left;
    (void)ring;
    if (strcmp(where, "arm") == 0)
        left = 2;
    if (strcmp(where, "state") == 0)
        n->fail_state = left > 0 && left-- > 0;
}

/* Nobody repeats a call after the end of the ring. So a switch that is busy for a moment is asked again. */
TEST(rt_end_of_a_ring_on_a_busy_switch)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    for (int how = 0; how < 3; how++) {
        c.enabled = true;
        c.shutdown = how == 2 ? ERPS_SHUTDOWN_FORWARD : ERPS_SHUTDOWN_BLOCK;
        REQUIRE(apply(n, &c, 0) == ERPS_OK);
        n->hook = busy_twice;
        busy_twice(n, "arm", NULL);
        if (how == 1) {
            c.enabled = false;
            CHECK_EQ(apply(n, &c, 0), ERPS_OK);
        } else {
            CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
        }
        n->hook = NULL;
        CHECK_EQ(nos_block(n, "R1", 1), how == 2 ? 0 : BOTH_BLOCKED);
        CHECK_EQ(nos_block(n, "R1", 2), how == 2 ? 0 : BOTH_BLOCKED);
    }
    nos_end(n);
}

/* A ring gets another port, but the switch refuses to block the old one, which is open. Nothing starts on the
 * new ports before that has worked, and the switch keeps what belongs to the ring until then. */
TEST(rt_restart_waits_until_the_old_ports_are_blocked)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    REQUIRE(nos_block(n, "R1", 2) == 0);
    n->fail_state = true;
    c.cfg.port[1].handle = 3;
    (void)snprintf(c.cfg.port[1].name, sizeof c.cfg.port[1].name, "eth3");
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART), ERPS_E_PLATFORM);
    CHECK_EQ(n->ups, 1);
    CHECK_EQ(n->downs, 0);
    CHECK(strstr(status(n, "R1").why, "there may be a loop") != NULL);
    n->logs = 0;
    nos_pass(n, ERPS_SEC(5));
    CHECK_EQ(n->ups, 1);
    CHECK_EQ(n->downs, 0);
    CHECK_EQ(n->logs, 0);

    /* the same VLANs on the same port cannot go to another ring now */
    erps_ring_config_t other = nos_ring("R2", 2, 4);
    other.cfg.ring_id = 2;
    CHECK_EQ(apply(n, &other, 0), ERPS_E_CONFIG);

    n->fail_state = false;
    n->calls[0] = '\0';
    nos_pass(n, ERPS_MSEC(100));
    CHECK_STREQ(n->calls, "state(2,3) down(R1) up(R1) link(1) link(3) state(1,3) state(3,0) ");
    CHECK_EQ(nos_block(n, "R1", 2), BOTH_BLOCKED);
    CHECK(status(n, "R1").running && !status(n, "R1").why[0]);
    nos_end(n);
}

/* The same for a ring that is disabled or deleted. */
TEST(rt_end_of_a_ring_on_a_switch_that_refuses)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->fail_state = true;
    c.enabled = false;
    CHECK_EQ(apply(n, &c, 0), ERPS_E_PLATFORM);
    erps_ring_status_t s = status(n, "R1");
    CHECK(!s.enabled && !s.running && strstr(s.why, "there may be a loop"));
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "there may be a loop"));
    n->fail_state = false;
    nos_pass(n, ERPS_MSEC(100));
    CHECK_EQ(nos_block(n, "R1", 2), BOTH_BLOCKED);
    CHECK_EQ(n->downs, 1);
    CHECK(!status(n, "R1").why[0]);
    CHECK_EQ(erps_rt_next_deadline(n->rt), ERPS_TIME_NEVER);

    /* It cannot be enabled as long as it has not ended. */
    c.enabled = true;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->fail_state = true;
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_E_PLATFORM);
    CHECK_EQ(apply(n, &c, 0), ERPS_E_PLATFORM);
    CHECK(!status(n, "R1").enabled);
    CHECK_EQ(n->ups, 2);
    /* Whoever insists gets rid of it, and has read why that is a risk. */
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
    CHECK_EQ(n->downs, 2);

    /* Another setting for the end: open both, or leave them. */
    for (int how = ERPS_SHUTDOWN_KEEP; how <= ERPS_SHUTDOWN_FORWARD; how++) {
        n->fail_state = false;
        c.enabled = true;
        c.shutdown = ERPS_SHUTDOWN_BLOCK;
        REQUIRE(apply(n, &c, 0) == ERPS_OK);
        n->fail_state = true;
        CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART_ALWAYS), ERPS_E_PLATFORM);
        n->fail_state = false;
        c.enabled = false;
        c.shutdown = (erps_shutdown_t)how;
        CHECK_EQ(apply(n, &c, 0), ERPS_OK);
        CHECK_EQ(nos_block(n, "R1", 1), how == ERPS_SHUTDOWN_KEEP ? BOTH_BLOCKED : 0);
        CHECK_EQ(nos_block(n, "R1", 2), 0);
        CHECK_EQ(n->ups, n->downs);
    }

    /* The end of the runtime does not wait. */
    c.enabled = true;
    c.shutdown = ERPS_SHUTDOWN_BLOCK;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->fail_state = true;
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART_ALWAYS), ERPS_E_PLATFORM);
    CHECK_EQ(erps_rt_destroy(n->rt), ERPS_E_PLATFORM);
    CHECK_EQ(n->ups, n->downs);
    free(n);
}

/* The setting for the end is about the last end: a restart blocks the ports, however long that takes. */
TEST(rt_restart_blocks_whatever_the_setting_for_the_end_is)
{
    for (int how = ERPS_SHUTDOWN_KEEP; how <= ERPS_SHUTDOWN_FORWARD; how++) {
        struct nos *n = nos_new(NULL, NULL);
        erps_ring_config_t c = nos_ring("R1", 1, 2);
        c.shutdown = (erps_shutdown_t)how;
        REQUIRE(apply(n, &c, 0) == ERPS_OK);
        n->fail_state = true;
        c.cfg.port[1].handle = 3;
        (void)snprintf(c.cfg.port[1].name, sizeof c.cfg.port[1].name, "eth3");
        CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART), ERPS_E_PLATFORM);
        nos_pass(n, ERPS_SEC(2));
        CHECK_EQ(n->ups, 1);
        CHECK_EQ(n->downs, 0);
        n->fail_state = false;
        nos_pass(n, ERPS_MSEC(100));
        CHECK_EQ(nos_block(n, "R1", 2), BOTH_BLOCKED);
        CHECK(status(n, "R1").running);
        nos_end(n);
    }
}

/* A port that shall be open but is not makes no loop: nobody has to wait for it. */
TEST(rt_end_does_not_wait_for_a_port_that_stays_blocked)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    c.shutdown = ERPS_SHUTDOWN_FORWARD;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->fail_state = true;
    c.enabled = false;
    CHECK_EQ(apply(n, &c, 0), ERPS_E_PLATFORM);
    CHECK_EQ(n->downs, 1);
    CHECK(!status(n, "R1").why[0]);
    CHECK_EQ(erps_rt_next_deadline(n->rt), ERPS_TIME_NEVER);
    nos_end(n);
}

/* One ring waits a second to start again. Another one, which has to block a port, does not wait so long. */
TEST(rt_a_missing_block_is_urgent)
{
    erps_ring_config_t c = nos_ring("R1", 1, 2), d = nos_ring("R2", 3, 4);
    d.cfg.ring_id = 2;
    for (int first = 0; first < 2; first++) { /* whichever of them is looked at first */
        struct nos *n = nos_new(NULL, NULL);
        REQUIRE(apply(n, first ? &d : &c, 0) == ERPS_OK && apply(n, first ? &c : &d, 0) == ERPS_OK);
        n->fail_state = true;
        CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART_ALWAYS), ERPS_E_PLATFORM);
        n->fail_state = false;
        n->fail_up = true;
        CHECK_EQ(apply(n, &d, ERPS_APPLY_RESTART_ALWAYS), ERPS_E_PLATFORM);
        n->fail_state = true; /* both have to be tried again, one soon and one later */
        nos_pass(n, ERPS_MSEC(100));
        n->fail_state = false;
        CHECK(erps_rt_next_deadline(n->rt) <= n->now + ERPS_MSEC(100));
        n->ups -= 2; /* it has failed twice: no ring_down() for it */
        n->fail_up = false;
        CHECK_EQ(nos_block(n, "R1", 2), 0);
        n->calls[0] = '\0';
        nos_pass(n, ERPS_MSEC(100));
        CHECK(strstr(n->calls, "state(2,3) down(R1) up(R1) ") != NULL);
        CHECK(status(n, "R1").running);
        nos_end(n);
    }
}

/* The old ports are blocked at last, but now the ring cannot start for another reason. Whoever looks before
 * the next try does not find the old one, and after it finds the new one. */
TEST(rt_says_why_after_the_ports_are_blocked)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    char err[160];
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    for (int how = 0; how < 3; how++) { /* it starts at the next try; the same after ring_down() has failed; it does not */
        const bool down = how == 1;
        n->fail_state = true;
        CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART_ALWAYS), ERPS_E_PLATFORM);
        n->fail_state = false;
        n->fail_up = !down;
        n->fail_down = down;
        CHECK_EQ(erps_rt_ring_apply(n->rt, &c, 0, err, sizeof err), ERPS_E_PLATFORM);
        CHECK(strstr(err, down ? "released" : "spanning tree group") != NULL);
        erps_ring_status_t s = status(n, "R1");
        CHECK(s.enabled && !s.running);
        CHECK_STREQ(s.why, "it has not been started again yet");
        n->logs = 0;
        if (how == 2) {
            nos_pass(n, ERPS_MSEC(100));
            s = status(n, "R1");
            CHECK(!s.running && strstr(s.why, "spanning tree group"));
            CHECK_EQ(n->logs, 1);
        }
        n->fail_up = n->fail_down = false;
        nos_pass(n, how == 2 ? ERPS_SEC(1) : ERPS_MSEC(100));
        s = status(n, "R1");
        CHECK(s.running && !s.why[0]);
        n->ups = n->downs + 1; /* each other start has failed: no ring_down() for it */
    }
    nos_end(n);
}

static void has_no_port_3(struct nos *n, const char *where, const erps_ring_t *ring)
{
    if (strcmp(where, "up") == 0 && n->fail_up)
        n->up_says = ring->config->cfg.port[1].handle == 3 ? "no such port" : "table full";
}

/* A ring waits for its next start. Whoever tries to start it gets an answer. The status has the reason of the last
 * try with the configuration that the ring has, never of one that was refused, and the log has it once. */
TEST(rt_says_why_a_waiting_ring_does_not_run)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2), other = nos_ring("R1", 1, 3);
    char err[160];
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->fail_up = true;
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART_ALWAYS), ERPS_E_PLATFORM);
    n->logs = 0;
    nos_pass(n, ERPS_SEC(5));
    CHECK_EQ(n->logs, 1);

    n->up_says = "table full"; /* another reason meanwhile */
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, 0, err, sizeof err), ERPS_E_PLATFORM);
    CHECK_STREQ(err, "table full");
    nos_pass(n, ERPS_MSEC(100));
    erps_ring_status_t s = status(n, "R1");
    CHECK_STREQ(s.why, "table full");
    nos_pass(n, ERPS_SEC(5));
    CHECK_EQ(n->logs, 2);

    n->hook = has_no_port_3;
    CHECK_EQ(erps_rt_ring_apply(n->rt, &other, 0, err, sizeof err), ERPS_E_PLATFORM);
    CHECK_STREQ(err, "no such port");
    s = status(n, "R1");
    CHECK_STREQ(s.why, "table full");
    nos_pass(n, ERPS_SEC(5));
    s = status(n, "R1");
    CHECK_STREQ(s.why, "table full");
    CHECK_EQ(n->logs, 2);

    n->fail_up = false;
    nos_pass(n, ERPS_SEC(1));
    CHECK(status(n, "R1").running && !status(n, "R1").why[0]);
    n->ups = n->downs + 1; /* each other start has failed: no ring_down() for it */
    nos_end(n);
}

/* At the end of time nothing is due in the past. */
TEST(rt_waits_at_the_end_of_time)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    n->now = ERPS_TIME_NEVER - ERPS_MSEC(50);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->fail_up = true;
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART_ALWAYS), ERPS_E_PLATFORM);
    CHECK(erps_rt_next_deadline(n->rt) > n->now);
    n->fail_up = false;
    n->ups--;
    nos_end(n);
}

static void refuses_port_1(struct nos *n, const char *where, const erps_ring_t *ring)
{
    static int calls;
    (void)ring;
    if (strcmp(where, "arm") == 0)
        calls = 0;
    if (strcmp(where, "state") == 0) {
        size_t len = strlen(n->calls);
        bool port_1 = len >= 11u && strcmp(n->calls + len - 11u, "state(1,3) ") == 0;
        n->fail_state = port_1 || calls++ == 0;
    }
}

/* A port that is blocked already is not blocked once more, which could fail and be a false alarm. */
TEST(rt_end_asks_only_for_the_open_port)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->calls[0] = '\0';
    n->hook = refuses_port_1;
    refuses_port_1(n, "arm", NULL);
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
    CHECK_STREQ(n->calls, "state(2,3) state(2,3) down(R1) ");
    n->hook = NULL;
    n->fail_state = false;
    nos_end(n);
}

/* A ring whose restart has failed is started as soon as the platform can, whoever has restarted it. */
TEST(rt_starts_again_when_it_can)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    char why[160];
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->fail_up = true;
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, ERPS_APPLY_RESTART_ALWAYS, why, sizeof why), ERPS_E_PLATFORM);
    unsigned ups = n->ups;
    erps_ring_status_t st = status(n, "R1");
    CHECK_STREQ(st.why, "no free spanning tree group");
    CHECK_EQ(erps_rt_ring_command(n->rt, "R1", ERPS_CMD_CLEAR, ERPS_PORT0, NULL), ERPS_E_REJECTED);

    /* once a second, and the log has the reason once */
    n->logs = 0;
    nos_pass(n, ERPS_MSEC(990));
    CHECK_EQ(n->ups, ups);
    nos_pass(n, ERPS_MSEC(3100));
    CHECK_EQ(n->ups, ups + 4);
    CHECK_EQ(n->logs, 1);

    /* a change of its configuration is one more try, and nothing changes if it fails */
    c.cfg.mel = 3;
    CHECK_EQ(apply(n, &c, 0), ERPS_E_PLATFORM);
    erps_ring_config_t now;
    CHECK_EQ(erps_rt_ring_get(n->rt, "R1", &now), ERPS_OK);
    CHECK(now.enabled && now.cfg.mel == 7);

    n->fail_up = false;
    nos_pass(n, ERPS_SEC(1));
    CHECK(status(n, "R1").running);
    CHECK(!status(n, "R1").why[0]);
    CHECK_EQ(n->logs, 3); /* started, and runs again */

    /* after lost events at once */
    n->fail_up = true;
    CHECK_EQ(apply(n, &now, ERPS_APPLY_RESTART_ALWAYS), ERPS_E_PLATFORM);
    n->fail_up = false;
    erps_rt_resync(n->rt);
    nos_pass(n, 0);
    CHECK(status(n, "R1").running);

    /* not after somebody has disabled it, or while no ring waits */
    n->fail_up = true;
    CHECK_EQ(apply(n, &now, ERPS_APPLY_RESTART_ALWAYS), ERPS_E_PLATFORM);
    now.enabled = false;
    CHECK_EQ(apply(n, &now, 0), ERPS_OK);
    n->fail_up = false;
    ups = n->ups;
    nos_pass(n, ERPS_SEC(3));
    CHECK_EQ(n->ups, ups);
    CHECK(!status(n, "R1").enabled && !status(n, "R1").why[0]);
    CHECK_EQ(erps_rt_next_deadline(n->rt), ERPS_TIME_NEVER);

    /* deleted while it waits */
    now.enabled = true;
    REQUIRE(apply(n, &now, 0) == ERPS_OK);
    n->fail_up = true;
    CHECK_EQ(apply(n, &now, ERPS_APPLY_RESTART_ALWAYS), ERPS_E_PLATFORM);
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
    nos_pass(n, ERPS_SEC(2));
    n->ups = n->downs; /* the failed starts have nothing to end */
    nos_end(n);
}

/* Each setting: does it change live, or does it need a restart? */
TEST(rt_live_changes_and_restarts)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    c.cfg.role = ERPS_ROLE_RPL_OWNER;
    c.cfg.rpl_port = ERPS_PORT1;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);

    c.cfg.wtr_ms = 60000;
    c.cfg.guard_ms = 100;
    c.cfg.holdoff_ms = 200;
    c.cfg.revertive = false;
    c.cfg.log_level = ERPS_LOG_DEBUG;
    c.cfg.debug = ERPS_CAT_RX;
    c.shutdown = ERPS_SHUTDOWN_KEEP;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(n->ups, 1);
    erps_ring_config_t now;
    CHECK_EQ(erps_rt_ring_get(n->rt, "R1", &now), ERPS_OK);
    CHECK_MEMEQ(&now, &c, sizeof c);
    CHECK_EQ(run(n, "show erps ring R1 config"), ERPS_OK);
    CHECK(says(n, "WTR 1m00s") && says(n, "non-revertive"));

    static const char *const words[] = { "ring-id", "raps-vid", "mel", "node-id", "port0", "port1", "role",
                                         "rpl-port", "init-timer", "compat-version", "relaxed-timers", "pcp",
                                         "R-APS transmission", "sw-forwarding", "failure of protocol",
                                         "history", "protected-vlans" };
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
        erps_ring_config_t d = c;
        switch (i) {
        case 0: d.cfg.ring_id = 9; break;
        case 1: d.cfg.raps_vid = 101; break;
        case 2: d.cfg.mel = 1; break;
        case 3: d.cfg.node_id[0] = 2; break;
        case 4: snprintf(d.cfg.port[0].name, sizeof d.cfg.port[0].name, "eth3"); break;
        case 5: snprintf(d.cfg.port[1].name, sizeof d.cfg.port[1].name, "eth3"); break;
        case 6: d.cfg.role = ERPS_ROLE_NONE; break;
        case 7: d.cfg.rpl_port = ERPS_PORT0; break;
        case 8: d.cfg.init_wtb = true; break;
        case 9: d.cfg.compat_version = 1; break;
        case 10: d.cfg.relaxed_timers = true; break;
        case 11: d.cfg.raps_pcp = 1; break;
        case 12: d.cfg.tx_burst_us = 1000; break;
        case 13: d.cfg.sw_raps_forwarding = !d.cfg.sw_raps_forwarding; break;
        case 14: d.cfg.fop_to_enable = true; break;
        case 15: d.cfg.history_depth = 5; break;
        default: erps_vlans_add(&d.vlans, 50); break;
        }
        char why[128] = "";
        /* the fake switch has no ring_vlans() here, see rt_vlans_change_live */
        CHECK_EQ(erps_rt_ring_apply(n->rt, &d, 0, why, sizeof why), ERPS_E_STATE);
        CHECK(strncmp(why, words[i], strlen(words[i])) == 0);
        CHECK_EQ(erps_rt_ring_get(n->rt, "R1", &now), ERPS_OK); /* nothing has changed */
        CHECK_MEMEQ(&now, &c, sizeof c);
        CHECK_EQ(erps_rt_ring_apply(n->rt, &d, ERPS_APPLY_RESTART, why, sizeof why), ERPS_OK);
        CHECK_EQ(n->ups, 2 + 2 * i);
        CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART), ERPS_OK); /* back */
    }
    nos_end(n);
}

/* The MAC address of a Linux bridge can change when a port joins it. That must not get in the way of a
 * change of the WTR time, and must not change the node ID of a running ring. */
TEST(rt_keeps_the_addresses_it_started_with)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_EQ(run(n, "show erps ring R1 config"), ERPS_OK);
    CHECK(says(n, "02:aa:00:00:00:01"));
    n->mac_shift = 7;
    c.cfg.wtr_ms = 60000;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(run(n, "show erps ring R1 config"), ERPS_OK);
    CHECK(says(n, "02:aa:00:00:00:01") && says(n, "WTR 1m00s"));
    c.cfg.ring_id = 2;
    CHECK_EQ(apply(n, &c, ERPS_APPLY_RESTART), ERPS_OK);
    CHECK_EQ(run(n, "show erps ring R1 config"), ERPS_OK);
    CHECK(says(n, "02:aa:00:00:07:01"));
    nos_end(n);
}

TEST(rt_vlans_change_live)
{
    erps_platform_t p = nos_platform();
    p.ring_vlans = nos_ring_vlans;
    struct nos *n = nos_new(&p, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2), now;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    erps_vlans_add(&c.vlans, 50);
    c.vlans.bits[10 / 8] &= (uint8_t)~(1u << (10 % 8));
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(n->vlan_changes, 1);
    CHECK_EQ(n->ups, 1);
    CHECK_MEMEQ(&n->vlans, &c.vlans, sizeof c.vlans);

    char why[64];
    n->fail_vlans = true;
    erps_vlans_add(&c.vlans, 51);
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, ERPS_APPLY_RESTART, why, sizeof why), ERPS_E_PLATFORM);
    CHECK_STREQ(why, "table full");
    CHECK_EQ(erps_rt_ring_get(n->rt, "R1", &now), ERPS_OK);
    CHECK(!erps_vlans_has(&now.vlans, 51) && now.enabled);
    n->fail_vlans = false;

    /* Not while a port state is not confirmed: the new VLANs would get a state that nobody knows. */
    n->fail_state = true;
    CHECK_EQ(run(n, "erps ring R1 force-switch port 1"), ERPS_OK);
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, 0, why, sizeof why), ERPS_E_STATE);
    CHECK_EQ(n->vlan_changes, 2);
    n->fail_state = false;
    nos_pass(n, ERPS_MSEC(200));
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(n->vlan_changes, 3);
    nos_end(n);
}

TEST(rt_apply_is_all_or_nothing)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 99);
    char why[128];
    CHECK_EQ(erps_rt_ring_apply(n->rt, &c, 0, why, sizeof why), ERPS_E_NOTFOUND);
    CHECK_STREQ(why, "there is no port eth99");
    size_t count = 7;
    CHECK_EQ(erps_rt_ring_list(n->rt, NULL, 0, &count), ERPS_OK);
    CHECK_EQ(count, 0);
    c = nos_ring("R1", 1, 2);
    c.vlans.bits[0] = 1; /* VLAN 0 */
    CHECK_EQ(apply(n, &c, 0), ERPS_E_CONFIG);
    c = nos_ring("R1", 1, 2);
    c.shutdown = (erps_shutdown_t)7;
    CHECK_EQ(apply(n, &c, 0), ERPS_E_CONFIG);
    c = nos_ring("R 1", 1, 2);
    CHECK_EQ(apply(n, &c, 0), ERPS_E_INVAL);
    c = nos_ring("R1", 1, 2);
    n->no_mac = true;
    CHECK_EQ(apply(n, &c, 0), ERPS_E_CONFIG);
    n->no_mac = false;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    c.cfg.wtr_ms = 1;
    CHECK_EQ(apply(n, &c, 0), ERPS_E_CONFIG);
    CHECK_EQ(erps_rt_ring_get(n->rt, "R1", &c), ERPS_OK);
    CHECK_EQ(c.cfg.wtr_ms, 300000);

    CHECK_EQ(erps_rt_ring_apply(NULL, &c, 0, NULL, 0), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_ring_apply(n->rt, NULL, 0, why, sizeof why), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R9"), ERPS_E_NOTFOUND);
    CHECK_EQ(erps_rt_ring_delete(n->rt, NULL), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_ring_get(n->rt, "R9", &c), ERPS_E_NOTFOUND);
    CHECK_EQ(erps_rt_ring_get(n->rt, "R9", NULL), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_ring_status(n->rt, "R1", NULL), ERPS_E_INVAL);
    erps_ring_config_init(NULL);
    nos_end(n);
}

TEST(rt_many_rings)
{
    struct nos *n = nos_new(NULL, NULL);
    char name[ERPS_NAME_MAX], names[16][ERPS_NAME_MAX];
    size_t count;
    for (unsigned i = 0; i < 12; i++) { /* the table grows twice */
        snprintf(name, sizeof name, "R%u", i);
        erps_ring_config_t c = nos_ring(name, 2 * i, 2 * i + 1);
        REQUIRE(apply(n, &c, 0) == ERPS_OK);
    }
    CHECK_EQ(erps_rt_ring_list(n->rt, names, 3, &count), ERPS_OK);
    CHECK_EQ(count, 12);
    CHECK_STREQ(names[2], "R2");
    CHECK_EQ(erps_rt_ring_list(n->rt, NULL, 3, &count), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_ring_list(n->rt, names, 16, NULL), ERPS_OK);
    CHECK_STREQ(names[11], "R11");
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R0"), ERPS_OK);
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R5"), ERPS_OK);
    CHECK_EQ(erps_rt_ring_list(n->rt, names, 16, &count), ERPS_OK);
    CHECK_EQ(count, 10);
    CHECK_STREQ(names[3], "R4");
    CHECK_STREQ(names[4], "R6");
    /* events still reach the right one */
    CHECK_EQ(erps_rt_link(n->rt, 23, false), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R11").sf_reasons[1], ERPS_SF_LINK);
    CHECK_EQ(status(n, "R10").sf_reasons[1], 0);
    nos_end(n);
}

TEST(rt_operator_commands)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    c.enabled = false;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    erps_reject_t why = ERPS_REJECT_NONE;
    CHECK_EQ(erps_rt_ring_command(n->rt, "R1", ERPS_CMD_FORCED_SWITCH, ERPS_PORT0, &why), ERPS_E_REJECTED);
    CHECK_EQ(why, ERPS_REJECT_NOT_RUNNING);
    c.enabled = true;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_EQ(erps_rt_ring_command(n->rt, "R1", ERPS_CMD_FORCED_SWITCH, ERPS_PORT0, &why), ERPS_OK);
    CHECK_EQ(why, ERPS_REJECT_NONE);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_FORCED_SWITCH);
    CHECK_EQ(erps_rt_ring_command(n->rt, "R1", ERPS_CMD_MANUAL_SWITCH, ERPS_PORT0, NULL), ERPS_E_REJECTED);
    CHECK_EQ(erps_rt_ring_command(n->rt, "R9", ERPS_CMD_CLEAR, ERPS_PORT_NONE, &why), ERPS_E_NOTFOUND);
    CHECK_EQ(erps_rt_ring_command(n->rt, NULL, ERPS_CMD_CLEAR, ERPS_PORT_NONE, &why), ERPS_E_INVAL);
    nos_end(n);
}

/* ---- failures of the switch ------------------------------------------------------------------- */

TEST(rt_nothing_opens_while_a_block_is_missing)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    n->fail_state = true;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(status(n, "R1").status.port[0].hw_pending, true);
    CHECK(strstr(n->calls, "state(2,0)") == NULL);
    n->fail_state = false;
    nos_pass(n, ERPS_MSEC(100));
    CHECK_EQ(nos_block(n, "R1", 1), BOTH_BLOCKED);
    CHECK_EQ(nos_block(n, "R1", 2), 0);
    CHECK_EQ(status(n, "R1").status.port[0].hw_pending, false);
    nos_end(n);
}

TEST(rt_end_reports_what_is_not_confirmed)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->fail_down = true;
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_E_PLATFORM);
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
    CHECK_EQ(n->ups, n->downs); /* not a second ring_down() */
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_EQ(run(n, "no erps ring R1"), ERPS_E_PLATFORM); /* it does not say that a port may be open */
    CHECK(says(n, "the switch has not released everything that the ring used"));
    CHECK_EQ(run(n, "no erps ring R1"), ERPS_OK);
    n->fail_down = false;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->fail_state = true;
    CHECK_EQ(erps_rt_destroy(n->rt), ERPS_E_PLATFORM);
    CHECK_EQ(n->closes, 1);
    CHECK_EQ(n->ups, n->downs);
    free(n);
    CHECK_EQ(erps_rt_destroy(NULL), ERPS_OK);
}

/* ---- links -------------------------------------------------------------------------------------- */

TEST(rt_link_failure_and_recovery)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    n->link[1] = 0; /* down already when the ring starts */
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_LINK);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PROTECTION);
    CHECK_EQ(erps_rt_link(n->rt, 1, true), ERPS_OK);
    CHECK_EQ(erps_rt_link(n->rt, 77, true), ERPS_OK); /* somebody else's port */
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_LINK); /* not yet processed */
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PENDING);

    /* down and up again before the ERPS thread looks: the ring has seen it */
    CHECK_EQ(erps_rt_link(n->rt, 2, false), ERPS_OK);
    CHECK_EQ(erps_rt_link(n->rt, 2, true), ERPS_OK);
    uint64_t before = status(n, "R1").counters.state_changes;
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").counters.state_changes, before + 2);
    CHECK_EQ(status(n, "R1").sf_reasons[1], 0);
    nos_end(n);
}

/* Link, continuity check and the platform each have a say; the port works when all are content. */
TEST(rt_reasons_for_signal_fail_add_up)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    CHECK_EQ(erps_rt_sf(n->rt, 1, true), ERPS_OK); /* before there is a ring */
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_EXTERNAL);
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_EXTERNAL | ERPS_SF_LINK);
    CHECK_EQ(erps_rt_sf(n->rt, 1, false), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PROTECTION);
    CHECK_EQ(erps_rt_link(n->rt, 1, true), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PENDING);
    CHECK_EQ(erps_rt_sf(n->rt, 55, false), ERPS_OK);
    CHECK_EQ(erps_rt_sf(NULL, 1, false), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_link(NULL, 1, false), ERPS_E_INVAL);
    nos_end(n);
}

/* The hold-off time counts from the report, not from when a busy ERPS thread sees it. */
TEST(rt_holdoff_counts_from_the_report)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    c.cfg.holdoff_ms = 100;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);

    /* 60 ms down: no signal fail, although it was seen 300 ms later */
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    n->now += ERPS_MSEC(60);
    CHECK_EQ(erps_rt_link(n->rt, 1, true), ERPS_OK);
    n->now += ERPS_MSEC(300);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PENDING);

    /* 120 ms down: a signal fail that has ended in the meantime */
    uint64_t before = status(n, "R1").counters.state_changes;
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    n->now += ERPS_MSEC(120);
    CHECK_EQ(erps_rt_link(n->rt, 1, true), ERPS_OK);
    n->now += ERPS_MSEC(300);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PENDING);
    CHECK_EQ(status(n, "R1").counters.state_changes, before + 2);

    /* down for good: at the right moment */
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    n->now += ERPS_MSEC(30);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(erps_rt_next_deadline(n->rt), n->now + ERPS_MSEC(70));
    n->now += ERPS_MSEC(70);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PROTECTION);
    nos_end(n);
}

/* Frames and link changes are handled in the order in which they came. */
TEST(rt_inputs_keep_their_order)
{
    uint8_t frame[128];
    size_t len = raps_frame(frame, sizeof frame, 1, 100, ERPS_RAPS_SF, 9);
    for (int frame_first = 0; frame_first < 2; frame_first++) {
        struct nos *n = nos_new(NULL, NULL);
        erps_ring_config_t c = nos_ring("R1", 1, 2);
        REQUIRE(apply(n, &c, 0) == ERPS_OK);
        nos_pass(n, ERPS_SEC(1));
        if (frame_first)
            CHECK_EQ(erps_rt_rx(n->rt, 1, frame, len), ERPS_OK);
        n->now += 10;
        CHECK_EQ(erps_rt_link(n->rt, 2, false), ERPS_OK);
        CHECK_EQ(erps_rt_link(n->rt, 2, true), ERPS_OK);
        n->now += 10;
        if (!frame_first)
            CHECK_EQ(erps_rt_rx(n->rt, 1, frame, len), ERPS_OK);
        n->now += 10;
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
        /* the guard timer started by the recovery hides a frame that came after it */
        CHECK_EQ(status(n, "R1").counters.rx_guard, frame_first ? 0 : 1);
        nos_end(n);
    }
}

TEST(rt_port_table)
{
    /* with port_link() only ports of rings take a place */
    erps_rt_opts_t o = { .max_ports = 4 };
    struct nos *n = nos_new(NULL, &o);
    for (uint32_t p = 0; p < 32; p++)
        CHECK_EQ(erps_rt_link(n->rt, p, false), ERPS_OK);
    erps_ring_config_t c = nos_ring("R1", 1, 2), d = nos_ring("R2", 3, 4), e = nos_ring("R3", 5, 6);
    d.cfg.ring_id = 2;
    e.cfg.ring_id = 3;
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0); /* port_link() counts, not what was said before */
    CHECK_EQ(apply(n, &d, 0), ERPS_OK);
    char why[128];
    CHECK_EQ(erps_rt_ring_apply(n->rt, &e, 0, why, sizeof why), ERPS_E_NOSPACE);
    CHECK(strstr(why, "max_ports") != NULL);
    CHECK_EQ(erps_rt_sf(n->rt, 9, true), ERPS_E_NOSPACE);
    CHECK_EQ(n->ups, n->downs + 2);
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
    CHECK_EQ(apply(n, &e, 0), ERPS_OK); /* the places are free again */
    nos_end(n);

    /* without port_link() the reports are all there is */
    erps_platform_t p = nos_platform();
    p.port_link = NULL;
    n = nos_new(&p, &o);
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    CHECK_EQ(erps_rt_link(n->rt, 2, true), ERPS_OK);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_LINK);
    CHECK_EQ(status(n, "R1").sf_reasons[1], 0);
    CHECK_EQ(apply(n, &d, 0), ERPS_OK); /* never reported: up */
    CHECK_EQ(status(n, "R2").sf_reasons[0], 0);
    CHECK_EQ(erps_rt_link(n->rt, 9, true), ERPS_E_NOSPACE);
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);
    CHECK_EQ(erps_rt_link(n->rt, 1, true), ERPS_OK); /* still known */
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    nos_end(n);
}

/* The same when a ring starts: up until the platform knows better. */
TEST(rt_link_state_unknown_at_the_start)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    n->link[1] = -1;
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK); /* not kept: no ring uses it yet */
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    n->link[1] = 0;
    nos_pass(n, ERPS_MSEC(101));
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_LINK);
    unsigned asks = n->link_asks;
    nos_pass(n, ERPS_SEC(1));
    CHECK_EQ(n->link_asks, asks);
    nos_end(n);
}

/* While port_link() finds out that a link is down, something else is reported about the same port. */
static void other_reason(struct nos *n, uint32_t port)
{
    CHECK_EQ(erps_rt_sf(n->rt, port, false), ERPS_OK);
}
static void old_report(struct nos *n, uint32_t port)
{
    CHECK_EQ(erps_rt_link(n->rt, port, true), ERPS_OK);
}

TEST(rt_link_state_with_reports_in_between)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    n->link[1] = 0;
    n->link_hook = other_reason; /* says nothing about the link: the answer counts */
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_LINK);
    CHECK_EQ(erps_rt_ring_delete(n->rt, "R1"), ERPS_OK);

    n->link_hook = old_report; /* which is newer? Ask again. */
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    n->link_hook = NULL;
    nos_pass(n, ERPS_MSEC(101));
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_LINK);

    n->link[1] = 1;
    n->link[2] = 0;
    n->link_hook = old_report;
    erps_rt_resync(n->rt);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0); /* both say the same */
    CHECK_EQ(status(n, "R1").sf_reasons[1], 0);
    n->link_hook = NULL;
    nos_pass(n, ERPS_MSEC(101));
    CHECK_EQ(status(n, "R1").sf_reasons[1], ERPS_SF_LINK);
    unsigned asks = n->link_asks;
    nos_pass(n, ERPS_SEC(1));
    CHECK_EQ(n->link_asks, asks);
    nos_end(n);
}

static void count_wakeup(void *ctx)
{
    ((struct nos *)ctx)->wakeups++;
}

/* The start of a ring finds out that a link is down. Another ring on the same port must hear of it at once,
 * also when the report that comes later says nothing new. */
TEST(rt_link_state_found_by_another_ring)
{
    erps_platform_t p = nos_platform();
    p.wakeup = count_wakeup;
    struct nos *n = nos_new(&p, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2), d = nos_ring("R2", 1, 3);
    d.cfg.ring_id = 2;
    d.cfg.raps_vid = 200;
    memset(&d.vlans, 0, sizeof d.vlans);
    erps_vlans_add(&d.vlans, 20);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    nos_pass(n, ERPS_SEC(10));
    unsigned before = n->wakeups;
    n->link[1] = 0;
    REQUIRE(apply(n, &d, 0) == ERPS_OK);
    CHECK_EQ(status(n, "R2").sf_reasons[0], ERPS_SF_LINK);
    CHECK_EQ(n->wakeups, before + 1);
    struct pollfd fd = { .fd = erps_rt_fd(n->rt), .events = POLLIN };
    CHECK(fd.fd < 0 || poll(&fd, 1, 0) == 1);
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_LINK);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PROTECTION);
    nos_end(n);
}

/* Failures of ports without a ring come and go: they must not use up the places. */
TEST(rt_ports_without_a_ring_are_forgotten)
{
    erps_rt_opts_t o = { .max_ports = 2 };
    struct nos *n = nos_new(NULL, &o);
    for (uint32_t p = 20; p < 30; p++) {
        CHECK_EQ(erps_rt_sf(n->rt, p, true), ERPS_OK);
        CHECK_EQ(erps_rt_sf(n->rt, p, false), ERPS_OK);
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    }
    CHECK_EQ(erps_rt_sf(n->rt, 2, true), ERPS_OK); /* one that lasts is kept */
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[1], ERPS_SF_EXTERNAL);
    nos_end(n);
}

TEST(rt_resync_after_lost_events)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->link[1] = 0; /* nobody says so */
    nos_pass(n, ERPS_SEC(1));
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    erps_rt_resync(n->rt);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_LINK);

    /* the platform cannot tell either: ask again until it can, but not for ever */
    n->link[1] = -1;
    n->link[2] = 0;
    erps_rt_resync(n->rt);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_LINK); /* the last report counts */
    CHECK_EQ(status(n, "R1").sf_reasons[1], ERPS_SF_LINK);
    CHECK_EQ(erps_rt_next_deadline(n->rt) <= n->now + ERPS_MSEC(100), true);
    nos_pass(n, ERPS_MSEC(500));
    n->link[1] = n->link[2] = 1;
    nos_pass(n, ERPS_MSEC(100));
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    unsigned asks = n->link_asks;
    nos_pass(n, ERPS_SEC(20));
    CHECK_EQ(n->link_asks, asks);
    n->link[1] = -1;
    erps_rt_resync(n->rt);
    nos_pass(n, ERPS_SEC(20));
    CHECK_EQ(n->link_asks, asks + 2 * 51); /* at once, and 50 times more */
    erps_rt_stats_t s;
    CHECK_EQ(erps_rt_get_stats(n->rt, &s), ERPS_OK);
    CHECK_EQ(s.resyncs, 3);
    erps_rt_resync(NULL);
    nos_end(n);
}

/* ---- frames ----------------------------------------------------------------------------------------- */

TEST(rt_receives_frames)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    uint8_t frame[128];
    size_t len = raps_frame(frame, sizeof frame, 1, 100, ERPS_RAPS_SF, 9);
    CHECK_EQ(erps_rt_rx(n->rt, 1, frame, len), ERPS_OK);
    memset(frame, 0xFF, sizeof frame); /* it was copied */
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PENDING);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_PROTECTION);

    /* the same without the header, on the other port */
    len = raps_frame(frame, sizeof frame, 1, 100, ERPS_RAPS_SF, 9);
    erps_rx_meta_t meta;
    memset(&meta, 0, sizeof meta);
    memcpy(meta.dst, frame, 6);
    memcpy(meta.src, frame + 6, 6);
    meta.vid = 100;
    CHECK_EQ(erps_rt_rx_pdu(n->rt, 2, &meta, frame + 18, len - 18), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").counters.port[1].rx_raps[ERPS_MSG_SF], 1);
    meta.vid = 0; /* untagged: no ring listens there */
    CHECK_EQ(erps_rt_rx_pdu(n->rt, 2, &meta, frame + 18, len - 18), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").counters.port[1].rx_raps[ERPS_MSG_SF], 1);

    CHECK_EQ(erps_rt_rx(NULL, 1, frame, len), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_rx(n->rt, 1, NULL, len), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_rx_pdu(n->rt, 1, NULL, frame, len), ERPS_E_INVAL);
    nos_end(n);
}

static uint8_t padding; /* all octets after the message together */

static void look_at_padding(struct nos *n, uint32_t port, const uint8_t *frame, size_t len)
{
    (void)n;
    (void)port;
    CHECK_EQ(len, ERPS_FRAME_MIN_LEN);
    for (size_t i = 18 + 37; i < len; i++)
        padding |= frame[i];
}

/* A frame that ends before the message does is not a message with zeros at the end, which would be "no
 * request". A frame without its padding is a good one, but it needs padding again when it is forwarded. */
TEST(rt_frames_that_are_too_short)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    c.cfg.sw_raps_forwarding = true;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->now += ERPS_SEC(1); /* the burst of the start is over */
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    uint8_t frame[128];
    size_t len = raps_frame(frame, sizeof frame, 1, 100, ERPS_RAPS_SF, 9);
    memset(frame + len, 0xFF, sizeof frame - len);
    erps_rx_meta_t meta;
    memset(&meta, 0, sizeof meta);
    memcpy(meta.dst, frame, 6);
    memcpy(meta.src, frame + 6, 6);
    meta.vid = 100;
    const size_t pdu = 37, whole = 18 + pdu; /* with the end TLV */
    const unsigned before = n->txs;
    for (size_t l = 18 + ERPS_PDU_HDR_LEN; l < whole - 1u; l++)
        CHECK_EQ(erps_rt_rx(n->rt, 1, frame, l), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    erps_ring_status_t s = status(n, "R1");
    CHECK_EQ(s.counters.port[0].rx_raps[ERPS_MSG_NR], 0);
    CHECK_EQ(s.counters.port[0].rx_drop[ERPS_DROP_SHORT], whole - 1u - 18u - ERPS_PDU_HDR_LEN);
    CHECK_EQ(s.status.state, ERPS_STATE_PENDING);
    CHECK_EQ(n->txs, before);

    n->sent = look_at_padding;
    padding = 0;
    CHECK_EQ(erps_rt_rx(n->rt, 1, frame, whole), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    s = status(n, "R1");
    CHECK_EQ(s.counters.port[0].rx_raps[ERPS_MSG_SF], 1);
    CHECK_EQ(s.counters.port[0].sw_forwarded, 1);
    CHECK_EQ(padding, 0);

    /* Now the way is open. But what is cut off is not completed with zeros for the next node either. */
    for (size_t l = 18 + ERPS_PDU_HDR_LEN; l < whole - 1u; l++) {
        CHECK_EQ(erps_rt_rx(n->rt, 1, frame, l), ERPS_OK);
        CHECK_EQ(erps_rt_rx_pdu(n->rt, 1, &meta, frame + 18, l - 18u), ERPS_OK);
    }
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").counters.port[0].sw_forwarded, 1);
    nos_end(n);
}

TEST(rt_sorts_out_frames)
{
    struct nos *n = nos_new(NULL, NULL);
    uint8_t f[ERPS_PORT_NAME_MAX + 400];
    memset(f, 0, sizeof f);
    size_t len = raps_frame(f, sizeof f, 1, 100, ERPS_RAPS_NR, 9);
    for (size_t i = 0; i < 20; i++) /* too short to tell what it is */
        CHECK_EQ(erps_rt_rx(n->rt, 1, f, i), ERPS_E_DROPPED);
    CHECK_EQ(erps_rt_rx(n->rt, 1, f, 240), ERPS_OK);
    CHECK_EQ(erps_rt_rx(n->rt, 1, f, 241), ERPS_E_DROPPED);
    f[17] = 0x03; /* another EtherType */
    CHECK_EQ(erps_rt_rx(n->rt, 1, f, len), ERPS_E_DROPPED);
    f[17] = 0x02;
    f[19] = 3; /* a loopback message */
    CHECK_EQ(erps_rt_rx(n->rt, 1, f, len), ERPS_E_DROPPED);
    f[19] = 1; /* a CCM; a long one is cut */
    CHECK_EQ(erps_rt_rx(n->rt, 1, f, len), ERPS_OK);
    CHECK_EQ(erps_rt_rx(n->rt, 1, f, 400), ERPS_OK);
    erps_rx_meta_t meta;
    memset(&meta, 0, sizeof meta);
    CHECK_EQ(erps_rt_rx_pdu(n->rt, 1, &meta, f, 3), ERPS_E_DROPPED);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    erps_rt_stats_t s;
    CHECK_EQ(erps_rt_get_stats(n->rt, &s), ERPS_OK);
    CHECK_EQ(s.rx_raps, 1);
    CHECK_EQ(s.rx_ccm, 2);
    CHECK_EQ(s.rx_other, 23);
    CHECK_EQ(s.rx_too_long, 1);
    CHECK_EQ(s.raps_unmatched, 1);
    CHECK_EQ(s.ccm_unmatched, 2);
    CHECK_EQ(run(n, "clear erps counters"), ERPS_OK);
    CHECK_EQ(erps_rt_get_stats(n->rt, &s), ERPS_OK);
    CHECK_EQ(s.rx_raps + s.rx_ccm + s.rx_other + s.rx_too_long + s.raps_unmatched, 0);
    CHECK_EQ(erps_rt_get_stats(n->rt, NULL), ERPS_E_INVAL);
    nos_end(n);
}

/* A flood of R-APS fills its own queue only, and the numbers of the slots may wrap. */
TEST(rt_queue_full)
{
    erps_rt_opts_t o = { .rx_frames = 5 }; /* becomes 8 */
    struct nos *n = nos_new(NULL, &o);
    uint8_t raps[128], ccm[128];
    size_t len = raps_frame(raps, sizeof raps, 1, 100, ERPS_RAPS_NR, 9);
    memcpy(ccm, raps, sizeof ccm);
    ccm[19] = 1;
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 8; i++)
            CHECK_EQ(erps_rt_rx(n->rt, 1, raps, len), ERPS_OK);
        for (int i = 0; i < 2; i++)
            CHECK_EQ(erps_rt_rx(n->rt, 1, raps, len), ERPS_E_NOSPACE);
        CHECK_EQ(erps_rt_rx(n->rt, 1, ccm, len), ERPS_OK);
        CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    }
    erps_rt_stats_t s;
    CHECK_EQ(erps_rt_get_stats(n->rt, &s), ERPS_OK);
    CHECK_EQ(s.rx_raps, 24);
    CHECK_EQ(s.rx_raps_full, 6);
    CHECK_EQ(s.rx_raps_peak, 8);
    CHECK_EQ(s.rx_ccm, 3);
    CHECK_EQ(run(n, "show erps log"), ERPS_OK);
    CHECK(says(n, "receive queue full: 2 R-APS lost, 6 in all"));
    nos_end(n);
}

/* ---- calls inside platform functions ------------------------------------------------------------------- */

static struct {
    unsigned calls, read_ok, busy;
    bool enabled;
} inside;

static void call_everything(struct nos *n, const char *where, const erps_ring_t *ring)
{
    if (!n->rt)
        return;
    erps_ring_status_t s;
    erps_ring_config_t c;
    erps_rt_stats_t st;
    size_t count;
    const char *name = ring->config->cfg.name;
    inside.calls++;
    inside.read_ok += erps_rt_ring_status(n->rt, name, &s) == ERPS_OK &&
                      erps_rt_ring_get(n->rt, name, &c) == ERPS_OK &&
                      erps_rt_ring_list(n->rt, NULL, 0, &count) == ERPS_OK && count == 1 &&
                      erps_rt_get_stats(n->rt, &st) == ERPS_OK;
    if (strcmp(where, "notify") == 0)
        inside.enabled = s.enabled;
    c.enabled = false;
    inside.busy += erps_rt_ring_apply(n->rt, &c, 0, NULL, 0) == ERPS_E_BUSY &&
                   erps_rt_ring_delete(n->rt, name) == ERPS_E_BUSY &&
                   erps_rt_ring_command(n->rt, name, ERPS_CMD_CLEAR, ERPS_PORT_NONE, NULL) == ERPS_E_BUSY &&
                   erps_rt_exec(n->rt, "show erps", NULL, NULL) == ERPS_E_BUSY &&
                   erps_rt_process(n->rt) == ERPS_E_BUSY && erps_rt_destroy(n->rt) == ERPS_E_BUSY &&
                   erps_rt_start(n->rt) == ERPS_E_BUSY && erps_rt_run(n->rt) == ERPS_E_BUSY;
    /* events are always possible; they are looked at later */
    CHECK_EQ(erps_rt_link(n->rt, 30, true), ERPS_OK);
}

TEST(rt_calls_inside_platform_functions)
{
    struct nos *n = nos_new(NULL, NULL);
    memset(&inside, 0, sizeof inside);
    n->hook = call_everything;
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK(inside.enabled);
    CHECK_EQ(run(n, "erps ring R1 disable"), ERPS_OK);
    CHECK(inside.calls > 8);
    CHECK_EQ(inside.read_ok, inside.calls);
    CHECK_EQ(inside.busy, inside.calls);
    n->hook = NULL;
    nos_end(n);
}

/* ---- event loop of the host ------------------------------------------------------------------------------- */

TEST(rt_wakeup_once_per_round)
{
    erps_platform_t p = nos_platform();
    p.wakeup = count_wakeup;
    struct nos *n = nos_new(&p, NULL);
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    CHECK_EQ(n->wakeups, 0); /* the first round comes anyway */
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    CHECK_EQ(n->wakeups, 0); /* the ERPS thread itself */
    for (int i = 0; i < 5; i++)
        CHECK_EQ(erps_rt_link(n->rt, 1, i & 1), ERPS_OK);
    CHECK_EQ(n->wakeups, 1);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK); /* nothing new */
    CHECK_EQ(n->wakeups, 1);
    CHECK_EQ(erps_rt_link(n->rt, 1, true), ERPS_OK);
    CHECK_EQ(n->wakeups, 2);
    erps_rt_resync(n->rt);
    CHECK_EQ(n->wakeups, 2);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(erps_rt_process(NULL), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_next_deadline(NULL), ERPS_TIME_NEVER);
    nos_end(n);
}

/* A platform that reports a change from inside its functions must not keep the ERPS thread for ever. */
static void flap(struct nos *n, const char *where, const erps_ring_t *ring)
{
    (void)where, (void)ring;
    if (n->rt) {
        CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
        CHECK_EQ(erps_rt_link(n->rt, 1, true), ERPS_OK);
    }
}

TEST(rt_endless_link_changes_do_not_block)
{
    erps_platform_t p = nos_platform();
    p.wakeup = count_wakeup;
    erps_rt_opts_t o = { .max_ports = 2 };
    struct nos *n = nos_new(&p, &o);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    CHECK_EQ(apply(n, &c, 0), ERPS_OK);
    n->hook = flap;
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK); /* returns ... */
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK(n->wakeups >= 1);                    /* ... and wants to be called again */
    n->hook = NULL;
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], 0);
    nos_end(n);
}

/* ---- messages ----------------------------------------------------------------------------------------------- */

TEST(rt_platform_messages)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_rt_log(n->rt, ERPS_LOG_ERR, "R7", "the SDK is unhappy: 100%");
    erps_rt_log(n->rt, ERPS_LOG_INFO, NULL, "not at this level");
    erps_rt_log(n->rt, (erps_log_level_t)99, NULL, "no such level");
    erps_rt_log(n->rt, ERPS_LOG_ERR, NULL, NULL);
    erps_rt_log(NULL, ERPS_LOG_ERR, NULL, "x");
    CHECK_EQ(run(n, "show erps log"), ERPS_OK);
    CHECK(says(n, "error   platform R7: the SDK is unhappy: 100%\n"));
    CHECK(!says(n, "level"));
    char longer[600];
    memset(longer, 'x', sizeof longer);
    longer[sizeof longer - 1] = '\0';
    erps_rt_log(n->rt, ERPS_LOG_ERR, longer, longer);
    CHECK_EQ(run(n, "show erps log 1"), ERPS_OK);
    CHECK(n->out_len < 260);
    nos_end(n);
}
