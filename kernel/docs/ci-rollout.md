# CI rollout validation (#466, epic #456)

**Status: validation tooling and intermediate measurements; final rollout
acceptance remains pending.** Do not close #466 or #456 on a local run or
on a partially integrated workflow. The dependency chain #459–#465 must
land first. This checklist does not authorize changing branch protection,
merging a PR, rerunning unrelated jobs or deleting shared caches.

## Observed performance so far

Read-only collection on 24 December 2026: the [baseline](ci-baseline.md)
contains 24 workflow runs / 188 job attempts. The
[intermediate numeric snapshot](ci-rollout-intermediate-2026-12-24.json)
contains 12 real workflow runs (48 attempts), the six workflows for
#471 (CI #459) and #481 (CI #460), collected by the new audit. No raw
Actions logs, command environment or credentials are in this snapshot.
Each row below groups the six legacy workflow runs at one head SHA.
Wall time spans first run creation to the latest job completion;
runner time sums elapsed job times, not billable minutes. First attempts
only are in the table; the report also shows all attempts and cancellations
including retries. APT MB is completed fetch output, including signed
metadata, **not** cache transfer or an estimate of all network traffic.

| PR / revision | First-attempt jobs | Wall min | Runner min | APT MB fetched | NET | Cancelled jobs |
|---|---:|---:|---:|---:|---|---:|
| #449 / 0505a60 | 21 | 48.2 | 250.1 | 4,074.0 | 55/59 | 2 |
| #450 / e16167d | 21 | 49.8 | 248.2 | 4,074.0 | 55/59 | 2 |
| #452 / 3bde40f | 21 | 51.8 | 273.6 | 4,286.0 | 53/59 | 1 |
| #452 / f8401eb | 21 | 49.9 | 195.4 | 258.0 | 59/59 | 0 |
| #471 / 55438df | 24 | 52.7 | 191.4 | 579.9 | 59/59 | 0 |
| #481 / ea867a9 | 24 | 51.0 | 195.2 | 296.7 | 59/59 | 0 |

Against the mean of the three pre-cache first attempts, #481 reports
about 93% fewer completed APT-fetch bytes and 24% fewer elapsed runner
minutes, while preserving all 59 NET stages. The pre-cache attempts
failed or were incomplete; source, job count, runner image and cache
state vary, so these are **observations, not a controlled experiment**.
Three of the older first attempts had five cancellations in total;
the last three complete cohorts had none. The full wall-time goal
15–25 minutes has **not** been demonstrated: #481 still took 51.0 minutes.
Ring 3's sequential chain remains the critical path before sharding.
#461–#465 are not all merged at the time of this snapshot. No performance
claim for the final graph, no physical-hardware claim.

Reproduce the numeric report offline:

```sh
python3 tools/ci_rollout_report.py report \
  kernel/docs/ci-baseline-2026-12-24.json \
  kernel/docs/ci-rollout-intermediate-2026-12-24.json \
  kernel/docs/ci-rollout-optimized-2026-12-25.json
```

The snapshot stores public run/job identities, timestamps, numeric
metric counters, fixed phase/enum classifications and validated Ubuntu
image/version fields; the historical baseline predates runner-image
recording, so its runner versions are unknown.

## Optimized unified CI observations (25 December)

The [optimized numeric snapshot](ci-rollout-optimized-2026-12-25.json)
adds seven completed, real unified workflow runs (260 recorded job
attempts, including deliberate skips). All 245 executed jobs have logs
and the identical runner image version `ubuntu-24.04@20261129.29.1`.
The four successful runs independently verify the full graph, both
required checks, and same-run NET 59/59. The other three are retained as
failed observations, not accepted evidence. All are first attempts.

| Trigger / run | Wall min | Runner min | Completed APT MB | Verified full |
|---|---:|---:|---:|---|
| #492 PR / [51683792778](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51683792778) | 23.3 | 202.6 | 387.0 | yes |
| main / [51687013044](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51687013044) | 24.4 | 194.5 | 387.0 | no |
| #493 PR / [51687586710](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51687586710) | 30.7 | 206.7 | 375.6 | yes |
| main / [51693212927](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51693212927) | 23.3 | 207.2 | 387.0 | yes |
| main / [51696328662](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51696328662) | 28.4 | 206.1 | 387.0 | yes |
| main / [51696553169](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51696553169) | 29.5 | 192.8 | 387.0 | no |
| #494 original PR / [51770341749](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51770341749) | 22.7 | 206.5 | 387.0 | no |

The successful runs range from 23.3 to 30.7 minutes: two meet the
15–25 minute goal, two exceed it. The historical full runs took about
50–53 minutes. Runner minutes still average approximately 206 for
these four successful runs; do not infer billing savings from wall
time. All seven report zero cancelled jobs and 375.6–387.0 MB of
completed APT fetches, but three runs fail actual assertions/timeouts.
The snapshot records mixed APT cache restoration and cold compiler
cache observations; there is no controlled cold/warm cohort. The #493
PR and its main push do share an identical tested Git tree, but both
are cold, and two runs are insufficient.

