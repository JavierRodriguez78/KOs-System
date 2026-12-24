# Same-run image profiles (#462)

Build and execute separately only for configurations that are actually
identical. An image is never a cached test result. Every existing Ring 3
and NET test still runs, at its existing vCPU counts and with the existing
network isolation. The required Ring 3 job names and NET report remain
unchanged.

## Profile inventory

| Profile | CMake fixture options | Sharing in this change |
| --- | --- | --- |
| normal | defaults, no private fixtures | Ring3 isolation 1/4 vCPU; also within NET IPv4 1/4 vCPU |
| ring3-probes | paging, TSS, SMP, process, KCC probes | Ring3 isolation 1/4 vCPU |
| ring3-media | media probe | Ring3 isolation 1/4 vCPU |
| ABI | context/fault/uaccess/syscall/ELF probes | one build at 1 vCPU, unchanged |
| NET protocol and driver variants | distinct driver/TCP/entropy/permission fixtures | separate builds, unchanged |
| LAN disabled | both portcheck switches disabled | separate build, unchanged |
| Web HTTP/TLS | matching TCP and user-web flags | separate workflow runs; never import across runs |
| Web renderer | additional renderer fixture | separate build, unchanged |

The reusable workflow `ci-build-images.yml` builds exactly the three
shared Ring3 profiles in one producer job, reusing signed APT preparation.
It uploads one run-local archive containing one manifest and four payload
files per profile (ISO, kernel ELF, FAT32 seed, existing hello-user ELF
used by the protected policy test). The 1- and 4-vCPU isolation jobs
download from **their own workflow run only**, configure fresh local CMake
trees, verify the input, and run exactly the original test targets. CMake's
internal `KOS_CI_PREBUILT_PROFILE` changes the explicit `iso`, `diskimg`,
and `kernel_bin` dependencies into verification in those consumer trees.
The kernel/app compiler flags and normal/local build rules are unchanged.
Host tests still compile and execute. The distinct ABI image is still built
where its only consumer runs.

NET IPv4 differs only in the QEMU runtime vCPU setting. The existing
1-vCPU normal image build is sealed before the first guest boots; its
original inputs are rechecked after the test. The 4-vCPU stage imports its
own verified read-only copy and still executes net, ping and traceroute
tests. Both configure/test pairs are recorded with their original names.
The report's required 59 stages and all other profiles are untouched.

