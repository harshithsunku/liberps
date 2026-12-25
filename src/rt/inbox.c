/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The inbox: everything other threads hand to the ERPS thread.
 *
 * R-APS are copied into a bounded queue. CCM are not: the thread that brings one updates the state of its
 * session (cc.c), so no flood can push them out, and as long as they arrive the ERPS thread sleeps on. The
 * states of links and of continuity checks are not queued but kept as state, so they cannot be lost. A port
 * of a ring has a reserved place among them; if the platform can be asked for link states, only such ports
 * need one.
 *
 * The lock is held for the copy of one frame or the update of one state. The ERPS thread is signalled after
 * the unlock, and only if it has not been signalled since it last looked.
 */
#include "rt_internal.h"

#define OPCODE_CCM 1u

/* ---- waking the ERPS thread ------------------------------------------------------------------ */

bool erpsi_rt_post(erps_rt_t *rt)
{
    bool first = !rt->in.woken;
    rt->in.woken = true;
    rt->in.visitors += first;
    return first;
}

/* The event is set with the lock held. Afterwards this thread does not touch the runtime any more, so the
 * one that waits may free it. */
void erpsi_rt_left(erps_rt_t *rt)
{
    if (rt->in.wanted)
        ERPS_PORT_EVENT_SET(&rt->handover);
}

void erpsi_rt_signal(erps_rt_t *rt)
{
#if ERPS_PORT_LINUX_LOOP
    erpsi_rt_loop_signal(rt);
#else
    ERPS_PORT_EVENT_SET(&rt->wake);
#endif
    if (rt->p.wakeup)
        rt->p.wakeup(rt->ctx);
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    rt->in.visitors--;
    erpsi_rt_left(rt);
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
}

/* The ERPS thread is running and will look into the inbox before it waits again. */
void erpsi_rt_awake(erps_rt_t *rt)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    rt->in.woken = true;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
}

/* ---- frames ---------------------------------------------------------------------------------- */

static erps_err_t queue_open(struct rt_queue *q, uint32_t frames)
{
    uint32_t n = 1;
    while (n < frames && n < 0x10000u)
        n *= 2u;
    q->slot = (struct rt_frame *)ERPS_PORT_MALLOC(n * sizeof *q->slot);
    q->mask = n - 1u;
    return q->slot ? ERPS_OK : ERPS_E_NOMEM;
}

/* Lock held. The slot to fill, or NULL if the queue is full. */
static struct rt_frame *queue_add(struct rt_queue *q)
{
    uint32_t used = q->head - q->tail;
    if (used > q->mask) {
        q->full++;
        return NULL;
    }
    if (used + 1u > q->peak)
        q->peak = used + 1u;
    q->accepted++;
    return &q->slot[q->head++ & q->mask];
}

const struct rt_frame *erpsi_rt_queue_first(const struct rt_queue *q, uint32_t end)
{
    return q->tail == end ? NULL : &q->slot[q->tail & q->mask];
}

void erpsi_rt_queue_drop_first(erps_rt_t *rt, struct rt_queue *q)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    q->tail++;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
}

/* Something with the EtherType of R-APS and CCM, or @pdu == NULL if it is something else. @head and @pdu
 * together are the frame, @eth is what @head says. */
static erps_err_t receive(erps_rt_t *rt, uint32_t port, const erps_eth_t *eth, const uint8_t *head,
                          const uint8_t *pdu, size_t len)
{
    if (pdu && len >= ERPS_PDU_HDR_LEN && pdu[1] == OPCODE_CCM) {
        erpsi_rt_cc_rx(rt, port, eth, pdu, len);
        return ERPS_OK;
    }
    erps_err_t rc = ERPS_OK;
    bool signal = false;
    erps_time_t when = erpsi_rt_now(rt);
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    struct rt_frame *f = NULL;
    if (!pdu || len < ERPS_PDU_HDR_LEN || pdu[1] != ERPS_OPCODE_RAPS) {
        rt->in.rx_other++;
        rc = ERPS_E_DROPPED;
    } else if (len > ERPS_PORT_FRAME_MAX - eth->hdr_len) {
        rt->in.rx_too_long++; /* it may have to be forwarded, so it cannot be cut */
        rc = ERPS_E_DROPPED;
    } else if ((f = queue_add(&rt->in.raps)) == NULL) {
        rc = ERPS_E_NOSPACE;
    } else {
        f->when = when;
        f->port = port;
        f->len = (uint16_t)(eth->hdr_len + len);
        ERPS_PORT_MEMCPY(f->data, head, eth->hdr_len);
        ERPS_PORT_MEMCPY(f->data + eth->hdr_len, pdu, len);
        if (f->len < ERPS_FRAME_MIN_LEN) { /* it may have to be forwarded */
            ERPS_PORT_MEMSET(f->data + f->len, 0, ERPS_FRAME_MIN_LEN - (size_t)f->len);
            f->len = ERPS_FRAME_MIN_LEN;
        }
        signal = erpsi_rt_post(rt);
    }
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (signal)
        erpsi_rt_signal(rt);
    return rc;
}

