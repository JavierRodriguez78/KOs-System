# CI phase budgets and recovery (#460)

## Evidence, not retries

The six existing workflows retain their tests, required check names, guest
configuration, CPU matrix, network isolation and 59 NET stages. The phase
supervisor records elapsed time, bounded streamed stdout/stderr (8 MiB
prefix plus final 128 KiB tail), exit code, outcome and a progress heartbeat
every minute. A phase starts with a running JSON record; completion updates
it atomically. An inner deadline terminates only its own new process group
(TERM, three seconds grace, then KILL); an interrupted run records the
signal. No process-wide kills, command-argument dumps, environment/secret
dumps, or retry of a failed test.

Structured outcomes distinguish a phase deadline, job-budget exhaustion,
dependency archive/update exhaustion, dpkg failure, compiler/configuration
failure, explicit test timeout/assertion, other test/mixed failure, and
interruption. The numeric exit code is preserved; a wrapper timeout returns
124, while a child's own 124 is not proof of a wrapper timeout. A test log
mentioning a deliberately exercised network timeout is not classified as a
hang. GitHub's explicit concurrency cancellation evidence is required to
attribute a cancellation to superseding work; a mere SIGTERM or cancelled
status remains unattributed. The only automated retries remain authenticated
APT metadata/package transfers and verified pinned HTTPS downloads, as in
#458/#459. Failed assertions are not retried.

Each job establishes a soft deadline approximately four minutes before the
GitHub job cap. Inner phase budgets are capped by the remaining soft job
time (an unstarted phase fails due to job-budget exhaustion). Dependencies
retain the separate 90s metadata / 180s archive attempts, two attempts with
five seconds backoff; the inner wrapper does not kill a live dpkg
transaction on a download deadline. The hard Actions dependency step cap
is 12 minutes (13 for prepare-only). An always-run step uploads structured
records and bounded partial logs and publishes a summary; separate
per-attempt artifact names preserve prior failed attempts. A hard runner
timeout, host outage or forced cancellation may prevent final upload;
partial GitHub job logs and a running record, when available, are evidence
of incomplete work, never a pass.

## Budget basis and limits

Warm #457 cohort: Ring 3 jobs ~49–50 min overall; LAN normal 935 s,
LAN disabled 45 s, HTTP 255 s, TLS 563 s, renderer 92 s (build/test
step times). NET healthy groups up to 618 s. In #458 PR #470, the normal
Ring 3 step took 46m12s (4 vCPU) and 47m07s (1 vCPU); subsequent
probes took 15–72s each. Base dependency median was 18.6s. These are
observed cohort times, not a promise of hosted performance.

| Workflow/profile | Job cap | Explicit phase limits |
| --- | ---: | --- |
| Prepare verified archives | 17 min | 13 min dependency step (bounded APT subphases), evidence margin |
| NET each suite | 45 min | configure 2m (host compile/policy 1m), ISO/seed build 3m, existing mixed QEMU target 8m, report 2m |
| Ring 3 | 75 min | host compile/test 1m, configure 2m, normal ISO/seed build 4m, full original normal test target list 55m, other probe targets 4m (hardware 5m) |
| LAN normal | 40 min | host compile/test 1–2m, configure 2m, ISO/seed build 4m, original mixed diagnostics 22m |
| LAN disabled | 22 min | configure 2m, ISO/seed build 4m, disabled help QEMU 5m |
| HTTP | 45 min | host compile/test 1–2m, HTTP app build 3m, configure 2m, ISO/seed 4m, QEMU 8m |
| TLS | 45 min | pinned inputs 5m, TLS/CA host tests 4m each, TLS ELF 5m, configure 2m, ISO/seed 4m, QEMU 8m each |
| Renderer | 45 min | host compile/test 1–2m, configure 2m, ISO/seed 4m, QEMU 8m |

The hard Ring 3/NET caps have more room for diagnosis rather than allowing
a stalled individual phase to consume the whole job. They are **ceilings**,
not expected run times. The independent job soft budget protects evidence
even if several NET profiles fail. Ring 3 normal and LAN normal prebuild
ISO/seed once within their own budget; NET prebuilds the needed ISO/seed
(TX requires only ISO) inside the existing test stage. Existing CMake test
targets retain dependency checks and may still build additional inputs;
they are honestly labeled build_test. No coverage reduction or timing
assertion relaxation. #462/#463 separately address duplicate builds/sharding.

## Default LAN split (CI #466, 27 December)

The main run [52100014685](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52100014685/job/161098660424)
expired at exactly 1,560 seconds in the cumulative 26-minute LAN phase.
Portcheck (7m11s), offline browser (9m36s), and KCurses/top (3m39s)
had passed before the remaining help scenarios were interrupted. This is
a measured phase-budget failure, not proof of a defect in the help
application or an APT failure. The other failure in the run was the NET
passive incoming-ss QMP read timeout; do not treat that as corrected
by partitioning LAN.

