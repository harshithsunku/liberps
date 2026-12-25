/* SPDX-License-Identifier: Apache-2.0 */
/* Instance manager — see include/erps/erps_mgr.h. */
#include "erps/erps_mgr.h"
#include "erps_internal.h"

#include <stdlib.h>
#include <string.h>

/*
 * Callbacks run inside erps_mgr_*() calls and may add or remove rings, or destroy the manager.
 * While a call walks the list (depth > 0), removal only clears the slot and destruction is
 * deferred; the outermost call compacts the list and frees the manager.
 */
struct erps_mgr {
    erps_t **inst;         /* NULL = removed while the list was being walked */
    size_t n, cap;
    unsigned depth;
    bool holes;
    bool destroy_pending;
    erps_mgr_unmatched_t unmatched;
};

erps_mgr_t *erps_mgr_create(void)
{
    return calloc(1, sizeof(struct erps_mgr));
}

static void mgr_free(erps_mgr_t *m)
{
    for (size_t i = 0; i < m->n; i++)
        erps_destroy(m->inst[i]); /* accepts NULL */
    free(m->inst);
    free(m);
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
            if (m->inst[i])
                m->inst[k++] = m->inst[i];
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
        if (!m->inst[i])
            continue;
        const erps_config_t *c = &m->inst[i]->cfg;
        if (strcmp(c->name, cfg->name) == 0)
            return ERPS_E_EXISTS;
        if (shares_port(c, cfg) && c->ring_id == cfg->ring_id && c->raps_vid == cfg->raps_vid)
            return ERPS_E_EXISTS;
    }
    if (m->n == m->cap) {
        size_t cap = m->cap ? m->cap * 2 : 4;
        erps_t **p = realloc(m->inst, cap * sizeof *p);
        if (!p)
            return ERPS_E_NOMEM;
        m->inst = p;
        m->cap = cap;
    }
    erps_err_t rc = erps_create(cfg, ops, user, out);
    if (rc != ERPS_OK)
        return rc;
    m->inst[m->n++] = *out;
    return ERPS_OK;
}

erps_err_t erps_mgr_remove(erps_mgr_t *m, erps_t *e)
{
    if (!m || !e)
        return ERPS_E_INVAL;
    for (size_t i = 0; i < m->n; i++) {
        if (m->inst[i] == e) {
            erps_destroy(e); /* deferred by the core if e is the one calling us */
            if (m->depth) {
                m->inst[i] = NULL;
                m->holes = true;
            } else {
                memmove(&m->inst[i], &m->inst[i + 1], (m->n - i - 1) * sizeof *m->inst);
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
        if (m->inst[i] && strcmp(m->inst[i]->cfg.name, name) == 0)
            return m->inst[i];
    return NULL;
}

size_t erps_mgr_count(const erps_mgr_t *m)
{
    if (!m || !m->holes)
        return m ? m->n : 0;
    size_t k = 0;
    for (size_t i = 0; i < m->n; i++)
        k += m->inst[i] != NULL;
    return k;
}

erps_t *erps_mgr_at(const erps_mgr_t *m, size_t i)
{
    if (!m || i >= m->n)
        return NULL;
    if (!m->holes)
        return m->inst[i];
    for (size_t j = 0; j < m->n; j++)
        if (m->inst[j] && i-- == 0)
            return m->inst[j];
    return NULL;
}

/* The instance and ring port a frame belongs to, or NULL. */
static erps_t *demux(const erps_mgr_t *m, uint32_t handle, uint16_t vid, uint8_t ring_id,
                     erps_port_t *port)
{
    for (size_t i = 0; i < m->n; i++) {
        erps_t *e = m->inst[i];
        if (!e || e->cfg.raps_vid != vid || e->cfg.ring_id != ring_id)
            continue;
        for (int p = 0; p < 2; p++) {
            if (e->cfg.port[p].handle == handle) {
                *port = (erps_port_t)p;
                return e;
            }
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
        memset(out, 0, sizeof *out);
}

void erps_mgr_clear_unmatched(erps_mgr_t *m)
{
    if (m)
        memset(&m->unmatched, 0, sizeof m->unmatched);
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
            erps_t *e = m->inst[i]; /* re-read: the previous port's callback may have removed it */
            if (!e || e->cfg.port[p].handle != handle)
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
        if (m->inst[i] && erps_next_deadline(m->inst[i]) <= now)
            erps_poll(m->inst[i], now);
    walk_end(m);
    return ERPS_OK;
}

erps_time_t erps_mgr_next_deadline(const erps_mgr_t *m)
{
    erps_time_t t = ERPS_TIME_NEVER;
    if (!m)
        return t;
    for (size_t i = 0; i < m->n; i++) {
        erps_time_t d = erps_next_deadline(m->inst[i]); /* NEVER for NULL */
        if (d < t)
            t = d;
    }
    return t;
}
