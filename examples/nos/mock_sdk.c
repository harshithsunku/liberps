/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* See mock_sdk.h. One lock for all switches keeps this short; a real SDK is different inside. */
#include "mock_sdk.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PORTS 4
#define SESSIONS 4
#define QUEUE 64
#define FRAME 256

struct port {
    mock_switch_t *peer;
    int peer_port;
    bool up, silent, reported;
    bool forward[4096];
};

struct session {
    mock_oam_params_t p; /* cookie 0: free */
    bool rdi, seen;
    unsigned defects, reported;
    uint64_t send_at, lost_at;
};

struct frame {
    int port;
    size_t len;
    uint8_t data[FRAME];
};

struct mock_switch {
    unsigned number;
    bool has_oam, quit;
    struct port port[PORTS + 1]; /* from 1 */
    struct session session[SESSIONS];
    struct frame queue[QUEUE];
    unsigned first, count;
    pthread_t thread;
    pthread_cond_t work;
    pthread_mutex_t calling; /* held during callbacks */
    mock_callbacks_t callbacks;
    void *ctx;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t now_us(void)
{
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

/* ---- with the lock ------------------------------------------------------------------------------------- */

static bool exists(int port)
{
    return port >= 1 && port <= PORTS;
}

static void put_on_wire(mock_switch_t *sw, int port, const uint8_t *frame, size_t len)
{
    const struct port *p = &sw->port[port];
    mock_switch_t *to = p->peer;
    if (!p->up || p->silent || !to || len > FRAME || to->count == QUEUE)
        return;
    struct frame *f = &to->queue[(to->first + to->count++) % QUEUE];
    f->port = p->peer_port;
    f->len = len;
    memcpy(f->data, frame, len);
    pthread_cond_signal(&to->work);
}

static struct session *find(mock_switch_t *sw, uint32_t cookie)
{
    for (int i = 0; i < SESSIONS; i++)
        if (cookie && sw->session[i].p.cookie == cookie)
            return &sw->session[i];
    return NULL;
}

static void send_ccm(mock_switch_t *sw, struct session *s)
{
    uint8_t f[89] = { 0 };
    memcpy(f, s->p.dst_mac, 6);
    memcpy(f + 6, s->p.src_mac, 6);
    f[12] = 0x89;
    f[13] = 0x02;
    f[14] = (uint8_t)(s->p.level << 5);
    f[15] = 1;
    f[16] = (uint8_t)((s->rdi ? 0x80 : 0) | s->p.interval_code);
    f[17] = 70;
    f[22] = (uint8_t)(s->p.local_mep >> 8);
    f[23] = (uint8_t)s->p.local_mep;
    memcpy(f + 24, s->p.meg_id, 48);
    put_on_wire(sw, s->p.port, f, sizeof f);
}

/* Is it a CCM for a session of this switch? Then the CPU does not see it. */
static bool take_ccm(mock_switch_t *sw, const struct frame *f)
{
    const uint8_t *d = f->data;
    if (f->len < 89 || d[12] != 0x89 || d[13] != 0x02 || d[15] != 1)
        return false;
    for (int i = 0; i < SESSIONS; i++) {
        struct session *s = &sw->session[i];
        if (!s->p.cookie || s->p.port != f->port || d[14] >> 5 != s->p.level ||
            (d[22] << 8 | d[23]) != s->p.remote_mep || memcmp(d + 24, s->p.meg_id, 48) != 0)
            continue;
        s->seen = true;
        s->defects = d[16] & 0x80 ? MOCK_OAM_RDI : 0;
        s->lost_at = now_us() + s->p.interval_us * 7u / 2u;
        return true;
    }
    return false;
}

/* ---- the thread ---------------------------------------------------------------------------------------- */

struct call {
    enum { NOTHING, RX, LINK, OAM } what;
    struct frame frame;
    int port;
    bool up;
    uint32_t cookie;
    unsigned defects;
};

static struct call next_call(mock_switch_t *sw, uint64_t now, uint64_t *wake)
{
    struct call c;
    memset(&c, 0, sizeof c);
    *wake = now + 1000000u;
    for (int i = 1; i <= PORTS; i++) {
        if (sw->port[i].reported != sw->port[i].up) {
            sw->port[i].reported = sw->port[i].up;
            c.what = LINK;
            c.port = i;
            c.up = sw->port[i].up;
            return c;
        }
    }
    for (int i = 0; i < SESSIONS; i++) {
        struct session *s = &sw->session[i];
        if (!s->p.cookie)
            continue;
        if (now >= s->send_at) {
            send_ccm(sw, s);
            s->send_at = now + s->p.interval_us;
        }
        if (now >= s->lost_at) {
            s->lost_at = UINT64_MAX;
            s->defects = MOCK_OAM_LOSS;
            s->seen = true;
        }
        if (s->seen && s->defects != s->reported) {
            s->reported = s->defects;
            c.what = OAM;
            c.cookie = s->p.cookie;
            c.defects = s->defects;
            return c;
        }
        *wake = s->send_at < *wake ? s->send_at : *wake;
        *wake = s->lost_at < *wake ? s->lost_at : *wake;
    }
    while (sw->count) {
        c.frame = sw->queue[sw->first];
        sw->first = (sw->first + 1) % QUEUE;
        sw->count--;
        if (take_ccm(sw, &c.frame)) {
            *wake = now; /* look at the sessions again */
            return c;
        }
        c.what = RX;
        return c;
    }
    return c;
}

static void *run(void *arg)
{
    mock_switch_t *sw = (mock_switch_t *)arg;
    pthread_mutex_lock(&lock);
    while (!sw->quit) {
        uint64_t now = now_us(), wake;
        struct call c = next_call(sw, now, &wake);
        if (c.what == NOTHING) {
            struct timespec until = { (time_t)(wake / 1000000u), (long)(wake % 1000000u) * 1000 };
            if (wake > now)
                (void)pthread_cond_timedwait(&sw->work, &lock, &until);
            continue;
        }
        pthread_mutex_unlock(&lock);
        pthread_mutex_lock(&sw->calling);
        if (c.what == RX && sw->callbacks.rx)
            sw->callbacks.rx(sw->ctx, c.frame.port, c.frame.data, c.frame.len);
        if (c.what == LINK && sw->callbacks.link)
            sw->callbacks.link(sw->ctx, c.port, c.up);
        if (c.what == OAM && sw->callbacks.oam)
            sw->callbacks.oam(sw->ctx, c.cookie, c.defects);
        pthread_mutex_unlock(&sw->calling);
        pthread_mutex_lock(&lock);
    }
    pthread_mutex_unlock(&lock);
    return NULL;
}

/* ---- functions of the SDK ------------------------------------------------------------------------------ */

mock_switch_t *mock_switch_new(unsigned number, bool has_oam)
{
    mock_switch_t *sw = (mock_switch_t *)calloc(1, sizeof *sw);
    pthread_condattr_t monotonic;
    if (!sw)
        return NULL;
    sw->number = number;
    sw->has_oam = has_oam;
    (void)pthread_condattr_init(&monotonic);
    (void)pthread_condattr_setclock(&monotonic, CLOCK_MONOTONIC);
    (void)pthread_cond_init(&sw->work, &monotonic);
    (void)pthread_condattr_destroy(&monotonic);
    (void)pthread_mutex_init(&sw->calling, NULL);
    if (pthread_create(&sw->thread, NULL, run, sw) != 0) {
        (void)pthread_cond_destroy(&sw->work);
        (void)pthread_mutex_destroy(&sw->calling);
        free(sw);
        return NULL;
    }
    return sw;
}

void mock_switch_free(mock_switch_t *sw)
{
    if (!sw)
        return;
    pthread_mutex_lock(&lock);
    for (int i = 1; i <= PORTS; i++)
        if (sw->port[i].peer)
            sw->port[i].peer->port[sw->port[i].peer_port].peer = NULL;
    sw->quit = true;
    pthread_cond_signal(&sw->work);
    pthread_mutex_unlock(&lock);
    (void)pthread_join(sw->thread, NULL);
    (void)pthread_cond_destroy(&sw->work);
    (void)pthread_mutex_destroy(&sw->calling);
    free(sw);
}

void mock_register(mock_switch_t *sw, const mock_callbacks_t *callbacks, void *ctx)
{
    pthread_mutex_lock(&sw->calling);
    sw->ctx = ctx;
    sw->callbacks = *callbacks;
    pthread_mutex_unlock(&sw->calling);
}

void mock_unregister(mock_switch_t *sw)
{
    static const mock_callbacks_t none = { NULL, NULL, NULL };
    mock_register(sw, &none, NULL);
}

void mock_base_mac(const mock_switch_t *sw, uint8_t mac[6])
{
    memset(mac, 0, 6);
    mac[0] = 0x02;
    mac[5] = (uint8_t)sw->number;
}

int mock_port_by_name(const mock_switch_t *sw, const char *name)
{
    int port = 0;
    char rest;
    (void)sw;
    return sscanf(name, "eth%2d%c", &port, &rest) == 1 && exists(port) ? port : -ENOENT;
}

bool mock_port_is_up(mock_switch_t *sw, int port)
{
    pthread_mutex_lock(&lock);
    bool up = exists(port) && sw->port[port].up;
    pthread_mutex_unlock(&lock);
    return up;
}

int mock_packet_tx(mock_switch_t *sw, int port, const uint8_t *frame, size_t len)
{
    if (!exists(port))
        return -ENOENT;
    pthread_mutex_lock(&lock);
    put_on_wire(sw, port, frame, len);
    pthread_mutex_unlock(&lock);
    return 0;
}

int mock_vlan_forward(mock_switch_t *sw, int port, unsigned vlan, bool forward)
{
    if (!exists(port) || vlan > 4094)
        return -EINVAL;
    pthread_mutex_lock(&lock);
    sw->port[port].forward[vlan] = forward;
    pthread_mutex_unlock(&lock);
    return 0;
}

int mock_fdb_flush(mock_switch_t *sw, int port, unsigned vlan)
{
    (void)sw; /* it learns no addresses */
    return exists(port) && vlan <= 4094 ? 0 : -EINVAL;
}

int mock_oam_create(mock_switch_t *sw, const mock_oam_params_t *params)
{
    int rc = -ENOTSUP;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < SESSIONS && sw->has_oam && rc != 0; i++) {
        struct session *s = &sw->session[i];
        rc = -ENOSPC;
        if (s->p.cookie)
            continue;
        memset(s, 0, sizeof *s);
        s->p = *params;
        s->reported = ~0u;
        s->send_at = now_us();
        s->lost_at = s->send_at + params->interval_us * 7u / 2u;
        pthread_cond_signal(&sw->work);
        rc = 0;
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

int mock_oam_delete(mock_switch_t *sw, uint32_t cookie)
{
    pthread_mutex_lock(&lock);
    struct session *s = find(sw, cookie);
    if (s)
        s->p.cookie = 0;
    pthread_mutex_unlock(&lock);
    return s ? 0 : -ENOENT;
}

int mock_oam_set_rdi(mock_switch_t *sw, uint32_t cookie, bool rdi)
{
    pthread_mutex_lock(&lock);
    struct session *s = find(sw, cookie);
    if (s)
        s->rdi = rdi;
    pthread_mutex_unlock(&lock);
    return s ? 0 : -ENOENT;
}

int mock_oam_get(mock_switch_t *sw, uint32_t cookie, unsigned *defects, bool *peer_seen)
{
    pthread_mutex_lock(&lock);
    const struct session *s = find(sw, cookie);
    if (s) {
        *defects = s->defects;
        *peer_seen = s->seen;
    }
    pthread_mutex_unlock(&lock);
    return s ? 0 : -ENOENT;
}

/* ---- the world ----------------------------------------------------------------------------------------- */

static void set_link(mock_switch_t *sw, int port, bool up)
{
    pthread_mutex_lock(&lock);
    struct port *p = &sw->port[port];
    if (p->peer) {
        p->up = p->peer->port[p->peer_port].up = up;
        pthread_cond_signal(&sw->work);
        pthread_cond_signal(&p->peer->work);
    }
    pthread_mutex_unlock(&lock);
}

void mock_cable(mock_switch_t *a, int port_a, mock_switch_t *b, int port_b)
{
    pthread_mutex_lock(&lock);
    a->port[port_a].peer = b;
    a->port[port_a].peer_port = port_b;
    b->port[port_b].peer = a;
    b->port[port_b].peer_port = port_a;
    pthread_mutex_unlock(&lock);
    set_link(a, port_a, true);
}

void mock_cable_pull(mock_switch_t *sw, int port)
{
    set_link(sw, port, false);
}

void mock_cable_plug(mock_switch_t *sw, int port)
{
    set_link(sw, port, true);
}

void mock_cable_silent(mock_switch_t *sw, int port, bool silent)
{
    pthread_mutex_lock(&lock);
    struct port *p = &sw->port[port];
    p->silent = p->peer->port[p->peer_port].silent = silent;
    pthread_mutex_unlock(&lock);
}

/* Follow a frame that leaves @from through @out until it reaches @to or is stopped. */
static bool walk(mock_switch_t *from, int out, const mock_switch_t *to, unsigned vlan)
{
    mock_switch_t *sw = from;
    for (int hops = 0; hops < 64; hops++) {
        const struct port *p = &sw->port[out];
        if (!p->forward[vlan] || !p->up || p->silent || !p->peer ||
            !p->peer->port[p->peer_port].forward[vlan])
            return false;
        sw = p->peer;
        out = 3 - p->peer_port;
        if (sw == to)
            return true;
    }
    return false;
}

bool mock_reaches(mock_switch_t *from, mock_switch_t *to, unsigned vlan)
{
    pthread_mutex_lock(&lock);
    bool yes = walk(from, 1, to, vlan) || walk(from, 2, to, vlan);
    pthread_mutex_unlock(&lock);
    return yes;
}

bool mock_loops(mock_switch_t *sw, unsigned vlan)
{
    pthread_mutex_lock(&lock);
    bool yes = walk(sw, 1, sw, vlan);
    pthread_mutex_unlock(&lock);
    return yes;
}
