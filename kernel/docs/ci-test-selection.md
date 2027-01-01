# CI #464 — safe test selection and exact deduplication

The existing **Ring 3** workflow is now the sole automatic PR/main CI
entry point. NET, Default LAN, HTTP, TLS and renderer are reusable
workflows in that run; each retains a full manual dispatch entry point.
The stable **CI coverage** job always runs. Both unchanged required names
**Ring 3 isolation (1 vCPU)** and **Ring 3 isolation (4 vCPU)** depend on
its success. No branch setting or required check was changed.

## Single selection catalogue

`tools/ci_selection.py` has only two plans, not a best-effort list of
path-dependent guest tests. The default is **full** (Ring 3, NET, LAN,
HTTP, TLS, renderer). A PR into main may be **docs** only when:

- HEAD is the exact GitHub PR merge revision, whose two parents match
  the event base and head. The diff is the whole base-to-merge tree,
  not a paginated changed-files API or a truncated path filter. Other
  base branches default to full.
- The nonempty diff contains only regular, non-executable additions or
  modifications of `Readme.md`, `docs/*.md` or `kernel/docs/*.md`.
  All paths have a simple ASCII name; each reviewed blob is UTF-8 text
  without NUL and no larger than 2 MiB. At most 500 files, 8 MiB total
  and a 30-second classification budget are allowed.
- The classifier is extracted from the **base commit**, not the proposed
  PR; a missing classifier (including the first rollout), invalid or
  unavailable diff, empty diff, symlinks, executable bits, removal,
  rename or unknown path defaults to full. The coverage job independently
  rechecks the exact docs-only merge and requires every heavy job to
  have been skipped. A failed selection job cannot produce a green gate.

| Change | Plan |
|---|---|
| Markdown addition/edit in those three locations only | Docs |
| Kernel or architecture source, userland, ABI/syscalls | All seven |
| CMake, Makefile, build flags, third-party dependencies | All seven |
| Tests, seeding or other scripts, disk contents | All seven |
| CI workflow, classifier, any unknown path | All seven |
| Renamed/deleted document, mode or type change | All seven |
| Mixed docs and any code/unknown path | All seven |
| Missing/malformed diff, wrong checkout/parents, non-PR event | All seven |

If a future build starts consuming Markdown as a runtime input, update
this allowlist before relying on the lightweight plan.

There are no automatic GitHub `paths:` filters for the seven suites (the x86-64 matrix of #390 is the seventh).
The previous HTTP/TLS/renderer/LAN lists missed transitive dependencies
such as common ABI, shell and disk-seed changes. Pushes to main and manual
dispatches explicitly run the full relevant suite(s). A docs-only PR
uses four short runner jobs (selection, coverage, two required check
bridges) with no build/emulator/APT setup. No duration is promised
before measuring an actual docs-only PR.

## Evidence and retained coverage

The gate validates the exact result set for selection, shared preparation,
image production (only skipped in the explicit local-build fallback),
all 10 Ring 3 shards and the five reusable suites. A failed, cancelled,
missing or unexpectedly skipped job fails the gate. NET still requires
its same-revision/run evidence report and all **59 required NET stages**.
For full coverage, `verify-all` validates exactly ten shard receipts
from the same run/revision and both CPU profiles (ordered steps, attempt,
image mode, guards and verification); a missing or invalid receipt is
a failure. Both required checks are real always-run jobs that report
failure if the gate is not successful, rather than skipped branch checks.

All **59 existing Ring 3 CMake target invocations** from #463 remain
(29 for 1 vCPU, 30 for 4). Every original guest profile and CPU-specific
case remains; no differences in LAN enable/disable, HTTP framing, TLS
identity/trust or renderer process isolation are removed. A failed shard
can be rerun with its dependent gate and bridges.

## Exact deduplication

- Ring 3, NET and LAN previously prepared the same authenticated base
  APT input independently. One same-run preparation now supplies all
  three and HTTP/renderer, with package reauthentication, verified
  fallback, trusted-main-only cache saves and unchanged per-runner
  installation. TLS keeps its distinct dependency profile. A standalone
  manual suite retains its independent preparation.
- The seven native host test executables in `ci_ring3_shards.HOST` use
  the same compiler, sources, flags, and host runner architecture.
  Neither those tests nor their inputs consume guest vCPU configuration.
  Local validation compiled each with KOS_QEMU_CPUS=1 and =4 and actually
  ran both: **7/7 byte-identical ELF SHA-256 and stdout/stderr**, all
  return codes zero. They now compile/execute once in diagnostics/1;
  the combined required receipt validation requires that common host
  evidence before either CPU bridge can pass. The 4-vCPU guest tests
  and all other security/network checks are retained.

Base APT preparation drops from three to one per full automatic run.
The two removed preparation runners are offset by selection and the
coverage gate; do not assume aggregate runner minutes or wall time fall
for all full PRs. In particular full coverage expands tests for paths
previously not selected. HTTP/TLS guest image reuse and CMake host/guest
targets remain distinct until their complete compiler, dependencies,
flags and scenario identity are proven; do not infer equivalence merely
from the same filename or a similar command. #465/#466 measure real
hosted runtimes and regressions.

## Branch policy and rollout checks

Read-only GitHub branch protection inspection of main (24 Dec 2026):
both Ring 3 isolation contexts above required from app 15368,
`strict=false` (current branch need not be up to date under the existing
settings). This implementation does not change those rules. The
workflow itself pins the checked merge revision per run. Requiring
up-to-date branches would be a separate policy decision.

Before declaring the optimization deployed, check the first full #464
PR in Actions: all six suites and NET 59/59, both old required names
and CI coverage success; failure injection must fail the dependent
gate in local regression fixtures. After the classifier is present in
main, use a small authorized documentation-only PR to confirm only
four light jobs consume runners and both existing checks succeed.
Run a code PR to confirm full coverage with the same contexts. Do not
change branch protection to get a PR green. Any change to that policy
requires explicit separate approval.

## Local validation

- 119 regression cases across selection (17), shard receipts/targets
  (12), image bundles (15), compiler cache (10), phase evidence (10),
  metrics (13), NET matrix evidence (19), dependency cache (12) and
  APT (11). The cache suite was run with the actual extracted ccache
  executable, not just its non-compiler fixtures.
- The selection test executes the literal workflow Bash block on an
  actual shallow two-parent merge, covers changed/missing base
  classifier and verifies the docs gate's real entry point. Result
  permutations exercise missing/failed/skipped/cancelled jobs.
- Verified all existing NET, LAN, HTTP, TLS and renderer job run
  commands, matrices and job budgets against the #463 parent: identical.
  Actionlint 1.7.7 (release checksum verified) passed all eight workflow
  files; parsed YAML and Bash syntax checks passed 53 run blocks.
- The host equivalence test ran each of the seven binaries twice under
  different guest CPU environments and compared SHA-256 and output.
  Hosted workflow execution and latency are still unmeasured.
- Real isolated QEMU TCG diagnostic shards using the normal verified
  image: 1 vCPU completed 4/4 CMake targets (22 receipt steps, including
  all seven host tests, 568.684s); 4 vCPU completed 6/6 CMake targets
  (9 receipt steps, no repeated host binaries, 647.008s). Both normal
  image guards, post-use checks and producer verification passed.
  Their actual partial two-receipt set was rejected by the joint gate
  (the other eight real shards were not run for #464). The final
  classifier-only bounds and reference guard were unit-tested after
  starting that isolated fixture; guest target commands were unchanged.
