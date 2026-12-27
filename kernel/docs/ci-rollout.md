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
   report job. Cache cohorts require evidence for all 31 current
   compiler-cache profiles (including LAN console and page-fetch),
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
| Branch context read-only snapshot | Verified 24–25 Dec; recheck after merge |
| Full #464/#465/#466 hosted PR / NET 59/59 / both CPUs | All three PRs passed; #465 and #466 also merged; same-run gate and NET logs verified |
| Actual docs-only PR with four light jobs | Pending separately approved PR |
| Main full and first actual scheduled/manual regression | Main after #466 passed; actual scheduled and manual runs still pending |
| Three comparable cold+warm full observations | Pending measured runs |
| Negative control and fail-closed local receipts/gate | Local regression and actual failed #494 aggregate verified; controlled injection pending approval |
| Actual final graph ≤25 min and runner-cost reduction | Eight new successes: 23.37–58.02 min; median 25.19 min, four within target; controlled comparison pending |
| Final supply-chain / artifact review | Local configuration audited; verify actual final artifacts |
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
