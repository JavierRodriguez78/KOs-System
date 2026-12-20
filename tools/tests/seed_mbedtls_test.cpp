/* Host-only interoperability with the maintained DRBG, not a KOs TLS port. */
#include <cassert>
#include <cstdio>
#include <mbedtls/ctr_drbg.h>
// Use the host fixed-width types in this host-only translation unit.
#define LIBC__STDINT_H
#include <kernel/seed_entropy.hpp>

using namespace kos::kernel::entropy;
struct Fixture { bool available; unsigned words; };
static bool FixtureWord(void* state, uint32_t& result) {
    auto& f = *static_cast<Fixture*>(state);
    if (!f.available) return false;
    result = 0x04030201u + f.words++;
    return true;
}
static int Entropy(void* state, unsigned char* output, size_t count) {
    auto& f = *static_cast<Fixture*>(state);
    if (count > KOS_SC_ENTROPY_MAX) return KOS_SC_E_ARGUMENT;
    return Collect(output, static_cast<uint32_t>(count), f.available ? FixtureWord : nullptr, state);
}
int main() {
    Fixture f{false, 0};
    mbedtls_ctr_drbg_context rng;
    mbedtls_ctr_drbg_init(&rng);
    mbedtls_ctr_drbg_set_entropy_len(&rng, 32);
    assert(mbedtls_ctr_drbg_seed(&rng, Entropy, &f, nullptr, 0) ==
           MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED);
    mbedtls_ctr_drbg_free(&rng);
    f.available = true;
    mbedtls_ctr_drbg_init(&rng);
    mbedtls_ctr_drbg_set_entropy_len(&rng, 32);
    assert(mbedtls_ctr_drbg_seed(&rng, Entropy, &f, nullptr, 0) == 0);
    const unsigned before = f.words;
    assert(mbedtls_ctr_drbg_reseed(&rng, nullptr, 0) == 0 && f.words > before);
    f.available = false;
    assert(mbedtls_ctr_drbg_reseed(&rng, nullptr, 0) == MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED);
    mbedtls_ctr_drbg_free(&rng);
    std::puts("Mbed TLS host: rejects absent seed and failed reseed; fixture reseed requests fresh words");
}
