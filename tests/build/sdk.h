/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* The imaginary switch SDK of the guides in docs/, so that run.sh can compile the code they show. */
#ifndef SDK_H
#define SDK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <erps/erps_rt.h>

int sdk_packet_tx(uint32_t port, const uint8_t *frame, size_t len);
int sdk_vlan_port_forward(unsigned vlan, uint32_t port, bool forward);
int sdk_fdb_flush(uint32_t port_a, uint32_t port_b, const erps_vlans_t *vlans);
int sdk_port_by_name(const char *name, uint32_t *port);
int sdk_port_mac(uint32_t port, uint8_t mac[6]);
int sdk_port_is_up(uint32_t port);
int sdk_base_mac(uint8_t mac[6]);
int sdk_register(void (*packet)(uint32_t port, const uint8_t *frame, size_t len),
                 void (*link)(uint32_t port, bool up));
void sdk_unregister(void);

/* Continuity check in hardware: docs/OFFLOAD.md */
typedef int sdk_oam_id_t;
typedef struct {
    sdk_oam_id_t group;
    uint16_t mep_id;
    uint8_t level;
    uint32_t port;
    uint16_t vlan;
    uint8_t priority;
    unsigned ccm_period_ms;
    uint8_t src_mac[6], dst_mac[6];
    bool is_remote;
    sdk_oam_id_t local; /* of a remote one: the endpoint that watches it */
} sdk_oam_endpoint_t;
int sdk_oam_group_create(const uint8_t *name, size_t len, sdk_oam_id_t *group);
int sdk_oam_endpoint_create(const sdk_oam_endpoint_t *endpoint, sdk_oam_id_t *id);

/* What the reader has already. */
struct my_session {
    uint32_t id;
    sdk_oam_id_t group, local, remote;
};
struct my_session *my_session_add(void *ctx, uint32_t id);
void my_session_remove(void *ctx, uint32_t id);
uint16_t my_port_vlan(uint32_t port);

#endif