The failed runs provide useful hosted coverage-gate negative evidence:
main run 51687013044 timed out focusing the browser address field;
main run 51696553169 had the same browser focus timeout, a Ring 3
runuser quoted-argument timeout, and the same NET driver root-prompt
timeout later observed on #494. In #494 run 51770341749 all ten Ring 3
shards, LAN, HTTP, TLS and renderer succeeded; NET driver failed
before the first 4-vCPU MAC command, and the NET evidence, joint
coverage gate and both required checks correctly failed. The local
VGA login synchronization correction landed on the #494 branch; its
new hosted run is pending at this observation. Do not equate any of
these failures with runner cancellation, nor assume the GUI timeouts
are fixed without a successful subsequent run.

Recheck the actual branch protection: two original Ring 3 check
contexts, GitHub app ID unchanged, non-strict mode and no additional
required contexts. This read-only audit did not change merge rules.
In all four successful unified runs the last runtime job was
`Ring 3 shard (4 vCPU, diagnostics)`. It started 11.62–17.10 minutes
after workflow creation and ran for 11.25–13.32 minutes, while the
image producer itself ran for 1.10–1.82 minutes. The two slower full
runs started that final shard around 17 minutes into the workflow.
These measurements identify the residual critical path; start offset
includes dependencies, max-parallel scheduling and runner availability,
so it is not a direct queue-time metric. If the controlled runs still
miss the target, investigate ordering/rebalancing this long shard
first (retaining every test and all coverage receipts), rather than
weakening tests or increasing deadlines.

## Post-integration observations (26 December)

The #465 and #466 implementation PRs (#494 and #496) are now merged.
The following first-attempt observations use the actual GitHub Actions
run and paginated job metadata (38 jobs per run), plus the same-run
coverage and NET evidence-job logs for each successful run. Each success
reports all six runtime suites, both 5/5 shard receipts, NET 59/59,
35 passing jobs and three intentional skips. These are observational
samples from different source trees, not a controlled cache comparison;
log inspection is not the final numeric artifact audit.

| Trigger / run | Wall min | Runner min | Outcome |
|---|---:|---:|---|
| #494 PR / [51774329101](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51774329101) | 23.37 | 204.50 | pass |
| main after #494 / [51779772842](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51779772842) | 25.20 | 191.70 | fail (LAN) |
| #495 PR / [51832286552](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51832286552) | 26.08 | 202.60 | pass |
| #496 PR / [51839462487](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51839462487) | 58.02 | 202.65 | pass |
| main after #496 / [51846528514](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51846528514) | 24.32 | 203.30 | pass |
| #497 PR / [51847772463](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51847772463) | 24.27 | 208.38 | pass |
| #499 PR / [51852639383](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51852639383) | 24.53 | 208.17 | pass |
| #500 PR / [51857294404](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51857294404) | 25.85 | 211.15 | pass |
| #512 PR / [51861595468](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51861595468) | 26.50 | 212.28 | pass |

Eight of nine observed runs succeeded, four of those eight within the
15–25 minute goal (median 25.19 minutes). There were no cancelled jobs.
The failed main run after #494 timed out while focusing the offline
browser address field (`Ctrl+L`); LAN, the coverage gate and both required
checks failed, providing another hosted fail-closed observation. The
successful post-#496 main run confirms the updated graph, not the absence
of every possible intermittent failure.

The #496 PR outlier started its first job 20.82 minutes after workflow
creation and took 58.02 minutes in total, despite 202.65 runner minutes.
This initial delay is not compilation or guest execution; the metadata
alone does not establish its cause. In the next four successful PRs,
wall time was 24.27–26.50 minutes. The last runtime job was the 4-vCPU
diagnostics shard in three and the 4-vCPU compute shard in #512. These
are candidates for further measured scheduling improvements without
omitting tests. A nightly and manual main run, a verified four-job
Markdown-only PR, controlled cache cohorts, branch-protection and
artifact rechecks remain necessary before final acceptance.

## Updated hosted evidence (27 December)

The existing read-only collector was run against five finished first-attempt
Ring 3 workflows, including both actual scheduled nightlies and the original
Markdown-only PR. The same-run NET artifact and coverage gate, both CPU
checks and the nightly numeric artifact were inspected rather than inferred
from workflow success. All graph logs were available to the collector **after**
each run completed. The runner image in all five samples was
`ubuntu-24.04@20261129.29.1`.

| Event / run | Graph wall min | Graph runner min | C++ cache restore | Verified |
|---|---:|---:|---|---|
| #527 Markdown PR / [51866188438](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51866188438) | 0.40 | 0.33 | not applicable | docs, 4 jobs |
| Main nightly 26 Dec / [51884240468](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51884240468) | 23.38 | 209.40 | mixed | full, 59/59 |
| #545 PR / [52014431302](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52014431302) | 51.20 | 249.40 | warm | full, 59/59 |
| Main after #545 / [52026314957](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52026314957) | 49.72 | 258.03 | mixed | full, 59/59 |
| Main nightly 27 Dec / [52044779499](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52044779499) | 27.62 | 255.38 | warm | full, 59/59 |