erps_err_t erps_rt_rx(erps_rt_t *rt, uint32_t port, const uint8_t *frame, size_t len)
{
    if (!rt || !frame)
        return ERPS_E_INVAL;
    erps_eth_t eth;
    if (erps_eth_parse(frame, len, &eth) != ERPS_DROP_NONE || eth.ethertype != ERPS_ETHERTYPE_CFM)
        return receive(rt, port, NULL, NULL, NULL, 0);
    return receive(rt, port, &eth, frame, frame + eth.hdr_len, len - eth.hdr_len);
}

erps_err_t erps_rt_rx_pdu(erps_rt_t *rt, uint32_t port, const erps_rx_meta_t *meta, const uint8_t *pdu,
                          size_t len)
{
    if (!rt || !meta || !pdu || meta->vid > 4094u)
        return ERPS_E_INVAL;
    uint8_t head[ERPS_ETH_HDR_LEN + ERPS_VLAN_TAG_LEN];
    size_t n = 12;
    ERPS_PORT_MEMCPY(head, meta->dst, 6);
    ERPS_PORT_MEMCPY(head + 6, meta->src, 6);
    if (meta->vid) { /* 0: the frame had no tag */
        head[n++] = 0x81;
        head[n++] = 0x00;
        head[n++] = (uint8_t)(((meta->pcp & 7u) << 5) | ((meta->vid >> 8) & 0x0Fu));
        head[n++] = (uint8_t)(meta->vid & 0xFFu);
    }
    head[n++] = 0x89;
    head[n++] = 0x02;
    erps_eth_t eth;
    (void)erps_eth_parse(head, n, &eth); /* it is long enough */
    return receive(rt, port, &eth, head, pdu, len);
}

/* ---- ports ------------------------------------------------------------------------------------ */

/* Lock held. */
static struct rt_port *port_find(erps_rt_t *rt, uint32_t port)
{
    for (uint32_t i = 0; i < rt->in.n_ports; i++)
        if (rt->in.ports[i].port == port)
            return &rt->in.ports[i];
    return NULL;
}

/* Lock held. NULL: no place left. */
static struct rt_port *port_find_or_add(erps_rt_t *rt, uint32_t port)
{
    struct rt_port *p = port_find(rt, port);
    if (p || rt->in.n_ports == rt->in.max_ports)
        return p;
    p = &rt->in.ports[rt->in.n_ports++];
    ERPS_PORT_MEMSET(p, 0, sizeof *p);
    p->port = port;
    return p;
}

bool erpsi_rt_latch_set(erps_rt_t *rt, struct rt_latch *l, unsigned state, unsigned failures,
                        erps_time_t when)
{
    unsigned failed = state & ~(unsigned)l->state & failures;
    l->reports++;
    if (state == l->state)
        return false;
    if (failed) {
        if (!l->fell)
            l->fell_at = when;
        l->fell = (uint8_t)(l->fell | failed);
    }
    l->state = (uint8_t)state;
    l->changed = true;
    l->changed_at = when;
    rt->in.states_changed = true;
    return true;
}

static erps_time_t latch_time(const struct rt_latch *l)
{
    return l->fell ? l->fell_at : l->changed_at;
}

/* The state for the ERPS thread. If a failure is over already, it gets that first and the present state
 * the next time. */
static unsigned latch_take(struct rt_latch *l)
{
    unsigned state = (unsigned)l->state | l->fell;
    l->changed = state != l->state;
    l->fell = 0;
    return state;
}

