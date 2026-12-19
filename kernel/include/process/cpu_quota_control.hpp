// The background CPU quota's control in the kernel (#78): the one way to
// change the scheduler's background quota. kernel/docs/cpu_quota.md.
#ifndef KOS_PROCESS_CPU_QUOTA_CONTROL_HPP
#define KOS_PROCESS_CPU_QUOTA_CONTROL_HPP

#include <process/cpu_quota.hpp>

namespace kos { namespace process { namespace quota {

struct State {
    bool enabled = false;
    uint32_t quota = kNormal;      // permille in force
    uint32_t lease_ms_left = 0;    // 0 at 100%
    uint32_t expirations = 0;      // reduced quotas that lapsed unrenewed
    uint32_t accepted = 0, rejected = 0;
};

// One of the five actions (-10, -5, 0, +5, +10 percentage points), held
// for lease_ms unless renewed. Off by default: SetEnabled(true) first.
Result Request(int32_t delta_pp, uint32_t lease_ms = kDefaultLeaseMs);
// Off restores the normal policy (100%) at once
void SetEnabled(bool on);
State Get();
// Walks the quota from where it is to the floor and back to 100%, 5 points
// at a time, `dwell_s` seconds (6-30) at each level, through Request() like
// anyone else. For taking data (#81). False if the control is off or a
// sweep is already running; `cpuquota off` ends one.
bool StartSweep(uint32_t dwell_s);

}}}  // namespace kos::process::quota

#endif