Graph figures exclude the additional nightly reporting job. Whole-run
nightly times are 23.70 and 27.80 min, respectively. All full runs had
29 compiler-cache restore/statistics profiles and complete graph logs;
all four had 387 MB in completed APT fetch markers. No cancelled jobs
were recorded in these five runs. The Markdown-only PR's other
CodeQL checks are separate from the four light Ring 3 jobs.

The main push and 27 December nightly share exactly the tested tree
`276ceb1cc28af5ab093c2a2a3ed408e54fa869c5`, runner image and full coverage.
The push was **mixed** (7,183 hits / 5,991 misses), the nightly **warm**
(12,375 hits / 799 misses). Their 49.72 versus 27.62 min wall times are
observations, not a cold/warm causal experiment. The #545 PR tested a
different tree (`9f804e1c5097af8e932af4baf7e0ccc4a4fd5d16`).
There is still no qualifying group of three comparable cold/warm
observations, and no completed workflow_dispatch on main. Do not
evict shared caches or pretend that mixed is cold to satisfy the gate.

The last substantive runtime job in the 27 December main push and nightly
was the 4-vCPU compute shard: 15.82 and 15.75 min elapsed, but it started
33.60 and 11.65 min after workflow creation, respectively. The #545 PR's
compute shard started at 26.35 min and took 15.95 min; the coverage gate
then finished later. This suggests runner availability/dependency and
shard scheduling as a residual latency bottleneck, not a 22-minute
compiler-speed improvement. The 27 December nightly's LAN normal-image
job also took 24.82 min. Study shard order/balance, start offsets and
available concurrency before proposing changes; do not reduce coverage
or raise deadlines to claim success. Only one of the four sampled full
runs is within 25 minutes, so the target cannot be marked met.

The actual nightly report from 27 December verified coverage and 59/59
with no regression alert, but its in-workflow log collection returned
**0 available logs**; the older nightly had the same telemetry limitation.
These are unknown cache counters, not evidence of zero downloads or
misses. The completed-run read-only collector could retrieve all graph
logs from both runs. Until nightly telemetry is demonstrated with logs,
use the latter for quantitative cache analysis; do not claim that the
nightly artifact alone measures cache hit rates.

The actual main branch protection still requires exactly the two
original Ring 3 isolation contexts (GitHub Actions app 15368,
strict=false); the collector also found no extra required rules.
A targeted read-only audit of the 27 December nightly downloaded its
image and APT artifacts. The image archive contains precisely three
expected profiles, four payloads plus manifest each; all twelve payload
SHA-256 hashes and the exact run/revision/attempt identity match.
The APT archive contains exactly 22 manifested Debian archives, with
allowlisted names and all hashes matching. The manifest check does not
replace signed APT repository authentication. The numeric snapshot was
screened for common credential patterns; cache keys/paths were reviewed,
but actual compiler-cache archive contents and arbitrary embedded
secrets have not been comprehensively audited.

To reproduce this historical (29-profile) numeric evidence before
log/artifact expiry, use an isolated checkout of **720bd68**. Its auditor
does not require the two jobs added in the later graph:

```sh
python3 tools/ci_rollout_report.py collect \
  --repo JavierRodriguez78/KOs-System --output /tmp/ci-2026-12-27.json \
  51866188438 51884240468 52014431302 52026314957 52044779499
python3 tools/ci_rollout_report.py report /tmp/ci-2026-12-27.json --require-final
```

The expected result remains **PENDING**, not acceptance. The next
measurement is an approved manual full main execution once active
CI jobs finish. Preserve its exact revision, runner image and cache
restore evidence, and compare only against genuinely matching trees.
If a cold comparable history is unavailable, record that blocker;
do not clear caches or misclassify the sample. No OS source, workflow,
branch rule or shared cache is changed by this audit.

## Current 31-profile graph after Default LAN split (27 December)

The completed PR #550 [run 52108814427](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52108814427)
is the first verified **cold** compiler-cache observation for the expanded
graph. The collector verified all 31 cache profiles and 38/38 graph logs,
NET 59/59, both Ring 3 receipts, the full gate, no failures or cancellations,
and the two original branch contexts. Its tested merge revision
`3e98926f7fb529a4af61b5adeec04b466c37940d` has exactly the same Git tree,
`f307189e44dceb79b29b451f8818a6def2334e52`, as the merged main revision
`008abd17997dea65bf888027743723693aa22fc1`. All graph jobs used
`ubuntu-24.04@20261129.29.1`.

