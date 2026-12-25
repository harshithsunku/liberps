/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* Instance manager — see include/erps/erps_mgr.h. */
#include "erps_internal.h"
#include "erps/erps_mgr.h"

/*
 * Callbacks run inside erps_mgr_*() calls and may add or remove rings, or destroy the manager.
 * While a call walks the list (depth > 0), removal only clears the slot and destruction is
 * deferred; the outermost call compacts the list and frees the manager.
 */
struct slot {
    erps_t *e;             /* NULL = removed while the list was being walked */
    uint32_t handle[2];    /* what a received frame is matched with; fixed for the life of a ring */
    uint16_t vid;
    uint8_t ring_id;
};

struct erps_mgr {
    struct slot *slot;
    size_t n, cap;
    unsigned depth;
    bool holes;
    bool destroy_pending;
    erps_mgr_unmatched_t unmatched;
};

erps_mgr_t *erps_mgr_create(void)
{
    erps_mgr_t *m = (erps_mgr_t *)ERPS_PORT_MALLOC(sizeof *m);
    if (m)
        ERPS_PORT_MEMSET(m, 0, sizeof *m);
    return m;
}

static void mgr_free(erps_mgr_t *m)
{
    for (size_t i = 0; i < m->n; i++)
        erps_destroy(m->slot[i].e); /* accepts NULL */
    ERPS_PORT_FREE(m->slot);
    ERPS_PORT_FREE(m);
}

void erps_mgr_destroy(erps_mgr_t *m)
{
    if (!m)
        return;
    if (m->depth) {
        m->destroy_pending = true;
        return;
    }
    mgr_free(m);
}

static void walk_begin(erps_mgr_t *m)
{
    m->depth++;
}

static void walk_end(erps_mgr_t *m)
{
    if (--m->depth)
        return;
    if (m->destroy_pending) {
        mgr_free(m);
        return;
    }
    if (m->holes) {
        size_t k = 0;
        for (size_t i = 0; i < m->n; i++)
            if (m->slot[i].e)
                m->slot[k++] = m->slot[i];
        m->n = k;
        m->holes = false;
    }
}

static bool shares_port(const erps_config_t *a, const erps_config_t *b)
{
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 2; j++)
            if (a->port[i].handle == b->port[j].handle)
                return true;
    return false;
}

static bool grow(erps_mgr_t *m)
{
    size_t cap = m->cap ? m->cap * 2 : 4;
    struct slot *p = (struct slot *)ERPS_PORT_MALLOC(cap * sizeof *p);
    if (!p)
        return false;
    if (m->n)
        ERPS_PORT_MEMCPY(p, m->slot, m->n * sizeof *p);
    ERPS_PORT_FREE(m->slot);
    m->slot = p;
    m->cap = cap;
    return true;
}

erps_err_t erps_mgr_add(erps_mgr_t *m, const erps_config_t *cfg, const erps_ops_t *ops,
                        void *user, erps_t **out)
{
    if (!m || !cfg || !out)
        return ERPS_E_INVAL;
    if (!memchr(cfg->name, '\0', sizeof cfg->name) || !cfg->name[0])
        return ERPS_E_CONFIG;
    if (cfg->port[0].handle == cfg->port[1].handle)
        return ERPS_E_CONFIG;
    for (size_t i = 0; i < m->n; i++) {
        if (!m->slot[i].e)
            continue;
        const erps_config_t *c = &m->slot[i].e->cfg;
        if (strcmp(c->name, cfg->name) == 0)
            return ERPS_E_EXISTS;
        if (shares_port(c, cfg) && c->ring_id == cfg->ring_id && c->raps_vid == cfg->raps_vid)
            return ERPS_E_EXISTS;
    }
    if (m->n == m->cap && !grow(m))
        return ERPS_E_NOMEM;
    erps_err_t rc = erps_create(cfg, ops, user, out);
    if (rc != ERPS_OK)
        return rc;
    struct slot *s = &m->slot[m->n++];
    s->e = *out;
    s->handle[0] = cfg->port[0].handle;
    s->handle[1] = cfg->port[1].handle;
    s->vid = cfg->raps_vid;
    s->ring_id = cfg->ring_id;
    return ERPS_OK;
}

erps_err_t erps_mgr_remove(erps_mgr_t *m, erps_t *e)
{
    if (!m || !e)
        return ERPS_E_INVAL;
    for (size_t i = 0; i < m->n; i++) {
        if (m->slot[i].e == e) {
            erps_destroy(e); /* deferred by the core if e is the one calling us */
            if (m->depth) {
                m->slot[i].e = NULL;
                m->holes = true;
            } else {
                memmove(&m->slot[i], &m->slot[i + 1], (m->n - i - 1) * sizeof *m->slot);
                m->n--;
            }
            return ERPS_OK;
        }
    }
    return ERPS_E_NOTFOUND;
}

