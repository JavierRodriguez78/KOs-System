// Host tests of the CPU telemetry's sample building (#80):
//   cmake --build <build> --target telemetry_tests
#include <process/cpu_telemetry.hpp>
#include <process/cpu_model_check.hpp>
#include <process/cpu_model_file_check.hpp>
#include <process/cpu_quota.hpp>
#include <cstdio>
#include <cstring>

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

static void cores() {
    Sample s;
    Counters a{}, b{};
    a.now_us=1000000; b.now_us=2000000;
    a.cpus=b.cpus=2; a.detected=b.detected=4; a.online_mask=b.online_mask=9;
    a.core[0]={100,200,30}; b.core[0]={140,260,40};
    a.core[3]={100,200,20}; b.core[3]={180,220,50};
    Build(a,b,nullptr,0,0,0,s);
    CHECK(s.complete && s.detected==4 && s.online_mask==9 && s.valid_mask==9);
    CHECK(s.ticks==200 && s.cpu_permille==600 && s.background_ticks==40 && s.background_permille==200);
    CHECK(s.core[0].busy_ticks==40 && s.core[0].idle_ticks==60 && s.core[0].cpu_permille==400);
    CHECK(s.core[3].busy_ticks==80 && s.core[3].idle_ticks==20 && s.core[3].cpu_permille==800);
    CHECK(s.core[1].cpu_permille==kNone && s.core[2].cpu_permille==kNone);
    b.online_mask=3; b.core[1]={100,100,0};
    Build(a,b,nullptr,0,0,0,s);
    CHECK(!s.complete && s.valid_mask==1 && s.ticks==100);
    b.online_mask=9; b.core[3]=a.core[3]; b.core[0]={260,300,40};
    Build(a,b,nullptr,0,0,0,s);
    CHECK(!s.complete && s.valid_mask==1);
    a.online_mask=b.online_mask=1;a.cpus=b.cpus=1;
    a.core[0]={0xfffffff0u,0xfffffff0u,0xfffffff0u};b.core[0]={24,44,4};
    Build(a,b,nullptr,0,0,0,s);
    CHECK(s.complete && s.ticks==100 && s.core[0].busy_ticks==40 &&
          s.core[0].idle_ticks==60 && s.core[0].background_ticks==20);
    b.now_us=a.now_us-1;
    Build(a,b,nullptr,0,0,0,s);
    CHECK(!s.complete && !s.valid_mask && !s.ticks);
    Build(Counters{},b,nullptr,0,0,0,s);
    CHECK(!s.complete && !s.valid_mask && !s.ticks);
}