| Event / run | Graph wall min | Graph runner min | Compiler cache restore | Compiler hits/misses | Graph logs |
|---|---:|---:|---|---:|---:|
| #550 PR / [52108814427](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52108814427) | 27.70 | 262.75 | cold (31/31) | 1,348 / 12,632 | 38/38 |

The cold label describes **restore** results, not zero hits within a job.
Completed APT fetch markers account for 412.8 MB (32 logs; mixed APT cache).
Do not conflate this with cache archive transfer bytes, or compare the
31-profile graph's cost causally against the prior 29-profile graph.

The two normal LAN jobs started together and finished in 16m32s
(network/browser) and 11m04s (console); their combined runner time is
27m36s, while their parallel wall time is 16m32s. This removes the
former cumulative 26-minute deadline from the combined suites; the
measurement does not establish a causal reduction in total CI cost.
The 4-vCPU compute job ran 16m13s but started 10m55s after workflow
creation; 4-vCPU diagnostics ran 13m27s and started 13m59s after creation.
Their starts followed the completion of earlier shards by two and three
seconds respectively. The time bound of 25 minutes was exceeded by
2m42s; shard ordering, the eight-way matrix limit and hosted runner
availability are the next measured candidates, not a reason to reduce
coverage. Do not change parallelism until warm observations distinguish
the effects and the runner capacity/cost trade-off is reviewed.

The cold-run image artifact (17975913141, 36.64 MB compressed) and
APT artifact (17975363119, 18.32 MB) were also inspected read-only.
The image contains exactly three profile manifests and the twelve
expected payloads; every size and SHA-256 matches and the revision,
run and attempt match this PR. The APT archive contains exactly 22
manifested .deb files, each matching the size and SHA-256, with the
same runner image. Targeted credential-pattern scans of the numeric
snapshot and both sets of manifest text returned no matches. This is
not an inspection of all possible secrets inside compiler-cache
archives or arbitrary binary content, and does not replace signed
APT validation. The reviewed cache/checkout permissions remain unchanged.

On the exact merged tree, the CI host regression suite passed 145
Python cases (5 real-ccache cases skipped because the local executable
was unavailable) and 11/11 dependency shell scenarios. No actionlint
binary was available locally. The rollout validator correctly reports
PENDING with old and current graph snapshots combined.

The main push and #551 PR were still in progress at the time of this
entry. The next controlled sample should be an explicitly authorized
manual full execution on exactly `008abd1` after existing runs finish;
a second warm observation may be obtained via another approved manual
run or the next nightly on the same tree. Do not merge unrelated changes
into main between comparable observations without recording a new tree.
Run only as necessary to reach a qualifying cohort, never evict existing
cache entries or invent a warm result. Scheduled and manual regressions
must be demonstrated on the current graph, independently of whether a
particular scheduled run belongs to the controlled cohort.

Reproduce this graph's cold observation with the current auditor:

```sh
python3 tools/ci_rollout_report.py collect \
  --repo JavierRodriguez78/KOs-System --output /tmp/ci-550-cold.json 52108814427
python3 tools/ci_rollout_report.py report /tmp/ci-550-cold.json --require-final
```

The expected result is still **PENDING**. No production workflow or
cache has been changed by this read-only audit.

### Main push and new controlled tree after #551

Two additional completed first-attempt runs on the current graph were
collected. Both verified all 31 cache profiles, all 38 graph logs, the
two original required contexts, 59/59 NET and both CPU receipts, with
no failures or cancellations and runner image `ubuntu-24.04@20261129.29.1`.

| Event / run | Graph wall min | Graph runner min | Compiler cache restore | Compiler hits/misses |
|---|---:|---:|---|---:|
| Main after #550 / [52113709964](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52113709964) | 32.82 | 261.93 | cold (31/31) | 1,358 / 12,622 |
| #551 PR / [52113919063](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52113919063) | 35.52 | 264.60 | cold (31/31) | 1,341 / 12,707 |

The #550 PR and its main push are two cold samples for the original
tree, not a cold/warm comparison. Main after #550 took 5.12 min longer
despite 0.82 fewer runner minutes: 4-vCPU diagnostics started 18m37s
after run creation and took 13m54s. #551's 4-vCPU compute job started
19m05s after creation and took 16m08s. The overlapping main/PR runs
illustrate runner availability and shard start offsets, not a proven
slowdown in compilation or the LAN split.

#551 was merged before the manual dispatch. The new main revision
`38259d22f53ea5808820c215465ac33f10dd829a` has the exact tested tree
`c6b090d5ade644001b1447c995b7e3a1d3d0497e` of the #551 PR merge
revision `90fbceac7415dcc6b2569bcf6e6a2832feefd5ec`. Thus the #551
PR is the verified cold sample for the new tree. Its main push
[52118537636](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52118537636)
subsequently failed in `lan / normal-console` (help screen-clear
synchronization). The authorized manual dispatch was paused; no manual
run was launched. #552 fixed the help fixture, and its main push
succeeded on a new tree. That change, the subsequent browser merge and
the priority reorder prevent pairing the previous cold sample with a
later warm sample. Do not claim readiness from this cold observation
alone.

