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
 * Only the library sources include this file. Your own code needs erps.h and friends only.
 */
#ifndef ERPS_PORT_H
#define ERPS_PORT_H

#ifdef ERPS_PORT_HEADER
#include ERPS_PORT_HEADER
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

/* Called only to create and to delete rings, never while a ring runs. ERPS_PORT_MALLOC returns
 * memory aligned for any type, or NULL. ERPS_PORT_FREE accepts NULL. */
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

/* ---- 5. Compiler ------------------------------------------------------------------------------- */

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
