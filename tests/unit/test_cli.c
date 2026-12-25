/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* The commands: configuration, enable and disable, operator commands, show, debug, running-config. */
#include "nos.h"

static const char *const ring_r1 =
    "erps ring R1 ring-id 1 raps-vid 100 port0 eth1 port1 eth2 role owner rpl-port 1 "
    "protected-vlans 10-20";

static struct nos *with_r1(void)
{
    struct nos *n = nos_new(NULL, NULL);
    REQUIRE(run(n, ring_r1) == ERPS_OK);
    REQUIRE(run(n, "erps ring R1 enable") == ERPS_OK);
    return n;
}

TEST(cli_configure_enable_show)
{
    struct nos *n = nos_new(NULL, NULL);
    CHECK_EQ(run(n, "erps ring R1 ring-id 1 raps-vid 100 port0 eth1 port1 eth2"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R1 role owner rpl-port 1"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R1 timers wtr 1m guard 200ms holdoff 100ms"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R1 protected-vlans 10-20,30"), ERPS_OK);
    CHECK_EQ(n->ups, 0);
    CHECK_EQ(run(n, "erps ring R1 enable"), ERPS_OK);
    CHECK_EQ(n->ups, 1);
    CHECK(erps_vlans_has(&n->vlans, 15) && !erps_vlans_has(&n->vlans, 21) && erps_vlans_has(&n->vlans, 30));
    CHECK_EQ(nos_block(n, "R1", 2), BOTH_BLOCKED); /* the RPL */
    CHECK_EQ(nos_block(n, "R1", 1), 0);

    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "R1") && says(n, "Pending") && says(n, "eth2:B"));
    CHECK_EQ(run(n, "show erps ring R1 detail"), ERPS_OK);
    CHECK(says(n, "Role: rpl-owner, RPL port 1 (eth2)") && says(n, "WTR 1m00s"));
    CHECK_EQ(run(n, "show erps ring R1 json"), ERPS_OK);
    CHECK(n->out[0] == '{' && says(n, "\"state\":\"Pending\""));
    CHECK_EQ(run(n, "show erps summary json"), ERPS_OK);
    CHECK(says(n, "{\"rings\":[{\"name\":\"R1\""));

    /* operator commands */
    nos_pass(n, ERPS_SEC(1));
    CHECK_EQ(run(n, "erps ring R1 force-switch port 0"), ERPS_OK);
    CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_FORCED_SWITCH);
    CHECK_EQ(run(n, "erps ring R1 manual-switch port 1"), ERPS_E_REJECTED);
    CHECK(says(n, "% manual-switch rejected"));
    CHECK_EQ(run(n, "erps ring R1 clear"), ERPS_OK);

    /* live changes: timers yes, ring ID no */
    CHECK_EQ(run(n, "erps ring R1 timers wtr 2m"), ERPS_OK);
    CHECK_EQ(run(n, "show erps ring R1 config"), ERPS_OK);
    CHECK(says(n, "WTR 2m00s"));
    CHECK_EQ(run(n, "erps ring R1 ring-id 5"), ERPS_E_STATE);
    CHECK(says(n, "disable it first"));
    CHECK_EQ(run(n, "erps ring R1 timers wtr 13m"), ERPS_E_CONFIG);

    CHECK_EQ(run(n, "erps ring R1 disable"), ERPS_OK);
    CHECK_EQ(n->downs, 1);
    CHECK_EQ(nos_block(n, "R1", 1), BOTH_BLOCKED);
    CHECK_EQ(nos_block(n, "R1", 2), BOTH_BLOCKED);
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "Disabled"));
    CHECK_EQ(run(n, "no erps ring R1"), ERPS_OK);
    CHECK_EQ(run(n, "show erps ring R1"), ERPS_E_NOTFOUND);
    nos_end(n);
}