### Browser graph expansion and shard-priority observations (27 December)

#554 added two required renderer jobs, offline regressions and guest
CPU/memory/latency budgets. The budget job restores one additional
compiler-cache profile. The final audit now explicitly requires both
jobs and all **32** compiler-cache profiles, so a report missing either
new job cannot be regarded as current-graph evidence. The standalone
scheduled public-HTTPS smoke workflow is informational and is not part
of the mandatory isolated PR graph; do not trigger it as a substitute
for the isolated main validation.

Three completed, first-attempt successful runs were collected with
the corresponding graph auditors (31 profiles for #555 PR and #552 main;
32 for #554). Each used `ubuntu-24.04@20261129.29.1`, both required
contexts, full coverage, actual same-run NET 59/59, no cancelled jobs,
and complete executed-job logs. The branch-protection contexts are
unchanged.

| Event / run | Graph jobs | Wall min | Runner min | Completed APT MB | C++ cache restore |
|---|---:|---:|---:|---:|---:|
| #554 PR / [52150741108](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52150741108) | 40 | 39.3 | 269.4 | 425.7 | cold (32/32) |
| #555 PR / [52151931802](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52151931802) | 38 | 43.8 | 263.2 | 412.8 | cold (31/31) |
| Main after #552 / [52151989393](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52151989393) | 38 | 43.8 | 266.3 | 412.8 | cold (31/31) |

The elapsed span from first shard start to last shard finish was 35.82,
32.45 and 34.38 minutes respectively. On the priority-ordered #555 PR
the process shards started first (335 and 388 seconds after workflow
creation), while the two short jobs started last (1,628 and 1,673 seconds).
The relative start order of other jobs varied; runner scheduling is not
guaranteed. The 112–153 second model in [ci-shard-order.md](ci-shard-order.md)
is an offline estimate, not the measured end-to-end benefit. #555 PR and
#552 main tested different trees; #554 additionally changed test coverage.
No causal performance or cost claim is justified from these samples.
The 15–25 minute wall-time target remains unverified.

The #555 main merge `d2afc1a` (tested Git tree
`16c01b3ed502102ff8b38cb4b5192228d4534120`) includes both browser
changes and priority ordering. Its main run
[52157433732](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52157433732)
was queued at this observation, along with #554 main and #556 PR.
The #555 PR tested the older 31-profile tree, so its cold sample is
not comparable to the new merge. Wait for current main evidence.
A qualifying manual full main run and a scheduled full current-graph
run, genuinely matching cold/warm samples, and final security review
remain outstanding.

The expanded audit's host tests now reject missing, failed, cancelled
or skipped renderer regression or budget jobs; it also requires the
budget cache profile. Old successful snapshots retain historical
verdicts but cannot satisfy the new graph's final gate. The audit-only
change does not alter runtime suites or branch policy. The final
report should continue to say PENDING until all evidence is present.

### Verified main, manual and scheduled runs (28 December)

The read-only auditor recovered complete first-attempt logs, exact tested
Git trees, all 40 mandatory jobs, 32/32 compiler-cache profiles, same-run
NET 59/59 and unchanged branch protection. Both actual scheduled and
manual main runs also have a verified numeric nightly artifact (41 jobs
overall, including the reporter). All successful rows use the same
runner image, `ubuntu-24.04@20261129.29.1`; none was cancelled.
APT fetch volume is 425.7 MB per full run (33 jobs), with mixed APT cache.
The graph wall/runner time excludes the extra nightly reporter; total
workflow time includes it.

| Event / run | Tested tree (prefix) | C++ cache | Graph wall min | Graph runner min | Total wall min | Hits / misses |
|---|---|---|---:|---:|---:|---:|
| Main push [52164640726](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52164640726) | 03c4abc291b9 | cold | 29.87 | 274.00 | 29.87 | 1384 / 13036 |
| Manual main [52170198344](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52170198344) | 03c4abc291b9 | warm | 47.33 | 264.08 | 49.47 | 13812 / 608 |
| README PR [52173191684](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52173191684) | 1e187d12a496 | warm | 40.62 | 267.65 | 40.62 | 13813 / 607 |
| Main push [52178578282](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52178578282) | eef92cfae45b | mixed | 32.05 | 270.77 | 32.05 | 5989 / 8431 |
| Scheduled main [52210119620](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52210119620) | eef92cfae45b | warm | 25.60 | 270.73 | 26.03 | 13780 / 640 |

