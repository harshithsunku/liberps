/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A switch chip with a CCM engine, as seen through its SDK: it takes sessions, sends and checks CCM by
 * itself, and reports changes from a thread of its own. The CCM code here shares nothing with that of the
 * library, so that one tests the other.
 *
 * It can also be as unpleasant as a real one: refuse a session, lose events, deliver them twice or late, or
 * not answer when it is asked for a state. See node_asic_command().
 */
#include "node.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SESSIONS 16u
#define EVENTS 256u
#define NEVER UINT64_MAX
#define LATE ERPS_MSEC(5)         /* the thread should have run so long ago: the computer is busy */
#define SECOND_LOOK ERPS_MSEC(10) /* enough to read what is waiting in the sockets */

struct session {
    erps_cc_session_t cc; /* id 0: free */
    bool rdi;
    unsigned state;    /* what was reported last: reception | defects */
    unsigned received; /* ERPS_CC_PENDING, ERPS_CC_LOC, ERPS_CC_RDI or 0 */
    unsigned defects;  /* ERPS_CC_WRONG_*, until defects_end */
    uint32_t sequence;
    uint64_t send_at, lost_at, defects_end;
    bool second_look; /* lost_at was moved once: see overslept() */
    unsigned long long tx, rx, wrong;
};

struct event {
    uint64_t at;
    uint32_t id;
    unsigned state;
};

struct node_asic {
    struct node *node;
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    bool quit;
    struct session session[SESSIONS];
    struct event event[EVENTS]; /* waiting: event[first .. first + count - 1], modulo EVENTS */
    unsigned first, count;
    /* faults */
    bool refuse, twice, mute;
    unsigned lose, delay_ms;
    unsigned long long events_lost;
    uint64_t late_max; /* the longest time for which the computer did not let the chip run */
};

/* ---- sessions ------------------------------------------------------------------------------------------ */

static struct session *with_id(struct node_asic *a, uint32_t id)
{
    for (unsigned i = 0; i < SESSIONS; i++)
        if (a->session[i].cc.id == id && id != 0u)
            return &a->session[i];
    return NULL;
}

static uint64_t loss_time(const struct session *s)
{
    return (uint64_t)s->cc.interval_us * 7u / 2u;
}

static void report(struct node_asic *a, struct session *s)
{
    const unsigned state = s->received | s->defects;
    if (state == s->state)
        return;
    s->state = state;
    if (a->lose || a->count + 2u > EVENTS) {
        a->lose -= a->lose != 0u;
        a->events_lost++;
        return;
    }
    for (unsigned i = 0; i < (a->twice ? 2u : 1u); i++) {
        struct event *e = &a->event[(a->first + a->count++) % EVENTS];
        e->at = node_now() + ERPS_MSEC(a->delay_ms);
        e->id = s->cc.id;
        e->state = state;
    }
}

int node_asic_create(void *node, const erps_cc_session_t *cc)
{
    struct node_asic *a = ((struct node *)node)->asic;
    int rc = -ENOSPC;
    pthread_mutex_lock(&a->lock);
    for (unsigned i = 0; i < SESSIONS && !a->refuse && rc != 0; i++) {
        struct session *s = &a->session[i];
        if (s->cc.id != 0u)
            continue;
        memset(s, 0, sizeof *s);
        s->cc = *cc;
        s->cc.ring = NULL;
        s->state = s->received = ERPS_CC_PENDING;
        s->defects_end = NEVER;
        s->send_at = node_now();
        s->lost_at = s->send_at + loss_time(s);
        rc = 0;
    }
    pthread_cond_signal(&a->changed);
    pthread_mutex_unlock(&a->lock);
    return rc;
}

void node_asic_delete(void *node, uint32_t id)
{
    struct node_asic *a = ((struct node *)node)->asic;
    pthread_mutex_lock(&a->lock);
    struct session *s = with_id(a, id);
    if (s)
        s->cc.id = 0; /* events that are on their way still come: the library must cope with them */
    pthread_mutex_unlock(&a->lock);
}

int node_asic_set_rdi(void *node, uint32_t id, bool rdi)
{
    struct node_asic *a = ((struct node *)node)->asic;
    pthread_mutex_lock(&a->lock);
    struct session *s = with_id(a, id);
    if (s)
        s->rdi = rdi;
    pthread_mutex_unlock(&a->lock);
    return s ? 0 : -ENOENT;
}

int node_asic_get(void *node, uint32_t id, unsigned *state)
{
    struct node_asic *a = ((struct node *)node)->asic;
    pthread_mutex_lock(&a->lock);
    const struct session *s = a->mute ? NULL : with_id(a, id);
    if (s)
        *state = s->state;
    pthread_mutex_unlock(&a->lock);
    return s ? 0 : -EIO;
}

/* ---- CCM ----------------------------------------------------------------------------------------------- */

