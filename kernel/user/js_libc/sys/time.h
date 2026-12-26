/* Freestanding C library for the bundled QuickJS (kernel/docs/browser-js.md).
   KOs defines all of it in kernel/user/js_runtime.c and js_math.c; there are no
   files, clocks, threads or system calls behind these names. */
#pragma once
#include <time.h>
struct timeval { time_t tv_sec; long tv_usec; };
int gettimeofday(struct timeval *, void *);
