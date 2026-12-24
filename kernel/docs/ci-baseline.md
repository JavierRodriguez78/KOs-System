# CI baseline (#457) — 2026-12-24

## Decision and context

Start from main `7f8e198` (after #452). The baseline compares the three
previous revisions with the first cached revision; these are **not identical
source revisions** and cannot establish a controlled performance benchmark.
All four triggered the same six workflow families and 21 jobs on their first
attempt (20 tool installations plus NET evidence). Capture includes all 188
job attempts, not just the successful ones. #449, #450 and the original #452
had the cold Ubuntu download path; #452 after `f8401eb` included the merged
APT cache and bounded retries. The snapshot is public CI metadata and numeric
summaries, no raw logs, credentials, environment variables or command output.

| Cohort | First attempts (jobs) | APT requested archives | APT fetched incl. metadata* | Runner min** | NET first attempt |
|---|---:|---:|---:|---:|---:|
| #449 / 0505a60 | 21 | 4,240 MB | 4,074 MB | 250.1 | 55/59 |
| #450 / e16167d | 21 | 4,240 MB | 4,074 MB | 248.2 | 55/59 |
| #452 / 3bde40f | 21 | 4,240 MB | 4,286 MB | 273.6 | 53/59 |
| #452 / f8401eb | 21 | **0 MB** | 258 MB | **195.4** | **59/59** |

*Reported completed APT fetches, decimal units as printed by APT, including
signed metadata and any complete retries; partial downloads and cache
transfers are not included. Requested bytes are not actually downloaded
bytes. Pinned upstream archive and CA sizes were not recorded as exact bytes
in old runs; new metrics record verified file sizes after SHA-256 checks.
**Sum of elapsed runner-job times with available timestamps, not billed
minutes, nor duration of the entire PR. Canceled jobs consume time too.

- Pre-cache APT install-step latency: 60 first-attempt jobs, p50 **41 s**,
  nearest-rank p95 **2,110 s** (35m10s). Cached revision: 20/20 restores,
  p50 **37 s**, p95 **58 s**. One warm cohort is not proof every cache
  will work: #458/#459 must exercise cold, warm, corrupted and invalidated cases.
- NET on the warm revision completed in **11.1 min**, 59/59; prior runs
  had retries, took 102.8/104.3/132.3 min across attempt lifetimes; the last
  cold run remained canceled. The pre-cache first attempts are incomplete,
  so neither coverage nor savings can be treated as strictly identical.
- Ring 3 is now the critical path. Pre-cache six job observations p50
  48.7 min; post-cache 1 vCPU 49m10s, 4 vCPU 49m53s. In the warm run the
  "Verify the normal ISO and launch policy" step took 47m07s (1 CPU)
  and 46m46s (4 CPU). Do not remove any tests. #461/#462/#463 should
  measure compilation reuse and split that long step into balanced shards.
- The warm Ring 3 logs contain 1,259/945 C/C++/ASM object messages and
  27/28 ISO target messages. These are counts of emitted build events,
  **not** 27/28 full rebuilds. Normal/probes/ABI/media configurations differ.
- No p95 for small groups (<20 measured observations). Missing timestamp or
  absent log yields null/n/d; skipped steps are not treated as zero-time tests.
  First job start offset is from run creation and includes scheduling/dependency
  delay; actual queue time for retries is not recoverable from a single run
  creation timestamp. "Total" includes reruns and time between them.

## Coverage and gates (read-only verification)

Branch protection API on main reports required contexts
`Ring 3 isolation (1 vCPU)` and `Ring 3 isolation (4 vCPU)` for the
GitHub Actions app; strict=false. Rules endpoint has no additional required
contexts. This is a snapshot, **not** a proposed protection change. NET report
also fails on missing/failed stages, regardless of branch protection.
Keep all six workflow families and existing filters, job names, conditions,
artifacts, exit statuses, namespaces and checks. No change in scope.

| Workflow | Jobs | Current scope and profiles | Evidence |
|---|---:|---|---|
| Ring 3 | 2 | 1/4 vCPU; normal ISO/23 test targets + telemetry/model checks, probes (paging/TSS/SMP/process/KCC), ABI 1 CPU only, media, graphical IDE, legacy/hardware 4 CPU | job status and serial stdout |
| Network integration | 14 | 13 independent suites, 1/4 vCPU as defined (IPv4 explicit); configure+build/test profile ledger, separate report | network-* logs/results.tsv and net-matrix-report |
| Default LAN diagnostics | 2 | normal default portcheck + browser, kcurses, help; disabled portcheck profile and catalog | job status and serial stdout |
| Web HTTP lab | 1 | host sanitizer, protected TCP/HTTP offline QEMU 1/4; TCP_LWIP + USER_NET_WEB | http-lab |
| Web TLS lab | 1 | pinned Mbed TLS + Mozilla CA, host policy, guest TLS/CA tests offline 1/4, same TCP_LWIP + USER_NET_WEB config as HTTP | tls-lab-results |
| Web renderer isolation | 1 | policy/ABI, lab worker isolation and recovery, renderer lab flag in addition to TCP_LWIP + USER_NET_WEB | renderer-qemu |

The normal Ring 3 target chain reuses one build directory. Other directories
are separate flag combinations. HTTP and TLS have an identical kernel
configuration, but distinct user-space fixtures; reuse only after #462
checks toolchain, flags, sources, ISO/FAT hashes and private scratch copies.
NET profile results are checked by the existing fail-closed reader; all
59 expected stages follow, not a count of individual vCPU tests.

| NET suite | Expected profile/stage pairs | Stages |
|---|---|---:|
| driver | tx/configure, tx/test, rx/configure, rx/test, recovery/configure, recovery/test | 6 |
| transport | client/configure, client/test, client-memory/configure, client-memory/test, server/configure, server/test | 6 |
| ring3 | user-grants/test, user-tcp/configure, user-tcp/test, user-outgoing-ss/configure, user-outgoing-ss/test, user-dns/configure, user-dns/test | 7 |
| ring3-memory | mailbox-memory/configure, mailbox-memory/test, passive-local-memory/configure, passive-local-memory/test | 4 |
| dns-seeded | dns-wire/configure, dns-wire/test, user-dns-seeded/configure, user-dns-seeded/test | 4 |
| dns-app | user-dns-app/configure, user-dns-app/test | 2 |
| local-app | local-grants/test, tcp-local-app/configure, tcp-local-app/test | 3 |
| e1000-app | tcp-e1000-app/configure, tcp-e1000-app/test | 2 |
| client-app | client-policy/configure, client-policy/test, tcp-client-app/configure, tcp-client-app/test | 4 |
| net-app | combined-grants/test, combined-net-app/configure, combined-net-app/test | 3 |
| web-app | web-egress-policy/test, web-net-app/configure, web-net-app/test, web-net-app/gui | 4 |
| passive | passive-mailbox/configure, passive-mailbox/test, passive-ring3/configure, passive-ring3/test, passive-loopback/configure, passive-loopback/test, passive-local-pair/configure, passive-local-pair/test, passive-incoming-ss/configure, passive-incoming-ss/test | 10 |
| ipv4 | ipv4-1vcpu/configure, ipv4-1vcpu/test, ipv4-4vcpu/configure, ipv4-4vcpu/test | 4 |


## Instrumentation and classification

`tools/ci_phase.py` times commands using monotonic timestamps and fixed
phase/identifier labels. Begin/end lines contain elapsed milliseconds and
numeric status, not argv, raw env or secrets. Exit codes and exceptions are
preserved, and an interrupted phase has a start without a matching end.
No automatic retries, timeout changes, permission changes or success
overrides are introduced. Existing APT retry/cache behavior remains.
A completed start/end may be nested (e.g. boot inside test inside
build_test); **do not sum overlapping durations**. Explicit CMake configure
and pure build commands, pinned TLS downloads, guest scripts and evidence
production are measured separately. CMake targets that mix build and test
remain labelled build_test, rather than inventing individual compile wall
times. Common text and graphical guest harnesses emit boot-to-ready
measurements and total test time. Other QEMU harnesses still have only
enclosing test timing until instrumented; no historical boot time inferred.

The reader separates infrastructure step failure from cancellation, records
the failed/canceled phase and an explicit timeout/concurrency reason only
when evidence says so. The five first-attempt cancellations below were
timeouts: APT was still active, the test steps were skipped, and each
check run carries GitHub's annotation "The job has exceeded the maximum
execution time" of its limit (35m0s for NET, 40m0s for normal-image).
The log itself only says "The operation was canceled" and the job ends
"cancelled", so the reader takes the reason from the annotations. Copies
of a job that a later attempt carries over without rerunning it have no
annotations; they inherit their original's cause. NET reports were
failures because their matrix evidence was incomplete. A compiler/test
exit remains a failure, even if a separate phase or rerun later passes.

Reproduce from the stored compact snapshot (without network):

```sh
python3 tools/ci_metrics.py report kernel/docs/ci-baseline-2026-12-24.json
python3 -B tools/tests/ci_metrics_test.py
python3 -B tools/tests/net_matrix_report_test.py
```

Collect new real data (read-only authenticated GitHub CLI; no token passed):

```sh
python3 tools/ci_metrics.py collect --repo JavierRodriguez78/KOs-System \
  --output /tmp/ci-measurements.json \
  51417339133 51417339350 51417339382 51417339307 51417339324 51417339446 \
  51423053590 51423053512 51423053505 51423053525 51423053516 51423053580 \
  51428789256 51428789276 51428789389 51428789540 51428789475 51428789205 \
  51542136985 51542137062 51542137049 51542136986 51542137042 51542137076
```

The API may expire old logs; data unavailable is represented by null and
reported as missing, not guessed. Collect runs for the exact HEAD of a
comparable PR, split cold and warm cache cohorts, compare first attempts and
all attempts independently. See the run IDs plus public workflow links
in the following table (open at /actions/runs/ID in this repository).

## Local validation of the instrumentation

- 7 offline metric/parser tests, including nonzero exit, timeout 124,
  missing timestamps, cancellation reason, exact allowlisted log parsing
  and literal argv; 16 NET report tests (fail-closed 59-stage contract).
- All six workflow files parse as YAML and their Bash steps pass syntax checks.
- Real QEMU CPU scene, 4 vCPU, same kernel/disk sources as main:
  graphical boot-to-ready 12.639 s, complete shell test 33.380 s,
  reference hash 4dfcce77 and no leaked resources.
- Actual isolated NET driver suite on a fresh build: 6/6 stages
  (TX, RX, recovery configuration and tests); 1 and 4 vCPU, DHCP reacquisition
  and resource recovery pass. The original TSV records remain identical
  in schema and required stages. Emitted configure timings 10.334/10.099/10.055 s
  and build_test 36.328/45.827/64.339 s are host-local observations, not
  GitHub runner measurements.
- Complete six-workflow gate for this change still needs to run on GitHub;
  no claim of improvement from the instrumentation itself.

## Run-level measurements and first-attempt phase distributions

| Run | Workflow | Intentos jobs | Estado | Primer inicio s | Min runner* | Min total** | APT MB solicitados*** | Jobs con logs |
|---:|---|---:|---|---:|---:|---:|---:|---:|
| 51417339133 | Ring 3 | 2 | success | 3.0 | 95.3 | 48.3 | 424.0 | 2 |
| 51417339350 | Network integration | 56 | success | 3.0 | 364.5 | 102.8 | 11024.0 | 56 |
| 51417339382 | Default LAN diagnostics | 6 | success | 10.0 | 66.8 | 124.1 | 1272.0 | 6 |
| 51417339307 | Web HTTP lab | 1 | success | 3.0 | 5.2 | 5.3 | 212.0 | 1 |
| 51417339324 | Web TLS lab | 1 | success | 3.0 | 9.9 | 10.0 | 212.0 | 1 |
| 51417339446 | Web renderer isolation | 1 | success | 57.0 | 2.4 | 3.4 | 212.0 | 1 |
| 51423053590 | Web renderer isolation | 1 | success | 3.0 | 2.3 | 2.4 | 212.0 | 1 |
| 51423053512 | Web HTTP lab | 1 | success | 67.0 | 5.2 | 6.4 | 212.0 | 1 |
| 51423053505 | Ring 3 | 2 | success | 2.0 | 98.1 | 49.8 | 424.0 | 2 |
| 51423053525 | Network integration | 28 | success | 2.0 | 150.9 | 104.3 | 5512.0 | 28 |
| 51423053516 | Default LAN diagnostics | 4 | success | 2.0 | 59.7 | 116.9 | 848.0 | 4 |
| 51423053580 | Web TLS lab | 1 | success | 42.0 | 9.6 | 10.3 | 212.0 | 1 |
| 51428789256 | Default LAN diagnostics | 2 | success | 291.0 | 17.8 | 20.8 | 424.0 | 2 |
| 51428789276 | Web HTTP lab | 1 | success | 93.0 | 8.6 | 10.1 | 212.0 | 1 |
| 51428789389 | Web TLS lab | 1 | success | 287.0 | 14.7 | 19.4 | 212.0 | 1 |
| 51428789540 | Ring 3 | 2 | success | 57.0 | 99.9 | 51.8 | 424.0 | 2 |
| 51428789475 | Web renderer isolation | 1 | success | 344.0 | 37.3 | 43.0 | 212.0 | 1 |
| 51428789205 | Network integration | 56 | cancelled | 16.0 | 381.9 | 132.3 | 11024.0 | 56 |
| 51542136985 | Web renderer isolation | 1 | success | 2.0 | 2.4 | 2.4 | 0.0 | 1 |
| 51542137062 | Default LAN diagnostics | 2 | success | 3.0 | 17.8 | 16.4 | 0.0 | 2 |
| 51542137049 | Web HTTP lab | 1 | success | 2.0 | 5.1 | 5.1 | 0.0 | 1 |
| 51542136986 | Web TLS lab | 1 | success | 2.0 | 10.0 | 10.1 | 0.0 | 1 |
| 51542137042 | Network integration | 14 | success | 2.0 | 61.1 | 11.1 | 0.0 | 14 |
| 51542137076 | Ring 3 | 2 | success | 3.0 | 99.0 | 50.0 | 0.0 | 2 |

### 0505a60c32f2 — first attempt (21 jobs)

| Fase (pasos Actions) | n | p50 s | p95 s | Total s |
|---|---:|---:|---:|---:|
| setup | 21 | 3.0 | 6.0 | 68.0 |
| dependencies | 20 | 44.5 | 2110.0 | 5389.0 |
| external_download | 1 | 0.0 | n/d | 0.0 |
| configure | 0 | n/d | n/d | n/d |
| build | 0 | n/d | n/d | n/d |
| test | 2 | 0.5 | n/d | 1.0 |
| build_test | 18 | 219.0 | n/d | 9469.0 |
| evidence | 17 | 1.0 | n/d | 19.0 |
| other | 0 | n/d | n/d | n/d |

- apt_requested_bytes: 4240.0 MB (20/21 jobs con dato).

- apt_fetch_reported_bytes: 4074.0 MB (20/21 jobs con dato).
- Cache restores: 0; ISO target events: 87; compile object events: 10905.
- Runner minutes (complete timestamps): 250.1.
- NET evidence: 55/59
- Job 158876683881 (Network (dns-seeded, 1 and 4 vCPU)): cancelled, phase(s) dependencies, cause timeout.
- Job 158900825191 (NET matrix evidence): failure, phase(s) evidence, cause step_failure.
- Job 158876683840 (normal-image): cancelled, phase(s) dependencies, cause timeout.

### e16167d69a4e — first attempt (21 jobs)

| Fase (pasos Actions) | n | p50 s | p95 s | Total s |
|---|---:|---:|---:|---:|
| setup | 21 | 3.0 | 6.0 | 73.0 |
| dependencies | 20 | 38.0 | 2109.0 | 5179.0 |
| external_download | 1 | 0.0 | n/d | 0.0 |
| configure | 0 | n/d | n/d | n/d |
| build | 0 | n/d | n/d | n/d |
| test | 2 | 0.5 | n/d | 1.0 |
| build_test | 18 | 218.0 | n/d | 9563.0 |
| evidence | 17 | 1.0 | n/d | 22.0 |
| other | 0 | n/d | n/d | n/d |

- apt_requested_bytes: 4240.0 MB (20/21 jobs con dato).

- apt_fetch_reported_bytes: 4074.0 MB (20/21 jobs con dato).
- Cache restores: 0; ISO target events: 89; compile object events: 11109.
- Runner minutes (complete timestamps): 248.2.
- NET evidence: 55/59
- Job 158896308330 (Network (dns-seeded, 1 and 4 vCPU)): cancelled, phase(s) dependencies, cause timeout.
- Job 158920143575 (NET matrix evidence): failure, phase(s) evidence, cause step_failure.
- Job 158896307508 (normal-image): cancelled, phase(s) dependencies, cause timeout.

### 3bde40f68025 — first attempt (21 jobs)

| Fase (pasos Actions) | n | p50 s | p95 s | Total s |
|---|---:|---:|---:|---:|
| setup | 21 | 3.0 | 5.0 | 64.0 |
| dependencies | 20 | 51.0 | 2109.0 | 5592.0 |
| external_download | 1 | 0.0 | n/d | 0.0 |
| configure | 0 | n/d | n/d | n/d |
| build | 0 | n/d | n/d | n/d |
| test | 3 | 0.0 | n/d | 1.0 |
| build_test | 19 | 258.0 | n/d | 10682.0 |
| evidence | 17 | 1.0 | n/d | 23.0 |
| other | 0 | n/d | n/d | n/d |

- apt_requested_bytes: 4240.0 MB (20/21 jobs con dato).

- apt_fetch_reported_bytes: 4286.0 MB (20/21 jobs con dato).
- Cache restores: 0; ISO target events: 93; compile object events: 10917.
- Runner minutes (complete timestamps): 273.6.
- NET evidence: 53/59
- Job 158915943725 (Network (driver, 1 and 4 vCPU)): cancelled, phase(s) dependencies, cause timeout.
- Job 158943310071 (NET matrix evidence): failure, phase(s) evidence, cause step_failure.

### f8401ebf155f — first attempt (21 jobs)

| Fase (pasos Actions) | n | p50 s | p95 s | Total s |
|---|---:|---:|---:|---:|
| setup | 21 | 2.0 | 4.0 | 58.0 |
| dependencies | 20 | 37.0 | 58.0 | 821.0 |
| external_download | 1 | 1.0 | n/d | 1.0 |
| configure | 0 | n/d | n/d | n/d |
| build | 0 | n/d | n/d | n/d |
| test | 3 | 1.0 | n/d | 2.0 |
| build_test | 20 | 217.0 | 2900.0 | 10764.0 |
| evidence | 17 | 1.0 | n/d | 20.0 |
| other | 0 | n/d | n/d | n/d |

- apt_requested_bytes: 0.0 MB (20/21 jobs con dato).

- apt_fetch_reported_bytes: 258.0 MB (20/21 jobs con dato).
- Cache restores: 20; ISO target events: 96; compile object events: 11844.
- Runner minutes (complete timestamps): 195.4.
- NET evidence: 59/59