TEST(cli_errors)
{
    struct nos *n = nos_new(NULL, NULL);
    CHECK_EQ(run(n, "erps ring R1 ring-id 300"), ERPS_E_INVAL);
    CHECK(says(n, "1..239"));
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "no rings")); /* a line that fails leaves nothing behind */
    CHECK_EQ(run(n, "erps ring R1 raps-vid 10 wtr 5x"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "erps ring R1 raps-vid 10 frobnicate"), ERPS_E_INVAL);
    CHECK(says(n, "unknown keyword"));
    CHECK_EQ(run(n, "erps ring R1 raps-vid 10"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R1 enable"), ERPS_E_CONFIG); /* ports missing */
    CHECK(says(n, "port0 is not set"));
    CHECK_EQ(run(n, "erps ring R1 port0 eth1 port1 eth1 protected-vlans 4000"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R1 enable"), ERPS_E_CONFIG);
    CHECK(says(n, "same port"));
    CHECK_EQ(run(n, "erps ring R1 port1 eth2"), ERPS_OK);
    n->fail_up = true;
    CHECK_EQ(run(n, "erps ring R1 enable"), ERPS_E_PLATFORM);
    CHECK(says(n, "no free spanning tree group"));
    CHECK_EQ(n->downs, 0); /* ring_up() has cleaned up itself */
    n->ups = 0;
    CHECK_EQ(run(n, "erps ring R1 clear"), ERPS_E_STATE);
    CHECK_EQ(run(n, "frobnicate"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "# a comment"), ERPS_OK);
    CHECK_EQ(run(n, "   "), ERPS_OK);
    CHECK_EQ(run(n, "help"), ERPS_OK);
    CHECK(says(n, "force-switch"));
    nos_end(n);
}

/* Interfaces may come up after the configuration is read. */
TEST(cli_port_must_exist_when_enabled)
{
    struct nos *n = nos_new(NULL, NULL);
    CHECK_EQ(run(n, "erps ring R1 raps-vid 100 port0 eth1 port1 eth99 protected-vlans 10"), ERPS_OK);
    CHECK(says(n, "note: there is no port eth99"));
    CHECK_EQ(run(n, "erps ring R1 enable"), ERPS_E_NOTFOUND);
    CHECK(says(n, "there is no port eth99"));
    CHECK_EQ(run(n, "erps ring R1 port1 eth2"), ERPS_OK);
    CHECK(!says(n, "note"));
    CHECK_EQ(run(n, "erps ring R1 enable"), ERPS_OK);
    nos_end(n);
}

TEST(cli_running_config_round_trip)
{
    struct nos *n = nos_new(NULL, NULL);
    const char *script = "erps ring R1 ring-id 3 raps-vid 200 mel 5 port0 eth1 port1 eth2\n"
                         "erps ring R1 node-id 02:00:00:00:00:42\n"
                         "erps ring R1 role neighbour rpl-port 0\n"
                         "erps ring R1 timers wtr 7m guard 1s holdoff 300ms\n"
                         "erps ring R1 non-revertive\n"
                         "erps ring R1 protected-vlans 1-5,7,9-10\n"
                         "erps ring R1 sw-forwarding on\n"
                         "erps ring R1 shutdown-action keep\n"
                         "erps ring R1 enable\n"
                         "debug erps level info\n"
                         "debug erps timer\n"
                         "debug erps ring R1 level error\n"
                         "debug erps ring R1 fsm\n"
                         "no debug erps ring R1 timer\n"
                         "erps ring R2 rpl-port 1\n"
                         "erps ring R2 ring-id 4 raps-vid 201 port0 eth3 port1 eth4\r\n"
                         "erps ring R3 init-timer wtb pcp 5 fop-pm off fop-to on fop-timeout 30s "
                         "relaxed-timers on wtr 1h guard 5ms compat-version 1 shutdown-action forward"; /* no \n */
    int line = 7;
    CHECK_EQ(erps_rt_exec_script(n->rt, script, NULL, NULL, &line), ERPS_OK);
    CHECK_EQ(line, 0);
    CHECK_EQ(run(n, "show running-config erps"), ERPS_OK);
    CHECK(says(n, "erps ring R1 timers wtr 7m guard 1s holdoff 300ms\n"));
    CHECK(says(n, "erps ring R1 protected-vlans 1-5,7,9-10\n"));
    CHECK(says(n, "erps ring R1 shutdown-action keep\n"));
    CHECK(says(n, "erps ring R1 enable\n") && !says(n, "erps ring R2 enable"));
    CHECK(strncmp(n->out, "debug erps level info\ndebug erps timer\nerps ring R1 ", 52) == 0);
    CHECK(says(n, "debug erps ring R1 level error\ndebug erps ring R1 fsm\nno debug erps ring R1 timer\n"));
    CHECK(says(n, "erps ring R2 rpl-port 1\n"));
    CHECK(says(n, "wtr 1h guard 5ms"));

    /* the same commands in a new runtime give exactly the same configuration */
    struct nos *n2 = nos_new(NULL, NULL);
    CHECK_EQ(erps_rt_exec_script(n2->rt, n->out, NULL, NULL, NULL), ERPS_OK);
    static const char *const names[] = { "R1", "R2", "R3" };
    for (int i = 0; i < 3; i++) {
        erps_ring_config_t a, b;
        CHECK_EQ(erps_rt_ring_get(n->rt, names[i], &a), ERPS_OK);
        CHECK_EQ(erps_rt_ring_get(n2->rt, names[i], &b), ERPS_OK);
        CHECK_MEMEQ(&a, &b, sizeof a);
    }
    CHECK_EQ(run(n2, "show running-config erps"), ERPS_OK);
    CHECK_STREQ(n2->out, n->out);

    CHECK_EQ(run(n, "show running-config erps ring R2"), ERPS_OK);
    CHECK(strncmp(n->out, "erps ring R2 ring-id 4 ", 23) == 0 && !says(n, "R1") && !says(n, "R3"));
    CHECK_EQ(run(n, "show running-config erps ring R9"), ERPS_E_NOTFOUND);

    /* a script ends at the first error */
    CHECK_EQ(erps_rt_exec_script(n2->rt, "help\nerps ring X ring-id 999\nno erps ring R2\n", NULL, NULL, &line),
             ERPS_E_INVAL);
    CHECK_EQ(line, 2);
    CHECK_EQ(run(n2, "show erps ring R2"), ERPS_OK);
    nos_end(n);
    nos_end(n2);
}

TEST(cli_command_table)
{
    size_t count = 0;
    const erps_rt_cmd_t *t = erps_rt_commands(&count);
    CHECK(count >= 20);
    for (size_t i = 0; i < count; i++)
        CHECK(t[i].syntax && t[i].help && t[i].syntax[0] && t[i].help[0]);
    CHECK(erps_rt_commands(NULL) == t);
}

TEST(cli_views_and_misc_paths)
{
    struct nos *n = nos_new(NULL, NULL);
    CHECK_EQ(run(n, "erps ring R1 ring-id 2 raps-vid 300 port0 eth5 port1 eth6 node-id 02:00:00:00:00:09 "
                    "pcp 5 fop-pm off fop-to on fop-timeout 30s relaxed-timers on wtr 20s compat-version 1 "
                    "mel 3 role neighbor rpl-port port1 protected-vlans 7"),
             ERPS_OK);
    CHECK_EQ(run(n, "show erps ring R1"), ERPS_OK); /* disabled: shows the configuration */
    CHECK(says(n, "disabled") && says(n, "erps ring R1 mel 3") == false && says(n, "mel 3"));
    CHECK_EQ(run(n, "show erps ring R1 json"), ERPS_OK);
    CHECK(says(n, "\"enabled\":false"));
    CHECK_EQ(run(n, "erps ring R1 enable"), ERPS_OK);
    static const char *const views[] = { "status", "config", "counters", "history", "detail" };
    for (size_t i = 0; i < 5; i++) {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "show erps ring R1 %s", views[i]);
        CHECK_EQ(run(n, cmd), ERPS_OK);
        CHECK(n->out_len > 0);
    }
    CHECK_EQ(run(n, "show erps ring R1 bogus"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "show erps running-config"), ERPS_OK);
    CHECK(says(n, "pcp 5") && says(n, "fop-pm off") && says(n, "fop-to on") && says(n, "fop-timeout 30s") &&
          says(n, "compat-version 1") && says(n, "relaxed-timers on") && says(n, "role neighbour rpl-port 1"));
    CHECK_EQ(run(n, "show running-config"), ERPS_OK);
    CHECK_EQ(run(n, "show running-config foo"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "show bogus"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "show erps foo bar"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "show"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "clear erps ring R1 counters"), ERPS_OK);
    CHECK_EQ(run(n, "clear erps ring R9 counters"), ERPS_E_NOTFOUND);
    CHECK_EQ(run(n, "clear erps bogus"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "clear erps"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "erps ring R1 flush-event"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R1 force-switch"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "erps ring R1 force-switch 1"), ERPS_E_REJECTED); /* compat v1 */
    CHECK(says(n, "compatible-version 1"));
    CHECK_EQ(run(n, "erps ring R1 manual-switch 0"), ERPS_E_REJECTED);
    CHECK_EQ(run(n, "erps ring R1 non-revertive"), ERPS_OK); /* live */
    CHECK_EQ(run(n, "erps ring R1 port0 eth7"), ERPS_E_STATE);
    CHECK_EQ(run(n, "erps ring R1"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "erps ring R9 enable"), ERPS_E_NOTFOUND);
    CHECK_EQ(run(n, "erps ring R9 clear"), ERPS_E_NOTFOUND);
    CHECK_EQ(run(n, "no erps ring R9"), ERPS_E_NOTFOUND);
    CHECK_EQ(run(n, "no erps"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "erps ring R2 timers wtr 5"), ERPS_E_CONFIG); /* checked when it is entered */
    CHECK(says(n, "WTR"));
    CHECK_EQ(run(n, "show erps ring R1 detail"), ERPS_OK);
    CHECK_EQ(erps_rt_exec(n->rt, NULL, nos_print, n), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_exec(NULL, "help", nos_print, n), ERPS_E_INVAL);
    CHECK_EQ(erps_rt_exec_script(n->rt, NULL, nos_print, n, NULL), ERPS_E_INVAL);
    CHECK_EQ(run(n, "show version"), ERPS_OK);
    CHECK(says(n, erps_version()));
    nos_end(n);
}

TEST(cli_rejects_bad_values)
{
    static const char *const bad[] = {
        "node-id zz",          "node-id 1:2:3:4:5",      "node-id 1:2:3:4:5:6:7", "node-id 1:2:3:4:5-6",
        "node-id 123456789012", "role boss",             "sw-forwarding maybe",   "protected-vlans 5-2",
        "protected-vlans 0",   "protected-vlans 4095",   "protected-vlans 1,,2",  "protected-vlans 1-",
        "protected-vlans add", "protected-vlans add x",  "protected-vlans 1;2",   "raps-vid",
        "raps-vid 0",          "raps-vid 4095",          "raps-vid 1x",           "raps-vid -1",
        "raps-vid 99999999999999999999",                 "mel 8",                 "pcp 8",
        "compat-version 3",    "wtr 5000000000",         "wtr 2000h",             "wtr s",
        "wtr",                 "init-timer now",         "rpl-port 2",            "shutdown-action open",
        "port0 a\"b",          "fop-timeout 0ms",        "timers wtr 20m",        "guard 3s",
        "port0 a-name-that-is-longer-than-an-interface-name-can-be",
        "timers",              "timers mel 7",           "protected-vlans 1,",    "protected-vlans add 7,",
    };
    struct nos *n = nos_new(NULL, NULL);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char cmd[128];
        snprintf(cmd, sizeof cmd, "erps ring R2 ring-id 2 %s", bad[i]);
        erps_err_t rc = run(n, cmd);
        if (rc != ERPS_E_INVAL && rc != ERPS_E_CONFIG)
            th_fail(__FILE__, __LINE__, "accepted: %s", bad[i]);
        CHECK_EQ(n->out[0], '%');
        CHECK_EQ(run(n, "show erps ring R2"), ERPS_E_NOTFOUND);
    }
    CHECK_EQ(run(n, "erps ring THIS-NAME-IS-WAY-TOO-LONG-FOR-A-RING ring-id 1"), ERPS_E_INVAL);
    /* what is unusual but clear is accepted */
    CHECK_EQ(run(n, "erps ring R2 node-id 2-0-0-0-0-a protected-vlans none init-timer wtr fop-pm enable "
                    "role none rpl-port port0 wtr 60000"),
             ERPS_OK);
    CHECK_EQ(run(n, "show erps ring R2"), ERPS_OK);
    CHECK(says(n, "node-id 02:00:00:00:00:0a") && says(n, "wtr 1m"));
    CHECK_EQ(run(n, "erps ring R2 node-id auto"), ERPS_OK);
    CHECK_EQ(run(n, "show erps ring R2"), ERPS_OK);
    CHECK(!says(n, "node-id"));
    nos_end(n);
}

/* A NOS without port names: ports are numbers. */
TEST(cli_ports_are_numbers_without_a_lookup)
{
    erps_platform_t p = nos_platform();
    p.port_lookup = NULL;
    p.system_mac = NULL;
    struct nos *n = nos_new(&p, NULL);
    CHECK_EQ(run(n, "erps ring X raps-vid 10 port0 3 port1 eth1 protected-vlans 5"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring X enable"), ERPS_E_INVAL);
    CHECK(says(n, "port1 must be a number"));
    CHECK_EQ(run(n, "erps ring X port1 4294967296"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring X enable"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "erps ring X port1 4"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring X enable"), ERPS_E_CONFIG);
    CHECK(says(n, "node-id is not set"));
    CHECK_EQ(run(n, "erps ring X node-id 02:00:00:00:00:01"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring X enable"), ERPS_OK);
    CHECK_NE(nos_block(n, "X", 3), 99);
    CHECK_NE(nos_block(n, "X", 4), 99);
    nos_end(n);
}

/* review2-2: a fragmented VLAN set (every odd VID) must survive show running-config -> replay */
TEST(cli_running_config_long_vlan_list_round_trip)
{
    struct nos *n = nos_new(NULL, NULL), *n2 = nos_new(NULL, NULL);
    CHECK_EQ(run(n, "erps ring R1 ring-id 1 raps-vid 4094 port0 eth1 port1 eth2"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R1 protected-vlans 1-2"), ERPS_OK);
    for (unsigned v = 3; v <= 4093; v += 2) {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "erps ring R1 protected-vlans add %u", v);
        REQUIRE(run(n, cmd) == ERPS_OK);
    }
    CHECK_EQ(run(n, "erps ring R1 protected-vlans remove 2"), ERPS_OK);
    erps_ring_config_t a, b;
    REQUIRE(erps_rt_ring_get(n->rt, "R1", &a) == ERPS_OK);
    CHECK(erps_vlans_has(&a.vlans, 1) && !erps_vlans_has(&a.vlans, 2) && erps_vlans_has(&a.vlans, 4093));
    CHECK_EQ(run(n, "show running-config erps"), ERPS_OK);
    CHECK(!says(n, "...") && says(n, "protected-vlans add ")); /* split over several lines */
    CHECK_EQ(erps_rt_exec_script(n2->rt, n->out, NULL, NULL, NULL), ERPS_OK);
    REQUIRE(erps_rt_ring_get(n2->rt, "R1", &b) == ERPS_OK);
    CHECK_MEMEQ(&a, &b, sizeof a);
    CHECK_EQ(run(n2, "show running-config erps"), ERPS_OK);
    CHECK_STREQ(n2->out, n->out);
    nos_end(n);
    nos_end(n2);
}

TEST(cli_runs_without_an_output_function)
{
    static const char *const cmds[] = { "show erps", "show erps ring R1", "show erps ring R1 json",
                                        "show erps ring R1 detail", "show running-config erps",
                                        "show erps tech-support", "help" };
    struct nos *n = with_r1();
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        CHECK_EQ(erps_rt_exec(n->rt, cmds[i], NULL, NULL), ERPS_OK);
    CHECK_EQ(erps_rt_exec(n->rt, "nonsense", NULL, NULL), ERPS_E_INVAL);
    nos_end(n);
}

/* "erps ring R1 clear counters" is an easy slip for "clear erps ring R1 counters". It used to
 * drop the operator's forced switch. */
TEST(cli_rejects_extra_words)
{
    static const char *const bad[] = {
        "erps ring R1 clear counters",       "erps ring R1 force-switch port 1 now",
        "erps ring R1 force-switch 1 now",   "erps ring R1 manual-switch port 1 now",
        "erps ring R1 flush-event now",      "erps ring R1 disable now",
        "erps ring R1 enable now",           "show erps ring R1 status now",
        "show erps ring R1 status now json", "no erps ring R1 now",
        "clear erps ring R1 counters now",   "debug erps ring R1 level debug now",
        "show erps runtime now",             "show erps log 5 now",
        "show version now",                  "show debugging erps now",
        "no debug erps ring R1 all now",     "show erps tech-support json",
    };
    struct nos *n = with_r1();
    REQUIRE(run(n, "erps ring R1 force-switch port 0") == ERPS_OK);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK_EQ(run(n, bad[i]), ERPS_E_INVAL);
        CHECK(says(n, "usage"));
        CHECK_EQ(status(n, "R1").status.state, ERPS_STATE_FORCED_SWITCH);
    }
    nos_end(n);
}

/* Names end up in JSON, in log lines and in the control protocol. */
TEST(cli_rejects_unprintable_names)
{
    static const char *const bad[] = { "a\"b", "a\\b", "a'b", "a\001b", "a\177b", "a\303\251" };
    struct nos *n = nos_new(NULL, NULL);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char cmd[96];
        snprintf(cmd, sizeof cmd, "erps ring %s ring-id 1", bad[i]);
        CHECK_EQ(run(n, cmd), ERPS_E_INVAL);
        snprintf(cmd, sizeof cmd, "erps ring R1 port0 eth%s", bad[i]);
        CHECK_EQ(run(n, cmd), ERPS_E_INVAL);
    }
    CHECK_EQ(run(n, "show erps summary json"), ERPS_OK);
    CHECK(says(n, "\"rings\":[]"));
    nos_end(n);
}

/* The operator must hear about ports that may still forward after the ring was stopped. */
TEST(cli_disable_reports_unconfirmed_block)
{
    struct nos *n = with_r1();
    n->fail_state = true;
    CHECK_EQ(run(n, "erps ring R1 disable"), ERPS_E_PLATFORM);
    CHECK(says(n, "not confirm") && says(n, "loop"));
    CHECK_EQ(n->downs, 0); /* the switch must not release a port that may be open */
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "Disabled") && says(n, "R1 cannot end: ") && says(n, "loop"));
    CHECK_EQ(run(n, "show erps ring R1"), ERPS_OK);
    CHECK(says(n, "disabled, but it cannot end: "));
    CHECK_EQ(run(n, "show erps ring R1 json"), ERPS_OK);
    CHECK(says(n, "\"enabled\":false") && says(n, "loop"));
    CHECK_EQ(run(n, "erps ring R1 disable"), ERPS_E_PLATFORM); /* still so */
    n->fail_state = false;
    CHECK_EQ(run(n, "erps ring R1 disable"), ERPS_OK);
    CHECK_EQ(n->downs, 1);
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "Disabled") && !says(n, "cannot"));
    CHECK_EQ(run(n, "erps ring R1 disable"), ERPS_OK); /* nothing left to stop */
    CHECK_EQ(n->downs, 1);

    REQUIRE(run(n, "erps ring R1 enable") == ERPS_OK);
    n->fail_state = true;
    CHECK_EQ(run(n, "no erps ring R1"), ERPS_E_PLATFORM);
    CHECK(says(n, "not confirm"));
    CHECK_EQ(run(n, "no erps ring R1"), ERPS_OK); /* the second attempt deletes it */
    CHECK_EQ(n->downs, 2);
    CHECK_EQ(run(n, "show erps ring R1"), ERPS_E_NOTFOUND);
    nos_end(n);
}

/* Two rings on one port must not both control the same VLAN, or each other's R-APS VLAN. */
TEST(cli_rejects_vlan_conflicts_on_a_shared_port)
{
    static const struct {
        const char *second, *word;
    } bad[] = {
        { "raps-vid 101 port0 eth2 port1 eth3 protected-vlans 20-30", "20" },
        { "raps-vid 15 port0 eth2 port1 eth3 protected-vlans 30", "15" },
        { "raps-vid 101 port0 eth3 port1 eth1 protected-vlans 100", "100" },
        { "raps-vid 101 port0 eth3 port1 eth4 protected-vlans 101", "101" }, /* its own */
        { "raps-vid 101 port0 eth3 port1 eth4 protected-vlans none", "nothing to protect" },
    };
    struct nos *n = with_r1();
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char cmd[128];
        snprintf(cmd, sizeof cmd, "erps ring R2 ring-id 2 %s", bad[i].second);
        CHECK_EQ(run(n, cmd), ERPS_OK);
        CHECK_EQ(run(n, "erps ring R2 enable"), ERPS_E_CONFIG);
        CHECK(says(n, bad[i].word));
    }
    /* the same VLANs on other ports, or other VLANs on a shared port, are fine */
    CHECK_EQ(run(n, "erps ring R2 raps-vid 101 port0 eth3 port1 eth4 protected-vlans 10-20"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R2 enable"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R3 ring-id 3 raps-vid 102 port0 eth1 port1 eth2 protected-vlans 21-30"),
             ERPS_OK);
    CHECK_EQ(run(n, "erps ring R3 enable"), ERPS_OK);
    /* instances on the same physical ring need different R-APS VLANs, whatever the ring ID (10.1.1) */
    CHECK_EQ(run(n, "erps ring R4 ring-id 4 raps-vid 102 port0 eth2 port1 eth1 protected-vlans 31"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R4 enable"), ERPS_E_EXISTS);
    CHECK(says(n, "102") && says(n, "R3"));
    nos_end(n);
}

/* A wrong R-APS VLAN or ring ID on one side is the most common wiring mistake: show it. */
TEST(cli_shows_raps_that_matches_no_ring)
{
    struct nos *n = with_r1();
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(!says(n, "no ring here"));

    uint8_t frame[128];
    size_t len = raps_frame(frame, sizeof frame, 7, 101, ERPS_RAPS_NR, 9);
    CHECK_EQ(erps_rt_rx(n->rt, 2, frame, len), ERPS_OK);
    CHECK_EQ(erps_rt_rx(n->rt, 2, frame, len), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "2 R-APS frames") && says(n, "eth2") && says(n, "VLAN 101") && says(n, "ring ID 7"));
    CHECK_EQ(run(n, "show erps summary json"), ERPS_OK);
    CHECK(says(n, "\"unmatched_raps\":{\"count\":2,\"port\":\"eth2\",\"vid\":101,\"ring_id\":7}"));
    CHECK_EQ(run(n, "clear erps counters"), ERPS_OK);
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(!says(n, "no ring here"));
    nos_end(n);
}

/* An interface that was deleted and created again has a new handle. The conflict check must use what is
 * really running. */
TEST(cli_vlan_conflict_check_uses_the_running_config)
{
    struct nos *n = nos_new(NULL, NULL);
    REQUIRE(run(n, ring_r1) == ERPS_OK);
    n->handle_shift = 9; /* eth1 is port 10 now */
    REQUIRE(run(n, "erps ring R1 enable") == ERPS_OK);
    n->handle_shift = 0;
    CHECK_EQ(run(n, "erps ring R2 ring-id 2 raps-vid 101 port0 eth10 port1 eth3 protected-vlans 10"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R2 enable"), ERPS_E_CONFIG);
    CHECK(says(n, "VLAN 10 is already protected by ring R1"));
    CHECK_EQ(n->ups, 1);
    nos_end(n);
}

/* Messages repeat what was typed. A control character in them would break the framing of the control
 * socket, or act on the terminal of the operator. */
TEST(cli_rejects_control_characters)
{
    static const char *const bad[] = { "show erps ring bad\036name", "un\033[2Jknown", "show \177",
                                       "erps ring R1 role \0369" };
    struct nos *n = nos_new(NULL, NULL);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK_EQ(run(n, bad[i]), ERPS_E_INVAL);
        for (const char *p = n->out; *p; p++)
            CHECK(*p == '\n' || (*p >= ' ' && *p <= '~'));
    }
    CHECK_EQ(run(n, "# any text in a comment: \303\251"), ERPS_OK);
    CHECK_EQ(run(n, "\tshow erps\r"), ERPS_OK);
    CHECK_EQ(run(n, "help me"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "show erps running-config json"), ERPS_E_INVAL);
    nos_end(n);
}

/* What a user types is quoted in the log: it must not forge a line there or control a terminal. */
TEST(cli_log_text_is_printable)
{
    struct nos *n = nos_new(NULL, NULL);
    CHECK_EQ(run(n, "debug erps level info"), ERPS_OK);
    CHECK_EQ(run(n, "erps\033[2J x\r"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "bad\1 word"), ERPS_E_INVAL);
    erps_rt_log(n->rt, ERPS_LOG_WARN, "no\nname", "line one\nline two \xff");
    CHECK_EQ(run(n, "show erps log"), ERPS_OK);
    CHECK(strstr(n->out, "command 'erps?[2J x"));
    CHECK(strstr(n->out, "line one?line two ?"));
    CHECK(!strstr(n->out, "no?name"));
    for (const char *p = n->out; *p; p++)
        CHECK(*p == '\n' || (*p >= ' ' && *p <= '~'));
    nos_end(n);
}

TEST(cli_line_limits)
{
    struct nos *n = nos_new(NULL, NULL);
    char line[2300];
    memset(line, ' ', sizeof line);
    memcpy(line + 2030, "help", 5);
    CHECK_EQ(run(n, line), ERPS_OK);
    memset(line, 'x', 2048);
    line[2048] = '\0';
    CHECK_EQ(run(n, line), ERPS_E_INVAL);
    CHECK(says(n, "too long"));
    for (int i = 0; i < 100; i += 2)
        memcpy(line + i, "a ", 3);
    CHECK_EQ(run(n, line), ERPS_E_INVAL);
    CHECK(says(n, "too many words"));
    nos_end(n);
}

TEST(cli_debug_levels_and_categories)
{
    struct nos *n = with_r1();
    CHECK_EQ(run(n, "show debugging erps"), ERPS_OK);
    CHECK(says(n, "(runtime)") && says(n, "R1               notice   -"));
    CHECK_EQ(run(n, "debug erps ring R1 level debug"), ERPS_OK);
    CHECK_EQ(run(n, "debug erps ring R1 rx"), ERPS_OK);
    CHECK_EQ(run(n, "debug erps ring R1 fsm"), ERPS_OK);
    CHECK_EQ(run(n, "show debugging"), ERPS_OK);
    CHECK(says(n, "R1               debug    fsm rx") && says(n, "(runtime)        notice   -"));
    CHECK_EQ(run(n, "no debug erps ring R1 rx"), ERPS_OK);
    CHECK_EQ(run(n, "show debugging erps"), ERPS_OK);
    CHECK(says(n, "debug    fsm\n"));
    CHECK_EQ(run(n, "no debug erps"), ERPS_OK);
    CHECK_EQ(run(n, "debug erps level warn"), ERPS_OK); /* all rings, and those to come */
    CHECK_EQ(run(n, "erps ring R2 ring-id 2"), ERPS_OK);
    CHECK_EQ(run(n, "show debugging erps"), ERPS_OK);
    CHECK(says(n, "(runtime)        warning  -") && says(n, "R1               warning  -") &&
          says(n, "R2               warning  -"));
    CHECK_EQ(run(n, "debug erps all"), ERPS_OK);
    CHECK_EQ(run(n, "show debugging erps"), ERPS_OK);
    CHECK(says(n, "fsm") && says(n, "platform") && says(n, "cli"));

    /* a live change of something else keeps them */
    CHECK_EQ(run(n, "erps ring R1 wtr 3m"), ERPS_OK);
    erps_ring_config_t c;
    CHECK_EQ(erps_rt_ring_get(n->rt, "R1", &c), ERPS_OK);
    CHECK_EQ(c.cfg.debug, ERPS_CAT_ALL);
    CHECK_EQ(c.cfg.log_level, ERPS_LOG_WARN);

    CHECK_EQ(run(n, "debug erps level loud"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "debug erps"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "debug erps nothing"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "no debug erps level debug"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "debug erps ring R9 level info"), ERPS_E_NOTFOUND);
    nos_end(n);
}

TEST(cli_log_and_runtime)
{
    erps_rt_opts_t opts = { .log_entries = 8 };
    struct nos *n = nos_new(NULL, &opts);
    CHECK_EQ(run(n, "show erps log"), ERPS_OK);
    CHECK_EQ(n->out_len, 0);
    CHECK_EQ(run(n, "debug erps level info"), ERPS_OK);
    REQUIRE(run(n, ring_r1) == ERPS_OK);
    REQUIRE(run(n, "erps ring R1 enable") == ERPS_OK);
    CHECK_EQ(run(n, "erps ring R1 frob"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "show erps log 1"), ERPS_OK);
    CHECK(says(n, "command 'erps ring ...' failed") && strchr(n->out, '\n')[1] == '\0');
    for (int i = 0; i < 20; i++)
        CHECK_EQ(run(n, "nonsense"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "show erps log"), ERPS_OK);
    int lines = 0;
    for (const char *p = n->out; *p; p++)
        lines += *p == '\n';
    CHECK_EQ(lines, 8);
    CHECK_EQ(run(n, "show erps log 0"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "clear erps log"), ERPS_OK);
    CHECK_EQ(run(n, "show erps log"), ERPS_OK);
    CHECK_EQ(n->out_len, 0);

    CHECK_EQ(run(n, "show erps runtime"), ERPS_OK);
    CHECK(says(n, "R-APS received"));
    CHECK_EQ(run(n, "show erps runtime json"), ERPS_OK);
    CHECK(says(n, "{\"rx_raps\":0,") && says(n, "\"call_max_name\":\"\"}"));
    CHECK_EQ(run(n, "show erps tech-support"), ERPS_OK);
    CHECK(says(n, "==== running-config\ndebug erps level info\nerps ring R1") && says(n, "==== ring R1\n") && says(n, "==== end\n"));

    CHECK_EQ(run(n, "show erps ring R1 history"), ERPS_OK);
    CHECK(says(n, "#1 "));
    CHECK_EQ(run(n, "clear erps ring R1 history"), ERPS_OK);
    CHECK_EQ(run(n, "show erps ring R1 history"), ERPS_OK);
    CHECK(!says(n, "#1 "));
    nos_end(n);
}

TEST(cli_restart)
{
    struct nos *n = with_r1();
    CHECK_EQ(run(n, "erps ring R1 restart"), ERPS_OK);
    CHECK_EQ(n->ups, 2);
    CHECK_EQ(n->downs, 1);
    CHECK_EQ(status(n, "R1").enabled, true);
    CHECK_EQ(run(n, "erps ring R1 restart now"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "erps ring R9 restart"), ERPS_E_NOTFOUND);
    CHECK_EQ(run(n, "erps ring R1 disable"), ERPS_OK);
    CHECK_EQ(run(n, "erps ring R1 restart"), ERPS_E_STATE);
    nos_end(n);
}

/* "B" alone would say that the port is blocked, but the switch has not done it. */
TEST(cli_shows_unconfirmed_ports)
{
    struct nos *n = with_r1();
    n->fail_state = true;
    CHECK_EQ(run(n, "erps ring R1 force-switch port 0"), ERPS_OK);
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "eth1:B? ") && says(n, "eth2:F? "));
    CHECK_EQ(run(n, "show erps json"), ERPS_OK);
    CHECK(says(n, "{\"name\":\"eth1\",\"blocked\":true,\"hw_pending\":true,"));
    n->fail_state = false;
    nos_pass(n, ERPS_MSEC(100));
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "eth1:B ") && says(n, "eth2:F "));
    nos_end(n);
}