static void send_ccm(struct node *n, struct session *s)
{
    uint8_t f[93] = { 0 };
    memcpy(f, s->cc.dst_mac, 6);
    memcpy(f + 6, s->cc.src_mac, 6);
    uint8_t *p = f + 12;
    if (s->cc.vid) {
        *p++ = 0x81;
        *p++ = 0x00;
        *p++ = (uint8_t)(s->cc.pcp << 5 | s->cc.vid >> 8);
        *p++ = (uint8_t)s->cc.vid;
    }
    *p++ = 0x89;
    *p++ = 0x02;
    *p++ = (uint8_t)(s->cc.level << 5);
    *p++ = 1; /* CCM */
    *p++ = (uint8_t)((s->rdi ? 0x80u : 0u) | (unsigned)s->cc.interval);
    *p++ = 70;
    for (int shift = 24; shift >= 0; shift -= 8)
        *p++ = (uint8_t)(s->sequence >> shift);
    s->sequence++;
    *p++ = (uint8_t)(s->cc.mep >> 8);
    *p++ = (uint8_t)s->cc.mep;
    memcpy(p, s->cc.meg_id, ERPS_MEG_ID_LEN);
    p += ERPS_MEG_ID_LEN + 16 + 1;
    struct node_port *port = node_port(n, s->cc.port);
    if (port && node_port_send(port, f, (size_t)(p - f)) == 0)
        s->tx++;
}

/* The first thing that is wrong with a CCM for this session, or 0. */
static unsigned wrong(const struct session *s, const uint8_t *pdu)
{
    if (pdu[0] >> 5 != s->cc.level)
        return ERPS_CC_WRONG_LEVEL;
    if (memcmp(pdu + 10, s->cc.meg_id, ERPS_MEG_ID_LEN) != 0)
        return ERPS_CC_WRONG_MEG;
    if (((unsigned)pdu[8] << 8 | pdu[9]) != s->cc.peer)
        return ERPS_CC_WRONG_MEP;
    return (pdu[2] & 7u) != (unsigned)s->cc.interval ? ERPS_CC_WRONG_INTERVAL : 0u;
}

void node_asic_rx(struct node *n, const struct node_port *p, const uint8_t *frame, size_t len)
{
    struct node_asic *a = n->asic;
    size_t header;
    unsigned type;
    uint16_t vid = node_frame_vlan(frame, &type, &header);
    const uint8_t *pdu = frame + header;
    if (len < header + 75u || pdu[1] != 1u)
        return;
    pthread_mutex_lock(&a->lock);
    for (unsigned i = 0; i < SESSIONS; i++) {
        struct session *s = &a->session[i];
        if (s->cc.id == 0u || s->cc.port != p->number || s->cc.vid != vid || pdu[0] >> 5 > s->cc.level)
            continue;
        const unsigned defect = wrong(s, pdu);
        if (defect) {
            s->wrong++;
            s->defects |= defect;
            s->defects_end = node_now() + loss_time(s);
        } else {
            s->rx++;
            s->lost_at = node_now() + loss_time(s);
            s->second_look = false;
            s->received = pdu[2] & 0x80u ? ERPS_CC_RDI : 0u;
        }
        report(a, s);
        pthread_cond_signal(&a->changed);
    }
    pthread_mutex_unlock(&a->lock);
}

/* ---- thread -------------------------------------------------------------------------------------------- */