The explicit manual dispatch on `e00254e` and its matching main push
form **two** same-tree observations, not the required three. Warm compiler
hits rose from 9.6% to 95.8%, with 9.92 fewer graph runner minutes (3.6%),
but graph wall time increased substantially; this is observational, not
a causal estimate of cache or ordering savings. The current main nightly
is near the 25-minute objective, not within it. The README PR ran the
full graph because new PNG assets do not satisfy the conservative docs
classifier. Its tested tree differs from the later merged main. The
older true documentation-only PR [51866188438](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51866188438)
ran four light jobs in 0.40 minutes; do not infer full coverage from it.
The two samples from the later tree are mixed/warm, not a cold/warm
comparison. There are **zero qualifying controlled cohorts**.

Keep the fail-closed observations in the ledger, not in successful
comparisons:

- Main [52161944898](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52161944898)
  failed renderer / budgets ([job 161296837091](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52161944898/job/161296837091)).
  The closed-document metric was interrupted by a UI log line, then the
  assertion waiting for the complete metric timed out. The evidence
  does not establish a budget violation. The coverage and both required
  checks failed; NET still reported 59/59.
- Main [52178543058](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52178543058)
  failed image preparation ([job 161350466640](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52178543058/job/161350466640)):
  two bounded dependency download/update attempts returned 124, followed
  by `KOS_APT_FAILURE phase=infrastructure dependency_download_exhausted`.
  All ten Ring 3 shard consumers and the coverage/required bridges failed
  closed. This is not a successful short run, nor evidence of a source
  compile defect. Subsequent push and scheduled full runs succeeded.
  No retry, threshold weakening or deletion of either historical failure.

Reproduce the numeric report (read-only; no workflow dispatch):

```sh
python3 -B tools/ci_rollout_report.py collect --repo JavierRodriguez78/KOs-System --output latest.json 52164640726 52170198344 52178578282 52210119620
python3 -B tools/ci_rollout_report.py collect --repo JavierRodriguez78/KOs-System --output prs-and-failures.json 52173191684 51866188438 52161944898 52178543058
python3 -B tools/ci_rollout_report.py report latest.json prs-and-failures.json --require-final
```

The expected result is PENDING (nonzero): full PR, main, documentation-only,
scheduled and manual evidence are now verified, but a qualifying
same-tree/runner cache comparison, full security/rollback review and
maintainer acceptance remain outstanding. New manual runs or cache setting
changes require separate approval. Neither #466 nor #456 should close.

## Coverage, reproducible final measurements

1. After #463/#464 land, verify the full #464 PR: selection full,
   six runtime suites, ten Ring 3 receipts (5/5 for 1 vCPU and 5/5 for
   4), all 59 NET stages, two unchanged required checks, and no
   failure/cancellation/skip hidden by the aggregate gate.
2. After #464 is in main, create a **separately approved** Markdown-only
   PR targeting main, e.g. a useful documentation correction. Verify
   the actual diff qualifies under the base-classifier rules, that
   exactly four light runner jobs execute (selection, coverage, both
   original check names), and all heavy tests are genuinely skipped
   by the validated docs plan. A code/mixed PR must run full. Do not
   manufacture a code defect on main or change branch settings.
3. After #465 and #466 are merged with approval, capture a full
   trusted-main push, and the first scheduled/authorized manual
   main runs. For a controlled comparison aim for at least three
   successful first-attempt full runs on the same tested Git tree,
   same Ubuntu runner image/version set, same test graph and image
   reuse policy. Capture one observed compiler-cache miss cohort
   and two observed warm restored cohorts. A push to trusted main
   may populate a new verified cache key; subsequent approved
   dispatches can consume it. Do not evict caches, alter runner
   capacity, skip tests, rewrite cache results or report a mixed
   cache run as cold/warm. If another merge changes the tree, restart
   the controlled comparison or label it observational. If a
   truly cold comparable run is unavailable, record that blocker.
4. Use the actual workflow run IDs from GitHub Actions, not placeholder
   IDs, for collection. The collector reads GitHub Actions through
   the authenticated `gh api` and makes **no mutations**:

   ```sh
   # Replace RUN_ID... with completed actual IDs, including full PR,
   # main push/dispatch and docs-only PR; keep snapshots outside the build.
   python3 tools/ci_rollout_report.py collect \
     --repo JavierRodriguez78/KOs-System --output /tmp/ci-final.json RUN_ID...
   python3 tools/ci_rollout_report.py report \
     kernel/docs/ci-baseline-2026-12-24.json \
     kernel/docs/ci-rollout-intermediate-2026-12-24.json \
     /tmp/ci-final.json --require-final
   ```

   The audit verifies the completed workflow, actual job names and
   results including the two original checks, full/doc gate log,
   both 5/5 receipt verdicts and the same-run NET 59/59 PASS artifact
   with tested revision/run/attempt identity. It looks up the tested
   tree (PR merge rather than blindly assuming HEAD), selects latest
   job attempts, records runner-image versions only from exact bounded
   log markers, and reads the actual required contexts. It separates
   whole-run cost from the test graph excluding the additional nightly
   report job. Cache cohorts require evidence for all 32 current
   compiler-cache profiles (including LAN console, page-fetch and WEB budgets),
   complete current test-graph logs/runner versions,
   successful first attempt, matching tree, and both cold and warm
   restoration results; mixed or missing data is not a controlled sample.
   APT fetches, misses, cache transfers and compile hits are distinct.
   p50/range are shown for comparable samples; p95 is reported only
   for n≥20. `--require-final` fails if the evidence is incomplete;
   readiness is for human review, never automatic PR merge or issue closure.
   Older snapshots retain their historical verdicts but do not validate
   a newer graph with additional required jobs; use the auditor at the
   historical revision when recollecting older runs.
