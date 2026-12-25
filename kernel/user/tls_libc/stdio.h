/* Freestanding declarations for the bundled Mbed TLS (kernel/docs/ipinfo-tls.md).
   The definitions are KOs's own (lib/libc/string.c, web_tls_libc.c, web_runtime.c). */
#pragma once
#include <stddef.h>
#include <stdarg.h>
int snprintf(char *, size_t, const char *, ...);
int vsnprintf(char *, size_t, const char *, va_list);