static void frames() {
    Sample s;
    Counters a = at(1000000, 1, 0, 0), b = at(2000000, 1, 50, 50);
    Build(a, b, nullptr, 0, 0, 0, s);
    CHECK(s.frames == 0 && s.frame_us == kNone);                // nothing drawn: no value, not 0
    a.frames = 10; a.frame_time_us = 0xFFFFFF00u;               // the sum wraps
    b.frames = 14; b.frame_time_us = 400000u - 0x100u;
    Build(a, b, nullptr, 0, 0, 0, s);
    CHECK(s.frames == 4 && s.frame_us == 100000);
    a = b; a.now_us = 1000000;                                  // none finished: the one in progress
    b.last_frame_us = 300000;
    Build(a, b, nullptr, 0, 0, 0, s);
    CHECK(s.frames == 0 && s.frame_us == 1700000);
    a.now_us = 3000000; b.now_us = 4000000; b.last_frame_us = 1000000;
    Build(a, b, nullptr, 0, 0, 0, s);                           // too long: not drawing
    CHECK(s.frames == 0 && s.frame_us == kNone);
    Build(Counters{}, b, nullptr, 0, 0, 0, s);                  // no previous reading
    CHECK(s.frames == 0 && s.frame_us == kNone);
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

// The model files of variable size (#274): the self-check `cpumodel test` also runs
static void model_files() {
    using namespace kos::process::cpumodel;
    static float storage[kFileCheckFloats];
    FileCheckReport r;
    FileSelfCheck(r, storage, kFileCheckFloats);
    std::printf("model files: %u checks, %u failed (first at cpu_model_file_check.cpp:%u), %u/%u actions, "
                "max score error %.3g, largest %u parameters in %u reads\n", r.checks, r.failed,
                r.first_failed_line, r.actions_matched, r.vectors, r.max_error_e9 * 1e-9, r.large_params,
                r.large_reads);
    CHECK(r.failed == 0 && r.vectors > 0 && r.actions_matched == r.vectors);
}

// The background quota (#78): the control's rules and the per-tick budget
static void quota_control() {
    using namespace kos::process::quota;
    QuotaControl c;
    uint32_t q = 0, lease = 0;
    // Off by default: nothing changes
    CHECK(c.Apply(kNormal, -10, kDefaultLeaseMs, 0, q, lease) == Result::Disabled && q == kNormal && lease == 0);
    c.enabled = true;
    // Only the five actions, and a lease within bounds
    const int32_t bads[] = {-20, -15, -7, -1, 1, 3, 7, 15, 20, 100, 999};
    for (int32_t bad : bads)
        CHECK(c.Apply(kNormal, bad, kDefaultLeaseMs, 0, q, lease) == Result::Invalid && q == kNormal);
    CHECK(c.Apply(kNormal, -5, kMinLeaseMs - 1, 0, q, lease) == Result::Invalid);
    CHECK(c.Apply(kNormal, -5, kMaxLeaseMs + 1, 0, q, lease) == Result::Invalid);
    CHECK(c.rejected == 14 && c.accepted == 0);
    // A change, then the cooldown: changes refused, renewals allowed
    CHECK(c.Apply(kNormal, -10, 8000, 100000, q, lease) == Result::Ok && q == 900 && lease == 8000);
    CHECK(c.Apply(900, -5, 8000, 100000 + kCooldownMs - 1, q, lease) == Result::TooSoon && q == 900);
    CHECK(c.Apply(900, +5, 8000, 100001, q, lease) == Result::TooSoon);
    CHECK(c.Apply(900, 0, 8000, 100001, q, lease) == Result::Ok && q == 900 && lease == 8000);   // renewal
    CHECK(c.Apply(900, -5, 8000, 100000 + kCooldownMs, q, lease) == Result::Ok && q == 850);
    // Bounds: never below kMin, never above kNormal; at 100% no lease
    uint64_t t = 200000;
    uint32_t in_force = 850;
    for (int i = 0; i < 10; ++i, t += kCooldownMs) {
        const Result r = c.Apply(in_force, -10, 8000, t, q, lease);
        CHECK(r == (in_force - 100 < kMin ? Result::Clamped : Result::Ok) || (in_force == 250 && r == Result::Clamped));
        in_force = q;
    }
    CHECK(in_force == kMin && lease == 8000);
    CHECK(c.Apply(250, -10, 8000, t, q, lease) == Result::Clamped && q == kMin);
    t += kCooldownMs;
    CHECK(c.Apply(950, +10, 8000, t, q, lease) == Result::Clamped && q == kNormal && lease == 0);
    t += kCooldownMs;
    CHECK(c.Apply(kNormal, +5, 8000, t, q, lease) == Result::Clamped && q == kNormal && lease == 0);
    CHECK(std::strcmp(ResultName(Result::TooSoon), "too-soon") == 0);
}

static void quota_budget() {
    using namespace kos::process::quota;
    CHECK(BudgetTicks(kNormal, 2) == 20 && BudgetTicks(200, 2) == 4 && BudgetTicks(200, 1) == 2);
    CHECK(BudgetTicks(250, 1) == 3 && BudgetTicks(1, 1) == 1 && BudgetTicks(500, 0) == 5);
    QuotaBudget b;
    CHECK(!b.Limited() && b.AllowsMore(2, 100) && !b.Over(2, 100));      // normal policy: no limit
    // 20% on 2 CPUs: 4 background ticks per 100 ms period
    b.Set(200, 1000, 500);
    b.OnTick(1000, false);
    CHECK(b.AllowsMore(2, 3) && !b.AllowsMore(2, 4));
    for (uint32_t i = 0; i < 3; ++i) b.OnTick(1001 + i, true);
    CHECK(b.used == 3 && b.AllowsMore(2, 0) && !b.AllowsMore(2, 1));
    CHECK(!b.Over(2, 1) && b.Over(2, 2));
    b.OnTick(1004, true);
    CHECK(!b.AllowsMore(2, 0) && b.Over(2, 1));
    b.OnTick(1010, false);                                                  // next period
    CHECK(b.used == 0 && b.AllowsMore(2, 3));
    // Simulated: 2 CPUs, both always wanting background work, over 100 periods
    uint32_t charged = 0;
    bool run[2] = {false, false};
    for (uint32_t tick = 2000; tick < 3000; ++tick) {
        b.Set(200, tick, 500);                                              // kept renewed
        for (uint32_t cpu = 0; cpu < 2; ++cpu) {
            b.OnTick(tick, run[cpu]);
            if (run[cpu]) ++charged;
            const uint32_t others = run[cpu ^ 1] ? 1u : 0u;
            if (run[cpu] && b.Over(2, others + 1)) run[cpu] = false;
            else if (!run[cpu] && b.AllowsMore(2, others)) run[cpu] = true;
        }
    }
    CHECK(charged <= 100 * 4 && charged >= 100 * 3);                       // within the budget, near it
    // Expiry: back to 100% at the lease's end, counted once
    b.Set(300, 5000, 100);
    b.OnTick(5099, false);
    CHECK(b.quota == 300 && b.expirations == 0);
    b.OnTick(5100, false);
    CHECK(b.quota == kNormal && b.expirations == 1 && !b.Limited());
    b.OnTick(5200, false);
    CHECK(b.expirations == 1);
    // Tick counter wrap
    b.Set(300, 0xFFFFFFF0u, 0x20);
    b.OnTick(0x0000000Fu, false);
    CHECK(b.quota == 300);
    b.OnTick(0x00000010u, false);
    CHECK(b.quota == kNormal);
}

int main() {
    percentiles();
    windows();
    cores();
    frames();
    input();
    model();
    model_files();
    quota_control();
    quota_budget();
    std::printf("cpu telemetry: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
