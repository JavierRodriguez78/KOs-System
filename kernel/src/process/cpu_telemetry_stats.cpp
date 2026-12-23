// CPU telemetry (#80): turning counter readings into a sample. No kernel
// calls, so kernel/tests/telemetry builds this file on the host as it is.
#include <process/cpu_telemetry.hpp>

namespace kos { namespace process { namespace telemetry {

uint32_t Percentile(uint32_t* v, uint32_t n, uint32_t pct) {
    if (n == 0) return kNone;
    for (uint32_t i = 1; i < n; ++i) {           // at most kMaxLatencies values
        const uint32_t x = v[i];
        uint32_t j = i;
        for (; j > 0 && v[j - 1] > x; --j) v[j] = v[j - 1];
        v[j] = x;
    }
    if (pct > 100) pct = 100;
    // nearest rank: the smallest value with at least pct% of them at or below it
    uint32_t rank = (pct * n + 99) / 100;
    if (rank == 0) rank = 1;
    return v[rank - 1];
}

static uint32_t permille(uint32_t part, uint32_t whole) {
    return whole ? (uint32_t)(((uint64_t)part * 1000u + whole / 2) / whole) : kNone;
}

void Build(const Counters& prev, const Counters& now, uint32_t* latencies, uint32_t kept,
           uint32_t events, uint32_t max_us, Sample& out) {
    out.end_us = now.now_us;
    out.cpus = now.cpus;
    const bool first = prev.now_us == 0;
    out.window_us = first || now.now_us < prev.now_us ? 0
                  : (uint32_t)(now.now_us - prev.now_us > 0xFFFFFFFFull ? 0xFFFFFFFFull : now.now_us - prev.now_us);

    // Counters wrap naturally. When topology is available, project the
    // same per-core delta windows into the aggregate. New/offline cores
    // are not fabricated; their counts and percentages are unavailable.
    uint32_t busy = now.busy_ticks - prev.busy_ticks;
    uint32_t idle = now.idle_ticks - prev.idle_ticks;
    uint32_t background = now.background_ticks - prev.background_ticks;
    out.detected = now.detected;
    out.online_mask = now.online_mask;
    out.valid_mask = 0;
    bool every_core = true;
    if (now.detected) {
        busy = idle = background = 0;
        for (uint32_t i=0; i<kCpuSlots; ++i) {
            auto& dst = out.core[i];
            dst = {};
            const uint32_t bit = 1u << i;
            if (!(now.online_mask & bit)) continue;
            if (!out.window_us || !(prev.online_mask & bit)) { every_core = false; continue; }
            const auto& cur = now.core[i];
            const auto& old = prev.core[i];
            const uint32_t cb = cur.busy-old.busy, ci = cur.idle-old.idle, bg = cur.background-old.background;
            const uint32_t t = cb+ci;
            if (!t || bg>cb || t<cb) { every_core = false; continue; }
            dst = {cb,ci,bg,permille(cb,t),permille(bg,t)};
            out.valid_mask |= bit;
            busy+=cb; idle+=ci; background+=bg;
            const uint64_t expected_core = (uint64_t)out.window_us*kTickHz/1000000u;
            if ((uint64_t)t*10 < expected_core*8) every_core = false;
        }
    }
    out.ticks = first ? 0 : busy + idle;
    out.cpu_permille = first ? kNone : permille(busy, busy + idle);
    out.background_ticks = first ? 0 : background;
    out.background_permille = first ? kNone : permille(out.background_ticks, busy + idle);
    out.background_units = first ? 0 : now.background_units - prev.background_units;

    // Times between frames, each counted in the window where it ended
    out.frames = first ? 0 : now.frames - prev.frames;
    out.frame_us = kNone;
    if (out.frames) out.frame_us = (now.frame_time_us - prev.frame_time_us) / out.frames;
    else if (!first && now.last_frame_us && now.now_us >= now.last_frame_us &&
             now.now_us - now.last_frame_us < kFramePauseUs)
        out.frame_us = (uint32_t)(now.now_us - now.last_frame_us);

    // What the window's length should have given, on every CPU, at 100 Hz
    const uint64_t expected = (uint64_t)out.window_us * kTickHz * now.cpus / 1000000u;
    out.complete = !first && now.cpus == prev.cpus && now.cpus > 0 &&
                   out.window_us >= kWindowUs / 10 * 9 && out.window_us <= kWindowUs / 10 * 11 &&
                   (uint64_t)out.ticks * 10 >= expected * 8 &&
                   (!now.detected || (now.detected == prev.detected &&
                    now.online_mask == prev.online_mask && every_core));

    if (kept > kMaxLatencies) kept = kMaxLatencies;
    out.input_events = events;
    out.input_dropped = events > kept ? events - kept : 0;
    out.input_p50_us = Percentile(latencies, kept, 50);
    out.input_p95_us = Percentile(latencies, kept, 95);
    out.input_max_us = events ? max_us : kNone;
    out.quota_permille = -1;
}

}}}  // namespace kos::process::telemetry
