/*
 * bk7258_qjs_compat.h — Minimal POSIX compatibility definitions for compiling
 * QuickJS-NG v0.14.0 on BK7258 Cortex-M33 (newlib + FreeRTOS).
 */
#ifndef BK7258_QJS_COMPAT_H
#define BK7258_QJS_COMPAT_H

#include <time.h>

#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 4
#endif

#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 1
#endif

#ifndef PTHREAD_CREATE_DETACHED
#define PTHREAD_CREATE_DETACHED 1
#endif

#ifndef PTHREAD_ONCE_INIT
#define PTHREAD_ONCE_INIT { 1, 0 }
#endif

int clock_gettime(clockid_t clk_id, struct timespec *tp);

#ifdef swap
#undef swap
#endif

#endif /* BK7258_QJS_COMPAT_H */
