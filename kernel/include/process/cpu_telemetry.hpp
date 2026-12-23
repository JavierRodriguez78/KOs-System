// CPU and desktop telemetry (#80): one sample a second of how busy the CPUs
// are, how quickly the desktop handles input, and how much background work
// gets done. kernel/docs/cpu_telemetry.md describes every field.
//
// The samples feed the adaptive CPU service (#77, #82). They hold counts and
// times only: never which key was pressed or what was typed.
#ifndef KOS_PROCESS_CPU_TELEMETRY_HPP
#define KOS_PROCESS_CPU_TELEMETRY_HPP

#include <common/types.hpp>

namespace kos { namespace process { namespace telemetry {

using kos::common::uint8_t;
using kos::common::uint32_t;
using kos::common::int32_t;
using kos::common::uint64_t;

constexpr uint32_t kWindowUs = 1000000;      // one sample a second
constexpr uint32_t kMaxLatencies = 256;      // input latencies kept per window
constexpr uint32_t kHistory = 64;            // samples kept
constexpr uint32_t kTickHz = 100;            // scheduler ticks a second, per CPU
constexpr uint32_t kFramePauseUs = 3000000;  // longer without a frame: the program is not drawing
constexpr uint32_t kCpuSlots = 16;
constexpr uint32_t kNone = 0xFFFFFFFFu;      // "no value" (no events, no ticks)

// Cumulative counters read at one instant. They wrap; a sample uses the
// difference between two readings.
struct Counters {
    uint64_t now_us = 0;             // monotonic clock (TSC)
    uint32_t cpus = 0;               // online CPUs
    uint32_t busy_ticks = 0;         // summed over the online CPUs
    uint32_t idle_ticks = 0;
    uint32_t background_ticks = 0;   // ticks run by background tasks
    uint32_t background_units = 0;   // work units background tasks reported
    uint32_t frames = 0;             // frames the program in the active window showed
    uint32_t frame_time_us = 0;      // and the sum of the times between them
    uint64_t last_frame_us = 0;      // when the last one was; 0: none yet
    uint32_t detected = 0, online_mask = 0;
    struct Core { uint32_t busy=0, idle=0, background=0; } core[kCpuSlots];
};

struct Sample {
    uint32_t seq = 0;                // 1, 2, 3... (0: none yet)
    uint64_t end_us = 0;             // when the window closed
    uint32_t window_us = 0;          // its real length
    uint8_t complete = 0;            // 1: a whole window (see Build)
    uint32_t cpus = 0;
    uint32_t ticks = 0;              // busy + idle ticks counted in it
    uint32_t cpu_permille = kNone;   // busy share of all CPUs' ticks
    uint32_t ready_tasks = 0;        // waiting to run at the end (idle threads not counted)
    uint32_t input_events = 0;       // input events the desktop handled
    uint32_t input_dropped = 0;      // of them, latencies not kept (over kMaxLatencies)
    uint32_t input_p50_us = kNone;   // from the interrupt to the end of the desktop's handling
    uint32_t input_p95_us = kNone;
    uint32_t input_max_us = kNone;
    uint32_t frames = 0;             // frames the program in the active window showed (#81)
    uint32_t frame_us = kNone;       // mean time between them. Without any: how long the next one
                                     // is taking, or none past kFramePauseUs (nothing is drawing)
    uint32_t ram_free_kib = 0;       // read only: a signal, nothing manages it
    uint32_t ram_total_kib = 0;
    uint32_t background_ticks = 0;
    uint32_t background_permille = kNone;  // of all CPUs' ticks
    uint32_t background_units = 0;
    int32_t quota_permille = -1;     // background CPU quota in force (#78; 1000 = no limit); -1 unknown
    uint32_t cost_us = 0;            // the sampler's own time for this sample
    uint32_t detected = 0, online_mask = 0, valid_mask = 0;
    struct Core {
        uint32_t busy_ticks=0, idle_ticks=0, background_ticks=0;
        uint32_t cpu_permille=kNone, background_permille=kNone;
    } core[kCpuSlots];
};

// ---- Pure functions (built on the host too: kernel/tests/telemetry) --------

// The value at percentile `pct` (nearest rank) of n values, sorted in place.
// kNone for n = 0.
uint32_t Percentile(uint32_t* values, uint32_t n, uint32_t pct);

// A sample from two counter readings and the window's input latencies
// (sorted in place). A window is complete when the previous reading exists,
// it lasted 90-110% of kWindowUs, and every CPU's ticks advanced at least
// 80% of what that time should give: a stalled or partial window is marked,
// never stretched or guessed. max_us is the largest latency of all `events`
// (kept or not).
void Build(const Counters& prev, const Counters& now, uint32_t* latencies, uint32_t kept,
           uint32_t events, uint32_t max_us, Sample& out);

// ---- Kernel ------------------------------------------------------------------

#ifndef KOS_TELEMETRY_HOST
void Start();                          // the sampler thread; once
uint64_t NowUs();                      // the clock the samples use
void RecordInputLatency(uint32_t us);  // the desktop, after handling an event
void AddBackgroundWork(uint32_t units);
// The active window's program showed a frame, `us` after its previous one
void RecordFrame(uint32_t us);
// The newest samples, oldest first; returns how many were copied
uint32_t Copy(Sample* out, uint32_t max);
// Writes each new sample to the serial log for `seconds` (0 stops): a data
// set is taken without typing, which would itself be input (#81)
void Stream(uint32_t seconds);
// Read an exact sequence (0 = newest), without moving or draining history.
// Count is the retained history length from the same locked snapshot.
bool Read(uint32_t seq, Sample& out, uint32_t& count);

// `cpuload THREADS SECONDS`: a controlled background load. Each thread is a
// background task pinned to a CPU in turn, at normal priority, counting work
// units. Returns the threads started.
// With burst_s, it works that many seconds and rests as many, over and over.
uint32_t StartLoad(uint32_t threads, uint32_t seconds, bool background = true, uint32_t burst_s = 0);
#endif

}}}  // namespace kos::process::telemetry

#endif
