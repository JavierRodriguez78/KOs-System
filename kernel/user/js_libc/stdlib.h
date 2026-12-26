/* Freestanding C library for the bundled QuickJS (kernel/docs/browser-js.md).
   KOs defines all of it in kernel/user/js_runtime.c and js_math.c; there are no
   files, clocks, threads or system calls behind these names. */
#pragma once
#include <stddef.h>
void *malloc(size_t);
void *realloc(void *, size_t);
void free(void *);
size_t malloc_usable_size(void *);
void abort(void) __attribute__((noreturn));
int abs(int);
#define alloca(n) __builtin_alloca(n)
