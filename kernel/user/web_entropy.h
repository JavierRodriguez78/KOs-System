#ifndef KOS_WEB_ENTROPY_H
#define KOS_WEB_ENTROPY_H

#include <stddef.h>


/* Compatible with the mbedtls_ctr_drbg_seed entropy callback shape.
 * Returns zero only after a complete fresh hardware seed of 1..64 bytes.
 * No soft fallback; nonzero errors must abort initialization/reseeding. */
int kos_web_drbg_entropy(void* context, unsigned char* output, size_t length);
const char* kos_web_entropy_error(int error);

#endif
