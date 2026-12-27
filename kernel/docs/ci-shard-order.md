# Prioritize long Ring 3 jobs (#466)

The 8-slot Ring 3 matrix has ten required CPU/shard combinations. On the
expanded 31-cache-profile graph, the 4-vCPU compute and diagnostics jobs
were regularly in the second wave. They ran after shorter jobs had freed
slots, even though their own elapsed times were relatively long.

Three complete first-attempt, successful workflows on 27 December 2026
were recorded by the existing rollout collector. All passed NET 59/59
and the two required Ring 3 checks, and used
`ubuntu-24.04@20261129.29.1`. The table uses elapsed job durations,
including setup and preparation, not guest-only time or billed minutes.

| Ordered combination | Median seconds |
|---|---:|
| 4 vCPU process | 1183 |
| 1 vCPU process | 1169 |
| 4 vCPU compute | 968 |
| 1 vCPU compute | 885 |
| 4 vCPU diagnostics | 807 |
| 4 vCPU ide | 752 |
| 1 vCPU ide | 749 |
| 1 vCPU policy | 681 |
| 1 vCPU diagnostics | 645 |
| 4 vCPU policy | 494 |

The workflow now explicitly requests those same ten combinations in
descending measured median duration. Keep the eight-slot concurrency
limit, the same names, profiles, targets, cache identities, timeout
budgets and receipt requirements. GitHub runner availability and
scheduling still determine actual starts; requested order is not a
guarantee of execution order.

## Offline scheduling estimate, not a hosted benchmark

For each run, simulate eight identical slots initially available at
time zero, assign the next matrix entry to the earliest available
slot, and add its observed job duration. Compare the old CPU-first
order with the proposed order above, preserving all ten job durations.

| Actual source run | Old model (s) | New model (s) | Difference (s) |
|---|---:|---:|---:|
| [52108814427](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52108814427) | 1459 | 1347 | -112 |
| [52113709964](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52113709964) | 1475 | 1322 | -153 |
| [52113919063](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52113919063) | 1462 | 1343 | -119 |

This suggests about 1.9–2.6 minutes less matrix elapsed time under
the model, at unchanged aggregate job duration. It does not measure
the full workflow wall time, queue delays, billing or warm-cache
behavior; other suites may dominate. Recollect actual first-attempt
observations on the new graph before asserting savings. A workflow
edit also changes the compiler-cache fingerprint; do not compare a
cold candidate with a warm baseline as if cache state were identical.

The host matrix test reads the actual YAML and requires all ten
unique CPU/shard pairs and the intended priority. Existing receipt
verification and mandatory coverage gates remain unchanged.
Rollback is to restore the previous Cartesian matrix and corresponding
matrix test, with no branch-protection or cache eviction changes.
