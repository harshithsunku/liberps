/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* The program and the commands of docs/SEVEN-STEPS.md, which run.sh takes out of it. The imaginary SDK of the
 * page is here the one of examples/nos: its switch 1 runs the program, switches 2 and 3 run the platform of
 * the examples. */
#include "steps-program.h"

#include "nos_platform.h"

#include <stdlib.h>
#include <time.h>

/* ---- the SDK of the page ---------------------------------------------------------------------- */

static mock_switch_t *sw;
static void (*packet_callback)(uint32_t port, const uint8_t *frame, size_t len);
static void (*link_callback)(uint32_t port, bool up);

int sdk_packet_tx(uint32_t port, const uint8_t *frame, size_t len)
{
    return mock_packet_tx(sw, (int)port, frame, len);
}
int sdk_vlan_port_forward(unsigned vlan, uint32_t port, bool forward)
{
    return mock_vlan_forward(sw, (int)port, vlan, forward);
}
int sdk_fdb_flush(uint32_t port_a, uint32_t port_b, const erps_vlans_t *vlans)
{
    int rc = 0;
    for (unsigned vlan = 1; vlan <= 4094; vlan++)
        if (erps_vlans_has(vlans, vlan))
            rc |= mock_fdb_flush(sw, (int)port_a, vlan) | mock_fdb_flush(sw, (int)port_b, vlan);
    return rc;
}
int sdk_port_by_name(const char *name, uint32_t *port)
{
    int n = mock_port_by_name(sw, name);
    *port = (uint32_t)n;
    return n < 0 ? n : 0;
}
int sdk_port_mac(uint32_t port, uint8_t mac[6])
{
    mock_base_mac(sw, mac);
    mac[4] = (uint8_t)port;
    return 0;
}
int sdk_port_is_up(uint32_t port)
{
    return mock_port_is_up(sw, (int)port);
}
int sdk_base_mac(uint8_t mac[6])
{
    mock_base_mac(sw, mac);
    return 0;
}

static void packet(void *ctx, int port, const uint8_t *frame, size_t len)
{
    (void)ctx;
    packet_callback((uint32_t)port, frame, len);
}
static void link_change(void *ctx, int port, bool up)
{
    (void)ctx;
    link_callback((uint32_t)port, up);
}
static void oam(void *ctx, uint32_t cookie, unsigned defects)
{
    (void)ctx, (void)cookie, (void)defects;
}
int sdk_register(void (*on_rx)(uint32_t, const uint8_t *, size_t), void (*on_change)(uint32_t, bool))
{
    static const mock_callbacks_t callbacks = { packet, link_change, oam };
    packet_callback = on_rx;
    link_callback = on_change;
    mock_register(sw, &callbacks, NULL);
    return 0;
}
void sdk_unregister(void)
{
    mock_unregister(sw);
}

/* ---- what the page says ----------------------------------------------------------------------- */

static int failures;
static void expect(bool ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

static void collect(void *ctx, const char *text)
{
    char *all = (char *)ctx;
    (void)strncat(all, text, 4000 - strlen(all));
}

static bool shows(erps_rt_t *runtime, const char *line, const char *what)
{
    char all[4096] = "";
    return erps_rt_exec(runtime, line, collect, all) == ERPS_OK && strstr(all, what) != NULL;
}

/* Wait at most 10 s, longer than the page says, until all three rings are in this state. Then the first two
 * and the last two switches reach each other, and no frame runs in circles. */
static bool all_in(erps_rt_t *const node[3], mock_switch_t *const s[3], const char *state)
{
    for (int i = 0; i < 1000; i++) {
        const struct timespec nap = { 0, 10000000 };
        if (shows(node[0], "show erps", state) && shows(node[1], "show erps", state) &&
            shows(node[2], "show erps", state) && mock_reaches(s[0], s[1], 15) &&
            mock_reaches(s[1], s[2], 15) && !mock_loops(s[0], 15))
            return true;
        (void)nanosleep(&nap, NULL);
    }
    return false;
}

int main(void)
{
    static const char *const lines[3][8] = {
#include "steps-commands.h"
    };
    static const char *const checks[] = {
#include "steps-checks.h"
    };
    mock_switch_t *s[3];
    struct nos other[3] = { { NULL, NULL } };
    erps_rt_t *node[3];

    /* step 5: one switch, one cable */
    sw = mock_switch_new(9, false);
    mock_cable(sw, 1, sw, 2);
    expect(my_erps_self_test("eth1", "eth2") == 0, "the self-test passes");
    mock_switch_free(sw);

    /* step 6: three switches */
    for (unsigned i = 0; i < 3; i++)
        s[i] = mock_switch_new(i + 1, false);
    for (int i = 0; i < 3; i++)
        mock_cable(s[i], 2, s[(i + 1) % 3], 1);
    mock_cable_pull(s[2], 2); /* the last cable comes later */
    sw = s[0];
    if (my_erps_start() != 0)
        return 1;
    node[0] = rt;
    for (int i = 1; i < 3; i++) {
        other[i].sw = s[i];
        if (erps_rt_create(&nos_platform, &other[i], NULL, &node[i]) != ERPS_OK ||
            erps_rt_start(node[i]) != ERPS_OK)
            return 1;
    }
    for (int i = 0; i < 3; i++)
        for (int k = 0; lines[i][k]; k++)
            if (!(i == 0 ? my_cli_line(lines[i][k])
                         : erps_rt_exec(node[i], lines[i][k], print, NULL) == ERPS_OK))
                expect(false, lines[i][k]);
    expect(all_in(node, s, "Protection"), "without the last cable: Protection");
    mock_cable_plug(s[2], 2);
    expect(all_in(node, s, "Pending"), "with it: Pending");
    expect(my_cli_line("erps ring R1 clear"), "clear at the owner");
    expect(all_in(node, s, "Idle"), "the ring is in Idle");
    expect(shows(node[0], "show erps", "eth1:B             eth2:F"), "the owner blocks eth1");
    (void)my_cli_line("show erps");
    expect(shows(node[1], "show erps", "eth1:F             eth2:F"), "switch 2 blocks nothing");
    expect(shows(node[2], "show erps", "eth1:F             eth2:B"), "switch 3 blocks eth2");

    /* step 7: a cable breaks, and is repaired */
    mock_cable_pull(s[0], 2);
    expect(all_in(node, s, "Protection"), "a cable is pulled: Protection, and the traffic goes on");
    mock_cable_plug(s[0], 2);
    expect(all_in(node, s, "Pending"), "plugged in again: Pending");
    for (size_t i = 0; i < sizeof checks / sizeof checks[0]; i++)
        expect(my_cli_line(checks[i]) || strstr(checks[i], "continuity-check"), checks[i]);

    my_erps_stop();
    for (int i = 1; i < 3; i++)
        (void)erps_rt_destroy(node[i]);
    for (int i = 0; i < 3; i++)
        mock_switch_free(s[i]);
    return failures ? 1 : 0;
}