/* A ring that was configured through the C functions with handles only. */
TEST(cli_shows_ports_without_a_name)
{
    erps_platform_t p = nos_platform();
    p.port_lookup = NULL;
    struct nos *n = nos_new(&p, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    c.cfg.port[0].name[0] = c.cfg.port[1].name[0] = '\0';
    c.cfg.port[0].handle = 5;
    c.cfg.port[1].handle = 6;
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, " 5:B ") && says(n, " 6:F "));
    nos_end(n);
}

/* Why a port has failed is the first question of an operator. */
TEST(cli_shows_failed_ports)
{
    struct nos *n = with_r1();
    CHECK_EQ(erps_rt_link(n->rt, 1, false), ERPS_OK);
    CHECK_EQ(erps_rt_sf(n->rt, 1, true), ERPS_OK);
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "eth1:B!") && says(n, "eth2:F "));
    CHECK_EQ(run(n, "show erps json"), ERPS_OK);
    CHECK(says(n, "{\"name\":\"eth1\",\"blocked\":true,\"hw_pending\":false,\"signal_fail\":true}"));
    CHECK_EQ(run(n, "show erps ring R1"), ERPS_OK);
    CHECK(says(n, "Port 0 (eth1) has failed: link down, reported by the platform"));
    nos_end(n);
}

