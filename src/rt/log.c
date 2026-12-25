/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* Messages of the rings and of the runtime: to the platform, to monitors, and into the kept log. */
#include "rt_internal.h"

void erpsi_rt_copy_text(char *dst, size_t size, const char *src)
{
    size_t n = strlen(src);
    if (n >= size)
        n = size - 1u;
    ERPS_PORT_MEMCPY(dst, src, n);
    dst[n] = '\0';
}

void erpsi_rt_log_write(erps_rt_t *rt, const erps_log_record_t *rec)
{
    struct rt_log_entry *en = &rt->log[rt->log_next++ % rt->log_size];
    en->time = rec->time;
    en->cat = rec->category;
    en->level = (uint8_t)rec->level;
    erpsi_rt_copy_text(en->ring, sizeof en->ring, rec->ring);
    erpsi_rt_copy_text(en->text, sizeof en->text, rec->text);

    for (const struct rt_monitor *m = rt->monitors, *next; m; m = next) {
        next = m->next; /* the function may remove its monitor */
        m->fn(m->ctx, rec);
    }
    if (rt->p.log)
        rt->p.log(rt->ctx, rec);
    else
        ERPS_PORT_LOG((int)rec->level, rec->category, rec->ring, rec->text);
}

/* Messages can quote what a user typed: that must not forge log lines or control a terminal. */
static void make_printable(char *text)
{
    for (; *text; text++)
        if (*text < ' ' || *text > '~')
            *text = '?';
}

void erpsi_rt_log(erps_rt_t *rt, erps_log_level_t lvl, unsigned cat, const char *ring, const char *fmt, ...)
{
    if ((int)lvl > ERPS_PORT_LOG_MAX || (lvl > rt->log_level && (rt->debug & cat) == 0u))
        return;
    char text[ERPS_PORT_LOG_LEN];
    va_list ap;
    va_start(ap, fmt);
    (void)ERPS_PORT_VSNPRINTF(text, sizeof text, fmt, ap);
    va_end(ap);
    make_printable(text);
    erps_log_record_t rec;
    rec.level = lvl;
    rec.category = cat;
    rec.ring = ring ? ring : "-";
    rec.text = text;
    rec.time = rt->now;
    erpsi_rt_log_write(rt, &rec);
}

void erps_rt_log(erps_rt_t *rt, erps_log_level_t level, const char *ring, const char *text)
{
    if (rt && text && (unsigned)level <= ERPS_LOG_TRACE)
        erpsi_rt_log(rt, level, ERPS_CAT_PLATFORM, erps_name_valid(ring) ? ring : NULL, "%s", text);
}

uint32_t erpsi_rt_log_count(const erps_rt_t *rt)
{
    return rt->log_next < rt->log_size ? (uint32_t)rt->log_next : rt->log_size;
}

const struct rt_log_entry *erpsi_rt_log_at(const erps_rt_t *rt, uint32_t i)
{
    return &rt->log[(rt->log_next - erpsi_rt_log_count(rt) + i) % rt->log_size];
}

erps_err_t erpsi_rt_log_open(erps_rt_t *rt, uint32_t entries)
{
    rt->log = (struct rt_log_entry *)ERPS_PORT_MALLOC(entries * sizeof *rt->log);
    rt->log_size = entries;
    return rt->log ? ERPS_OK : ERPS_E_NOMEM;
}

void erpsi_rt_log_close(erps_rt_t *rt)
{
    ERPS_PORT_FREE(rt->log);
    rt->log = NULL;
}
