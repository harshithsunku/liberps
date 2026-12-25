/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The SDK of a switch that does not exist, so that the examples run on any computer. It stands for the
 * vendor SDK or hardware abstraction layer of your NOS: not to be copied.
 *
 * Like a real one it calls back from a thread of its own.
 */
#ifndef MOCK_SDK_H
#define MOCK_SDK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mock_switch mock_switch_t;

/* Defects of a continuity check session. */
#define MOCK_OAM_LOSS 1u /* no CCM from the peer */
#define MOCK_OAM_RDI 2u  /* the peer says that it gets none */

typedef struct {
    void (*rx)(void *ctx, int port, const uint8_t *frame, size_t len); /* copied to the CPU */
    void (*link)(void *ctx, int port, bool up);
    void (*oam)(void *ctx, uint32_t cookie, unsigned defects); /* also when all is well for the first time */
} mock_callbacks_t;

typedef struct {
    uint32_t cookie;
    int port;
    uint8_t level, meg_id[48];
    uint16_t local_mep, remote_mep;
    unsigned interval_us;
    uint8_t interval_code; /* as in the CCM */
    uint8_t src_mac[6], dst_mac[6];
} mock_oam_params_t;

/* A switch with ports 1, 2, ... */
mock_switch_t *mock_switch_new(unsigned number, bool has_oam);
void mock_switch_free(mock_switch_t *sw);
/* When mock_unregister() returns, no callback runs any more. */
void mock_register(mock_switch_t *sw, const mock_callbacks_t *callbacks, void *ctx);
void mock_unregister(mock_switch_t *sw);
void mock_base_mac(const mock_switch_t *sw, uint8_t mac[6]);

int mock_port_by_name(const mock_switch_t *sw, const char *name); /* "eth1" is 1; negative: there is none */
bool mock_port_is_up(mock_switch_t *sw, int port);
int mock_packet_tx(mock_switch_t *sw, int port, const uint8_t *frame, size_t len);
int mock_vlan_forward(mock_switch_t *sw, int port, unsigned vlan, bool forward);
int mock_fdb_flush(mock_switch_t *sw, int port, unsigned vlan);

int mock_oam_create(mock_switch_t *sw, const mock_oam_params_t *params);
int mock_oam_delete(mock_switch_t *sw, uint32_t cookie);
int mock_oam_set_rdi(mock_switch_t *sw, uint32_t cookie, bool rdi);
int mock_oam_get(mock_switch_t *sw, uint32_t cookie, unsigned *defects, bool *peer_seen);

/* The world around it. */
void mock_cable(mock_switch_t *a, int port_a, mock_switch_t *b, int port_b);
void mock_cable_pull(mock_switch_t *sw, int port); /* both ends lose their link */
void mock_cable_plug(mock_switch_t *sw, int port);
void mock_cable_silent(mock_switch_t *sw, int port, bool silent); /* frames are lost, the link stays up */
/* Can a frame in this VLAN get from one switch to the other over ports 1 and 2? And round in circles? */
bool mock_reaches(mock_switch_t *from, mock_switch_t *to, unsigned vlan);
bool mock_loops(mock_switch_t *sw, unsigned vlan);

#ifdef __cplusplus
}
#endif

#endif
