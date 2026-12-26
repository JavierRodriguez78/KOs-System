/* Freestanding C library for the bundled QuickJS (kernel/docs/browser-js.md).
   KOs defines all of it in kernel/user/js_runtime.c and js_math.c; there are no
   files, clocks, threads or system calls behind these names. */
#pragma once
#include <stdint.h>
typedef int64_t time_t;
struct timespec { time_t tv_sec; long tv_nsec; };
struct tm { int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst; long tm_gmtoff; };
#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
int clock_gettime(int, struct timespec *);
struct tm *localtime_r(const time_t *, struct tm *);