erps_t *erps_mgr_find(const erps_mgr_t *m, const char *name)
{
    if (!m || !name)
        return NULL;
    for (size_t i = 0; i < m->n; i++)
        if (m->slot[i].e && strcmp(m->slot[i].e->cfg.name, name) == 0)
            return m->slot[i].e;
    return NULL;
}

size_t erps_mgr_count(const erps_mgr_t *m)
{
    if (!m || !m->holes)
        return m ? m->n : 0;
    size_t k = 0;
    for (size_t i = 0; i < m->n; i++)
        k += m->slot[i].e != NULL;
    return k;
}

erps_t *erps_mgr_at(const erps_mgr_t *m, size_t i)
{
    if (!m || i >= m->n)
        return NULL;
    if (!m->holes)
        return m->slot[i].e;
    for (size_t j = 0; j < m->n; j++)
        if (m->slot[j].e && i-- == 0)
            return m->slot[j].e;
    return NULL;
}

/* The instance and ring port a frame belongs to, or NULL. */
static erps_t *demux(const erps_mgr_t *m, uint32_t handle, uint16_t vid, uint8_t ring_id,
                     erps_port_t *port)
{
    for (size_t i = 0; i < m->n; i++) {
        const struct slot *s = &m->slot[i];
        if (s->vid != vid || s->ring_id != ring_id || !s->e)
            continue;
        if (s->handle[0] == handle || s->handle[1] == handle) {
            *port = s->handle[0] == handle ? ERPS_PORT0 : ERPS_PORT1;
            return s->e;
        }
    }
    return NULL;
}

erps_err_t erps_mgr_rx_frame(erps_mgr_t *m, uint32_t handle, const uint8_t *frame, size_t len,
                             erps_time_t now)
{
    if (!m || (!frame && len))
        return ERPS_E_INVAL;
    erps_eth_t eth;
    uint8_t ring_id;
    if (erps_eth_parse(frame, len, &eth) != ERPS_DROP_NONE ||
        !erps_is_raps_dmac(eth.dst, &ring_id))
        return ERPS_E_NOTFOUND;
    erps_port_t port = ERPS_PORT0;
    erps_t *e = eth.tagged ? demux(m, handle, eth.vid, ring_id, &port) : NULL;
    if (!e) {
        m->unmatched.count++;
        m->unmatched.handle = handle;
        m->unmatched.vid = eth.vid;
        m->unmatched.ring_id = ring_id;
        m->unmatched.when = now;
        return ERPS_E_NOTFOUND;
    }
    walk_begin(m);
    erps_err_t rc = erps_rx_frame(e, port, frame, len, now);
    walk_end(m);
    return rc;
}

void erps_mgr_get_unmatched(const erps_mgr_t *m, erps_mgr_unmatched_t *out)
{
    if (!out)
        return;
    if (m)
        *out = m->unmatched;
    else
        ERPS_PORT_MEMSET(out, 0, sizeof *out);
}

void erps_mgr_clear_unmatched(erps_mgr_t *m)
{
    if (m)
        ERPS_PORT_MEMSET(&m->unmatched, 0, sizeof m->unmatched);
}

erps_err_t erps_mgr_set_signal_fail(erps_mgr_t *m, uint32_t handle, bool ssf, erps_time_t now)
{
    if (!m)
        return ERPS_E_INVAL;
    erps_err_t rc = ERPS_E_NOTFOUND;
    walk_begin(m);
    /* Rings added by a callback are appended: they see the event too, which is harmless. */
    for (size_t i = 0; i < m->n && !m->destroy_pending; i++) {
        for (int p = 0; p < 2; p++) {
            erps_t *e = m->slot[i].e; /* re-read: the previous port's callback may have removed it */
            if (!e || m->slot[i].handle[p] != handle)
                continue;
            erps_err_t r = erps_set_signal_fail(e, (erps_port_t)p, ssf, now);
            if (rc == ERPS_E_NOTFOUND || r != ERPS_OK)
                rc = r;
        }
    }
    walk_end(m);
    return rc;
}

erps_err_t erps_mgr_poll(erps_mgr_t *m, erps_time_t now)
{
    if (!m)
        return ERPS_E_INVAL;
    walk_begin(m);
    for (size_t i = 0; i < m->n && !m->destroy_pending; i++)
        if (m->slot[i].e && erpsi_next(m->slot[i].e) <= now)
            erps_poll(m->slot[i].e, now);
    walk_end(m);
    return ERPS_OK;
}

erps_time_t erps_mgr_next_deadline(const erps_mgr_t *m)
{
    erps_time_t t = ERPS_TIME_NEVER;
    if (!m)
        return t;
    for (size_t i = 0; i < m->n; i++) {
        if (m->slot[i].e) {
            erps_time_t d = erpsi_next(m->slot[i].e);
            t = d < t ? d : t;
        }
    }
    return t;
}
