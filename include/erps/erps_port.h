/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Porting header: everything in liberps that a network operating system may want to replace.
 *
 * Every macro below has a working default. To change some of them, choose one way:
 *
 *   1. Edit this file.
 *   2. Keep your changes outside the liberps tree (easier to update): write your own header with only
 *      the macros you want to change, and build the library with
 *          -DERPS_PORT_HEADER='"my_erps_port.h"'
 *      examples/my_erps_port.h is a template.
 *
 * The library sources compile as C11 and as C++17, so a macro body may contain C++ code, for example
 *      #define ERPS_PORT_LOG(level, cat, ring, text) MY_LOG(INFO) << (ring) << ": " << (text)
 *
 * No argument has a side effect, so a macro may use it more than once (a va_list only after va_copy()).
 *
 * Only the library sources include this file. Your own code needs erps.h and friends only.
 */
#ifdef ERPS_PORT_READS_YOURS
#error \
    "ERPS_PORT_HEADER leads back to erps/erps_port.h. Give your header another name, and do not include this one in it"
#endif
#ifndef ERPS_PORT_H
#define ERPS_PORT_H

#ifdef ERPS_PORT_HEADER
#define ERPS_PORT_READS_YOURS
#include ERPS_PORT_HEADER
#undef ERPS_PORT_READS_YOURS
#endif

/* ---- 1. Messages ------------------------------------------------------------------------------ */

/*
 * One finished log message, without a newline at the end. Used when the instance has no log callback.
 *   level   erps_log_level_t: 0 error, 1 warning, 2 notice, 3 info, 4 debug, 5 trace
 *   cat     one ERPS_CAT_* bit: the part of the library that speaks (erps_cat_str() names it)
 *   ring    name of the ring, never NULL
 *   text    the message, never NULL; valid during the call only
 * Default: one line on stderr.
 */
#ifndef ERPS_PORT_LOG
#define ERPS_PORT_LOG(level, cat, ring, text) erps_port_default_log((level), (cat), (ring), (text))
#define ERPS_PORT_DEFAULT_LOG 1
#ifdef __cplusplus
extern "C"
#endif
void erps_port_default_log(int level, unsigned cat, const char *ring, const char *text);
#endif

/*
 * Messages above this level are not compiled in: 5 keeps everything, 3 removes debug and trace.
 * This saves code size. At run time a disabled message costs one comparison, and its arguments are
 * not evaluated.
 */
#ifndef ERPS_PORT_LOG_MAX
#define ERPS_PORT_LOG_MAX 5
#endif

/* Longest message in octets. The text is built on the stack. */
#ifndef ERPS_PORT_LOG_LEN
#define ERPS_PORT_LOG_LEN 256
#endif

/* ---- 2. Internal errors ------------------------------------------------------------------------ */

/*
 * The library found its own state to be impossible: a bug in the library, or memory overwritten by
 * something else. After this macro returns, the library puts the ring into a safe state (row 1 of
 * Table 10-2: one ring port blocked) and goes on. So it may return, which is best in production.
 * Default: the message goes to ERPS_PORT_LOG; with ERPS_PORT_DEBUG=1 the program is then aborted.
 */
#ifndef ERPS_PORT_DEBUG
#define ERPS_PORT_DEBUG 0
#endif
#ifndef ERPS_PORT_PANIC
#if ERPS_PORT_DEBUG
#include <stdlib.h>
#define ERPS_PORT_PANIC(text) abort()
#else
#define ERPS_PORT_PANIC(text) ((void)(text))
#endif
#endif

/* ---- 3. C library ------------------------------------------------------------------------------ */

/* Called when a runtime, a ring or its continuity check begins and ends, and for commands. Never for a
 * frame, an event or a timer. ERPS_PORT_MALLOC returns memory aligned for any type, or NULL.
 * ERPS_PORT_FREE accepts NULL. */
#ifndef ERPS_PORT_MALLOC
#include <stdlib.h>
#define ERPS_PORT_MALLOC(size) malloc(size)
#define ERPS_PORT_FREE(ptr) free(ptr)
#endif

/* The library checks the size before each call; these exist for rules that ban the C functions. */
#ifndef ERPS_PORT_MEMCPY
#include <string.h>
#define ERPS_PORT_MEMCPY(dst, src, n) memcpy((dst), (src), (n))
#endif
#ifndef ERPS_PORT_MEMSET
#include <string.h>
#define ERPS_PORT_MEMSET(dst, value, n) memset((dst), (value), (n))
#endif

/* C99 behaviour is required: always terminate the text, return the untruncated length. Formats used:
 * %s %c %d %u %x %llu, with width, precision, '0' and '-'. */
#ifndef ERPS_PORT_SNPRINTF
#include <stdio.h>
#define ERPS_PORT_SNPRINTF(...) snprintf(__VA_ARGS__)
#define ERPS_PORT_VSNPRINTF(buf, size, fmt, ap) vsnprintf((buf), (size), (fmt), (ap))
#endif

/* ---- 4. Sizes ---------------------------------------------------------------------------------- */

/* State changes kept per ring for "show erps ring X history", 88 octets each. The history is most of
 * the memory of a ring. The rest is about 1.2 KB. */
#ifndef ERPS_HISTORY_MAX
#define ERPS_HISTORY_MAX 128
#endif

/* Longest received frame that the runtime accepts, in octets. R-APS have 60 and CCM 93, and options
 * (TLVs) may follow. One queue entry takes 16 octets more. */
#ifndef ERPS_PORT_FRAME_MAX
#define ERPS_PORT_FRAME_MAX 240
#endif

/* Longest message kept for "show erps log", in octets. */
#ifndef ERPS_PORT_LOG_KEEP
#define ERPS_PORT_LOG_KEEP 160
#endif

