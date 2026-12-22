# Hardware seed for the browser's future TLS library

Issue #153 adds the read-only Ring 3 syscall **ENTROPY**. It copies at
most 64 fresh hardware-seed bytes into a caller-owned buffer. It returns
**E_UNAVAILABLE** when no source is authorized/advertised and **E_AGAIN**
when the source is contended or the bounded instruction retries are
exhausted. No partial seed is copied on source failure; temporary
buffers are cleared. RTC, MAC, PID, ticks and software PRNGs are not
used as substitutes.

## Trust boundary

- Default: no trusted entropy source. A trusted physical boot can select
  **entropy=rdseed** for CPUs with RDSEED. KOs checks CPUID on the current
  processor and consumes a word only when the instruction reports success.
- For a VM, **entropy=rdseed-vm** explicitly authorizes a trusted
  hypervisor that exposes RDSEED. Do not select it for an untrusted VM,
  for a deterministic QEMU **-seed** run, or for cloned VM state without
  a fresh host entropy source. CPUID detects an advertised hypervisor;
  it cannot prove the hypervisor's identity or detect one that hides itself.
- The [Intel RDSEED interface](https://www.intel.com/content/www/us/en/developer/articles/guide/intel-digital-random-number-generator-drng-software-implementation-guide.html)
  supplies conditioned seed material. KOs does not estimate entropy
  statistically, create a software DRBG, cache seed, or silently use RDRAND.
  Virtual RDSEED under [QEMU 8.2.2 TCG](https://github.com/qemu/qemu/blob/v8.2.2/target/i386/tcg/translate.c)
  uses the [guest RNG interface](https://github.com/qemu/qemu/blob/v8.2.2/util/guest-random.c);
  trust in the host and correct nondeterministic configuration is required.

The Ring 3 adapter **kos_web_drbg_entropy** has the callback shape required
by **mbedtls_ctr_drbg_seed**. The future TLS port must use a maintained
DRBG, call it with this explicit seed callback, and require successful
initialization and reseeding before use. A failed seed or reseed must
abort the connection and discard that DRBG instance; never retry the TLS
handshake with weaker randomness. The isolated [TLS 1.3 laboratory port](browser-tls.md) uses the TF-PSA-Crypto driver callback instead of a host RNG. No TLS client is enabled in the normal image.

## Verify

Host source policy and bounded transactional output:

    c++ -std=c++17 -Wall -Wextra -Werror -I kernel/include kernel/src/kernel/seed_entropy_policy.cpp tools/tests/seed_entropy_test.cpp -o /tmp/kos-entropy
    /tmp/kos-entropy

Host interoperability was checked with the official
[Mbed TLS 3.6.6 release](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.6)
and its published archive checksum. The host-only test checks that the
library rejects absent initial entropy, requests new seed words on a
fixture reseed, and rejects absent reseed entropy:

    c++ -std=c++17 -I kernel/include -I /path/to/mbedtls/include kernel/src/kernel/seed_entropy_policy.cpp tools/tests/seed_mbedtls_test.cpp /path/to/libmbedcrypto.a -o /tmp/kos-mbed-entropy
    /tmp/kos-mbed-entropy

QEMU without a NIC:

    cmake -S . -B /tmp/kos-rng
    cmake --build /tmp/kos-rng --target ring3-browser-entropy-test
    python3 tools/browser_entropy_test.py /tmp/kos-rng/mykernel.iso /tmp/kos-rng/images/kos-seed.img vm
    cmake -S . -B /tmp/kos-rng-test -DKOS_ENTROPY_TEST=ON
    cmake --build /tmp/kos-rng-test --target ring3-browser-entropy-test

The VM matrix checks no source, virtual RDSEED without/with explicit
permission, and success/exhaustion in the deterministic fixture.
**KOS_ENTROPY_TEST** is off by default. Its deterministic bytes are only
available through a different selector in a fixture kernel. Even in
that kernel, the production selector cannot read the fixture. The tests
never log production seed bytes.