5. Check the 15–25 min target against actual complete first-attempt
   graph wall time and show the whole-run time and runner minutes
   separately. More parallel runners may cost more despite lower wall
   time. If slower than 25 min, look at APT/compile/transfer, shard
   payloads, max-parallel second wave and queue delays. Use
   `tools/ci_metrics.py report /tmp/ci-final.json` for phase-level data.
   Create a focused follow-up only for a measured bottleneck; do not
   remove coverage or weaken deadlines to manufacture the target.

### Coverage contract and failure injection

- The gate keeps the same 59 Ring 3 CMake target invocations (29/30 by
  CPU) and NET 13 groups/59 stages. LAN normal/disabled, HTTP framing,
  TLS/CA and isolated renderer are unchanged; common host binaries run
  once with the combined receipt proof. Compare #463/#464's inventory
  with current main when integrating; include any newer IA/telemetry
  tests. Future additions must not be silently omitted.
- Local tests exercise the actual Bash coverage bridge, selection
  classifier, exact receipt validator, missing/duplicate/foreign
  result, failed assertion, failed/missing/cancelled phase and
  incomplete matrix. Both required checks must fail if coverage
  fails. A local fixture is not a falsely failed production PR.
- For an actual controlled negative workflow experiment, use a
  separate explicitly approved disposable PR/job branch with a
  documented reversible fault, never main and never a change to
  branch protection. Remove the injected fault and verify recovery.
- Run the regression suite locally on the exact candidate revision:
  `python3 -B tools/tests/ci_rollout_report_test.py`,
  `ci_selection_test.py`, `ci_ring3_shards_test.py`,
  `ci_image_bundle_test.py`, `net_matrix_report_test.py`,
  `ci_evidence_test.py`, `ci_metrics_test.py`, `ci_nightly_test.py`,
  `ci_ccache_test.py`, `ci_dependency_cache_test.py` (all under
  `tools/tests/`), and `bash tools/tests/ci_install_qemu_deps_test.sh`.
  Run actionlint and diff checks. No target may be removed merely to
  make the final validator green.

## Local suite and selective retries

See [image profiles](ci-image-profiles.md), [shards](ci-ring3-shards.md),
[selection](ci-test-selection.md), [phase budgets](ci-budgets.md) and
[nightly](ci-nightly.md). The reference Linux environment is QEMU TCG.
For disposable local testing, keep the user's disk.img and main checkout
intact. Use a clean isolated checkout with the desired SHA. Example local
fallback (only the specified shard; no claim of full CI):

```sh
work=$(mktemp -d)
export KOS_CI_REUSE_IMAGES=0 KOS_CI_CCACHE=0 KOS_QEMU_ACCEL=tcg
export KOS_CI_REVISION=$(git rev-parse HEAD)
export KOS_CI_RUN_ID=46601 KOS_CI_ATTEMPT=1
python3 -B tools/ci_ring3_shards.py run --cpus 1 --shard policy \
  --workspace "$work/shard" --images "$work/unused" \
  --receipt "$work/kos-ring3-result-1-policy/receipt.json"
NET_GROUP=driver JOBS=4 make net-integration-test
```

For verified reuse, build the three profiles once with
`ci_image_bundle.py build`, consume in the same revision/run and use
`verify-all` only with all ten receipts. An individual receipt does
not prove aggregate success. Review the corresponding failed job and
`ci-evidence-...-attempt-N`, its bounded log, phase status/exit and
timeout information; use GitHub's retry failed jobs or exact failed
shard and dependents. Do not rerun successful suites just because one
job was cancelled, and do not infer a code defect from an APT timeout.
A platform kill may prevent evidence upload.

## Supply chain, permissions and rollback

Read-only branch protection inspection (24 December 2026) confirms
exactly **Ring 3 isolation (1 vCPU)** and **Ring 3 isolation (4 vCPU)**
required, GitHub Actions app ID 15368, strict=false, no extra required
rules. The validator reads this configuration; it does not change it.
Verify again after the final merge.

The CI workflow/action inventory currently uses first-party
`actions/checkout@v4`, `actions/cache/{restore,save}@v4` and
`actions/{upload,download}-artifact@v4`. No version/provider upgrade
is made in #466: review official releases, deprecations, provenance
and full SHA pinning separately before changing execution. All
workflows have contents:read; the main-only nightly reporter alone
adds actions:read and receives the short-lived GitHub token in its
read-only reporting step. All CI checkout steps explicitly use
`persist-credentials: false`; tests need no Git write/authenticated
remote access after checkout. No external secret is passed to the
guest or the cache. No changes to branch policy, OS code or guest test
commands.

