// The background CPU quota's control in the kernel (#78): QuotaControl's
// rules (cpu_quota_policy.cpp) over the scheduler's budget.
// kernel/docs/cpu_quota.md describes both.
#include <process/cpu_quota_control.hpp>
#include <process/cpu_telemetry.hpp>
#include <process/scheduler.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <lib/serial.hpp>

namespace smp = kos::arch::x86::smp;

namespace kos { namespace process { namespace quota {

namespace {
smp::SpinLock g_lock;
QuotaControl g_control;
bool g_sweeping = false;
uint32_t g_dwell_ms = 0;

void sweep_entry() {
    const char* end = "cpuquota-sweep: done\n";
    for (int32_t delta = -5; delta <= 5 && end[16] == 'd'; delta += 10) {
        for (;;) {
            const uint32_t q = Get().quota;
            if (delta < 0 ? q <= kMin : q >= kMax) break;
            if (Request(delta, g_dwell_ms + 10000) != Result::Ok) { end = "cpuquota-sweep: stopped\n"; break; }
            SchedulerAPI::SleepThread(g_dwell_ms);
        }
    }
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_sweeping = false;
    smp::SpinUnlockIrqRestore(g_lock, f);
    kos::lib::serial_write(end);
}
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

bool StartSweep(uint32_t dwell_s) {
    if (!g_scheduler || dwell_s * 1000 <= kCooldownMs || dwell_s > 30) return false;
    uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool start = g_control.enabled && !g_sweeping;
    if (start) { g_sweeping = true; g_dwell_ms = dwell_s * 1000; }
    smp::SpinUnlockIrqRestore(g_lock, f);
    if (!start) return false;
    if (g_scheduler->CreateTask((void*)&sweep_entry, 8192, PRIORITY_NORMAL, "cpuquota-sweep", nullptr, -1)) return true;
    f = smp::SpinLockIrqSave(g_lock);
    g_sweeping = false;
    smp::SpinUnlockIrqRestore(g_lock, f);
    return false;
}

}}}  // namespace kos::process::quota
