/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Test traffic: a node sends numbered broadcast frames in a VLAN, all nodes count what arrives. What is
 * missing shows how long the ring has interrupted the traffic; what comes twice shows a loop.
 *
 * Frame: broadcast, MAC of the node, VLAN tag, EtherType 0x88B5 (for local experiments), "ERPS", number, and
 * another number that is new whenever the node starts.
 */
#include "node.h"

#include <errno.h>
#include <string.h>
#include <sys/random.h>
#include <sys/timerfd.h>
#include <unistd.h>

#define PROBE_TYPE 0x88B5u

static const uint8_t mark[4] = { 'E', 'R', 'P', 'S' };

static void put32(uint8_t *to, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        to[i] = (uint8_t)(v >> (24 - 8 * i));
}

static uint32_t get32(const uint8_t *from)
{
    return (uint32_t)from[0] << 24 | (uint32_t)from[1] << 16 | (uint32_t)from[2] << 8 | from[3];
}

static void send_one(struct node *n)
{
    const struct node_probe *b = &n->probe;
    uint8_t f[64] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    memcpy(f + 6, n->mac, 6);
    f[12] = 0x81;
    f[14] = (uint8_t)(b->vid >> 8);
    f[15] = (uint8_t)b->vid;
    f[16] = (uint8_t)(PROBE_TYPE >> 8);
    f[17] = (uint8_t)PROBE_TYPE;
    memcpy(f + 18, mark, 4);
    put32(f + 22, b->seq);
    put32(f + 26, b->run);
    n->probe.seq++;
    n->probe.sent++;
    node_switch_rx(n, NULL, f, sizeof f);
}

static void on_timer(void *node, int fd, unsigned events)
{
    struct node *n = node;
    uint64_t due = 0;
    (void)events;
    if (read(fd, &due, sizeof due) != (ssize_t)sizeof due)
        return;
    node_late(n, fd, due);
    for (; due && n->probe.vid; due--)
        send_one(n);
}

int node_probe_open(struct node *n)
{
    if (getrandom(&n->probe.run, sizeof n->probe.run, 0) != (ssize_t)sizeof n->probe.run)
        return -errno;
    n->probe.fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (n->probe.fd < 0)
        return -errno;
    return erps_rt_fd_add(n->rt, n->probe.fd, ERPS_FD_READ, on_timer, n) == ERPS_OK ? 0 : -ENOMEM;
}

void node_probe_close(struct node *n)
{
    if (n->probe.fd < 0)
        return;
    (void)erps_rt_fd_del(n->rt, n->probe.fd);
    close(n->probe.fd);
    n->probe.fd = -1;
}

erps_err_t node_probe_send(struct node *n, unsigned vid, unsigned interval_ms)
{
    struct itimerspec t;
    memset(&t, 0, sizeof t);
    t.it_interval.tv_sec = (time_t)(interval_ms / 1000u);
    t.it_interval.tv_nsec = (long)(interval_ms % 1000u) * 1000000;
    t.it_value = t.it_interval;
    n->probe.vid = (uint16_t)vid;
    n->probe.interval_ms = interval_ms;
    return timerfd_settime(n->probe.fd, 0, &t, NULL) == 0 ? ERPS_OK : ERPS_E_PLATFORM;
}

/* The entry for a sender and VLAN; an empty one if it is new, NULL if there is no more room. */
static struct node_probe_source *source_of(struct node *n, const uint8_t *mac, uint16_t vid)
{
    struct node_probe *b = &n->probe;
    for (unsigned i = 0; i < b->n_sources; i++)
        if (b->source[i].vid == vid && memcmp(b->source[i].mac, mac, 6) == 0)
            return &b->source[i];
    if (b->n_sources == NODE_PROBE_SOURCES)
        return NULL;
    struct node_probe_source *s = &b->source[b->n_sources++];
    memset(s, 0, sizeof *s);
    memcpy(s->mac, mac, 6);
    s->vid = vid;
    return s;
}

