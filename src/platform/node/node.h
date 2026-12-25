/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * erps-node: one ring node as a Linux process, for tests and demonstrations. No bridge, no root, unless a
 * port is a real interface.
 *
 *   node.c         options, platform table, commands, clock
 *   vswitch.c      the switch: ports, VLANs, MAC addresses, blocking
 *   link_udp.c     a link to another erps-node, frames in UDP datagrams
 *   link_packet.c  a network interface: a real switch, a virtual machine, a veth pair
 *   fake_asic.c    a switch chip that sends and checks CCM, with the faults that real ones have
 *   probe.c        numbered test frames: how long is traffic interrupted, does it loop
 *   capture.c      all frames of all ports into a file for Wireshark
 *
 * Everything runs in the ERPS thread, except the fake ASIC, which is a thread like the one of an SDK.
 */
#ifndef ERPS_NODE_H
#define ERPS_NODE_H

#include "erps/erps_rt.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>

#define NODE_PORTS 8u
#define NODE_FRAME 9220u /* longest frame, with its VLAN tag */
#define NODE_TICK ERPS_MSEC(100)

struct node;
struct node_port;

/* A kind of link. */
struct node_link {
    const char *prefix; /* "udp:" */
    /* @spec is what follows the prefix. Sets fd, and mac if it has one; also after an error, what is open is
     * closed by node.c. 0, or -1 with a reason in @err. */
    int (*open)(struct node_port *p, const char *spec, char *err, size_t errlen);
    int (*send)(struct node_port *p, const uint8_t *frame,
                size_t len); /* any thread; 0 or a negative errno */
    void (*read)(void *port, int fd, unsigned events);
    void (*cut)(struct node_port *p);                   /* p->cut has changed: tell the other side */
    void (*tick)(struct node_port *p, erps_time_t now); /* may be NULL */
};
extern const struct node_link node_link_udp, node_link_packet;

struct node_port {
    struct node *node;
    const struct node_link *link;
    char name[ERPS_NAME_MAX];
    uint8_t mac[6];
    unsigned number; /* handle for the runtime: 1, 2, ... */
    bool host;       /* not a ring port: forwards all VLANs, always */
    const char *spec;
    int fd;
    int ifindex, event_fd; /* packet */
    erps_time_t heard;     /* udp: last sign of life */
    bool peer_up;          /* udp: what it said */
    bool up;               /* as reported to the runtime */
    erps_vlans_t open;     /* VLANs that it forwards */
    /* also used by the thread of the ASIC */
    atomic_bool cut;              /* by command: the cable is pulled out */
    atomic_uint loss_rx, loss_tx; /* by command: percent of frames that vanish; the link stays up */
    atomic_ulong rx, tx, lost;    /* not "long long": 32-bit CPUs would need libatomic */
};

/* ---- vswitch.c ---- */
struct node_switch {
    struct {
        erps_time_t seen; /* 0: empty */
        uint16_t vid;
        uint8_t mac[6];
        uint8_t port;
    } fdb[4096];     /* one place for each address; a second one there replaces the first */
    unsigned budget; /* frames that may still be flooded in this tick */
    unsigned long long flooded, forwarded, blocked, dropped;
};
/* A frame has arrived on @p, or if NULL, comes from the node itself. */
void node_switch_rx(struct node *n, struct node_port *p, const uint8_t *frame, size_t len);
void node_switch_set(struct node_port *p, const erps_vlans_t *vlans, bool open);
void node_switch_flush(struct node *n, const struct node_port *p, const erps_vlans_t *vlans);
/* Every way out of the node ends here. Any thread. 0 or a negative errno. */
int node_port_send(struct node_port *p, const uint8_t *frame, size_t len);
/* Every way in begins here. */
void node_port_receive(struct node_port *p, const uint8_t *frame, size_t len);
/* The link has changed, or may have. */
void node_port_link(struct node_port *p, bool up);

/* ---- fake_asic.c ---- */
struct node_asic;
int node_asic_start(struct node *n); /* 0 or a negative errno */
void node_asic_stop(struct node *n);
void node_asic_rx(struct node *n, const struct node_port *p, const uint8_t *frame, size_t len);
int node_asic_create(void *node, const erps_cc_session_t *s);
void node_asic_delete(void *node, uint32_t id);
int node_asic_set_rdi(void *node, uint32_t id, bool rdi);
int node_asic_get(void *node, uint32_t id, unsigned *state);
erps_err_t node_asic_command(struct node *n, int argc, char **argv);
void node_asic_show(struct node *n, FILE *out, bool json);

/* ---- probe.c ---- */
#define NODE_PROBE_SOURCES 64u
#define NODE_PROBE_WINDOW 1024u
struct node_probe {
    int fd;       /* timer */
    uint16_t vid; /* 0: we do not send */
    unsigned interval_ms;
    uint32_t run; /* a random number: tells the others that a node has started again */
    uint32_t seq;
    unsigned long long sent; /* since "clear node" */
    unsigned n_sources;
    struct node_probe_source {
        uint8_t mac[6];
        uint16_t vid;
        uint32_t run;
        uint32_t next; /* expected */
        uint8_t seen[NODE_PROBE_WINDOW / 8u];
        erps_time_t last;
        unsigned long long received, lost, duplicates, late;
        uint32_t longest_lost;   /* frames in a row */
        erps_time_t longest_gap; /* and the time between the frames before and after */
    } source[NODE_PROBE_SOURCES];
};
int node_probe_open(struct node *n);
void node_probe_close(struct node *n);
void node_probe_rx(struct node *n, const uint8_t *frame, size_t len, uint16_t vid);
erps_err_t node_probe_send(struct node *n, unsigned vid, unsigned interval_ms); /* vid 0: stop */
void node_probe_show(struct node *n, FILE *out, bool json);

/* ---- capture.c ---- */
struct node_capture {
    FILE *file; /* NULL: off */
    pthread_mutex_t lock;
};
int node_capture_open(struct node *n, const char *path); /* 0 or a negative errno */
void node_capture_frame(const struct node_port *p, const uint8_t *frame, size_t len, bool sent);
void node_capture_close(struct node *n);

/* ---- node.c ---- */
struct node {
    erps_rt_t *rt;
    uint8_t mac[6];
    unsigned n_ports;
    struct node_port port[NODE_PORTS];
    bool hw_raps; /* the switch forwards R-APS itself and gives a copy to the library */
    bool has_asic;
    int tick_fd;
    erps_time_t late_max; /* the longest time for which the computer did not let the node run */
    struct node_switch sw;
    struct node_asic *asic; /* NULL: not started */
    struct node_probe probe;
    struct node_capture capture;
};
int node_main(int argc, char **argv);
struct node_port *node_port(struct node *n, uint32_t number); /* NULL if there is none */
erps_time_t node_now(void);
void node_late(struct node *n, int fd, uint64_t times); /* after read() of a timer */
void node_log(struct node *n, erps_log_level_t level, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
bool node_parse_number(const char *s, unsigned long max, unsigned long *out);

/* VLAN of a frame, 0 without a tag; *type is what comes after the tag. The frame has at least 18 octets. */
static inline uint16_t node_frame_vlan(const uint8_t *f, unsigned *type, size_t *header)
{
    bool tagged = f[12] == 0x81u && f[13] == 0u;
    *header = tagged ? 18u : 14u;
    *type = tagged ? ((unsigned)f[16] << 8) | f[17] : ((unsigned)f[12] << 8) | f[13];
    return tagged ? (uint16_t)(((f[14] & 0x0Fu) << 8) | f[15]) : 0u;
}

#endif