Do not reuse HTTP/TLS/normal artifacts across different workflow runs even
if the flags happen to match. Cross-workflow consolidation would require
an explicitly designed single-run execution graph, considered in #464.
Do not share ABI/entropy/server/renderer or diagnostic-disabled variants
with a normal profile. Future Ring3 sharding (#463) can reuse this producer
without introducing new compilation for each shard.

## Integrity and isolation

* Every manifest binds the exact checkout commit SHA (including a PR merge
  SHA), workflow run ID, producer attempt, declared profile, all actual KOs
  boolean options, CPU/audio defaults, CMake generator/flags and compiler
  paths, compiler/backend/tool fingerprints and relevant installed package
  versions. A prior successful attempt within the same run/revision may
  be used when retrying individual jobs; future attempts or different
  runs/revisions fail.
* Each payload has an exact size and SHA-256. Only the four fixed filenames
  and manifest are accepted, with bounded sizes and no symlinks, devices,
  hardlinks or duplicate manifest keys. The ISO's actual embedded kernel
  is compared to the supplied ELF. The seed is checked with read-only
  fsck and has the expected 128 MiB FAT32 size. The normal kernel is checked
  by the fail-closed symbol guard; media has its expected fixture marker.
* The consumer verifies hashes before materializing and configuration/
  toolchain identity before copying. Files are independent read-only copies
  and are checked at the CMake test boundary and after the tests. Existing
  test harnesses copy the seed to their own writable disposable disks.
  A missing, tampered, mismatched or unverified bundle fails rather than
  falling back to an apparently passing test. No cross-run download, secrets,
  elevated artifact processing, or mutable runtime image is shared.
* The manifest does not cryptographically authenticate arbitrary malicious
  producer code. It establishes integrity and identity under this
  same-execution trust boundary, not a release/signing provenance system.
  Only read-only repository-permission jobs use it. The NET producer and
  consumer remain inside the existing unprivileged network namespace.

Set the repository Actions variable `KOS_CI_REUSE_IMAGES=0` to benchmark
or roll back to the original independent clean builds. Local NET defaults
to its original path; opt in with `KOS_CI_REUSE_IMAGES=1` from a clean Git
snapshot. A verification failure in enabled mode is deliberately not a
silent clean-build fallback.

## Measurement (WSL Ubuntu 24.04, GCC 13, four builders, cache disabled)

Fresh isolated checkout, with actual ISO/FAT payloads. Compiling and sealing
normal/probes/media took 19.162 / 19.586 / 19.033 seconds respectively.
Total raw content 460,812,428 bytes in the three profiles; the compressed
local gzip archive was 24,382,290 bytes (6.760 s compression; 2.150 and
2.049 s extraction for the two independent consumers). These are local
archive measurements, not claimed Actions network times. Each fully
verified import (including fresh CMake configuration and copy) took:

| Consumer | normal | probes | media |
| --- | ---: | ---: | ---: |
| 1 vCPU | 9.261 s | 8.439 s | 8.713 s |
| 4 vCPU | 10.477 s | 10.517 s | 9.294 s |

Six imported build trees performed zero kernel compiler or ISO-generation
commands; the three corresponding builds were eliminated relative to
the six previous Ring3 profile builds (ABI is still separate).
All payloads matched the producer bytes after booting. The actual
protected policy, Ring3 process and media tests passed at both 1 and 4
vCPU (6/6). This validates the shared execution path, not the complete
hosted Ring3 suite.

The shared producer adds an extra job and transfers; with fast warm
ccache this may not reduce total runner time for just two consumers.
The imports, producer time, compression and extra runner scheduling
must be measured together. This design is particularly useful when #463
adds more consumers. Do not equate fewer builds with a guaranteed
wall-clock gain.

CI logs `KOS_IMAGE_BUILT`, `KOS_IMAGE_SEALED`, `KOS_IMAGE_REUSED`,
and `KOS_IMAGE_TRANSFER`, including raw bytes and measured times.
The metrics collector counts actual builds/imports and transfer elapsed
time separately. The metrics collector also records actual compressed upload size from recognized Ring3 artifact log lines.
Artifacts are retained for seven days to support individual job reruns.
Local CI/installer/cache/manifest regressions: 89 cases, including exact
configuration mismatches, bad hashes, linked payloads, future/wrong run
identities, and the two traceroute synchronization controls. During the
first IPv4 run the unshared 1-vCPU test hit a pre-existing input race:
the next command began before the prompt was ready, dropping the first
character and matching old output. The 4-vCPU imported profile reached
the full traceroute and route-map tests. The test now waits for the fresh
short-command completion prompt and checks the exact long command/output
before pressing Q. No traceroute code or expected network behavior was
changed. The old screenshot is not accepted as a fresh passing result.

The complete corrected local IPv4 run finished with all four matrix stages
passing: configure 1/4 vCPU in 8/8 s, test 1/4 vCPU in 397/239 s. The second
profile imported 153,726,416 bytes in 8.457 s, compiled no kernel objects or
ISO, and passed the independent hash check after the guest tests. The one
initial normal build was shared by both executions. This removes one more
build in NET (four duplicate builds removed across NET+Ring3), while
preserving the required 59-stage hosted matrix. Full NET 59/59 is pending
hosted CI, not inferred from the successful IPv4 subset.

Full hosted CI and transferred bytes will be measured on the PR.
