# TLS client port (#166): isolated laboratory proof

KOs uses a maintained third-party TLS implementation, not homemade
cryptography. The candidate is Mbed TLS 4.1.2 with its bundled TF-PSA-Crypto,
under its Apache-2.0 option. The archive is not added to the regular kernel
or disk build. Obtain the official release archive separately:

- [Mbed TLS 4.1.2 release](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-4.1.2)
- File: `mbedtls-4.1.2.tar.bz2`
- SHA256: `392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126`

The older 3.6.6 used for the entropy adapter test is not a suitable TLS
implementation now: see the [TLS version-confusion security advisory](https://mbed-tls.readthedocs.io/en/latest/security-advisories/mbedtls-security-advisory-2026-11-tls-version-confusion/).
4.1.x is API-compatible within the series, but its original LTS schedule
cannot be relied on: the [8 October 2026 maintainer announcement](https://lists.trustedfirmware.org/archives/list/mbed-tls@lists.trustedfirmware.org/thread/YPIGCB7WN6GCHOGEGKOJXUYAP7OK527W/)
states that TLS/X.509 maintenance could end in April 2027 unless successors
take over; TF-PSA-Crypto is expected to continue. Therefore the currently
patched Mbed TLS release is a **laboratory candidate only**. Before enabling
public HTTPS or shipping a TLS image, verify continuing maintenance, review
the upstream security advisories, or select a maintained licensed alternative.
Update the pinned version/hash, verify a new official archive, rebuild and
rerun all tests; never download unpinned code during a normal build.
WolfSSL has a different license model, so Mbed TLS is the first candidate
for this BSD project; no proprietary license or GPL redistribution is introduced.

## Architecture and limits

- Client, TCP, TLS 1.3 ephemeral key exchange, certificate verification
  required, explicit DNS hostname/SNI (or IPv4 SAN with no SNI) and no automatic fallback to TLS 1.2
  or plaintext. No tickets retained, early data, PSK or public services.
- Separate library configuration disables server, DTLS, host networking,
  file-based crypto storage and host entropy. The platform entropy driver
  forwards bounded fresh bytes from `ENTROPY` (#153) and reports an error
  and clears the entire seed on any failure. The upstream PSA DRBG supplies
  random bytes. No local PRNG, clock or identifiers substitute.
- Entire trusted UTC interval (#160), including uncertainty, must be
  contained in the validity interval of every certificate encountered by
  the verify callback. Existing chain/name/key-usage failure flags are
  never cleared. Monotonic uptime supplies the bounded per-probe lifetime and rejects rollback. The guest profile
  omits library host-time checks; the callback is mandatory.
- The lab CA is passed explicitly in DER form. The probe reads a bounded
  file in the user's home. Strict SAN/IP verification and a versioned candidate CA bundle are described in [#168](browser-trust.md). Public trust and updates remain disabled. No test CA/key is shipped.
- The i386 probe allocates a fixed 512 KiB arena for library allocations,
  uses only protected sockets under the explicit `run-tcp-web-user` grant,
  and is not included in normal disk images. Port 443 is used with a local
  QEMU peer. Buffered operations are bounded by the 512-byte socket ABI;
  the wrapper polls without granting raw networking, and aborts errors.
- No HTTP, browser integration, default public Internet, physical NIC,
  certificate bundle or broad TLS interoperability claim. One test session
  owns its PSA state; concurrent sessions in a single process are not yet
  supported by this probe.

## Build and verification

GNU GCC i386/multilib, binutils, CMake, Python 3, OpenSSL and QEMU/GRUB
are needed. The scripts reject a different archive hash and extract to a
temporary directory. An optional extracted i386 sysroot can provide
32-bit compiler headers and libgcc without modifying the host packages.
The static guest binary links only upstream static libraries, KOs CRT,
platform adapters, and i386 libgcc; it does not link Linux libc or use
Linux syscalls. The platform selects the upstream portable address parser and disables Unix-specific fork handling in this OS without fork; no libc compatibility shim simulates a Linux PID or wall time. The build rejects unresolved symbols and ELF files over
256 KiB; the bounded arena is in BSS rather than the on-disk executable.

```sh
python3 -B tools/web_tls_host_test.py /path/to/mbedtls-4.1.2.tar.bz2
python3 -B tools/web_tls_build.py /path/to/mbedtls-4.1.2.tar.bz2 /tmp/tls.uelf
cmake -S . -B /tmp/kos-tls-kernel -DKOS_TCP_LWIP=ON -DKOS_USER_NET_WEB=ON
cmake --build /tmp/kos-tls-kernel --parallel 4 --target iso diskimg
unshare --user --map-root-user --net bash -ec '
 ip link set lo up
 export KOS_QEMU_ACCEL=tcg
 python3 -B tools/web_tls_qemu_test.py /tmp/kos-tls-kernel/mykernel.iso /tmp/kos-tls-kernel/images/kos-seed.img /tmp/tls.uelf
'
```

The host control uses a localhost SSL peer, a fresh ephemeral CA and a
nonblocking transport that deliberately fragments writes/reads. It verifies
TLS 1.3 exact echo, close notifications, wrong CA, wrong server name, no
trusted time, insufficient validity interval, timeout, cancellation and
TLS 1.2 rejection, and truncated TCP close rejection. Host randomness/time are **not** guest evidence.
The QEMU harness generates the temporary CA on the host, uses a disposable
disk and fresh BIOS ISO with explicit entropy/time policy, and restricts
the network to an isolated loopback forward. Never deploy that CA or
the fixture launch arguments in an ordinary image.


## Local evidence (2026-12-22)

Base kernel revision `47f9693403e167740a06a32682b6f8f48314fa77`,
QEMU TCG offline, 256 MiB. The protected ELF32 built twice has exactly
233,716 bytes, no unresolved symbols, and SHA256
`cc50512435264a34f917751b8d0a856ab51b5242f4e16f2c993e9f18cce1923f`.
All nine host cases passed including the truncated close. Guest matrix:

| Scenario | 1 vCPU | 4 vCPU |
| --- | --- | --- |
| Missing authorized entropy (PSA init fails) | PASS | PASS |
| Missing trusted UTC | PASS | PASS |
| TLS 1.3, verified certificate, ping/pong, close | PASS | PASS |
| Wrong CA | PASS (denied) | PASS (denied) |
| Wrong server DNS name | PASS (denied) | PASS (denied) |
| Silent peer timeout | PASS (denied) | PASS (denied) |
| Explicit cancellation | PASS (denied) | PASS (denied) |

A further positive guest run passed at both CPU counts with the server
sending its normal post-handshake tickets; guest resumption remains
disabled and tickets are ignored. The test binary uses the protected
socket profile without an independent TCP or crypto implementation.
The new Web TLS lab workflow is prepared for CI; no CI result is asserted
before the branch is published. The laboratory port meets the isolated
TLS 1.3 proof only, not public HTTPS readiness.