/* Lock held. True: something is new for the ERPS thread. */
static bool port_set(erps_rt_t *rt, struct rt_port *p, unsigned reason, bool failed, erps_time_t when)
{
    unsigned state = failed ? p->in.state | reason : p->in.state & ~reason;
    return erpsi_rt_latch_set(rt, &p->in, state, reason, when);
}

erps_err_t erps_rt_link(erps_rt_t *rt, uint32_t port, bool up)
{
    if (!rt)
        return ERPS_E_INVAL;
    erps_time_t when = erpsi_rt_now(rt);
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    /* With port_link() a ring asks for the state when it starts: no need to remember other ports. */
    struct rt_port *p = rt->p.port_link ? port_find(rt, port) : port_find_or_add(rt, port);
    erps_err_t rc = p || rt->p.port_link ? ERPS_OK : ERPS_E_NOSPACE;
    if (p)
        p->link_reports++;
    bool signal = p && port_set(rt, p, ERPS_SF_LINK, !up, when) && erpsi_rt_post(rt);
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (signal)
        erpsi_rt_signal(rt);
    return rc;
}

erps_err_t erps_rt_sf(erps_rt_t *rt, uint32_t port, bool failed)
{
    if (!rt)
        return ERPS_E_INVAL;
    erps_time_t when = erpsi_rt_now(rt);
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    struct rt_port *p = failed ? port_find_or_add(rt, port) : port_find(rt, port);
    erps_err_t rc = p || !failed ? ERPS_OK : ERPS_E_NOSPACE;
    bool signal = p && port_set(rt, p, ERPS_SF_EXTERNAL, failed, when) && erpsi_rt_post(rt);
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (signal)
        erpsi_rt_signal(rt);
    return rc;
}

erps_err_t erps_rt_cc_event(erps_rt_t *rt, uint32_t id, unsigned set, unsigned clear)
{
    /* Only these tell whether CCM of the peer arrive. */
    const unsigned decided = ERPS_CC_LOC | ERPS_CC_RDI;
    if (!rt || ((set | clear) & ~ERPS_CC_ALL) != 0u)
        return ERPS_E_INVAL;
    if (((set | clear) & decided) != 0u)
        clear |= ERPS_CC_PENDING;
    erps_time_t when = erpsi_rt_now(rt);
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    struct rt_cc *s = rt->in.cc;
    while (s && (s->cfg.id != id || !s->hardware))
        s = s->next;
    erps_err_t rc = s ? ERPS_OK : ERPS_E_NOTFOUND;
    rt->in.stale_cc_events += !s;
    bool signal = s && erpsi_rt_latch_set(rt, &s->in, (s->in.state & ~clear) | set, ERPS_CC_SF_MASK, when) &&
                  erpsi_rt_post(rt);
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (signal)
        erpsi_rt_signal(rt);
    return rc;
}

/* Lock held. Drop a port that no ring uses, if its state can be asked for later. */
static void port_forget(erps_rt_t *rt, struct rt_port *p)
{
    if (p->users == 0u && rt->p.port_link && (p->in.state & ERPS_SF_EXTERNAL) == 0u)
        *p = rt->in.ports[--rt->in.n_ports];
}

/* Each state gives up to two events: it failed (even if it works again now), and the present state. */
bool erpsi_rt_event_next(erps_rt_t *rt, erps_time_t limit, struct rt_event *out)
{
    struct rt_latch *first = NULL;
    struct rt_port *port = NULL;
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    if (rt->in.states_changed) {
        out->when = ERPS_TIME_NEVER;
        for (uint32_t i = 0; i < rt->in.n_ports; i++) {
            struct rt_port *p = &rt->in.ports[i];
            if (p->in.changed && latch_time(&p->in) < out->when) {
                port = p;
                first = &p->in;
                out->when = latch_time(first);
                out->port = p->port;
                out->cc = NULL;
            }
        }
        for (struct rt_cc *s = rt->in.cc; s; s = s->next) {
            if (s->in.changed && latch_time(&s->in) < out->when) {
                port = NULL;
                first = &s->in;
                out->when = latch_time(first);
                out->port = s->cfg.port;
                out->cc = s;
            }
        }
        rt->in.states_changed = first != NULL;
    }
    bool found = first && out->when <= limit;
    if (found) {
        out->state = latch_take(first);
        if (port && !first->changed)
            port_forget(rt, port);
    }
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    return found;
}

