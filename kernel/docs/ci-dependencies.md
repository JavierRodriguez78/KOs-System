# CI dependencies on Ubuntu 24.04 (issue #458)

The six QEMU workflows keep the same build targets, isolation, guest tests and
required checks. The shared dependency action now selects missing capabilities
instead of requesting a fixed union of packages on every job.

## Profiles

* `base` (default): native C/C++17 compile/link/run, freestanding i386
  C/C++ compile/link and ELF32/Intel 80386 checks, CMake >= 3.16, GRUB
  i386-pc modules, xorriso, mtools, dosfstools, Python, QEMU, iproute2 and
  util-linux.
* `tls` (only Web TLS lab): also tests an i386 link with a 64-bit division
  helper requiring libgcc, curl with the OS CA bundle, and OpenSSL. Requests
  gcc-multilib only if that probe fails. The non-TLS workflows do not require
  hosted i386 Linux libc/libstdc++ merely to build freestanding KOs programs.
  If a preinstalled toolchain cannot generate i386, the base profile requests
  the multilib packages and requires the same final probes to pass.

Install only missing groups with `--no-install-recommends --no-remove`. There
is no unconditional upgrade or pinned package version. APT may select security
or matching dependency upgrades when an actual required package needs them.
A compatible complete image skips APT update, downloads and installation.

## Network and package installation policy

1. Official runner deb822 Ubuntu sources only; no third-party source parts.
   Existing suites, components, keyring and signature verification stay intact.
2. Each metadata update has a 90-second deadline, each package-only download
   has 180 seconds (five-second forced termination grace); connection timeouts
   are 15 seconds, with one APT transfer retry.
3. At most two attempts, five seconds of backoff. On failure, a temporary
   source file can switch the known Azure archive to Ubuntu's primary archive,
   or the primary archive to the official US country mirror, retaining the
   original protocol and never rewriting a security suite. Otherwise retry
   the existing source. No global source configuration changes.
   [Ubuntu archive documentation](https://ubuntu.com/project/docs/how-ubuntu-is-made/concepts/package-archive/)
   and [official mirror naming](https://ubuntu.com/project/docs/release-team/mirrors/).
4. Download authenticated packages before beginning the single offline
   `apt-get --no-download install` transaction. Never retry a failed dpkg
   transaction or apply a download timeout to it. Fail visibly when a probe,
   download, or installation fails. The job-level deadline still applies.
5. The existing archive cache has separate base/TLS keys; the exact previous
   signed Debian-package cache prefix is a migration bridge to avoid a new
   cold download burst. APT selects and verifies packages regardless of cache
   hit. Issue #459 will generalize cache manifests/validation.

## Measured evidence (24 December 2026)

A clean `ubuntu:24.04` amd64 container, same pristine dpkg status and signed
package indexes, compared APT print-URI plans:

| Metric | Previous fixed list | New base profile | Change |
| --- | ---: | ---: | ---: |
| Package archives | 190 | 155 | -35 (-18.4%) |
| Bytes | 178,688,498 | 150,780,180 | -27,908,318 (-15.6%) |
| New packages | 176 | 148 | -28 |
| Upgraded packages | 14 | 7 | -7 |

The actual cold base install downloaded 151 MB in 11 seconds, metadata 35 MB
in two seconds (three seconds update phase, 12 seconds archive phase,
20 seconds installation). A previous run had slower metadata (87 seconds)
but the same archive plan. Both used the same script; the first container
was externally terminated during package installation; its partial install
was discarded. A second clean container completed and verified the base
toolchain. Immediately repeating the installer selected zero packages,
performed zero APT network operations and passed all capability checks.

These are local container measurements, not matched GitHub-hosted-runner
benchmarks. The earlier 212 MB GitHub cohort in #457 used a different
preinstalled runner image and cache; do not infer a 61 MB exact hosted-runner
saving from this local comparison. Measure the next full workflow cohort
against #457 by runner image/cache state/profile. Zero-request reuse is
explicitly reported as zero, not missing data.

The fallback archive InRelease from both archive.ubuntu.com and
us.archive.ubuntu.com was independently fetched and verified against
Ubuntu's archive keyring (noble, valid Ubuntu archive signatures).
The mock tests exercise transient update failure with official fallback,
two bounded slow-download failures, a real one-second timeout, an offline
dpkg failure with no retry, missing capabilities and reuse. No signatures,
permissions or guest test gates are relaxed.

Run `bash tools/tests/ci_install_qemu_deps_test.sh` (10 groups) and
`python3 -B tools/tests/ci_metrics_test.py` (8 tests). Additional clean-container validation: the ISO and disposable FAT32 image
both built successfully from a writable, isolated copy, then the normal
`runuser` test passed in QEMU TCG with four vCPUs (shell, argv/exit,
protected launch policy). The TLS profile selected four missing groups
(gcc-multilib, curl, ca-certificates, openssl), downloaded 27.3 MB
(4s update, 3s download, 5s installation), then verified and reused all
tools on its second invocation with no APT network. The pinned Mbed TLS
archive was SHA-256 verified and the actual freestanding TLS builder
produced a 237,812-byte protected i386 ELF with no unresolved symbols.

The extra, non-CI `--clock` smoke has an existing fixture mismatch:
it expects `Exec=/bin/date.elf`, while the generated desktop entry now
uses `Exec=builtin:clock`. This stops before QEMU. It is not a dependency
failure or removed CI gate; the normal Ring 3 smoke above exercised the
built image instead. A full GitHub CI run is still required before merging.
