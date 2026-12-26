/* Freestanding C library for the bundled QuickJS (kernel/docs/browser-js.md).
   KOs defines all of it in kernel/user/js_runtime.c and js_math.c; there are no
   files, clocks, threads or system calls behind these names. */
#pragma once
#ifdef NDEBUG
#define assert(x) ((void)0)
#else
void kos_js_assert_failed(const char *, int) __attribute__((noreturn));
#define assert(x) ((x) ? (void)0 : kos_js_assert_failed(__FILE__, __LINE__))
#endif