/* Ask the platform for the link state of @port, which has a place, and return its ERPS_SF_*. If something
 * else was reported in the meantime, nobody knows which is newer: the report stays, and *known = false.
 * Rings that run already get the change as an event; for the @first one the return value is enough. Only the
 * ERPS thread removes places, so p stays valid. */
static unsigned port_refresh(erps_rt_t *rt, uint32_t port, bool first, bool *known)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    struct rt_port *p = port_find(rt, port);
    uint32_t reports = p ? p->link_reports : 0u;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    *known = true;
    if (!p)
        return 0;
    int up = -1;
    erps_time_t begin = erpsi_rt_now(rt);
    if (rt->p.port_link) {
        up = rt->p.port_link(rt->ctx, port);
        erpsi_rt_call_end(rt, "port_link", begin);
        *known = up >= 0;
    }
    bool signal = false;
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    if (up >= 0 && p->link_reports == reports)
        signal = port_set(rt, p, ERPS_SF_LINK, up == 0, begin) && !first && erpsi_rt_post(rt);
    else if (up >= 0)
        *known = (up == 0) == ((p->in.state & ERPS_SF_LINK) != 0u);
    if (first) {
        p->in.changed = false;
        p->in.fell = 0;
    }
    unsigned reasons = p->in.state;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (signal)
        erpsi_rt_signal(rt);
    return reasons;
}

erps_err_t erpsi_rt_port_use(erps_rt_t *rt, uint32_t port, unsigned *reasons)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    struct rt_port *p = port_find_or_add(rt, port);
    bool first = p && p->users++ == 0u;
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (!p)
        return ERPS_E_NOSPACE;
    bool known;
    *reasons = port_refresh(rt, port, first, &known);
    if (!known)
        erpsi_rt_ask_again(rt);
    return ERPS_OK;
}

void erpsi_rt_port_release(erps_rt_t *rt, uint32_t port)
{
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    struct rt_port *p = port_find(rt, port);
    if (p && p->users) {
        p->users--;
        port_forget(rt, p);
    }
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
}

bool erpsi_rt_ports_refresh(erps_rt_t *rt)
{
    bool all_known = true;
    for (uint32_t i = 0;; i++) {
        ERPS_PORT_MUTEX_LOCK(&rt->lock);
        bool more = i < rt->in.n_ports;
        bool used = more && rt->in.ports[i].users != 0u;
        uint32_t port = more ? rt->in.ports[i].port : 0u;
        ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
        if (!more)
            return all_known;
        bool known = true;
        if (used)
            (void)port_refresh(rt, port, false, &known);
        all_known = all_known && known;
    }
}

void erps_rt_resync(erps_rt_t *rt)
{
    if (!rt)
        return;
    ERPS_PORT_MUTEX_LOCK(&rt->lock);
    rt->in.resync = true;
    bool signal = erpsi_rt_post(rt);
    ERPS_PORT_MUTEX_UNLOCK(&rt->lock);
    if (signal)
        erpsi_rt_signal(rt);
}

/* ---- lifecycle -------------------------------------------------------------------------------- */

erps_err_t erpsi_rt_inbox_open(erps_rt_t *rt, uint32_t frames, uint32_t max_ports)
{
    if (ERPS_PORT_MUTEX_INIT(&rt->lock) != 0)
        return ERPS_E_PLATFORM;
    rt->in.woken = true; /* no wakeup() before the first round, which looks at everything */
    rt->in.max_ports = max_ports;
    rt->in.ports = (struct rt_port *)ERPS_PORT_MALLOC(max_ports * sizeof *rt->in.ports);
    if (!rt->in.ports || queue_open(&rt->in.raps, frames) != ERPS_OK) {
        erpsi_rt_inbox_close(rt);
        return ERPS_E_NOMEM;
    }
    return ERPS_OK;
}

void erpsi_rt_inbox_close(erps_rt_t *rt)
{
    ERPS_PORT_FREE(rt->in.raps.slot);
    ERPS_PORT_FREE(rt->in.ports);
    ERPS_PORT_MUTEX_DESTROY(&rt->lock);
}
