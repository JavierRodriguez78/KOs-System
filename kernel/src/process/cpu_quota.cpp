// The background CPU quota's control in the kernel (#78): QuotaControl's
// rules (cpu_quota_policy.cpp) over the scheduler's budget.
// kernel/docs/cpu_quota.md describes both.
#include <process/affinity.hpp>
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
bool g_sweeping = false, g_sweep_cancelled = false;
uint32_t g_dwell_ms = 0;

// Caller holds g_lock; cancellation and an individual sweep step are
// serialized with SetEnabled, including an immediate off/on cycle.
Result request_locked(int32_t delta_pp, uint32_t lease_ms) {
    uint32_t in_force,left,expired;
    g_scheduler->GetBackgroundQuota(in_force,left,expired);
    uint32_t q, lease;
    const Result r=g_control.Apply(in_force,delta_pp,lease_ms,telemetry::NowUs()/1000,q,lease);
    if(r==Result::Ok||r==Result::Clamped)
        g_scheduler->SetBackgroundQuota(q,(lease+kTickMs-1)/kTickMs);
    return r;
}

void sweep_entry() {
    bool stopped=false;
    for(int32_t delta=-5;delta<=5&&!stopped;delta+=10) {
        for(;;) {
            uint32_t f=smp::SpinLockIrqSave(g_lock);
            uint32_t q,left,expired;
            g_scheduler->GetBackgroundQuota(q,left,expired);
            bool at_bound=delta<0?q<=kMin:q>=kMax;
            stopped=g_sweep_cancelled||!g_control.enabled;
            if(!stopped&&!at_bound) {
                Result r=request_locked(delta,g_dwell_ms+10000);
                stopped=r!=Result::Ok&&r!=Result::Clamped;
                if(stopped)g_scheduler->SetBackgroundQuota(kNormal,0);
            }
            smp::SpinUnlockIrqRestore(g_lock,f);
            if(stopped||at_bound)break;
            SchedulerAPI::SleepThread(g_dwell_ms);
        }
    }
    const uint32_t f=smp::SpinLockIrqSave(g_lock);
    g_sweeping=false;
    smp::SpinUnlockIrqRestore(g_lock,f);
    kos::lib::serial_write(stopped?"cpuquota-sweep: stopped\n":"cpuquota-sweep: done\n");
}
}

Result Request(int32_t delta_pp,uint32_t lease_ms) {
    if(!g_scheduler)return Result::Disabled;
    const uint32_t f=smp::SpinLockIrqSave(g_lock);
    Result r=request_locked(delta_pp,lease_ms);
    smp::SpinUnlockIrqRestore(g_lock,f);
    return r;
}

void SetEnabled(bool on) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_control.enabled = on;
    // Turning the control off restores the normal policy at once
    if (!on) {
        g_sweep_cancelled = true;
        if(g_scheduler)g_scheduler->SetBackgroundQuota(kNormal,0);
    }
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
    if (!g_scheduler || dwell_s < 6 || dwell_s > 30) return false;
    uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool start = g_control.enabled && !g_sweeping;
    if (start) { g_sweeping = true; g_sweep_cancelled = false; g_dwell_ms = dwell_s * 1000; }
    smp::SpinUnlockIrqRestore(g_lock, f);
    if (!start) return false;
    if (g_scheduler->CreateTask((void*)&sweep_entry, 8192, PRIORITY_NORMAL, "cpuquota-sweep", nullptr, kos::process::affinity::kAny)) return true;
    f = smp::SpinLockIrqSave(g_lock);
    g_sweeping = false;
    smp::SpinUnlockIrqRestore(g_lock, f);
    return false;
}

}}}  // namespace kos::process::quota
