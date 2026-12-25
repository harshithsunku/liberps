/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * udp:<local port>:<remote port> or udp:<local port>:<remote host>:<remote port>
 *
 * Each frame is one datagram. A datagram of one octet says that the sender is there: 1, or that somebody
 * has pulled out its cable: 0. So the link behaves like a real one: both sides see at once when it fails.
 */
#include "node.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define SILENCE ERPS_MSEC(500)

static int udp_connect(const char *host, const char *local, const char *remote, char *err, size_t errlen)
{
    struct addrinfo hints, *to = NULL, *from = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_DGRAM;
    int fd = -1, rc = getaddrinfo(host, remote, &hints, &to);
    if (rc == 0) {
        hints.ai_family = to->ai_family;
        hints.ai_flags = AI_PASSIVE;
        rc = getaddrinfo(NULL, local, &hints, &from);
    }
    if (rc != 0) {
        snprintf(err, errlen, "%s: %s", host, gai_strerror(rc));
    } else {
        fd = socket(to->ai_family, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0 || bind(fd, from->ai_addr, from->ai_addrlen) < 0 ||
            connect(fd, to->ai_addr, to->ai_addrlen) < 0) {
            snprintf(err, errlen, "UDP port %s to %s port %s: %s", local, host, remote, strerror(errno));
            if (fd >= 0)
                close(fd);
            fd = -1;
        }
    }
    if (to)
        freeaddrinfo(to);
    if (from)
        freeaddrinfo(from);
    return fd;
}

static int udp_open(struct node_port *p, const char *spec, char *err, size_t errlen)
{
    char text[256], *host, *remote;
    if ((size_t)snprintf(text, sizeof text, "%s", spec) >= sizeof text || !(host = strchr(text, ':'))) {
        snprintf(err, errlen, "expected udp:<local port>:[<remote host>:]<remote port>");
        return -1;
    }
    *host++ = '\0';
    remote = strrchr(host, ':');
    if (remote)
        *remote++ = '\0';
    p->fd = udp_connect(remote ? host : "127.0.0.1", text, remote ? remote : host, err, errlen);
    return p->fd < 0 ? -1 : 0;
}

static void greet(const struct node_port *p)
{
    const uint8_t there = !atomic_load(&p->cut);
    (void)send(p->fd, &there, 1, MSG_NOSIGNAL); /* there may be nobody yet */
}

static void check(struct node_port *p, erps_time_t now)
{
    bool was = p->up;
    node_port_link(p, p->peer_up && now - p->heard < SILENCE);
    if (p->up && !was)
        greet(p); /* so that the other side need not wait for the next tick */
}

static int udp_send(struct node_port *p, const uint8_t *frame, size_t len)
{
    if (send(p->fd, frame, len, MSG_NOSIGNAL) >= 0 || errno == ECONNREFUSED || errno == EAGAIN)
        return 0; /* lost, like on any link without a receiver */
    return -errno;
}

static void udp_read(void *port, int fd, unsigned events)
{
    static uint8_t frame[NODE_FRAME + 1u];
    struct node_port *p = port;
    (void)events;
    for (unsigned count = 0; count < 64; count++) {
        ssize_t n = recv(fd, frame, sizeof frame, MSG_DONTWAIT);
        if (n == 1) {
            p->peer_up = frame[0] != 0;
            p->heard = node_now();
            check(p, p->heard);
        } else if (n > 0 && (size_t)n <= NODE_FRAME) {
            node_port_receive(p, frame, (size_t)n);
        } else if (n < 0 && errno == ECONNREFUSED) {
            p->peer_up = false; /* nobody listens there any more */
            check(p, node_now());
        } else if (n < 0 && errno != EINTR) {
            return;
        }
    }
}

static void udp_cut(struct node_port *p)
{
    greet(p);
    check(p, node_now());
}

static void udp_tick(struct node_port *p, erps_time_t now)
{
    greet(p);
    check(p, now);
}

const struct node_link node_link_udp = { "udp:", udp_open, udp_send, udp_read, udp_cut, udp_tick };