Cache paths: job-local APT archive bundle/manifest (signed Ubuntu index
authenticates package bytes before use), bounded compiler cache (content
key, fresh local configuration not cached), pinned TLS/CA source
archives with SHA-256 verification. Trust scope is main-only writes,
PR restore-only, same-run verified artifacts, private consumer copies.
No home directory, entire checkout, .git, auth configuration or
credentials is an intended cache entry. The three image profiles bind
revision/run/attempt, tools/configuration and hashes, and contain only
four expected payloads each. Receipts and structured NET/evidence
reports validate identity and completeness; logs are bounded and
retained for diagnosis (normally 7 days). Nightly numeric results
retain 30 days. The intermediate snapshot has been checked for known
credential patterns; this is a targeted check, not a claim that arbitrary
raw logs or all future artifacts cannot contain secrets. In the final
acceptance review inspect the manifest/path allowlists and actual
artifact/cache contents locally, without printing secret values; flag
unexpected paths, tokens or indiscriminate logs. If a credential is
found, stop publication, restrict/revoke the affected token and notify
the maintainer before any further action. Never share raw sensitive logs.

Rollback, **without weakening required checks**:

- Disable ccache if a cache regression is suspected: set repository
  variable KOS_CI_CCACHE=0 with separate maintainer authorization.
  Verify the full build and both checks still pass.
- Disable image reuse if bundle import breaks:
  KOS_CI_REUSE_IMAGES=0 builds the same profiles locally and still
  requires every receipt and both CPU checks. Full tests remain.
- If selection/sharding/reporting itself regresses, revert the
  affected workflow PR in a new reviewed PR, in dependency-reverse
  order where needed (nightly/selection before shard/image changes).
  Restore the previous full suite workflows and stable required
  contexts; use a full run to validate the rollback. Do not force
  push main, delete shared caches, disable checks or approve a
  missing/cancelled test. A docs-only rollback touching workflows
  must correctly select full. Any repository setting change requires
  explicit approval.

## Final acceptance ledger

| Required evidence | Status |
|---|---|
| Baseline and intermediate measurements reproducible | Verified (historical six-workflow graph) |
| Branch context read-only snapshot | Verified 27 Dec after #550 merge, same two required contexts |
| Full #464/#465/#466 hosted PR / NET 59/59 / both CPUs | Verified #560 PR: current 40-job graph, both CPUs, NET 59/59 |
| Actual docs-only PR with four light jobs | Verified #527, run 51866188438 (0.40 min) |
| Main full and first actual scheduled/manual regression | Verified main push 52164640726; manual 52170198344 and scheduled 52210119620 with nightly artifacts |
| Three comparable cold+warm full observations | Pending: same-tree e00254e cold/warm pair only, zero qualifying ≥3-observation cohorts |
| Negative control and fail-closed local receipts/gate | Local regression and actual failed #494 aggregate verified; controlled injection pending approval |
| Actual final graph ≤25 min and runner-cost reduction | Not met: graph 25.60–47.33 min in latest successes; 264.08–274.00 runner min; no cancellations, two failures retained |
| Final supply-chain / artifact review | Required contexts unchanged; actual nightly image/APT artifact names, identity and hashes verified; compiler cache content/secret review pending |
| Maintainer accepts optimized deployment | Pending |

Keep #466 and epic #456 open until evidence is complete. If the time goal
is missed, report the measured residual path and propose a new issue
rather than remove tests.

### Local preparation evidence (24 December)

151 CI regression cases passed (137 existing plus 14 rollout audit);
the real historical/intermediate snapshot reproduced 36 workflow runs
and 236 job attempts. The eight workflow YAMLs were parsed and compared
structurally against the #465 parent: identical job graphs, matrices,
commands, dependencies and timeouts except credential persistence
disabled at checkout. Actionlint and diff checks passed. The auditor
also requires the actual same-run numeric nightly result artifact for
both scheduled and manual main executions. An incomplete report, a
missing artifact or an unverified runner cohort cannot pass
`--require-final`. No new guest payload was modified or run solely for
this reporting/credential change; actual final hosted checks remain
mandatory.

### Updated local preparation evidence (25 December)

The #466 worktree was integrated with the repaired #465 branch. All 170
CI regression cases passed, including the five new VGA login tests and
14 rollout audit cases. Actionlint and diff checks passed; all 13 checkout
steps now explicitly disable credential persistence and the eight
workflow job structures are otherwise identical to the #465 branch.
The seven-run optimized snapshot was collected with the read-only
auditor; the scanner found no common credential patterns in the numeric
snapshot, not a universal proof of secret absence. The reporter still
rejects final acceptance until the required main, docs-only, scheduled,
manual and controlled cache measurements are complete.
