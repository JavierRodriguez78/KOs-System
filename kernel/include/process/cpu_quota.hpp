// Background CPU quota (#78, kernel/docs/cpu_quota.md).
//
// Background tasks (Thread::background, #80) share a budget of scheduler
// ticks every 100 ms period: quota x CPUs online x 10 ticks. Once it is
// spent they are not picked, and one that is running leaves its CPU, until
// the next period. Every other task (the desktop, input, services, critical
// work) is never limited. The normal policy is a quota of 100%: no limit.
//
// Two parts, both free of kernel calls so the host tests build them as
// they are:
//   - QuotaBudget, kept by the scheduler under its lock, one tick at a time.
//     A reduced quota carries an expiry tick: when it passes, the scheduler
//     itself goes back to 100%, whatever happened to whoever set it.
//   - QuotaControl, the only way to change the quota: five actions, bounds,
//     a minimum time between changes, a lease, and off by default.
#ifndef KOS_PROCESS_CPU_QUOTA_HPP
#define KOS_PROCESS_CPU_QUOTA_HPP

#include <common/types.hpp>

namespace kos { namespace process { namespace quota {

using kos::common::uint8_t;
using kos::common::uint32_t;
using kos::common::int32_t;
using kos::common::uint64_t;

constexpr uint32_t kNormal = 1000;            // permille: 100%, the normal policy
constexpr uint32_t kMin = 200;                // never below 20%: background work keeps progressing
constexpr uint32_t kMax = 1000;
constexpr uint32_t kPeriodTicks = 10;         // 100 ms at 100 Hz
constexpr uint32_t kTickMs = 10;
constexpr uint32_t kCooldownMs = 5000;        // between two changes of the quota
constexpr uint32_t kDefaultLeaseMs = 10000;   // how long a change holds unless renewed
constexpr uint32_t kMinLeaseMs = 1000, kMaxLeaseMs = 60000;

// Ticks background tasks may use in one period: at least one, so a quota
// above zero always lets them run
inline uint32_t BudgetTicks(uint32_t quota_permille, uint32_t cpus) {
    if (!cpus) cpus = 1;
    const uint32_t t = (quota_permille * cpus * kPeriodTicks + kNormal - 1) / kNormal;
    return t ? t : 1;
}

struct QuotaBudget {
    uint32_t quota = kNormal;      // permille in force
    uint32_t expires_tick = 0;     // when a reduced quota lapses (global tick)
    uint32_t period = 0;           // current period: tick / kPeriodTicks
    uint32_t used = 0;             // background ticks in this period
    uint32_t expirations = 0;      // reduced quotas that lapsed unrenewed

    bool Limited() const { return quota < kNormal; }
    // Each background task on a CPU will be charged at least once more, at
    // that CPU's next tick: count it as spent already, so the CPUs together
    // stay within the budget instead of each finding out at its own tick.
    // May one more background task start? (`running`: on the other CPUs)
    bool AllowsMore(uint32_t cpus, uint32_t running) const {
        return !Limited() || used + running < BudgetTicks(quota, cpus);
    }
    // Must a running one stop? (`running` includes it, already charged)
    bool Over(uint32_t cpus, uint32_t running) const {
        return Limited() && used + running > BudgetTicks(quota, cpus);
    }

    // Once per CPU per tick, before choosing what runs: roll the period,
    // let an expired quota go, charge the tick if background work ran
    void OnTick(uint32_t now_tick, bool background_ran) {
        if (Limited() && (int32_t)(now_tick - expires_tick) >= 0) {
            quota = kNormal;
            ++expirations;
        }
        const uint32_t p = now_tick / kPeriodTicks;
        if (p != period) { period = p; used = 0; }
        if (background_ran) ++used;
    }

    void Set(uint32_t permille, uint32_t now_tick, uint32_t lease_ticks) {
        quota = permille;
        expires_tick = now_tick + lease_ticks;
    }
};

enum class Result : uint8_t {
    Ok,          // the quota changed (or was renewed)
    Clamped,     // changed, but held at a bound
    Disabled,    // the control is off: nothing changes
    Invalid,     // not one of -10, -5, 0, +5, +10 percentage points, or a bad lease
    TooSoon,     // a change less than kCooldownMs after the last one
};

const char* ResultName(Result r);

// The control's state. The scheduler's quota is the truth: Apply() takes it
// as `in_force`, so a quota that lapsed is seen as 100%.
struct QuotaControl {
    bool enabled = false;          // off until the pilot is validated (#83)
    bool changed_once = false;
    uint64_t last_change_ms = 0;
    uint32_t accepted = 0, rejected = 0;

    // Asks for `delta_pp` percentage points on the quota in force, held for
    // `lease_ms`. 0 renews the quota in force (allowed at any time). On Ok or
    // Clamped, `out_quota` is the new quota and `out_lease_ms` how long it
    // holds (0: back at 100%, which needs no lease).
    Result Apply(uint32_t in_force, int32_t delta_pp, uint32_t lease_ms, uint64_t now_ms,
                 uint32_t& out_quota, uint32_t& out_lease_ms);
};

}}}  // namespace kos::process::quota

#endif