static bool test_and_set(struct node_probe_source *s, uint32_t seq)
{
    uint8_t *octet = &s->seen[seq % NODE_PROBE_WINDOW / 8u], bit = (uint8_t)(1u << seq % 8u);
    bool was = *octet & bit;
    *octet |= bit;
    return was;
}

void node_probe_rx(struct node *n, const uint8_t *frame, size_t len, uint16_t vid)
{
    if (len < 30u || frame[16] != PROBE_TYPE >> 8 || frame[17] != (PROBE_TYPE & 0xFFu) ||
        memcmp(frame + 18, mark, 4) != 0)
        return;
    const uint32_t seq = get32(frame + 22), run = get32(frame + 26);
    struct node_probe_source *s = source_of(n, frame + 6, vid);
    if (!s)
        return;
    erps_time_t now = node_now();
    if (s->received == 0u || s->run != run) { /* it is new or has started again */
        s->run = run;
        s->next = seq;
        memset(s->seen, 0, sizeof s->seen);
    }
    int32_t ahead = (int32_t)(seq - s->next);
    if (ahead < 0) {
        /* A frame that is so old has made many rounds. */
        if (ahead < -(int32_t)NODE_PROBE_WINDOW || test_and_set(s, seq)) {
            s->duplicates++;
        } else {
            s->received++;
            s->late++;
            s->lost -= s->lost != 0u;
        }
        return;
    }
    if (ahead > 0) {
        s->lost += (unsigned)ahead;
        s->longest_lost = (uint32_t)ahead > s->longest_lost ? (uint32_t)ahead : s->longest_lost;
        s->longest_gap = now - s->last > s->longest_gap ? now - s->last : s->longest_gap;
    }
    /* the places of the numbers in between may still be marked from the last round */
    for (uint32_t i = 0; i < (uint32_t)ahead && i < NODE_PROBE_WINDOW; i++) {
        uint32_t skipped = seq - 1u - i;
        s->seen[skipped % NODE_PROBE_WINDOW / 8u] &= (uint8_t)~(1u << skipped % 8u);
    }
    s->seen[seq % NODE_PROBE_WINDOW / 8u] |= (uint8_t)(1u << seq % 8u);
    s->next = seq + 1u;
    s->received++;
    s->last = now;
}

void node_probe_show(struct node *n, FILE *out, bool json)
{
    const struct node_probe *b = &n->probe;
    erps_time_t now = node_now();
    if (json)
        fprintf(out, ",\"traffic\":{\"vlan\":%u,\"interval_ms\":%u,\"sent\":%llu,\"from\":[", b->vid,
                b->interval_ms, b->sent);
    else if (b->vid)
        fprintf(out, "Sending test traffic in VLAN %u every %u ms, %llu frames so far\n", b->vid,
                b->interval_ms, b->sent);
    for (unsigned i = 0; i < b->n_sources; i++) {
        const struct node_probe_source *s = &b->source[i];
        const uint8_t *m = s->mac;
        fprintf(
            out,
            json ? "%s{\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"vlan\":%u,\"received\":%llu,\"lost\":%llu,"
                   "\"duplicates\":%llu,\"late\":%llu,\"longest_lost\":%u,\"longest_gap_us\":%llu,"
                   "\"last_us\":%llu}"
                 : "%sTraffic from %02x:%02x:%02x:%02x:%02x:%02x in VLAN %u: received %llu, lost %llu, "
                   "duplicates %llu, late %llu; longest interruption %u frames, %llu us; last %llu us ago\n",
            json && i ? "," : "", m[0], m[1], m[2], m[3], m[4], m[5], s->vid, s->received, s->lost,
            s->duplicates, s->late, (unsigned)s->longest_lost, (unsigned long long)s->longest_gap,
            (unsigned long long)(now - s->last));
    }
    if (json)
        fputs("]}", out);
}
