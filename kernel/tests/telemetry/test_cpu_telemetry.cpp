// Host tests of the CPU telemetry's sample building (#80):
//   cmake --build <build> --target telemetry_tests
#include <process/cpu_telemetry.hpp>
#include <process/cpu_model_check.hpp>
#include <cstdio>

using namespace kos::process::telemetry;

static int g_checks = 0, g_failed = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failed; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static Counters at(uint64_t us, uint32_t cpus, uint32_t busy, uint32_t idle, uint32_t bg = 0, uint32_t units = 0) {
    Counters c;
    c.now_us = us; c.cpus = cpus; c.busy_ticks = busy; c.idle_ticks = idle;
    c.background_ticks = bg; c.background_units = units;
    return c;
}

static void percentiles() {
    CHECK(Percentile(nullptr, 0, 95) == kNone);
    uint32_t one[] = {7};
    CHECK(Percentile(one, 1, 50) == 7 && Percentile(one, 1, 95) == 7 && Percentile(one, 1, 0) == 7);
    uint32_t v[100];
    for (uint32_t i = 0; i < 100; ++i) v[i] = 100 - i;          // 100..1, unsorted
    CHECK(Percentile(v, 100, 50) == 50);
    CHECK(Percentile(v, 100, 95) == 95);
    CHECK(Percentile(v, 100, 100) == 100);
    CHECK(v[0] == 1 && v[99] == 100);                           // sorted in place
    uint32_t w[] = {30, 10, 20};
    CHECK(Percentile(w, 3, 95) == 30);                          // nearest rank: ceil(2.85) = 3rd
    CHECK(Percentile(w, 3, 50) == 20);
}

static void windows() {
    Sample s;
    // The first sample has no previous reading: incomplete, no CPU share
    Build(Counters{}, at(5000000, 2, 300, 100), nullptr, 0, 0, 0, s);
    CHECK(!s.complete && s.window_us == 0 && s.cpu_permille == kNone && s.ticks == 0);
    CHECK(s.input_p95_us == kNone && s.input_max_us == kNone && s.quota_permille == -1);

    // A whole second on 2 CPUs at 100 Hz: 200 ticks, 150 busy
    Build(at(1000000, 2, 100, 100, 10, 5), at(2000000, 2, 250, 150, 70, 905), nullptr, 0, 0, 0, s);
    CHECK(s.complete && s.window_us == 1000000 && s.ticks == 200);
    CHECK(s.cpu_permille == 750);
    CHECK(s.background_ticks == 60 && s.background_permille == 300 && s.background_units == 900);

    // Too short, too long, a CPU came online, or ticks did not advance: incomplete
    Build(at(1000000, 2, 0, 0), at(1800000, 2, 160, 0), nullptr, 0, 0, 0, s);
    CHECK(!s.complete && s.window_us == 800000);
    Build(at(1000000, 2, 0, 0), at(2200000, 2, 240, 0), nullptr, 0, 0, 0, s);
    CHECK(!s.complete);
    Build(at(1000000, 1, 0, 0), at(2000000, 2, 200, 0), nullptr, 0, 0, 0, s);
    CHECK(!s.complete);
    Build(at(1000000, 2, 0, 0), at(2000000, 2, 100, 50), nullptr, 0, 0, 0, s);   // 150 of 200 ticks
    CHECK(!s.complete && s.cpu_permille == 667);
    Build(at(1000000, 2, 0, 0), at(2000000, 2, 100, 60), nullptr, 0, 0, 0, s);   // 160: 80%, enough
    CHECK(s.complete);
    // The clock going backwards gives no window
    Build(at(2000000, 2, 0, 0), at(1000000, 2, 100, 100), nullptr, 0, 0, 0, s);
    CHECK(!s.complete && s.window_us == 0);

    // Counters wrap around 2^32
    Build(at(1000000, 1, 0xFFFFFFF0u, 0xFFFFFFFFu, 0xFFFFFFFEu, 0xFFFFFFFFu),
          at(2000000, 1, 0x00000040u, 0x0000001Fu, 0x00000002u, 0x00000009u), nullptr, 0, 0, 0, s);
    CHECK(s.ticks == 0x50 + 0x20 && s.background_ticks == 4 && s.background_units == 10 && s.complete);
}

static void input() {
    Sample s;
    uint32_t lat[] = {9000, 1000, 5000, 3000};
    Build(at(1000000, 1, 0, 0), at(2000000, 1, 50, 50), lat, 4, 4, 9000, s);
    CHECK(s.input_events == 4 && s.input_dropped == 0);
    CHECK(s.input_p50_us == 3000 && s.input_p95_us == 9000 && s.input_max_us == 9000);
    // More events than kept: the percentiles use the kept ones, the maximum all
    uint32_t many[kMaxLatencies];
    for (uint32_t i = 0; i < kMaxLatencies; ++i) many[i] = 1000 + i;
    Build(at(1000000, 1, 0, 0), at(2000000, 1, 50, 50), many, kMaxLatencies, 300, 70000, s);
    CHECK(s.input_events == 300 && s.input_dropped == 300 - kMaxLatencies);
    CHECK(s.input_max_us == 70000 && s.input_p95_us == 1000 + 243);   // ceil(0.95*256) = 244th
    // No events: no latency, not zero
    Build(at(1000000, 1, 0, 0), at(2000000, 1, 50, 50), nullptr, 0, 0, 0, s);
    CHECK(s.input_events == 0 && s.input_p50_us == kNone && s.input_max_us == kNone);
}

// The CPU model (#79): the shared self-check, the one `cpumodel test` runs in KOs
static void model() {
    kos::process::cpumodel::CheckReport r;
    kos::process::cpumodel::SelfCheck(r);
    std::printf("cpu model: %u checks, %u failed (first at cpu_model_check.cpp:%u), %u/%u actions, "
                "max score error %.3g\n", r.checks, r.failed, r.first_failed_line, r.actions_matched,
                r.vectors, r.max_error_e9 * 1e-9);
    CHECK(r.failed == 0 && r.vectors > 0 && r.actions_matched == r.vectors);
}

int main() {
    percentiles();
    windows();
    input();
    model();
    std::printf("cpu telemetry: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
