/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* POSIX defaults of the operating system macros in erps_port.h. Empty when a NOS replaces them. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "rt_internal.h"

#if defined(ERPS_PORT_POSIX_THREADS) || defined(ERPS_PORT_POSIX_CLOCK)
#include <time.h>

static uint64_t monotonic_us(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
#else
typedef int erps_port_no_posix; /* C does not allow an empty source file */
#endif

#ifdef ERPS_PORT_POSIX_CLOCK
uint64_t erps_port_now_us(void)
{
    return monotonic_us();
}
#endif

#ifdef ERPS_PORT_POSIX_THREADS
#include <signal.h>
#include <stdlib.h>

int erps_port_event_init(erps_port_event_t *e)
{
    pthread_condattr_t attr;
    e->set = 0;
    if (pthread_mutex_init(&e->lock, NULL) != 0)
        return -1;
    if (pthread_condattr_init(&attr) != 0) {
        pthread_mutex_destroy(&e->lock);
        return -1;
    }
    int rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (rc == 0)
        rc = pthread_cond_init(&e->cond, &attr);
    pthread_condattr_destroy(&attr);
    if (rc != 0)
        pthread_mutex_destroy(&e->lock);
    return rc != 0 ? -1 : 0;
}

/* The signal is sent under the lock: the waiter can destroy the event as soon as it has the lock. */
void erps_port_event_set(erps_port_event_t *e)
{
    pthread_mutex_lock(&e->lock);
    e->set = 1;
    pthread_cond_signal(&e->cond);
    pthread_mutex_unlock(&e->lock);
}

void erps_port_event_wait(erps_port_event_t *e, uint64_t us)
{
    struct timespec until = { 0, 0 };
    if (us != ERPS_PORT_FOREVER) {
        const uint64_t hour = 3600000000u; /* enough: the caller looks again; keeps 32-bit time_t valid */
        uint64_t t = monotonic_us() + (us < hour ? us : hour);
        until.tv_sec = (time_t)(t / 1000000u);
        until.tv_nsec = (long)(t % 1000000u) * 1000;
    }
    pthread_mutex_lock(&e->lock);
    int rc = 0;
    while (!e->set && rc == 0)
        rc = us == ERPS_PORT_FOREVER ? pthread_cond_wait(&e->cond, &e->lock)
                                     : pthread_cond_timedwait(&e->cond, &e->lock, &until);
    e->set = 0;
    pthread_mutex_unlock(&e->lock);
}

void erps_port_event_destroy(erps_port_event_t *e)
{
    pthread_cond_destroy(&e->cond);
    pthread_mutex_destroy(&e->lock);
}

struct start {
    void (*fn)(void *);
    void *arg;
};

static void *trampoline(void *p)
{
    struct start s = *(struct start *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}

/* All signals stay with the threads of the application. */
int erps_port_thread_create(pthread_t *t, void (*fn)(void *), void *arg)
{
    struct start *s = (struct start *)malloc(sizeof *s);
    if (!s)
        return -1;
    s->fn = fn;
    s->arg = arg;
    sigset_t all, old;
    sigfillset(&all);
    int rc = pthread_sigmask(SIG_SETMASK, &all, &old);
    if (rc == 0) {
        rc = pthread_create(t, NULL, trampoline, s);
        pthread_sigmask(SIG_SETMASK, &old, NULL);
    }
    if (rc != 0)
        free(s);
    return rc != 0 ? -1 : 0;
}
#endif
