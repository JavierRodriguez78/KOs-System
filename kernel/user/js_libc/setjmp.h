/* Freestanding C library for the bundled QuickJS (kernel/docs/browser-js.md).
   KOs defines all of it in kernel/user/js_runtime.c and js_math.c; there are no
   files, clocks, threads or system calls behind these names. */
#pragma once
typedef unsigned long jmp_buf[6];   /* ebx, esi, edi, ebp, esp, eip */
int setjmp(jmp_buf) __attribute__((returns_twice));
void longjmp(jmp_buf, int) __attribute__((noreturn));