static uint64_t earlier(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

static uint64_t run_sessions(struct node_asic *a, uint64_t now)
{
    uint64_t next = NEVER;
    for (unsigned i = 0; i < SESSIONS; i++) {
        struct session *s = &a->session[i];
        if (s->cc.id == 0u)
            continue;
        if (now >= s->send_at) {
            send_ccm(a->node, s);
            s->send_at += s->cc.interval_us;
            if (s->send_at <= now) /* we were asleep: do not send all that is missing at once */
                s->send_at = now + s->cc.interval_us;
        }
        if (now >= s->lost_at) {
            s->lost_at = NEVER;
            s->received = ERPS_CC_LOC;
        }
        if (now >= s->defects_end) {
            s->defects_end = NEVER;
            s->defects = 0u;
        }
        report(a, s);
        next = earlier(next, earlier(s->send_at, earlier(s->lost_at, s->defects_end)));
    }
    return next;
}

/* A chip never sleeps, but this one does when the computer is busy. The CCM of that time wait in the socket:
 * let the other thread read them before one is called lost. But only once, or on a computer that is always
 * busy a loss would never be found. */
static void overslept(struct node_asic *a, uint64_t now, uint64_t time)
{
    a->late_max = time > a->late_max ? time : a->late_max;
    for (unsigned i = 0; i < SESSIONS && time > LATE; i++) {
        struct session *s = &a->session[i];
        if (s->second_look || s->lost_at >= now + SECOND_LOOK) /* also NEVER */
            continue;
        s->second_look = true;
        s->lost_at = now + SECOND_LOOK;
    }
}

static void *run(void *asic)
{
    struct node_asic *a = asic;
    uint64_t wake_at = NEVER;
    pthread_mutex_lock(&a->lock);
    while (!a->quit) {
        uint64_t now = node_now();
        if (now > wake_at)
            overslept(a, now, now - wake_at);
        uint64_t next = run_sessions(a, now);
        wake_at = NEVER;
        if (a->count && a->event[a->first].at <= now) {
            struct event e = a->event[a->first];
            a->first = (a->first + 1u) % EVENTS;
            a->count--;
            pthread_mutex_unlock(&a->lock); /* like an SDK, which calls back without its locks */
            (void)erps_rt_cc_event(a->node->rt, e.id, e.state, ERPS_CC_ALL);
            pthread_mutex_lock(&a->lock);
            continue;
        }
        if (a->count)
            next = earlier(next, a->event[a->first].at);
        if (next == NEVER) {
            pthread_cond_wait(&a->changed, &a->lock);
        } else {
            struct timespec until = { (time_t)(next / 1000000u), (long)(next % 1000000u) * 1000 };
            wake_at = next;
            pthread_cond_timedwait(&a->changed, &a->lock, &until);
        }
    }
    pthread_mutex_unlock(&a->lock);
    return NULL;
}

int node_asic_start(struct node *n)
{
    struct node_asic *a = calloc(1, sizeof *a);
    pthread_condattr_t monotonic;
    if (!a)
        return -ENOMEM;
    a->node = n;
    (void)pthread_mutex_init(&a->lock, NULL);
    (void)pthread_condattr_init(&monotonic);
    (void)pthread_condattr_setclock(&monotonic, CLOCK_MONOTONIC);
    (void)pthread_cond_init(&a->changed, &monotonic);
    (void)pthread_condattr_destroy(&monotonic);
    int rc = pthread_create(&a->thread, NULL, run, a);
    if (rc != 0) {
        free(a);
        return -rc;
    }
    n->asic = a;
    return 0;
}

void node_asic_stop(struct node *n)
{
    struct node_asic *a = n->asic;
    if (!a)
        return;
    pthread_mutex_lock(&a->lock);
    a->quit = true;
    pthread_cond_signal(&a->changed);
    pthread_mutex_unlock(&a->lock);
    (void)pthread_join(a->thread, NULL);
    (void)pthread_cond_destroy(&a->changed);
    (void)pthread_mutex_destroy(&a->lock);
    if (a->late_max > ERPS_MSEC(20))
        node_log(n, ERPS_LOG_WARN, "the simulated chip was held up for up to %u ms: the computer is busy",
                 (unsigned)(a->late_max / 1000u));
    n->asic = NULL;
    free(a);
}

/* ---- commands ------------------------------------------------------------------------------------- */

/* refuse|twice|mute on|off, lose <events>, delay <ms> */
erps_err_t node_asic_command(struct node *n, int argc, char **argv)
{
    struct node_asic *a = n->asic;
    unsigned long v = 0;
    if (!a || argc != 2)
        return ERPS_E_INVAL;
    bool on = strcmp(argv[1], "on") == 0, number = node_parse_number(argv[1], 100000u, &v);
    if (!on && !number && strcmp(argv[1], "off") != 0)
        return ERPS_E_INVAL;
    erps_err_t rc = ERPS_OK;
    pthread_mutex_lock(&a->lock);
    if (strcmp(argv[0], "refuse") == 0 && !number)
        a->refuse = on;
    else if (strcmp(argv[0], "twice") == 0 && !number)
        a->twice = on;
    else if (strcmp(argv[0], "mute") == 0 && !number)
        a->mute = on;
    else if (strcmp(argv[0], "lose") == 0 && number)
        a->lose = (unsigned)v;
    else if (strcmp(argv[0], "delay") == 0 && number)
        a->delay_ms = (unsigned)v;
    else
        rc = ERPS_E_INVAL;
    pthread_mutex_unlock(&a->lock);
    return rc;
}

void node_asic_show(struct node *n, FILE *out, bool json)
{
    struct node_asic *a = n->asic;
    if (!a)
        return;
    pthread_mutex_lock(&a->lock);
    fprintf(out,
            json ? ",\"asic\":{\"events_lost\":%llu,\"late_max_us\":%llu,\"sessions\":["
                 : "ASIC: %llu events lost, at most %llu us late\n",
            a->events_lost, (unsigned long long)a->late_max);
    bool first = true;
    for (unsigned i = 0; i < SESSIONS; i++) {
        const struct session *s = &a->session[i];
        const struct node_port *p = s->cc.id ? node_port(n, s->cc.port) : NULL;
        char state[96];
        if (!p)
            continue;
        (void)erps_cc_state_format(s->state, state, sizeof state);
        fprintf(out,
                json ? "%s{\"id\":%u,\"port\":\"%s\",\"state\":\"%s\",\"tx\":%llu,\"rx\":%llu,\"wrong\":%llu}"
                     : "%s  session %u on %s: %s, CCM sent %llu, received %llu, wrong %llu\n",
                json && !first ? "," : "", (unsigned)s->cc.id, p->name, state, s->tx, s->rx, s->wrong);
        first = false;
    }
    if (json)
        fputs("]}", out);
    pthread_mutex_unlock(&a->lock);
}
