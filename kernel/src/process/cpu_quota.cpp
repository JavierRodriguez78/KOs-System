// The background CPU quota's control in the kernel (#78): QuotaControl's
// rules (cpu_quota_policy.cpp) over the scheduler's budget.
// kernel/docs/cpu_quota.md describes both.
#include <process/cpu_quota_control.hpp>
#include <process/cpu_telemetry.hpp>
#include <process/scheduler.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>

namespace smp = kos::arch::x86::smp;

namespace kos { namespace process { namespace quota {

namespace {
smp::SpinLock g_lock;
QuotaControl g_control;
}

static uint32_t ms_to_ticks(uint32_t ms) { return (ms + kTickMs - 1) / kTickMs; }

Result Request(int32_t delta_pp, uint32_t lease_ms) {
    if (!g_scheduler) return Result::Disabled;
    uint32_t in_force, left, expired;
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_scheduler->GetBackgroundQuota(in_force, left, expired);
    uint32_t q, lease;
    const Result r = g_control.Apply(in_force, delta_pp, lease_ms, telemetry::NowUs() / 1000, q, lease);
    if (r == Result::Ok || r == Result::Clamped) g_scheduler->SetBackgroundQuota(q, ms_to_ticks(lease));
    smp::SpinUnlockIrqRestore(g_lock, f);
    return r;
}

void SetEnabled(bool on) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_control.enabled = on;
    // Turning the control off restores the normal policy at once
    if (!on && g_scheduler) g_scheduler->SetBackgroundQuota(kNormal, 0);
    smp::SpinUnlockIrqRestore(g_lock, f);
}

State Get() {
    State s;
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    s.enabled = g_control.enabled;
    s.accepted = g_control.accepted;
    s.rejected = g_control.rejected;
    smp::SpinUnlockIrqRestore(g_lock, f);
    uint32_t left = 0;
    if (g_scheduler) g_scheduler->GetBackgroundQuota(s.quota, left, s.expirations);
    s.lease_ms_left = left * kTickMs;
    return s;
}

}}}  // namespace kos::process::quota
