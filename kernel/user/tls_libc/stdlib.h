/* Freestanding declarations for the bundled Mbed TLS (kernel/docs/ipinfo-tls.md).
   The definitions are KOs's own (lib/libc/string.c, web_tls_libc.c, web_runtime.c). */
#pragma once
#include <stddef.h>
void *calloc(size_t, size_t);
void free(void *);
void abort(void);