/* ---- 5. Operating system ------------------------------------------------------------------------ */

/*
 * Used by the runtime (erps_rt.h) only; the protocol core needs none of this. The defaults use POSIX
 * threads. For another system replace all of them: define ERPS_PORT_MUTEX_T and the rest here, or in your
 * own header. Only ERPS_PORT_NOW_US keeps its default, clock_gettime(), if you do not define it.
 *
 *   ERPS_PORT_MUTEX_T                    a mutex. Held for a few hundred nanoseconds at most
 *   ERPS_PORT_MUTEX_INIT(m)              0 = done
 *   ERPS_PORT_MUTEX_LOCK(m), _UNLOCK(m), _DESTROY(m)
 *
 *   ERPS_PORT_EVENT_T                    a binary semaphore, empty after _INIT
 *   ERPS_PORT_EVENT_INIT(e)              0 = done
 *   ERPS_PORT_EVENT_SET(e)               from any thread; setting it twice is like once
 *   ERPS_PORT_EVENT_WAIT(e, us)          wait until it is set or @us microseconds have passed, then
 *                                        empty it. us = ERPS_PORT_FOREVER: no limit
 *   ERPS_PORT_EVENT_DESTROY(e)           may follow directly after _WAIT, also when _SET is just returning
 *
 *   ERPS_PORT_THREAD_T                   a thread, for erps_rt_start()
 *   ERPS_PORT_THREAD_CREATE(t, fn, arg)  0 = done. fn is void (*)(void *). Choose stack (16 KB is
 *                                        enough: the library uses 10 KB, your platform functions
 *                                        the rest), priority and name here
 *   ERPS_PORT_THREAD_JOIN(t)             wait until fn has returned
 *   ERPS_PORT_THREAD_ID_T, ERPS_PORT_THREAD_SELF(), ERPS_PORT_THREAD_SAME(a, b)
 *
 *   ERPS_PORT_NOW_US()                   monotonic clock in microseconds (uint64_t), from any thread
 *
 * All pointers are to objects inside the runtime; the library never copies them.
 */
#ifdef ERPS_PORT_USE_OS
#ifndef ERPS_PORT_MUTEX_T
#include <pthread.h>
#include <stdint.h>
#define ERPS_PORT_POSIX_THREADS 1

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int set;
} erps_port_event_t;
#ifdef __cplusplus
extern "C" {
#endif
int erps_port_event_init(erps_port_event_t *e);
void erps_port_event_set(erps_port_event_t *e);
void erps_port_event_wait(erps_port_event_t *e, uint64_t us);
void erps_port_event_destroy(erps_port_event_t *e);
int erps_port_thread_create(pthread_t *t, void (*fn)(void *), void *arg);
#ifdef __cplusplus
}
#endif

#define ERPS_PORT_MUTEX_T pthread_mutex_t
#define ERPS_PORT_MUTEX_INIT(m) pthread_mutex_init((m), NULL)
#define ERPS_PORT_MUTEX_LOCK(m) ((void)pthread_mutex_lock(m))
#define ERPS_PORT_MUTEX_UNLOCK(m) ((void)pthread_mutex_unlock(m))
#define ERPS_PORT_MUTEX_DESTROY(m) ((void)pthread_mutex_destroy(m))
#define ERPS_PORT_EVENT_T erps_port_event_t
#define ERPS_PORT_EVENT_INIT(e) erps_port_event_init(e)
#define ERPS_PORT_EVENT_SET(e) erps_port_event_set(e)
#define ERPS_PORT_EVENT_WAIT(e, us) erps_port_event_wait((e), (us))
#define ERPS_PORT_EVENT_DESTROY(e) erps_port_event_destroy(e)
#define ERPS_PORT_THREAD_T pthread_t
#define ERPS_PORT_THREAD_CREATE(t, fn, arg) erps_port_thread_create((t), (fn), (arg))
#define ERPS_PORT_THREAD_JOIN(t) ((void)pthread_join(*(t), NULL))
#define ERPS_PORT_THREAD_ID_T pthread_t
#define ERPS_PORT_THREAD_SELF() pthread_self()
#define ERPS_PORT_THREAD_SAME(a, b) (pthread_equal((a), (b)) != 0)
#endif

#ifndef ERPS_PORT_FOREVER
#include <stdint.h>
#define ERPS_PORT_FOREVER UINT64_MAX
#endif

#ifndef ERPS_PORT_NOW_US
#include <stdint.h>
#define ERPS_PORT_POSIX_CLOCK 1
#ifdef __cplusplus
extern "C"
#endif
uint64_t erps_port_now_us(void);
#define ERPS_PORT_NOW_US() erps_port_now_us()
#endif

/* Linux: wait in epoll, so that the runtime can also watch file descriptors (erps_rt_fd_add), show itself
 * as one (erps_rt_fd), and be a daemon (erps_main). 0: wait with ERPS_PORT_EVENT_WAIT. */
#ifndef ERPS_PORT_LINUX_LOOP
#if defined(__linux__) && defined(ERPS_PORT_POSIX_THREADS)
#define ERPS_PORT_LINUX_LOOP 1
#else
#define ERPS_PORT_LINUX_LOOP 0
#endif
#endif
#endif /* ERPS_PORT_USE_OS */

/* ---- 6. Compiler ------------------------------------------------------------------------------- */

#ifndef ERPS_PORT_PRINTF
#if defined(__GNUC__)
#define ERPS_PORT_PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#define ERPS_PORT_COLD __attribute__((cold, noinline))
#define ERPS_PORT_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define ERPS_PORT_PRINTF(fmt, args)
#define ERPS_PORT_COLD
#define ERPS_PORT_UNLIKELY(x) (x)
#endif
#endif

#endif /* ERPS_PORT_H */