/* ---- commands of the platform ---- */

static erps_err_t own_command(void *ctx, int n, char **words, erps_rt_out_fn out, void *out_ctx)
{
    struct nos *nos = ctx;
    char text[128];
    if (strcmp(words[0], "help") == 0) {
        out(out_ctx, "  show sdk    the driver\n");
        return ERPS_OK;
    }
    if (n == 3 && strcmp(words[0], "show") == 0 && strcmp(words[1], "sdk") == 0) {
        snprintf(text, sizeof text, "sdk %s%%s: ", words[2]);
        out(out_ctx, text);
        for (int i = 0; i < 100; i++)
            out(out_ctx, "0123456789");
        out(out_ctx, "\n");
        /* events are allowed, changes are not */
        CHECK_EQ(erps_rt_link(nos->rt, 1, false), ERPS_OK);
        CHECK_EQ(erps_rt_exec(nos->rt, "erps ring R1 disable", NULL, NULL), ERPS_E_BUSY);
        return ERPS_OK;
    }
    return strcmp(words[0], "debug") == 0 ? ERPS_E_UNSUPPORTED : ERPS_E_NOTFOUND;
}

TEST(cli_commands_of_the_platform)
{
    erps_platform_t p = nos_platform();
    p.command = own_command;
    struct nos *n = nos_new(&p, NULL);
    REQUIRE(run(n, ring_r1) == ERPS_OK);
    REQUIRE(run(n, "erps ring R1 enable") == ERPS_OK);
    CHECK_EQ(run(n, "show sdk ports"), ERPS_OK);
    CHECK(says(n, "sdk ports%s: 0123456789012"));
    CHECK(says(n, "456789\n"));
    CHECK_EQ(erps_rt_process(n->rt), ERPS_OK);
    CHECK_EQ(status(n, "R1").sf_reasons[0], ERPS_SF_LINK);
    CHECK_EQ(run(n, "debug sdk on"), ERPS_E_UNSUPPORTED); /* its own error, and its own text */
    CHECK(!says(n, "%"));
    CHECK_EQ(run(n, "clear sdk"), ERPS_E_INVAL);
    CHECK(says(n, "% unknown command 'clear sdk' (try 'help')\n"));
    CHECK_EQ(run(n, "help"), ERPS_OK);
    CHECK(says(n, "show erps ring <name>") && says(n, "  show sdk    the driver\n"));
    /* what the library knows never gets there */
    CHECK_EQ(run(n, "show version"), ERPS_OK);
    CHECK(says(n, "liberps "));
    CHECK_EQ(run(n, "debug erps nonsense"), ERPS_E_INVAL);
    CHECK_EQ(run(n, "show"), ERPS_E_INVAL);
    CHECK(says(n, "usage: show erps"));
    nos_end(n);
}

