#pragma once
#include <kos/cpu_sample.h>
#include <process/cpu_telemetry.hpp>

namespace kos::lib {
inline kos_cpu_sample_t MakeCpuSample(const process::telemetry::Sample& s, uint32_t have) {
    kos_cpu_sample_t out{};
    out.size = sizeof(out); out.version = KOS_CPU_SAMPLE_VERSION; out.history_count = have;
    out.seq = s.seq; out.end_us_lo = uint32_t(s.end_us); out.end_us_hi = uint32_t(s.end_us >> 32);
    out.window_us = s.window_us; out.complete = s.complete;
    out.cpus = s.cpus; out.ticks = s.ticks; out.cpu_permille = s.cpu_permille;
    out.ready_tasks = s.ready_tasks; out.input_events = s.input_events; out.input_dropped = s.input_dropped;
    out.input_p50_us = s.input_p50_us; out.input_p95_us = s.input_p95_us; out.input_max_us = s.input_max_us;
    out.frames = s.frames; out.frame_us = s.frame_us; out.ram_free_kib = s.ram_free_kib;
    out.ram_total_kib = s.ram_total_kib; out.background_ticks = s.background_ticks;
    out.background_permille = s.background_permille; out.background_units = s.background_units;
    out.quota_permille = s.quota_permille; out.cost_us = s.cost_us;
    out.detected = s.detected; out.online_mask = s.online_mask; out.valid_mask = s.valid_mask;
    static_assert(process::telemetry::kCpuSlots == KOS_CPU_SAMPLE_SLOTS);
    for (unsigned i=0; i<KOS_CPU_SAMPLE_SLOTS; ++i) {
        const auto& c = s.core[i];
        if ((s.valid_mask & (1u<<i)) && i < s.detected)
            out.core[i] = {c.busy_ticks,c.idle_ticks,c.background_ticks,c.cpu_permille,c.background_permille};
        else {
            out.core[i].cpu_permille = KOS_CPU_SAMPLE_NONE;
            out.core[i].background_permille = KOS_CPU_SAMPLE_NONE;
        }
    }
    return out;
}
}
