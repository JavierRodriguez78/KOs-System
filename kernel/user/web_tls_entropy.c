#include "web_entropy.h"
#include <mbedtls/platform.h>
#include <mbedtls/platform_util.h>
#include <psa/crypto.h>

/* TF-PSA-Crypto driver: RDSEED supplies conditioned entropy, the maintained
 * library supplies its own DRBG. Never synthesize bytes or report a partial
 * seed as successful. The kernel contract is bounded to 64 bytes per call. */
int mbedtls_platform_get_entropy(psa_driver_get_entropy_flags_t flags,
                                 size_t *estimate_bits,
                                 unsigned char *output, size_t output_size) {
    if (!estimate_bits) return PSA_ERROR_INVALID_ARGUMENT;
    *estimate_bits = 0;
    if (flags != PSA_DRIVER_GET_ENTROPY_FLAGS_NONE) return PSA_ERROR_NOT_SUPPORTED;
    if (!output || !output_size || output_size > 256u) return PSA_ERROR_INVALID_ARGUMENT;
    size_t off = 0;
    while (off < output_size) {
        size_t n = output_size - off;
        if (n > 64u) n = 64u;
        if (kos_web_drbg_entropy(NULL, output + off, n)) {
            mbedtls_platform_zeroize(output, output_size);
            return PSA_ERROR_INSUFFICIENT_ENTROPY;
        }
        off += n;
    }
    *estimate_bits = output_size * 8u;
    return PSA_SUCCESS;
}
