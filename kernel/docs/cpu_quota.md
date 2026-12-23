# Background CPU quota (#78)

The third piece of the adaptive CPU work (#77). The quota caps how much CPU
background tasks may use together, in a way that is bounded and always
reverts. Once the pilot is validated (#83), the adaptive service ([cpu_adaptive.md](cpu_adaptive.md), #82) will
move it with the model's proposals ([cpu_model.md](cpu_model.md), #79). Until
then the control is **off**: nothing changes the quota unless someone turns
it on with `cpuquota on`.

## The gap it fills

The scheduler had no way to limit a group of tasks. It picks the
highest-priority ready task on each tick, round robin within a priority, and
the CPU's idle thread only when nothing else is ready. Lowering a task's
priority is not a quota:

- a low-priority task still takes the whole CPU when nothing else wants it;
- priorities are shared with the desktop and the system services, which this
  work must not touch.

The quota is therefore a new, minimal mechanism, which adds no permission
and changes no priority.

## What is limited, and what never is

- **Limited**: background tasks, the threads the kernel marks with
  `Thread::background` before they first run ([cpu_telemetry.md](cpu_telemetry.md)).
  Today that means only the verified Ring 3 workers of `cpuload`. No program can mark itself.
- **Never limited**: everything else. That includes the desktop and input
  handling (the kernel's main loop), the terminal, the system services,
  critical and high-priority work, and the telemetry sampler. The quota does
  not change any task's priority.

## The mechanism

[`cpu_quota.hpp`](../include/process/cpu_quota.hpp): `QuotaBudget`, kept by the
scheduler under its lock.

- **Budget.** Time is cut into periods of 100 ms (10 ticks). In each period,
  background tasks together may run `quota × CPUs × 10` ticks, rounded up
  and never less than one. At 20% on 2 CPUs, that is 4 of the period's 20
  CPU ticks.
- **Charging.** Every tick, each CPU charges the tick to the budget if it
  ran a background task, in the same place it counts busy and idle time.
- **Throttling.** Each background task running on a CPU is counted as spent
  already, because it will be charged again at that CPU's next tick. This
  keeps the CPUs together within the budget, instead of each one finding out
  at its own tick. Once `used + running` reaches the budget:
  - no CPU picks a background task;
  - a running one leaves its CPU at its next tick (or at a wake-up
    interrupt) for the best other task, which may be the CPU's idle thread.

  A new period lets them run again.
- **Minimum progress.** The quota never goes below **20%**, so background
  work always moves forward. The control refuses lower quotas, and so does
  the scheduler's own setter.
- **Revert by default.** A reduced quota carries an expiry tick. When the
  expiry passes, the scheduler goes back to 100% on its own, at its next
  tick, whatever happened to whoever set the quota. This is the fallback when
  the service dies, hangs or simply stops renewing.

## The control

`QuotaControl` (`cpu_quota_policy.cpp`, the rules) and
`kos::process::quota::Request()` (`cpu_quota.cpp`) are the only way to change
the quota:

| Rule | Value | Refusal |
|---|---|---|
| Off by default | `cpuquota on` turns it on, until reboot or `cpuquota off` | `disabled` |
| Only the five actions | −10, −5, 0, +5, +10 percentage points on the quota in force | `invalid` |
| Bounds | 20% to 100%; beyond them, held at the bound | `clamped` (accepted) |
| Cooldown | 5 s between two changes; a renewal (0) is allowed at any time | `too-soon` |
| Lease | A reduced quota holds 10 s by default (1–60 s); renewing restarts it | `invalid` lease |
| Off | `cpuquota off` restores 100% at once | — |

At 100% there is no limit, so no lease is needed. The control reads the
quota in force from the scheduler on every request, so a quota that lapsed
is seen as 100%.

```text
root@kos:/# cpuquota on
cpuquota: result=on enabled=1 quota_pct=100.0 lease_ms=0 expired=0 accepted=0 rejected=0
root@kos:/# cpuquota -10 60
cpuquota: result=ok enabled=1 quota_pct=90.0 lease_ms=60000 expired=0 accepted=1 rejected=0
root@kos:/# cpuquota -5
cpuquota: result=too-soon enabled=1 quota_pct=90.0 lease_ms=58740 expired=0 accepted=1 rejected=1
```

`cpuquota sweep S` is for taking data (#81). A thread walks the quota down to
the 20% floor and back up to 100%, 5 points at a time, with S seconds (6 to
30) at each level. Going both ways measures most levels twice, which shows
whether a result only drifted with time. It asks through the same control as
anyone else, so the rules above hold: it is refused while the control is off,
and `cpuquota off` ends it. The serial log gets `cpuquota-sweep: done`, or
`stopped`.

`cpuquota` alone shows the state. `cpustat` reports the quota in force in
every sample (`quota=`), with what background work actually got (`bg_pct`)
and how far it went (`bg_units`).

## Tests

- **Host** (`telemetry_tests`):
  - the control's rules: off by default, the five actions, lease bounds,
    cooldown and renewal, the bounds and clamping;
  - the budget: ticks per period, charging, period roll-over, expiry once,
    and a wrapping tick counter;
  - a simulation of 2 CPUs that always want background work, which stays
    within the budget.
- **QEMU** ([`tools/cpu_quota_test.py`](../../tools/cpu_quota_test.py),
  `cmake --build build --target cpu-quota-test`). QMP moves the mouse
  throughout. The script:
  1. **Refusals**, checked first, before any load: off by default, then a
     change inside the cooldown, an invalid action and an invalid lease.
  2. **Load**: one background thread per CPU, plus one **foreground** thread
     (`cpuload 1 S fg`), which is never limited.
  3. **Normal quota**: six samples at 100%.
  4. **Lowering**: 10 points at a time down to 20%, 8 accepted changes,
     then a ninth that is clamped.
  5. **Floor**: six samples at 20%. Background CPU must stay within 22%,
     background work must still progress, the foreground thread must not
     lose CPU, and input latency must not get worse.
  6. **Lapse**: a renewal with a 3 s lease, left to lapse. The quota must go
     back to 100% on its own, and background CPU back up.
  7. **Off**: lower it again, then `cpuquota off`. The quota must be back at
     100% at once, and a change while off must be refused.

QEMU 8.2, TCG, on an Intel Core i7-9700F (medians of complete windows,
2 vCPU):

| | Quota 100% | Quota 20% | After the lapse |
|---|---|---|---|
| CPU % | 100.0 | 66.5 | 100.0 |
| background % of all CPU | 57.4 | **19.9** | 54.8 |
| background work units/s | 2,188 | 759 | 2,014 |
| foreground thread % | 42.6 | 46.6 | 45.2 |

The quota holds the background tasks to their 20%. The work they do drops in
proportion, but does not stop. The excluded thread keeps its CPU, and in
fact gains a little.
