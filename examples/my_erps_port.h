/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Template: what a NOS changes in liberps. Copy it into your tree, keep the macros you need, and build
 * the library with  -DERPS_PORT_HEADER='"my_erps_port.h"'.  Everything you leave out keeps the default
 * in include/erps/erps_port.h, where each macro is explained.
 */
#ifndef MY_ERPS_PORT_H
#define MY_ERPS_PORT_H

/* ---- Messages: here they go to syslog. In C++, for example:
 *      #define ERPS_PORT_LOG(level, cat, ring, text) NOS_LOG_NOTICE("%s: %s", (ring), (text))  */
#include <syslog.h>
#define ERPS_PORT_LOG(level, cat, ring, text)                                                \
    syslog((level) <= 2 ? LOG_ERR + (level) : LOG_INFO, "erps[%s] %s", (ring), (text))

/* ---- Smaller code: leave out all debug and trace messages. */
/* #define ERPS_PORT_LOG_MAX 3 */

/* ---- Your crash handler. It may return; the ring then restarts in a safe state. */
/* #define ERPS_PORT_PANIC(text) my_report_error("erps", (text)) */

/* ---- Your memory pool. Used only when rings are created and deleted. */
/* #define ERPS_PORT_MALLOC(size) my_pool_alloc(my_erps_pool, (size)) */
/* #define ERPS_PORT_FREE(ptr) my_pool_free(my_erps_pool, (ptr)) */

/* ---- Less memory per ring: 32 history entries instead of 128 save 8 KB. */
/* #define ERPS_HISTORY_MAX 32 */

#endif
