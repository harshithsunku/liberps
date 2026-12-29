/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* A NOS that replaces every macro of erps_port.h (see test_port.c). */
#ifndef NOS_PORT_H
#define NOS_PORT_H

#include <semaphore.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#include <sstream> /* a C++ body must work when the library is built as C++ */
extern "C" {
#endif
void nos_log(int level, unsigned cat, const char *ring, const char *text);
void nos_panic(const char *text);
void *nos_malloc(size_t size);
void nos_free(void *p);
void *nos_memcpy(void *dst, const void *src, size_t n);
void *nos_memset(void *dst, int value, size_t n);
int nos_snprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int nos_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
    __attribute__((format(printf, 3, 0)));

typedef struct {
    pthread_mutex_t m;
} nos_mutex_t;
typedef struct {
    sem_t s;
} nos_event_t;
typedef struct {
    pthread_t id;
    void (*fn)(void *);
    void *arg;
} nos_thread_t;
int nos_mutex_init(nos_mutex_t *m);
void nos_mutex_lock(nos_mutex_t *m);
void nos_mutex_unlock(nos_mutex_t *m);
void nos_mutex_destroy(nos_mutex_t *m);
int nos_event_init(nos_event_t *e);
void nos_event_set(nos_event_t *e);
void nos_event_wait(nos_event_t *e, uint64_t us);
void nos_event_destroy(nos_event_t *e);
int nos_thread_create(nos_thread_t *t, void (*fn)(void *), void *arg);
void nos_thread_join(nos_thread_t *t);
unsigned long nos_thread_self(void);
uint64_t nos_now(void);
/* A macro may use its arguments more than once: the library must not give it one that does something. */
#define TWICE(x) ((void)(x))

#ifdef __cplusplus
}
#define ERPS_PORT_LOG(level, cat, ring, text)                                                \
    do {                                                                                     \
        TWICE(level), TWICE(cat), TWICE(ring), TWICE(text);                                  \
        std::ostringstream line;                                                             \
        line << (text);                                                                      \
        nos_log((level), (cat), (ring), line.str().c_str());                                 \
    } while (0)
#else
#define ERPS_PORT_LOG(level, cat, ring, text)                                                \
    (TWICE(level), TWICE(cat), TWICE(ring), TWICE(text), nos_log((level), (cat), (ring), (text)))
#endif

#define ERPS_PORT_LOG_MAX 3 /* debug and trace are not compiled in */
#define ERPS_PORT_LOG_LEN 40
#define ERPS_PORT_PANIC(text) (TWICE(text), nos_panic(text))
#define ERPS_PORT_MALLOC(size) (TWICE(size), nos_malloc(size))
#define ERPS_PORT_FREE(ptr) (TWICE(ptr), nos_free(ptr))
#define ERPS_PORT_MEMCPY(dst, src, n) (TWICE(dst), TWICE(src), TWICE(n), nos_memcpy((dst), (src), (n)))
#define ERPS_PORT_MEMSET(dst, value, n) (TWICE(dst), TWICE(value), TWICE(n), nos_memset((dst), (value), (n)))
#define ERPS_PORT_SNPRINTF(...) nos_snprintf(__VA_ARGS__)
#define ERPS_PORT_VSNPRINTF(buf, size, fmt, ap)                                              \
    (TWICE(buf), TWICE(size), TWICE(fmt), nos_vsnprintf((buf), (size), (fmt), (ap)))
#define ERPS_HISTORY_MAX 8
#define ERPS_PORT_LOG_KEEP 30
#define ERPS_PORT_FRAME_MAX 100

#define ERPS_PORT_MUTEX_T nos_mutex_t
#define ERPS_PORT_MUTEX_INIT(m) (TWICE(m), nos_mutex_init(m))
#define ERPS_PORT_MUTEX_LOCK(m) (TWICE(m), nos_mutex_lock(m))
#define ERPS_PORT_MUTEX_UNLOCK(m) (TWICE(m), nos_mutex_unlock(m))
#define ERPS_PORT_MUTEX_DESTROY(m) (TWICE(m), nos_mutex_destroy(m))
#define ERPS_PORT_EVENT_T nos_event_t
#define ERPS_PORT_EVENT_INIT(e) (TWICE(e), nos_event_init(e))
#define ERPS_PORT_EVENT_SET(e) (TWICE(e), nos_event_set(e))
#define ERPS_PORT_EVENT_WAIT(e, us) (TWICE(e), TWICE(us), nos_event_wait((e), (us)))
#define ERPS_PORT_EVENT_DESTROY(e) (TWICE(e), nos_event_destroy(e))
#define ERPS_PORT_THREAD_T nos_thread_t
#define ERPS_PORT_THREAD_CREATE(t, fn, arg) (TWICE(t), TWICE(fn), TWICE(arg), nos_thread_create((t), (fn), (arg)))
#define ERPS_PORT_THREAD_JOIN(t) (TWICE(t), nos_thread_join(t))
#define ERPS_PORT_THREAD_ID_T unsigned long
#define ERPS_PORT_THREAD_SELF() nos_thread_self()
#define ERPS_PORT_THREAD_SAME(a, b) ((a) == (b))
#define ERPS_PORT_NOW_US() nos_now()

#endif
