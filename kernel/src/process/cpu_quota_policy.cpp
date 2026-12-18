// The background quota's control rules (#78). No kernel calls: the host
// tests (telemetry_tests) build this file as it is.
#include <process/cpu_quota.hpp>

namespace kos { namespace process { namespace quota {

const char* ResultName(Result r) {
    switch (r) {
        case Result::Ok: return "ok";
        case Result::Clamped: return "clamped";
        case Result::Disabled: return "disabled";
        case Result::Invalid: return "invalid";
        case Result::TooSoon: return "too-soon";
    }
    return "?";
}

Result QuotaControl::Apply(uint32_t in_force, int32_t delta_pp, uint32_t lease_ms, uint64_t now_ms,
                           uint32_t& out_quota, uint32_t& out_lease_ms) {
    out_quota = in_force;
    out_lease_ms = 0;
    Result r = Result::Ok;
    if (!enabled) r = Result::Disabled;
    else if (delta_pp != -10 && delta_pp != -5 && delta_pp != 0 && delta_pp != 5 && delta_pp != 10)
        r = Result::Invalid;
    else if (lease_ms < kMinLeaseMs || lease_ms > kMaxLeaseMs) r = Result::Invalid;
    else if (delta_pp != 0 && changed_once && now_ms - last_change_ms < kCooldownMs) r = Result::TooSoon;
    if (r != Result::Ok) { ++rejected; return r; }

    int32_t q = (int32_t)in_force + delta_pp * 10;
    if (q < (int32_t)kMin) { q = (int32_t)kMin; r = Result::Clamped; }
    if (q > (int32_t)kMax) { q = (int32_t)kMax; r = Result::Clamped; }
    if (delta_pp != 0) {
        changed_once = true;
        last_change_ms = now_ms;
    }
    ++accepted;
    out_quota = (uint32_t)q;
    out_lease_ms = (uint32_t)q < kNormal ? lease_ms : 0;
    return r;
}

}}}  // namespace kos::process::quota
