# CI compiler cache (#461)

A compiler cache is an optimization, not a build artifact, a test result or a
security boundary. All six QEMU workflows still compile/link their own images
and run the same required tests. No branch protection, kernel flags, test
profile definitions or NET stages are removed. A clean run is available by
setting the repository Actions variable `KOS_CI_CCACHE=0` (or running local
builds without a launcher). New clean work directories remain the default.

## Paths covered

- Ubuntu 24.04's supported ccache is reused or selected through the existing
  signed APT preparation. CMake receives C and C++ launchers. The kernel,
  native app targets and custom ELF32/uelf compile commands use those
  launchers; assembly unsupported by ccache runs normally.
- CMake image profiles have a namespace based on the separate build directory's
  name (normal, probes, ABI, media, individual NET profiles). The actual
  compiler flags, source and dependencies are hashed independently by ccache.
  Link commands, disk image generation, GRUB, QEMU, guest KCC/IDE and the
  program loader are **never** cached.
- Direct browser runtime, HTTP and TLS freestanding C compilation uses the
  same launcher. The pinned Mbed TLS upstream CMake build inherits the
  launcher: its extracted temporary paths can limit reuse, deliberately not
  hidden with unsafe timestamp or path sloppiness.
- CI host-test compile+link calls and CMake host targets separate supported
  simple GCC C/C++ inputs into temporary objects, then use the exact original
  link driver and flags, replacing source arguments with those objects in
  their original positions. The sanitizer and warning flags are retained.
  Syntax-only, partial linking, unknown options and other unsupported command
  forms go directly to the real compiler unchanged. The uncached path uses the
  original single invocation. Tests still execute even on a complete hit.

## Cache boundary and rollback

Each compilation job has a unique profile and a job-local 96 MB cache, outside
the checkout. Its key includes runner OS/image version, architecture, tool
versions and contents (including cc1/cc1plus, assembler/linker), CMake and CI
build definitions and relevant direct-build scripts. Keys add an ISO week
suffix; a matching prefix may reuse the preceding trusted week. Translation
units, headers, flags and compiler content are checked on each ccache lookup;
source edits therefore do not throw away unrelated valid objects.

Only successful `push` builds on `refs/heads/main` publish caches via the
explicit save action. PRs and dispatches restore only; GitHub also scopes PR
caches to their merge ref. These workflows have read-only repository
permissions and no privileged cache consumer. The directory is checked for
symlinks, hardlinks, special files and excessive size before use; rejected
contents are quarantined. Configuration is written anew **outside** the cached
directory; no cached config, compiler, script, ISO, FAT image or secret is
executed as a tool. ccache's own result checksums detect accidental corruption
but do not authenticate hostile objects. Do not import this cache into a
privileged workflow or a release/signing job. No network storage, relaxed
sloppiness, hardlinks or file cloning is enabled. The network-isolated jobs
load the freshly created job settings only after dropping privileges.

Restore, setup, save or unavailable-tool failures are allowed to fall back to
real compilation; opt out completely (including optional APT package selection)
with `KOS_CI_CCACHE=0`. Actual compilation/link/test failures still fail.
GitHub cancellation can interrupt optimization or diagnostic steps; neither
cache stats nor a cached object replaces the existing phase/evidence verdict.

## Measurements and evidence

Each enabled job prints `KOS_CCACHE_RESTORE` (key+restore elapsed seconds,
match and exact hit) and `KOS_CCACHE_STATS` (direct/preprocessed hits, misses,
KiB and files). `ci_metrics.py` aggregates these numeric counters separately
from verified APT archives and pinned downloads. Cache size is at-rest storage,
not network bytes. Compare cold and warm runs with the same toolchain/profile
and unchanged source; overall CI includes configure, build, boot and tests.

Local WSL Ubuntu 24.04, GCC 13, ccache 4.9.1 extracted from signed Ubuntu
packages, four build workers; fresh CMake trees and same source directory:

| Normal ISO + FAT32 build | Configure | Build | Cacheable hits/misses |
|---|---:|---:|---:|
| Uncached | 8 s | 11 s | n/a |
| Cold | 7 s | 13 s | 27/311 |
| Warm | 7 s | 4 s | 337/1 (99.7% hits) |

Warm cache: 5,056 KiB. Build-only time fell about 64% versus the uncached
sample (13 → 4 s versus cold); no projected end-to-end saving is asserted.
All three `mykernel.bin` files and 21 generated protected `.uelf` files
matched byte-for-byte; ISO/FAT containers include non-normalized timestamps,
so the equivalence claim is for their compiled payloads. Normal kernel lacked
both test-only symbols; a separate media profile had its expected embedded
symbol and different bytes (295 misses, 30 hits for repeated inputs).

Direct HTTP ELF32 and three host-test compilation units: 10 misses on the
first invocation and 10 hits on the second, both 18,020-byte HTTP executables
identical. Both host runs passed all 41 HTTP regression groups (including
1,024 malformed bounded inputs). QEMU protected launch policy passed at 1 and 4
vCPUs from the warm image; the separate media test passed at 4 vCPUs.
A compressed local cache containing normal, media and TLS results measured
9,427,927 bytes and extracted in 0.283 s (local gzip, not network/Actions).
The reconstructed normal image from this archive matched the uncached kernel
and again obtained 337 hits, one miss; build time was 8 s under concurrent
local tests.

A separate fresh direct-build sample (seconds, host includes final linking):

| Path | Uncached | Cold | Warm |
|---|---:|---:|---:|
| HTTP ELF32 | 0.915 | 0.694 | 0.089 |
| HTTP sanitizer host test | 1.951 | 1.457 | 0.357 |

All three protected HTTP executables matched exactly and each host test ran.
The TLS 1.3 host lab passed 9/9 cases and the verified upstream archive
produced a protected 237,812-byte Intel 80386 ELF32 (no unresolved symbols).
Initial TLS host 1/119 hits and guest 0/127; temporary extraction paths
limit reuse, so no claimed TLS speedup. Host and guest retain their
separate flags and verified pinned source. The real-cache tests check source/header changes,
`-m32`, a used test definition, namespace, compiler-content changes, and
actual re-link/run and corrupt-result reconstruction. Policy tests verify fallback and restoration restrictions.

The isolated e1000 integration driver matrix also passed all six stages
(TX, RX and recovery configure/test, each running the existing 1/4-vCPU
cases, plus the 4-vCPU DHCP recovery). All 72 local CI/installer/cache
regressions passed, YAML and 48 embedded Bash blocks parsed, all six original
CMake target sequences and CMake compiler flags were preserved.

Hosted CI measurements will be collected from the actual PR and first
subsequent main/PR cohorts; this local sample is not a claim that hosted
Ring3 latency is already reduced by 64%.
