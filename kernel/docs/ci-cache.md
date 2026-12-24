# Verified dependency caches (CI #459)

## Architecture and trust boundary

The Ubuntu 24.04 hosted runner remains the execution platform. This keeps
the existing `sudo unshare --net`, loopback, `setpriv`, and protected guest
test setup; no privileged custom container or changed required checks.
A prebuilt CI image would add image pulls/maintenance and security patching,
and requires separately validating namespace permissions. Start with
measured archive reuse rather than introduce it without evidence.

* APT cache identity binds release, dpkg architecture, runner ImageOS and
  ImageVersion, dependency profile, exact ubuntu.sources SHA-256, dependency
  script and manifest helper fingerprints. Weekly keys allow refresh;
  restoration may fall back only to a previous week with the **same**
  identity. No broad/legacy key and no cached dpkg database, installed tool,
  APT index or credentials.
* Sealed manifests enumerate only regular .deb archives, package/version/
  architecture, size and SHA-256. No unexpected members, symlinks or
  partial restoration. Incompatible, missing or corrupted cache data means
  a clean archive directory. A manifest is a corruption detector, **not**
  a certificate of origin.
* Every actual consumer first refreshes the signed official Ubuntu index
  (the existing strict update, bounded retries and mirror fallback).
  Before APT downloads, compare restored package identities, byte sizes and
  SHA-256 with current apt-cache metadata that has an archive Filename.
  Installed-only metadata and missing/outdated versions do not authorize a
  cache file. After APT downloads verify again; reject before any offline
  dpkg transaction. A successful actual installation still verifies Python,
  native/freestanding compilers, GRUB, xorriso, FAT and QEMU.
* Only trusted main push/dispatch writes cache entries. PRs restore only,
  using GitHub's branch-scoped cache isolation, and may exchange verified
  archive artifacts only within their own current workflow run. No
  pull_request_target, token permission increase or secret-bearing data.
  [GitHub cache scope and security](https://docs.github.com/en/actions/reference/workflows-and-actions/dependency-caching).
* If no tools are missing, bypass archive/cache transfer entirely. When
  archives are missing, download once per fan-out workflow, seal, upload a
  compressed-package artifact without redundant compression, then consume
  it in the dependent test jobs. The artifact is run-local and expires in
  one day. Full reruns replace that run's preparation artifact; if a later
  partial rerun cannot retrieve it, try the matching trusted cache, then
  clean installation. A whole preparation job failure explicitly fails
  dependent checks instead of allowing a green skipped required job.
* If the runner image changes between producer and consumer, the manifest
  deliberately rejects it; the consumer installs its own missing tools.
  Artifact/cache outages may require clean per-job downloads. The usual cold
  fan-out is bounded, not a distributed lock across independent workflows.
* Pinned TLS and Mozilla CA files use fixed filenames, URLs and expected
  SHA-256 from the existing reviewed source constants; cache identity
  includes both exact pins. Strict HTTPS, bounded curl retries and size
  caps. Verify on every hit, replace corrupt data with a freshly downloaded
  and verified file; reject any bad upstream hash. No mutable trust store
  is cached. Existing builders/CA converter retain their hash checks too.
  A corrupt immutable trusted exact key can be repaired locally but cannot
  be overwritten in place by Actions; weekly rotation refreshes it.

Portcheck and web renderer path filters previously omitted the shared
dependency action/helper. All four filtered workflows now include them;
Ring 3 and NET already run without these path filters. No test removed.

## Aggregate effect across the six workflows

| Workflow | Prior independent APT consumers | Cold preparation/download source |
| --- | ---: | ---: |
| Network integration (13 suites) | 13 | 1 |
| Ring 3 (1/4 vCPU) | 2 | 1 |
| Default LAN diagnostics | 2 | 1 |
| Web HTTP lab | 1 | 1 |
| Web renderer isolation | 1 | 1 |
| Web TLS lab | 1 | 1 |
| Total | 20 | 6 |

The normal matched-image cold path therefore avoids 14 of 20 independent
Ubuntu archive downloads (70% fewer archive-fetch transactions), while
all 20 consumer jobs still verify signed metadata and install if needed.
With trusted cache hits even the preparation jobs reuse authenticated
archives. This is **external archive traffic**, not total traffic: metadata
refresh, GitHub cache/artifact transfers, queueing and three small
preparation jobs still cost time. No claim of a matched end-to-end speedup
until the six hosted workflows have run.

Reference from actual #458 PR #470 logs, partial cohort 24 December:
10 completed NET jobs requested only xorriso, mtools, qemu-system-x86;
9 showed 17.7 MB archives, 1 showed 17.4 MB, all got 0 B from Ubuntu
archives with the old cache. TLS lab requested 195 MB and got 0 B with
its cache. Based on that representative 17.7 MB base plan and 195 MB
TLS plan, a hypothetical fully cold matched cohort would fetch
19 * 17.7 + 195 = 531.3 MB before versus 5 * 17.7 + 195 = 283.5 MB
after this fan-out change, saving 247.8 MB (46.6%) of archive payload.
These are projected cold counts, not measured #459 GitHub results.
Source: [network run](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51566846426),
[TLS run](https://github.com/JavierRodriguez78/KOs-System/actions/runs/51566846286).

## Real local validation

In a disposable Ubuntu 24.04 container (Python bootstrap separate), the
cold prepare downloaded 141 archives (manifest exact 143,477,098 bytes),
verified all 141 against current signed metadata and sealed them without
installing. The warm consumer restored all 141, refreshed APT, authenticated
all 141, requested **0 B / 143 MB**, authenticated again, installed and
passed capability checks. A subsequent fully installed run selected zero.
Corrupt archive rejected by manifest; independently altered archive
rejected by signed index even without relying on the manifest. The same
restored build tools created the actual ISO and FAT image; normal protected
runuser smoke passed in QEMU TCG 4 vCPU.

Pinned actual cold: Mbed TLS 6,552,353 bytes (0.700s), CA 189,475 bytes
(0.205s). Warm: both hits, no network download. After corrupting only CA,
only that pinned file was fetched (0.140s); both files matched their
existing SHA-256. Real CA converter produced 120,426-byte reviewed bundle.
Local response times are not GitHub latency benchmarks.

Run `python3 -B tools/tests/ci_dependency_cache_test.py`,
`bash tools/tests/ci_install_qemu_deps_test.sh`,
`python3 -B tools/tests/ci_metrics_test.py` and
`python3 -B tools/tests/net_matrix_report_test.py`.
The collector now reports validated manifest outcomes, signed-index
accept/reject counts, pinned verified downloads/hits, and existing build
and test durations. Prior snapshots remain readable. Require all six
hosted workflows, including both required Ring 3 checks and 59/59 NET
stages, before claiming the CI change is fully validated in GitHub.