The original four CMake targets are now split into two independently
required jobs of the same reusable LAN workflow:

| Job | Required tests | Mixed build/test cap |
| --- | --- | ---: |
| `normal-image` | `portcheck-test`, `ring3-browser-offline-test` | 22m |
| `normal-console` | `ring3-kcurses-top-test`, `ring3-help-test` | 18m |
| `help-without-portcheck` | original disabled-profile help and ipinfo | unchanged |

Both normal jobs depend on the same prepared APT input, have separate
disposable normal builds, bounded compiler-cache profiles and unique
phase-evidence artifacts, and run in the existing isolated network
namespace. The original host policy checks remain in normal-image.
No guest scenarios, CPU configurations, dependency authenticity checks,
or required isolation contexts are removed. A missing, failed, skipped
or cancelled console job cannot pass the full nightly or rollout gate.
The separate JavaScript engine and #172 page-fetch jobs are also explicitly
required in the updated nightly/audit graph; page-fetch adds a compiler
cache profile. There are now 31 expected compiler-cache profiles
(including the new console and page-fetch profiles).

Local verification on the merged main tree `720bd68` with QEMU TCG
and the actual CMake targets under the new supervisors passed both
phases: network/browser 1,052.6 s (20 Portcheck and 12 protected browser
scenarios), console 706.8 s (top and help on 1/4 vCPU, all 93 catalog
entries). The exact incoming-ss profile passed locally with both CPU
counts (98.2 s); the following main run [52104016804](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52104016804)
also passed NET 59/59 and its original normal-image job in 24m56s.
Local phases used one disposable normal build sequentially; hosted
jobs have independent normal builds and can run concurrently. These
are observed runtimes and not a prediction of hosted wall time.

Splitting changes the workload fingerprint and adds one build/runner
and artifact; measure hosted elapsed time and total runner minutes before
claiming an improvement. The historical, pre-split numeric snapshots
remain observational evidence for their original graph. Recollect them
using the auditor at the pre-split tree (e.g. `720bd68`), as the current
validator intentionally requires the expanded job graph and will not
accept absent new jobs for final rollout proof.

## Concurrency and re-run semantics

Workflow concurrency groups use workflow name and PR number; other triggers
use independent run IDs. Only first-attempt pull_request synchronize events
(new commits) cancel a running obsolete PR workflow. Different PRs, pushes
to main and manual dispatches use different groups. GitHub may replace
pending runs within the same group under its concurrency rules.
[GitHub Actions concurrency reference](https://docs.github.com/en/actions/how-tos/write-workflows/choose-when-workflows-run/control-workflow-concurrency).

NET stages keep the original five-column results.tsv and exactly 59 required
rows across the 13 suites. A separate identity.tsv binds each artifact to
suite, checked-out Git SHA, GitHub run ID and attempt. The strict hosted
report validates the same revision/run and an attempt no newer than the
report; it can reuse successful artifacts from earlier attempts of the
**same** run when GitHub reruns failed jobs independently. Other revisions,
other runs, missing identity, omitted suites, missing/duplicate stages,
nonzero exit codes or unsuccessful matrix conclusion block PASS. Report
lists missing stages instead of fabricating successful execution. Manual
local/historical --groups reporting remains available and is explicitly
partial; the hosted --workflow path requires the full matrix.

Failed jobs can be retried using GitHub Actions' rerun failed jobs, without
rerunning successful suites. Inspect structured reason and partial log first;
no automatic QEMU/assertion rerun is introduced. If a preparation artifact
expired, the safe matching-cache/clean fallback from #459 applies.
On full hosted validation, expect both required Ring 3 checks, all seven
workflows and NET 59/59. Hard cancellation may prevent a report from
running, which is not an approval.

## Validation

Simulated slow APT exhaustion, dpkg failure, compilation error, QEMU timeout
exception, assertion, wrapper timeout with a live child, ordinary exit 124,
expired job budget and signal interruption; explicit concurrency metadata
versus unattributed cancellation is tested separately. The original process
is supervised without killing an unrelated VM. NET tests check
revision/run/attempt, partial result and incomplete suite rejection; prior
same-revision attempts remain eligible. YAML and all 34 embedded Bash
scripts syntax checked. Actual NET driver QEMU TCG in a user/network
namespace passed TX, RX and recovery (six of six required stages); separate
configure/build/test phase records and identity.tsv were retained.

Run the evidence, metrics, NET report, APT installer and dependency cache
regression suites before publication. Full six-workflow hosted CI remains
required.

Final local regressions: 60 checks (9 evidence, 10 metrics, 19 NET report,
12 cache, 10 APT). A synthetic CMake compile failure inside the driver's
real isolated control flow produced three successful configure rows and
three failed test rows with exit 7; no test command ran after a failed
build. The actual e1000 driver report independently validated six of six
rows with its run/revision identity.
