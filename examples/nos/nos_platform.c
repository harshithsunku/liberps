/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a NOS writes to connect liberps: the functions that program its switch, a table of them, and the
 * callbacks of its SDK. Copy this file and replace the mock_ calls by those of your SDK.
 *
 * All functions below the line "called by liberps" run in the ERPS thread, one at a time, and the library
 * holds no lock meanwhile. The callbacks of the SDK run in its own thread.
 */
#include "nos_platform.h"

#include <stdio.h>
#include <string.h>

/* ---- called by the SDK, in its thread ------------------------------------------------------------------ */

static void on_packet(void *ctx, int port, const uint8_t *frame, size_t len)
{
    const struct nos *n = (const struct nos *)ctx;
    (void)erps_rt_rx(n->rt, (uint32_t)port, frame, len); /* takes what it needs; never waits */
}

static void on_link(void *ctx, int port, bool up)
{
    const struct nos *n = (const struct nos *)ctx;
    (void)erps_rt_link(n->rt, (uint32_t)port, up);
}

static unsigned to_erps(unsigned defects)
{
    return (defects & MOCK_OAM_LOSS ? ERPS_CC_LOC : 0u) | (defects & MOCK_OAM_RDI ? ERPS_CC_RDI : 0u);
}

static void on_oam(void *ctx, uint32_t cookie, unsigned defects)
{
    const struct nos *n = (const struct nos *)ctx;
    (void)erps_rt_cc_event(n->rt, cookie, to_erps(defects), ERPS_CC_ALL);
}

/* ---- called by liberps: required ----------------------------------------------------------------------- */

static int nos_tx(void *ctx, uint32_t port, const uint8_t *frame, size_t len)
{
    return mock_packet_tx(((struct nos *)ctx)->sw, (int)port, frame, len);
}

static int nos_set_port_state(void *ctx, const erps_ring_t *ring, uint32_t port, unsigned block)
{
    /* One call per VLAN. With many VLANs, reserve a spanning tree group in ring_up() and set its state. */
    int rc = 0;
    for (unsigned vlan = 1; vlan <= 4094 && rc == 0; vlan++)
        if (erps_vlans_has(&ring->config->vlans, vlan))
            rc = mock_vlan_forward(((struct nos *)ctx)->sw, (int)port, vlan, !(block & ERPS_BLOCK_TRAFFIC));
    return rc;
}

static int nos_flush_fdb(void *ctx, const erps_ring_t *ring)
{
    int rc = 0;
    for (unsigned vlan = 1; vlan <= 4094; vlan++)
        for (int p = 0; p < 2 && erps_vlans_has(&ring->config->vlans, vlan); p++)
            if (mock_fdb_flush(((struct nos *)ctx)->sw, (int)ring->config->cfg.port[p].handle, vlan) != 0)
                rc = -1;
    return rc;
}

/* ---- ports --------------------------------------------------------------------------------------------- */

static int nos_port_lookup(void *ctx, const char *name, uint32_t *port, uint8_t mac[6])
{
    const struct nos *n = (const struct nos *)ctx;
    int found = mock_port_by_name(n->sw, name);
    if (found < 0)
        return found;
    *port = (uint32_t)found;
    mock_base_mac(n->sw, mac);
    mac[4] = (uint8_t)found;
    return 0;
}

static int nos_port_link(void *ctx, uint32_t port)
{
    return mock_port_is_up(((struct nos *)ctx)->sw, (int)port);
}

static int nos_system_mac(void *ctx, uint8_t mac[6])
{
    mock_base_mac(((const struct nos *)ctx)->sw, mac);
    return 0;
}

/* ---- continuity check in hardware: leave these out if your switch cannot do it ------------------------- */

static int nos_cc_create(void *ctx, const erps_cc_session_t *s)
{
    mock_oam_params_t p = { 0 };
    if (s->vid != 0)
        return -1; /* this switch only knows CCM without a VLAN tag; "auto" then uses the library */
    p.cookie = s->id;
    p.port = (int)s->port;
    p.level = s->level;
    p.local_mep = s->mep;
    p.remote_mep = s->peer;
    p.interval_us = s->interval_us;
    p.interval_code = (uint8_t)s->interval;
    memcpy(p.meg_id, s->meg_id, sizeof p.meg_id);
    memcpy(p.src_mac, s->src_mac, 6);
    memcpy(p.dst_mac, s->dst_mac, 6);
    return mock_oam_create(((struct nos *)ctx)->sw, &p);
}

static void nos_cc_delete(void *ctx, uint32_t id)
{
    (void)mock_oam_delete(((struct nos *)ctx)->sw, id);
}

static int nos_cc_set_rdi(void *ctx, uint32_t id, bool rdi)
{
    return mock_oam_set_rdi(((struct nos *)ctx)->sw, id, rdi);
}

static int nos_cc_get(void *ctx, uint32_t id, unsigned *state)
{
    unsigned defects = 0;
    bool peer_seen = false;
    int rc = mock_oam_get(((struct nos *)ctx)->sw, id, &defects, &peer_seen);
    /* "no defect" means nothing before the first CCM has come */
    *state = peer_seen ? to_erps(defects) : ERPS_CC_PENDING;
    return rc;
}

/* ---- begin and end ------------------------------------------------------------------------------------- */

static int nos_open(void *ctx, erps_rt_t *rt)
{
    static const mock_callbacks_t callbacks = { on_packet, on_link, on_oam };
    struct nos *n = (struct nos *)ctx;
    n->rt = rt;
    mock_register(n->sw, &callbacks, n);
    return 0;
}

static void nos_close(void *ctx, erps_rt_t *rt)
{
    (void)rt;
    mock_unregister(((struct nos *)ctx)->sw); /* waits for a callback that runs */
}

/* A command of our own, next to those of the library. */
static erps_err_t nos_command(void *ctx, int n, char **words, erps_rt_out_fn out, void *out_ctx)
{
    struct nos *nos = (struct nos *)ctx;
    char line[64];
    if (strcmp(words[0], "help") == 0) { /* comes here too, for our part of the list */
        out(out_ctx, "show ports                                   link state of the ports\n");
        return ERPS_OK;
    }
    if (n != 2 || strcmp(words[0], "show") != 0 || strcmp(words[1], "ports") != 0)
        return ERPS_E_NOTFOUND;
    for (int port = 1; port <= 4; port++) {
        (void)snprintf(line, sizeof line, "eth%d %s\n", port, mock_port_is_up(nos->sw, port) ? "up" : "down");
        out(out_ctx, line);
    }
    return ERPS_OK;
}

/* ---- the table ----------------------------------------------------------------------------------------- */

const erps_platform_t nos_platform = {
    .abi = ERPS_PLATFORM_ABI,
    .flags = ERPS_PLATFORM_SW_RAPS_FORWARDING, /* this switch does not forward R-APS by itself */
    .tx = nos_tx,
    .set_port_state = nos_set_port_state,
    .flush_fdb = nos_flush_fdb,
    .port_lookup = nos_port_lookup,
    .port_link = nos_port_link,
    .system_mac = nos_system_mac,
    .cc_create = nos_cc_create,
    .cc_delete = nos_cc_delete,
    .cc_set_rdi = nos_cc_set_rdi,
    .cc_get = nos_cc_get,
    .open = nos_open,
    .close = nos_close,
    .command = nos_command,
};
