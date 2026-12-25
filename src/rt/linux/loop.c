/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Waiting on Linux: one epoll descriptor holds an eventfd (another thread has put something into the
 * inbox), a timerfd (next deadline) and the descriptors of the platform. An event loop of the host can
 * watch the epoll descriptor itself, see erps_rt_fd().
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../rt_internal.h"

#if ERPS_PORT_LINUX_LOOP
#include <errno.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

#define EVENTS_PER_ROUND 32

/* A watched descriptor. The generation tells an event of a descriptor that was removed, and whose number
 * is in use again, from an event of its successor. */
struct rt_source {
    struct rt_source *next;
    int fd;
    uint32_t generation;
    erps_rt_fd_fn fn;
    void *ctx;
};

enum { ID_WAKE = 1, ID_TIMER = 2, ID_FIRST_SOURCE = 16 };

struct rt_loop {
    int epoll_fd, wake_fd, timer_fd;
    struct rt_source *sources;
    uint32_t generation;
    erps_time_t armed; /* deadline the timer is set to */
};

static int ctl(struct rt_loop *l, int op, int fd, uint32_t events, uint32_t id)
{
    struct epoll_event ev;
    ERPS_PORT_MEMSET(&ev, 0, sizeof ev);
    ev.events = events;
    ev.data.u64 = ((uint64_t)id << 32) | (uint32_t)fd;
    return epoll_ctl(l->epoll_fd, op, fd, &ev);
}

erps_err_t erpsi_rt_loop_open(erps_rt_t *rt)
{
    struct rt_loop *l = (struct rt_loop *)ERPS_PORT_MALLOC(sizeof *l);
    if (!l)
        return ERPS_E_NOMEM;
    ERPS_PORT_MEMSET(l, 0, sizeof *l);
    rt->loop = l;
    l->generation = ID_FIRST_SOURCE;
    l->armed = ERPS_TIME_NEVER;
    l->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    l->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    l->timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (l->epoll_fd < 0 || l->wake_fd < 0 || l->timer_fd < 0 ||
        ctl(l, EPOLL_CTL_ADD, l->wake_fd, EPOLLIN, ID_WAKE) != 0 ||
        ctl(l, EPOLL_CTL_ADD, l->timer_fd, EPOLLIN, ID_TIMER) != 0) {
        erpsi_rt_loop_close(rt);
        return ERPS_E_PLATFORM;
    }
    return ERPS_OK;
}

void erpsi_rt_loop_close(erps_rt_t *rt)
{
    struct rt_loop *l = rt->loop;
    if (!l)
        return;
    while (l->sources) {
        struct rt_source *s = l->sources;
        l->sources = s->next;
        ERPS_PORT_FREE(s);
    }
    if (l->timer_fd >= 0)
        (void)close(l->timer_fd);
    if (l->wake_fd >= 0)
        (void)close(l->wake_fd);
    if (l->epoll_fd >= 0)
        (void)close(l->epoll_fd);
    ERPS_PORT_FREE(l);
    rt->loop = NULL;
}

/* From any thread. The only possible error, a full counter, means that it is already readable. */
void erpsi_rt_loop_signal(erps_rt_t *rt)
{
    const uint64_t one = 1;
    ssize_t n;
    do {
        n = write(rt->loop->wake_fd, &one, sizeof one);
    } while (n < 0 && errno == EINTR);
}

/* Set the timer to @deadline. A deadline in the past fires at once. */
void erpsi_rt_loop_arm(erps_rt_t *rt, erps_time_t deadline)
{
    struct rt_loop *l = rt->loop;
    if (deadline == l->armed)
        return;
    struct itimerspec ts;
    ERPS_PORT_MEMSET(&ts, 0, sizeof ts);
    if (deadline != ERPS_TIME_NEVER) {
        /* relative, because the platform may have a clock of its own */
        const erps_time_t day = ERPS_SEC(86400);
        erps_time_t now = erpsi_rt_now(rt);
        erps_time_t wait = deadline > now ? deadline - now : 0;
        wait = wait < day ? wait : day;
        ts.it_value.tv_sec = (time_t)(wait / 1000000u);
        ts.it_value.tv_nsec = (long)(wait % 1000000u) * 1000 + 1; /* 0 would stop the timer */
    }
    if (timerfd_settime(l->timer_fd, 0, &ts, NULL) == 0)
        l->armed = deadline;
}

static struct rt_source *find(struct rt_loop *l, int fd)
{
    for (struct rt_source *s = l->sources; s; s = s->next)
        if (s->fd == fd)
            return s;
    return NULL;
}

