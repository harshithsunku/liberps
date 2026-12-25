/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* A packet socket on one interface: whole Ethernet frames without FCS, with the VLAN tag in its place. Used
 * by erpsd and erps-node. */
#ifndef ERPS_LINUX_PACKET_H
#define ERPS_LINUX_PACKET_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct sock_filter;

/* A BPF program sees the frame without its outermost VLAN tag; NULL: all frames. Returns the descriptor,
 * non-blocking, or a negative errno. It receives what arrives, not what this host sends. */
int lnx_packet_open(int ifindex, struct sock_filter *filter, size_t instructions);
int lnx_packet_filter(int fd, struct sock_filter *filter, size_t instructions);
/* Read one frame: its length, 0 if it was none for us, or a negative errno: -EAGAIN if there is none. */
ssize_t lnx_packet_read(int fd, uint8_t *frame, size_t size);
/* 0 or a negative errno. */
int lnx_packet_send(int fd, int ifindex, const uint8_t *frame, size_t len);

#endif
