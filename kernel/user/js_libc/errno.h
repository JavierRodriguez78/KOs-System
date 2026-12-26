/* Freestanding C library for the bundled QuickJS (kernel/docs/browser-js.md).
   KOs defines all of it in kernel/user/js_runtime.c and js_math.c; there are no
   files, clocks, threads or system calls behind these names. */
#pragma once
extern int errno;
#define ERANGE 34
#define EDOM 33
#define EINVAL 22
#define ETIMEDOUT 110
