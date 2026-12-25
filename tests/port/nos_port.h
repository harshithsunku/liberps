/* SPDX-License-Identifier: Apache-2.0 */
/* A NOS that replaces every macro of erps_port.h (see test_port.c). */
#ifndef NOS_PORT_H
#define NOS_PORT_H

#include <stdarg.h>
#include <stddef.h>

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
#ifdef __cplusplus
}
#define ERPS_PORT_LOG(level, cat, ring, text)                                                \
    do {                                                                                     \
        std::ostringstream line;                                                             \
        line << (text);                                                                      \
        nos_log((level), (cat), (ring), line.str().c_str());                                 \
    } while (0)
#else
#define ERPS_PORT_LOG(level, cat, ring, text) nos_log((level), (cat), (ring), (text))
#endif

#define ERPS_PORT_LOG_MAX 3 /* debug and trace are not compiled in */
#define ERPS_PORT_LOG_LEN 40
#define ERPS_PORT_PANIC(text) nos_panic(text)
#define ERPS_PORT_MALLOC(size) nos_malloc(size)
#define ERPS_PORT_FREE(ptr) nos_free(ptr)
#define ERPS_PORT_MEMCPY(dst, src, n) nos_memcpy((dst), (src), (n))
#define ERPS_PORT_MEMSET(dst, value, n) nos_memset((dst), (value), (n))
#define ERPS_PORT_SNPRINTF(...) nos_snprintf(__VA_ARGS__)
#define ERPS_PORT_VSNPRINTF(buf, size, fmt, ap) nos_vsnprintf((buf), (size), (fmt), (ap))
#define ERPS_HISTORY_MAX 8

#endif
