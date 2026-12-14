#ifndef FARO_TYPES_H
#define FARO_TYPES_H

/* Match the KOs graphics ABI types for host checks, too. */
#ifdef __KOS__
#include <stdint.h>
#else
#include <lib/libc/stdint.h>
#endif

#endif
