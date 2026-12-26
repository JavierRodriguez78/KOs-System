# CI #463 — Ring 3 shards

The two existing required check names remain **Ring 3 isolation (1 vCPU)**
and **Ring 3 isolation (4 vCPU)**. They are blocking aggregate jobs.
Every original target remains mandatory.

**Follow-up #464:** [safe test selection](ci-test-selection.md) supersedes
the automatic workflow aggregation and runs the seven identical native host
binaries once with joint receipt evidence. This document describes the #463
baseline and its original shard plan.

## Measured baseline and partition

Source: successful Ring 3 run [51575949573](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51575949573),
jobs 159407458418/159407458625 (24 December 2026).
Durations are differences between completed target timestamps in the
normal build/test step; for additional profiles, measured build/test
phase duration is used. They include all original scenario(s).
Original normal phase: 46.96/46.07 minutes (1/4 vCPU).
The full logged job spans were 49.10/48.79 min, plus 0.21 min of
dependency preparation (98.09 combined logged runner-minutes); the
span from first preparation log to last test job log was 49.89 min.
These log spans are not rounded billable minutes.
The table sums target durations assigned to each new shard; it is a
**projection**, not an observed new Actions wall time.

| Shard | Original targets (existing CMake invocations) | 1 vCPU (s) | 4 vCPU (s) |
|---|---|---:|---:|
| policy | policy, net, monitor, memtest, fputest, smpbench, hardware, ping, traceroute; process probe; syscall probe (1 only) | 614 | 473 |
| ide | user-io, kcc-ide, kcc-bin, runuser-bin, protected graphical KCC | 706 | 709 |
| process | process-bin, process-control, sleep-yield | 512 | 517 |
| compute | cpustat-bin, cpuload, cpumodel, gpu-bin, gpu-scene, protected media | 561 | 622 |
| diagnostics | net-diag-bin, cpu-admin, telemetry_tests, cpu-model-file-test; context-menu and full hardware-diagnostics (4 only), HDA PCM quick test (1 only), seven host binaries (both), CI unit suite (1 only) | 496 | 584 |

The counts are **29 and 30 distinct CMake targets**, respectively
(25 normal plus 3 additional targets for both CPUs, one ABI probe for 1,
two explicit compatibility/hardware targets for 4). Both CPU profiles
still run all seven host check binaries and all normal targets.
The independent inventory regression checks exact target/profile/CPU
sets, including the previous host compiler inputs and CI unit tests.
A CMake target may boot multiple times: all of its original commands run
serially with the same arguments. No individual boot scenario is removed.
Expected target payloads are roughly 8–12 minutes; queue, checkout, APT,
image transfer, import and report overhead are additional. With an
eight-slot matrix, two scheduling waves are possible. The projected
96.6 summed target minutes do not shrink simply by parallelizing;
additional runner setup may increase total runner minutes even when
critical-path wall time decreases.

## Workflow semantics

One verified dependency preparation and one producer of three image
profiles supply the ten CPU/shard combinations. Each shard has its own
runner, fresh build workspace, read-only verified ISO/FAT32 bundle and
guest-local writable copy; no concurrent commands mutate a shared disk.
ABI tests (1 vCPU) still build the dedicated exact flags locally.
Each target receives a separately supervised phase/log with the original
CPU count and explicit probe environment where required.
The normal-image symbol guard and all imported image checks run before
a shard can emit a receipt, including the independently-built fallback.

The matrix uses fail-fast false and at most eight simultaneous jobs
(the existing NET workflow already uses thirteen suites). This avoids a
ten-job burst; measure actual queue times and tune if necessary.
The workflow only prepares APT archives once. Individual hosted runners
must still install their verified local packages, and each downloads the
same-run image bundle; the overhead is explicitly measured, not free.
The 45-minute hard job cap / 41-minute soft deadline are safety limits,
not timing targets. A failure in a long multi-boot target produces a
separate bounded log instead of restarting the whole Ring 3 suite.

Successful shards upload one small receipt with fixed schema, exact
checkout/run/attempt/CPU/shard, ordered completed steps, image mode and
elapsed time. The aggregate first requires the dependency, image (when
enabled) and entire matrix job outcomes to be successful; then it
downloads only matching same-run artifacts, verifies exactly five
receipts per CPU (no duplicates, extras, missing or invalid fields), and
fails closed on any mismatch. An earlier successful attempt of this
same run is valid; a different revision/run or future attempt is not.
A failed/cancelled/skipped shard cannot produce a passing aggregate even
if a stale receipt exists. Failed-job rerun retries the failed shard and
dependent aggregates, retaining valid receipts of successful siblings.
Neither PR labels nor external artifact data choose what is run.

Rollback for image reuse: repository variable KOS_CI_REUSE_IMAGES=0 makes
each shard build its own matching profile. It does not skip any target.
No branch protection or permissions change is required. To reduce
parallel scheduling pressure, lower max-parallel in a reviewed change;
the inventory and aggregates remain exactly the same.

## Follow-up measurement

Use ci_metrics.py collect/report on completed run IDs for real elapsed
workflow time, queue delay, total runner minutes (including prep,
artifact transfer and failed attempts), per-target phases, shard
payloads, and input preparation. The aggregate summary separately shows
payload durations; the longest payload is not the critical path and the
sum is not billable runner time. Compare identical revision/runner
cohorts and record failures/reruns, not just fastest successes.

## Local validation, 24 December 2026

- 101 offline CI regressions passed, including 11 shard tests exercising
  all ten combinations in both image modes, exact inventory, missing or
  cancelled shards, invalid receipt identity, earlier attempts, and the
  actual blocking shell gate. All seven original host binaries were
  compiled and executed successfully (the host command output flag was
  corrected and covered by the regression).
- Real QEMU TCG on Ubuntu 24.04/WSL, concurrent independent checkouts and
  identical verified producer inputs: policy at 1 vCPU (11/11 targets,
  including SMP/process and ABI probes) completed in 695.964 s; compute
  at 4 vCPU (6/6, including CPU load/model, GPU and media isolation) in
  703.135 s. GPU used the host software renderer for this local run.
  Three image profiles were built once, four private consumer imports
  verified, and all four postchecks plus three producer integrity
  checks passed. ABI kept its own independently compiled image.
- A real partial receipt directory containing only the successful 1-vCPU
  policy shard was correctly rejected by the aggregate CLI. Complete
  synthetic receipts and failed/cancelled/invalid variants were tested
  separately; they are not reported as real guest runs.
- The other eight complete shards and end-to-end hosted timings remain
  to be exercised by the PR's GitHub Actions run. NET59/59 and other
  existing workflows remain unchanged by this refactor.
