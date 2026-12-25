/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* pcapng: Wireshark shows the port and the direction of each frame. */
#include "node.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void put_block(FILE *f, uint32_t type, const void *body, size_t len)
{
    /* the numbers are in host byte order: the first block says which that is */
    uint32_t total = (uint32_t)len + 12u;
    (void)fwrite(&type, 4, 1, f);
    (void)fwrite(&total, 4, 1, f);
    (void)fwrite(body, len, 1, f);
    (void)fwrite(&total, 4, 1, f);
}

/* Block type 1 describes an interface. Those of a file are numbered 0, 1, ... in this order. */
static void put_interface(FILE *f, const char *name)
{
    uint8_t b[8 + 4 + ERPS_NAME_MAX + 4 + 4] = { 0 };
    const uint16_t ethernet = 1, if_name = 2, len = (uint16_t)strlen(name);
    memcpy(b, &ethernet, 2);
    memcpy(b + 8, &if_name, 2);
    memcpy(b + 10, &len, 2);
    memcpy(b + 12, name, len);
    put_block(f, 1, b, 12u + (len + 3u) / 4u * 4u + 4u); /* ends with an option of zeros */
}

int node_capture_open(struct node *n, const char *path)
{
    const uint32_t section[4] = { 0x1A2B3C4Du, 1u << 0, UINT32_MAX, UINT32_MAX };
    uint8_t body[16];
    const uint16_t version[2] = { 1, 0 };
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); /* fopen() would take 0666 */
    if (fd < 0)
        return -errno;
    n->capture.file = fdopen(fd, "wb");
    if (!n->capture.file) {
        const int error = errno;
        (void)close(fd);
        return -error;
    }
    (void)pthread_mutex_init(&n->capture.lock, NULL);
    memcpy(body, section, sizeof body);
    memcpy(body + 4, version, 4);
    put_block(n->capture.file, 0x0A0D0D0Au, body, sizeof body);
    for (unsigned i = 0; i < n->n_ports; i++)
        put_interface(n->capture.file, n->port[i].name);
    if (fflush(n->capture.file) == 0)
        return 0;
    int rc = -errno;
    node_capture_close(n);
    return rc;
}

void node_capture_frame(const struct node_port *p, const uint8_t *frame, size_t len, bool sent)
{
    struct node_capture *c = &p->node->capture;
    if (!c->file || len > NODE_FRAME)
        return;
    uint8_t b[20 + NODE_FRAME + 3 + 12] = { 0 };
    struct timespec t;
    (void)clock_gettime(CLOCK_REALTIME, &t);
    uint64_t us = (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
    const uint32_t head[5] = { p->number - 1u, (uint32_t)(us >> 32), (uint32_t)us, (uint32_t)len,
                               (uint32_t)len };
    const uint16_t option[2] = { 2, 4 }; /* epb_flags, 4 octets: 1 received, 2 sent */
    const uint32_t direction = sent ? 2u : 1u;
    size_t at = 20u + (len + 3u) / 4u * 4u;
    memcpy(b, head, sizeof head);
    memcpy(b + 20, frame, len);
    memcpy(b + at, option, 4);
    memcpy(b + at + 4, &direction, 4);
    pthread_mutex_lock(&c->lock);
    put_block(c->file, 6, b, at + 12u);
    (void)fflush(c->file); /* a node that is killed leaves a complete file */
    pthread_mutex_unlock(&c->lock);
}

void node_capture_close(struct node *n)
{
    if (!n->capture.file)
        return;
    (void)fclose(n->capture.file);
    n->capture.file = NULL;
    (void)pthread_mutex_destroy(&n->capture.lock);
}