static void drain(int fd)
{
    uint64_t count;
    while (read(fd, &count, sizeof count) < 0 && errno == EINTR)
        ;
}

/* Wait until something happens (or not at all, if @wait is false), then serve the descriptors. The
 * inbox and the timers are the business of the caller. */
erps_err_t erpsi_rt_loop_poll(erps_rt_t *rt, bool wait)
{
    struct rt_loop *l = rt->loop;
    struct epoll_event ev[EVENTS_PER_ROUND];
    int n;
    do {
        n = epoll_wait(l->epoll_fd, ev, EVENTS_PER_ROUND, wait ? -1 : 0);
    } while (n < 0 && errno == EINTR);
    if (n < 0)
        return ERPS_E_PLATFORM;
    erpsi_rt_awake(rt); /* what the functions below put into the inbox needs no signal */
    rt->polling = true;
    for (int i = 0; i < n; i++) {
        uint32_t id = (uint32_t)(ev[i].data.u64 >> 32);
        int fd = (int)(uint32_t)ev[i].data.u64;
        if (id == ID_WAKE) {
            drain(fd);
        } else if (id == ID_TIMER) {
            drain(fd);
            l->armed = ERPS_TIME_NEVER; /* it has fired: set it again even for the same deadline */
        } else {
            struct rt_source *s = find(l, fd);
            if (!s || s->generation != id)
                continue; /* removed by a function called just before */
            unsigned events = 0;
            if (ev[i].events & EPOLLIN)
                events |= ERPS_FD_READ;
            if (ev[i].events & EPOLLOUT)
                events |= ERPS_FD_WRITE;
            if (ev[i].events & (EPOLLERR | EPOLLHUP))
                events |= ERPS_FD_ERROR;
            s->fn(s->ctx, fd, events);
        }
    }
    rt->polling = false;
    return ERPS_OK;
}

static uint32_t to_epoll(unsigned events)
{
    return ((events & ERPS_FD_READ) ? (uint32_t)EPOLLIN : 0u) |
           ((events & ERPS_FD_WRITE) ? (uint32_t)EPOLLOUT : 0u);
}

erps_err_t erps_rt_fd_add(erps_rt_t *rt, int fd, unsigned events, erps_rt_fd_fn fn, void *ctx)
{
    if (!rt || fd < 0 || !fn)
        return ERPS_E_INVAL;
    struct rt_loop *l = rt->loop;
    if (find(l, fd))
        return ERPS_E_EXISTS;
    struct rt_source *s = (struct rt_source *)ERPS_PORT_MALLOC(sizeof *s);
    if (!s)
        return ERPS_E_NOMEM;
    s->fd = fd;
    s->fn = fn;
    s->ctx = ctx;
    s->generation = l->generation++;
    if (l->generation < ID_FIRST_SOURCE)
        l->generation = ID_FIRST_SOURCE;
    if (ctl(l, EPOLL_CTL_ADD, fd, to_epoll(events), s->generation) != 0) {
        ERPS_PORT_FREE(s);
        return ERPS_E_PLATFORM;
    }
    s->next = l->sources;
    l->sources = s;
    return ERPS_OK;
}

erps_err_t erps_rt_fd_mod(erps_rt_t *rt, int fd, unsigned events)
{
    if (!rt || fd < 0)
        return ERPS_E_INVAL;
    struct rt_source *s = find(rt->loop, fd);
    if (!s)
        return ERPS_E_NOTFOUND;
    return ctl(rt->loop, EPOLL_CTL_MOD, fd, to_epoll(events), s->generation) == 0 ? ERPS_OK
                                                                                 : ERPS_E_PLATFORM;
}

erps_err_t erps_rt_fd_del(erps_rt_t *rt, int fd)
{
    if (!rt || fd < 0)
        return ERPS_E_INVAL;
    struct rt_loop *l = rt->loop;
    for (struct rt_source **it = &l->sources; *it; it = &(*it)->next) {
        struct rt_source *s = *it;
        if (s->fd != fd)
            continue;
        *it = s->next;
        ERPS_PORT_FREE(s);
        /* An error means that fd is already closed: then the kernel has removed it. */
        (void)epoll_ctl(l->epoll_fd, EPOLL_CTL_DEL, fd, NULL);
        return ERPS_OK;
    }
    return ERPS_E_NOTFOUND;
}

int erps_rt_fd(const erps_rt_t *rt)
{
    return rt ? rt->loop->epoll_fd : -1;
}
#else
typedef int erps_rt_no_linux_loop; /* C does not allow an empty source file */
#endif
