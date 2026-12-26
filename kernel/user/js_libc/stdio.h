/* Freestanding C library for the bundled QuickJS (kernel/docs/browser-js.md).
   KOs defines all of it in kernel/user/js_runtime.c and js_math.c; there are no
   files, clocks, threads or system calls behind these names. */
#pragma once
#include <stddef.h>
#include <stdarg.h>
/* The renderer already links KOs's small kernel-style snprintf; QuickJS gets
   its own, complete one under another name. */
#define snprintf kos_js_snprintf
#define vsnprintf kos_js_vsnprintf
int snprintf(char *, size_t, const char *, ...) __attribute__((format(printf, 3, 4)));
int vsnprintf(char *, size_t, const char *, va_list);
typedef struct kos_js_file FILE;
extern FILE *const kos_js_stdout, *const kos_js_stderr;
#define stdout kos_js_stdout
#define stderr kos_js_stderr
/* Diagnostics only (JS_Dump*): KOs discards them */
int fprintf(FILE *, const char *, ...) __attribute__((format(printf, 2, 3)));
int printf(const char *, ...) __attribute__((format(printf, 1, 2)));
int putchar(int);
int fputc(int, FILE *);
int fputs(const char *, FILE *);
int putc(int, FILE *);
size_t fwrite(const void *, size_t, size_t, FILE *);
int fflush(FILE *);
#define EOF (-1)