/* A ring that could not start again is not a disabled one: the operator sees why, and a saved configuration
 * still enables it. */
TEST(cli_ring_that_cannot_run)
{
    struct nos *n = nos_new(NULL, NULL);
    erps_ring_config_t c = nos_ring("R1", 1, 2);
    REQUIRE(apply(n, &c, 0) == ERPS_OK);
    n->fail_up = true;
    CHECK_EQ(run(n, "erps ring R1 restart"), ERPS_E_PLATFORM);
    CHECK(says(n, "no free spanning tree group"));
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "Not running") && says(n, "R1 cannot run: no free spanning tree group; trying again"));
    CHECK_EQ(run(n, "show erps summary json"), ERPS_OK);
    CHECK(says(n, "\"enabled\":true,\"running\":false,\"reason\":\"no free spanning tree group\""));
    CHECK_EQ(run(n, "show erps ring R1"), ERPS_OK);
    CHECK(says(n, "enabled, but it cannot run: no free spanning tree group"));
    CHECK_EQ(run(n, "show erps ring R1 json"), ERPS_OK);
    CHECK(says(n, "\"running\":false,\"reason\":\"no free spanning tree group\""));
    CHECK_EQ(run(n, "show running-config erps"), ERPS_OK);
    CHECK(says(n, "erps ring R1 enable"));
    CHECK_EQ(run(n, "erps ring R1 force-switch port 0"), ERPS_E_STATE);
    CHECK(says(n, "cannot run: no free"));

    n->fail_up = false;
    CHECK_EQ(run(n, "erps ring R1 restart"), ERPS_OK);
    CHECK_EQ(run(n, "show erps summary json"), ERPS_OK);
    CHECK(says(n, "\"enabled\":true,\"running\":true,\"reason\":\"\""));

    n->fail_up = true;
    CHECK_EQ(run(n, "erps ring R1 restart"), ERPS_E_PLATFORM);
    CHECK_EQ(run(n, "erps ring R1 disable"), ERPS_OK);
    CHECK_EQ(run(n, "show erps"), ERPS_OK);
    CHECK(says(n, "Disabled") && !says(n, "cannot run"));
    CHECK_EQ(run(n, "erps ring R1 restart"), ERPS_E_STATE);
    CHECK(says(n, "not enabled"));
    n->ups = n->downs; /* a start that fails has nothing to end */
    nos_end(n);
}
