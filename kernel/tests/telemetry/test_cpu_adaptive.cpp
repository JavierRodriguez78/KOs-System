// Host tests of the adaptive CPU service's decisions (#82):
//   cmake --build <build> --target telemetry_tests
#include <process/cpu_adaptive_pilot.hpp>
#include <process/cpu_model_testdata.hpp>
#include <cstdio>
#include <cstring>

using namespace kos::process;
using namespace kos::process::adaptive;
using telemetry::Sample;
namespace td = cpumodel::testdata;

static int g_checks = 0, g_failed = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failed; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

constexpr uint32_t kMiddle = (kLowFrameUs + kHighFrameUs) / 2;   // between the thresholds

static Sample sample(uint32_t seq, uint32_t frame_us, int32_t quota = 1000, uint32_t bg = 700) {
    Sample s;
    s.seq = seq; s.end_us = (uint64_t)seq * 1000000u; s.window_us = 1000000; s.complete = 1;
    s.cpus = 2; s.ticks = 200; s.cpu_permille = 1000; s.ready_tasks = 4;
    s.frames = 1; s.frame_us = frame_us;
    s.ram_free_kib = 100000; s.ram_total_kib = 131072;
    s.background_ticks = bg / 5; s.background_permille = bg; s.background_units = bg;
    s.quota_permille = quota;
    return s;
}

struct Run {
    Engine e;
    uint32_t seq = 0;
    Record r;
    Record& step(uint32_t frame_us, int32_t quota = 1000, uint32_t bg = 700) { return feed(sample(seq + 1, frame_us, quota, bg)); }
    Record& feed(const Sample& s) {
        seq = s.seq;
        e.Step(&s, s.end_us + 100000, r);
        e.Charge(r, 10);
        return r;
    }
};

static void unusable_samples() {
    Run t;
    // None yet
    t.e.Step(nullptr, 5000000, t.r); t.e.Charge(t.r, 1);
    CHECK(t.r.input == Input::None && !t.r.rule.proposed && !t.r.model.proposed && t.r.why == Why::NoSignal);
    Sample empty;
    t.e.Step(&empty, 5000000, t.r); t.e.Charge(t.r, 1);
    CHECK(t.r.input == Input::None);

    t.e.LoadModel(td::kWeights, sizeof td::kWeights, td::kInfo);
    // Too old; exactly at the limit; from the future; the same one again
    Sample s = sample(1, kVeryHighFrameUs + 1000);
    t.e.Step(&s, s.end_us + kMaxAgeUs + 1, t.r); t.e.Charge(t.r, 1);
    CHECK(t.r.input == Input::Stale && !t.r.rule.proposed && !t.r.model.proposed);
    s = sample(2, kVeryHighFrameUs + 1000);
    t.e.Step(&s, s.end_us + kMaxAgeUs, t.r); t.e.Charge(t.r, 1);
    CHECK(t.r.input == Input::Ok && t.r.rule.proposed && t.r.model.proposed && t.r.age_ms == 1500);
    t.e.Step(&s, s.end_us + 1000, t.r); t.e.Charge(t.r, 1);
    CHECK(t.r.input == Input::Stale && !t.r.rule.proposed && !t.r.model.proposed);
    s = sample(3, kVeryHighFrameUs + 1000);
    t.e.Step(&s, s.end_us - 1, t.r); t.e.Charge(t.r, 1);
    CHECK(t.r.input == Input::Stale);

    // A partial window, and each signal missing in turn
    for (int k = 0; k < 6; ++k) {
        s = sample(10 + (uint32_t)k, kVeryHighFrameUs + 1000);
        if (k == 0) s.complete = 0;
        if (k == 1) s.cpu_permille = telemetry::kNone;
        if (k == 2) s.background_permille = telemetry::kNone;
        if (k == 3) s.ram_total_kib = 0;
        if (k == 4) s.quota_permille = -1;
        if (k == 5) s.cpus = 0;
        t.feed(s);
        CHECK(t.r.input == Input::Incomplete && !t.r.rule.proposed && !t.r.model.proposed);
        CHECK(t.r.rule.outcome == Outcome::None && t.r.model.outcome == Outcome::None);
    }
    CHECK(t.e.Sum().incomplete == 6 && t.e.Sum().stale == 5 && t.e.Sum().steps == 12);
    CHECK(t.e.Sum().rule.keep == 1);
}

static void rule_lowers() {
    Run t;
    CHECK(t.step(kHighFrameUs).rule.delta_pp == 0 && t.r.why == Why::Hold);
    CHECK(t.step(kHighFrameUs).rule.delta_pp == -5 && t.r.why == Why::Slow && t.r.rule.outcome == Outcome::Observed);
    for (uint32_t i = 0; i < kSettleWindows; ++i) CHECK(t.step(kVeryHighFrameUs + 1000).rule.delta_pp == 0 && t.r.why == Why::Settling);
    CHECK(t.step(kVeryHighFrameUs + 1000).rule.delta_pp == -10);           // very slow: the larger step
    // One slow window alone is not enough, nor with a gap or a lost window between two
    Run u;
    u.step(kHighFrameUs + 1); u.step(kMiddle);
    CHECK(u.step(kHighFrameUs + 1).rule.delta_pp == 0);
    u.seq += 3;
    CHECK(u.step(kHighFrameUs + 1).rule.delta_pp == 0 && u.r.why == Why::Hold);
    Sample bad = sample(u.seq + 1, kHighFrameUs + 1); bad.complete = 0; u.feed(bad);
    CHECK(u.step(kHighFrameUs + 1).rule.delta_pp == 0);
    CHECK(u.step(kHighFrameUs + 1).rule.delta_pp == -5);
    // Background work is not what uses the CPU
    Run v;
    v.step(kHighFrameUs + 1, 1000, 49);
    CHECK(v.step(kHighFrameUs + 1, 1000, 49).rule.delta_pp == 0 && v.r.why == Why::NotBackground);
    // The floor: never below 20%, and the larger step only when it fits
    Run w;
    w.step(kVeryHighFrameUs + 1000, 200);
    CHECK(w.step(kVeryHighFrameUs + 1000, 200).rule.delta_pp == 0 && w.r.why == Why::Floor && w.r.rule.outcome == Outcome::None);
    Run x;
    x.step(kVeryHighFrameUs + 1000, 250);
    CHECK(x.step(kVeryHighFrameUs + 1000, 250).rule.delta_pp == -5);
    Run y;
    y.step(kVeryHighFrameUs + 1000, 300);
    CHECK(y.step(kVeryHighFrameUs + 1000, 300).rule.delta_pp == -10);
}

static void rule_raises() {
    Run t;
    for (uint32_t i = 1; i < kLowWindows; ++i) CHECK(t.step(kLowFrameUs, 500).rule.delta_pp == 0);
    CHECK(t.step(kLowFrameUs, 500).rule.delta_pp == 5 && t.r.why == Why::Calm);
    // Between the thresholds nothing changes, however long
    Run u;
    for (int i = 0; i < 50; ++i) CHECK(u.step(kMiddle, 500).rule.delta_pp == 0 && u.r.why == Why::Hold);
    // At 100% there is nothing to raise
    Run v;
    for (int i = 0; i < 20; ++i) CHECK(v.step(kLowFrameUs / 2).rule.delta_pp == 0);
    CHECK(v.r.why == Why::Normal);
    // Nothing drawing: nobody is waiting, so it counts as calm
    Run w;
    for (uint32_t i = 1; i <= kLowWindows; ++i) {
        Sample s = sample(i, 0, 500); s.frames = 0; s.frame_us = telemetry::kNone;
        w.feed(s);
    }
    CHECK(w.r.rule.delta_pp == 5 && w.r.why == Why::Calm);
    // Background work that runs and gets nothing done: raise, even if frames are slow
    Run x;
    Sample s = sample(1, kVeryHighFrameUs + 1000, 300); s.background_units = 0;
    CHECK(x.feed(s).rule.delta_pp == 5 && x.r.why == Why::Progress);
    // The quota changed under it: wait for windows measured with the new one
    Run y;
    y.step(kHighFrameUs + 1, 1000);
    CHECK(y.step(kHighFrameUs + 1, 900).rule.delta_pp == 0 && y.r.why == Why::Settling);
}

// The rule in charge of a desktop that is slow above 60% and calm at 40% or
// less: it must settle, not swing
static void rule_settles() {
    Run t;
    int32_t quota = 1000, lowest = 1000;
    uint32_t last_change = 0, changes_late = 0;
    for (uint32_t i = 1; i <= 600; ++i) {
        const uint32_t frame = quota > 600 ? kHighFrameUs + 1 : quota <= 400 ? kLowFrameUs : kMiddle;
        const int32_t d = t.step(frame, quota).rule.delta_pp;
        if (d) {
            CHECK(last_change == 0 || i - last_change >= quota::kCooldownMs / 1000);
            last_change = i;
            if (i > 300) ++changes_late;
        }
        quota += d * 10;
        if (quota < lowest) lowest = quota;
        CHECK(quota >= (int32_t)quota::kMin && quota <= (int32_t)quota::kMax);
    }
    CHECK(quota == 600 && lowest == 600 && changes_late == 0);
}

static void models() {
    // None, and every way a load fails: the rule goes on alone
    Run t;
    CHECK(!t.step(kHighFrameUs + 1).model.proposed && t.r.model_status == cpumodel::Status::NoModel && t.r.rule.proposed);
    CHECK(t.e.LoadModel(td::kWeights, sizeof td::kWeights, td::kInfo) == cpumodel::Status::Ok);
    CHECK(t.step(kHighFrameUs + 1).model.proposed && t.r.model_trained == 0 && t.r.model_version == td::kInfo.model_version);
    CHECK(t.e.LoadModel(td::kWeights, 403, td::kInfo) == cpumodel::Status::BadSize);
    CHECK(!t.step(kHighFrameUs + 1).model.proposed && t.r.model_status == cpumodel::Status::BadSize && t.r.rule.proposed);
    cpumodel::ModelInfo info = td::kInfo; ++info.feature_version;
    t.e.LoadModel(td::kWeights, sizeof td::kWeights, info);
    CHECK(!t.step(kHighFrameUs + 1).model.proposed && t.r.model_status == cpumodel::Status::BadVersion);
    unsigned char nan[sizeof td::kWeights];
    std::memcpy(nan, td::kWeights, sizeof nan); nan[2] = 0xC0; nan[3] = 0x7F;
    t.e.LoadModel(nan, sizeof nan, td::kInfo);
    CHECK(!t.step(kHighFrameUs + 1).model.proposed && t.r.model_status == cpumodel::Status::NotFinite);
    t.e.ClearModel();
    CHECK(!t.step(kHighFrameUs + 1).model.proposed && t.r.model_status == cpumodel::Status::NoModel);

    // Constant models: what they propose is recorded, or has no room
    unsigned char w[sizeof td::kWeights];
    for (uint32_t a = 0; a < cpumodel::kOutputs; ++a) {
        std::memset(w, 0, sizeof w);
        const float one = 1.0f;
        std::memcpy(w + (cpumodel::kParams - cpumodel::kOutputs + a) * 4, &one, 4);
        Run u;
        CHECK(u.e.LoadModel(w, sizeof w, td::kInfo) == cpumodel::Status::Ok);
        const int32_t d = cpumodel::kDeltaPp[a];
        CHECK(u.step(kMiddle, 500).model.delta_pp == d);
        CHECK(u.r.model.outcome == (d ? Outcome::Observed : Outcome::None));
        u.step(kMiddle, 1000);
        CHECK(u.r.model.outcome == (d > 0 ? Outcome::Rejected : d ? Outcome::Observed : Outcome::None));
        u.step(kMiddle, 200);
        CHECK(u.r.model.outcome == (d < 0 ? Outcome::Rejected : d ? Outcome::Observed : Outcome::None));
        const Tally& m = u.e.Sum().model;
        CHECK(m.lower + m.raise + m.keep + m.rejected == 3 && m.rejected == (d ? 1u : 0u));
        CHECK(u.e.Sum().both == 3 && u.e.Sum().agree == (d ? 0u : 3u));
    }
}

static void activity() {
    cpumodel::Model m;
    cpumodel::Activity a;
    const float* x = td::kVectors[0].features;
    CHECK(!cpumodel::Explain(m, x, a) && a.action == 0 && a.output[0] == 0);     // no model: nothing to show
    CHECK(cpumodel::Load(td::kWeights, sizeof td::kWeights, td::kInfo, m) == cpumodel::Status::Ok);
    for (uint32_t v = 0; v < td::kVectorCount; ++v) {
        CHECK(cpumodel::Explain(m, td::kVectors[v].features, a) && a.action == td::kVectors[v].action);
        CHECK(a.output[a.action] == 255);                                    // the winner is the brightest
        int most = 0;
        for (uint32_t j = 0; j < cpumodel::kHidden; ++j) {
            for (uint32_t i = 0; i < cpumodel::kInputs; ++i) {
                const int c = a.in_hidden[j][i] < 0 ? -a.in_hidden[j][i] : a.in_hidden[j][i];
                if (c > most) most = c;
            }
            if (a.hidden[j] == 0)                                            // a silent neuron sends nothing
                for (uint32_t o = 0; o < cpumodel::kOutputs; ++o) CHECK(a.hidden_out[o][j] == 0);
        }
        CHECK(most == 127);
    }
    // The normalisation's centre: every input is 0 and adds nothing
    CHECK(cpumodel::Explain(m, td::kInfo.norm.mean, a));
    for (uint32_t i = 0; i < cpumodel::kInputs; ++i) CHECK(a.input[i] == 0 && a.in_hidden[0][i] == 0);
    float bad[cpumodel::kInputs] = {};
    bad[2] = __builtin_nanf("");
    CHECK(!cpumodel::Explain(m, bad, a) && a.input[0] == 0);
}

static void budget_and_trace() {
    Run t;
    t.e.LoadModel(td::kWeights, sizeof td::kWeights, td::kInfo);
    const auto charge = [&](uint32_t cost) {
        const Sample s = sample(++t.seq, kMiddle);
        t.e.Step(&s, s.end_us, t.r);
        return t.e.Charge(t.r, cost);
    };
    CHECK(charge(kStepBudgetUs) && t.r.rule.outcome != Outcome::Dropped);
    for (uint32_t i = 1; i < kMaxOverBudget; ++i)
        CHECK(charge(kStepBudgetUs + 1) && t.r.rule.outcome == Outcome::Dropped && t.r.model.outcome == Outcome::Dropped);
    CHECK(charge(1));                                                   // back in time: the count starts again
    for (uint32_t i = 1; i < kMaxOverBudget; ++i) CHECK(charge(9999));
    CHECK(!charge(9999));                                               // five in a row: stop
    t.e.Restart();
    CHECK(charge(9999));
    CHECK(t.e.Sum().max_cost_us == 9999 && t.e.Sum().over_budget == 10 && t.e.Sum().rule.dropped == 10);

    static Trace tr;
    static Record out[kTraceSize + 8];
    CHECK(tr.Copy(out, kTraceSize) == 0);
    for (uint32_t i = 1; i <= 1000; ++i) { Record r; r.seq = i; tr.Push(r); }
    CHECK(tr.Copy(out, kTraceSize + 8) == kTraceSize);
    CHECK(out[0].seq == 1000 - kTraceSize + 1 && out[kTraceSize - 1].seq == 1000);
    CHECK(tr.Copy(out, 3) == 3 && out[0].seq == 998 && out[2].seq == 1000);
}

// The pilot in charge of a simulated desktop, through the real control's rules
struct Plant {
    Pilot pilot;
    quota::QuotaControl control;
    uint32_t quota = quota::kNormal, lease_end = 0, t = 0, ready = 6, lowest = quota::kNormal, changes = 0;
    uint32_t best = 0, worst = 0;              // frame time at the floor and at 100%, us; 0: not drawing
    uint32_t noise = 0;                        // percent, up and down
    uint32_t rng = 1;
    uint32_t cpus = 2;
    bool signal = true, progress = true, partial = false, background = true;
    bool throttled_show = false;               // held-back tasks counted as ready, some of the time
    PilotAction last;

    Plant(uint32_t b, uint32_t w, uint32_t n = 0) : best(b), worst(w), noise(n) { pilot.Start(); control.enabled = true; }
    PilotWhy step(int32_t wanted) {
        ++t;
        if (quota < quota::kNormal && t >= lease_end) quota = quota::kNormal;
        Record r;
        r.input = !signal ? Input::Stale : partial ? Input::Incomplete : Input::Ok;
        r.quota_permille = (int32_t)quota;
        r.cpus = (uint8_t)cpus;
        r.ready_tasks = ready + (throttled_show && quota < quota::kNormal && t / 7 % 2 ? cpus : 0);
        r.background_permille = background ? quota * 7 / 10 : 0;
        r.background_units = progress ? quota : 0;
        if (worst) {
            uint32_t f = best + (worst - best) * (quota - quota::kMin) / (quota::kNormal - quota::kMin);
            rng = rng * 1103515245u + 12345u;
            if (noise) f = f * (100 - noise + (rng >> 16) % (2 * noise + 1)) / 100;
            r.frame_us = f;
        }
        Proposal p;
        p.proposed = signal && !partial;
        p.delta_pp = wanted;
        last = pilot.Step(r, p);
        if (last.kind == PilotAction::Normal) quota = quota::kNormal;
        else if (last.kind != PilotAction::Nothing) {
            uint32_t q, lease;
            const quota::Result res = control.Apply(quota, last.delta_pp, quota::kDefaultLeaseMs, t * 1000u, q, lease);
            const bool ok = res == quota::Result::Ok || res == quota::Result::Clamped;
            if (ok) { if (q != quota) ++changes; quota = q; lease_end = t + lease / 1000; }
            pilot.Done(last, ok, q);
        }
        if (quota < lowest) lowest = quota;
        return pilot.Why();
    }
    void run(uint32_t n, int32_t wanted) { while (n--) step(wanted); }
    bool confirmed(uint32_t n, int32_t wanted) {   // the next change may hide the state
        const uint32_t c = pilot.Sum().confirmed;
        while (n--) { step(wanted); if (pilot.Sum().confirmed > c) return quota < quota::kNormal; }
        return false;
    }
    bool until(PilotWhy w, uint32_t n, int32_t wanted) { while (n--) if (step(wanted) == w) return true; return false; }
};

static void pilot_gains() {
    for (uint32_t noise = 0; noise <= 20; noise += 10) {
        Plant d(150000, 400000, noise);
        d.run(400, -10);                        // always asks for less. Background work is in proportion to the quota
        CHECK(d.lowest == quota::kMin && d.pilot.Sum().confirmed >= 2 && d.pilot.Sum().refused == 0);
        // At 20% it gets under a quarter of its normal, so it does not stay
        // there, and the last steps gain under 10%: near the last good quota
        if (!noise) CHECK(d.quota >= 250 && d.quota <= 500 && d.pilot.Sum().reverted <= 4);
        // One change at a time, with a measurement in between
        CHECK(d.changes <= 400 / (kMeasureWindows + 1));
    }
    // The last step never gains enough: it is tried ever less often
    Plant l(150000, 400000);
    l.run(1800, -10);
    CHECK(l.pilot.Sum().reverted >= 2 && l.pilot.Sum().reverted <= 7 && l.quota <= 500);
    // Asked to go back up, it does, and does not come down at once
    Plant u(150000, 400000);
    u.run(120, -10);
    CHECK(u.quota >= 250 && u.quota <= 500);
    for (int i = 0; i < 80 && u.quota < quota::kNormal; ++i) u.step(10);
    CHECK(u.quota == quota::kNormal);
    const uint32_t lowered = u.pilot.Sum().lowered;
    u.run(kHoldWindows / 2, -10);
    CHECK(u.pilot.Sum().lowered == lowered);
    // Nobody asks: nothing happens
    Plant n(150000, 400000, 20);
    n.run(300, 0);
    CHECK(n.changes == 0 && n.quota == quota::kNormal);
}

static void pilot_no_gain() {
    // The quota does nothing for this program: every trial is taken back, and
    // they come ever further apart
    Plant d(200000, 200000);
    d.run(1800, -10);
    const PilotTotals& s = d.pilot.Sum();
    CHECK(s.confirmed == 0 && s.reverted >= 3 && s.reverted <= 7);
    Plant e(200000, 200000);
    CHECK(e.until(PilotWhy::Unconfirmed, 100, -10));
    CHECK(e.quota == quota::kNormal && e.last.kind == PilotAction::Normal);
    uint32_t wait = 0;
    while (e.step(-10) != PilotWhy::Lowered && wait < 1000) ++wait;
    CHECK(wait >= kHoldWindows - 1 && wait < kHoldWindows + 3 * kMeasureWindows);
    // A small gain at first, then none: back to the last good quota, not to 100%
    Plant f(150000, 400000);
    CHECK(f.confirmed(100, -10));
    f.best = f.worst = 300000;                  // flat from here on, so nothing more is gained
    f.step(0);
    CHECK(f.until(PilotWhy::Unconfirmed, 200, -10));
    const uint32_t reverted_at = f.quota;
    CHECK(reverted_at < quota::kNormal);
    f.run(60, 0);
    CHECK(f.quota > reverted_at && f.quota < quota::kNormal);
}

// Exploration (#475): tries of its own while the rule keeps the quota
static void pilot_explores() {
    // A program the quota helps: tries come, ±5 points each, at least
    // kExploreGap windows apart. 5 points never gain the 10% a lowering needs
    // to stay here: each is taken back after one measurement
    for (uint32_t seed = 1; seed <= 5; ++seed) {
        Plant d(150000, 400000, 5);
        d.pilot.Start(true, seed);
        uint32_t last_try = 0, tries = 0, gap = 1000000;
        for (uint32_t i = 0; i < 1800; ++i) {
            const uint32_t before = d.quota;
            d.step(0);
            if (d.pilot.Tried()) {
                CHECK(d.quota + 50 == before || before + 50 == d.quota);
                if (tries++ && d.t - last_try < gap) gap = d.t - last_try;
                last_try = d.t;
            }
            CHECK(d.quota >= quota::kMin && d.quota <= quota::kNormal);
        }
        CHECK(d.pilot.Sum().tries == tries && tries >= 5 && tries <= 1800 / kExploreGap);
        CHECK(gap >= kExploreGap);
        CHECK(d.pilot.Sum().tries_kept == 0 && d.pilot.Sum().confirmed == 0);
        CHECK(d.pilot.Sum().reverted + 1 >= d.pilot.Sum().lowered);
    }
    // A program the quota does nothing for: every lowering tried is taken back
    // after one measurement, and the rule is not held back for it
    Plant f(200000, 200000);
    f.pilot.Start(true, 3);
    CHECK(f.until(PilotWhy::Unconfirmed, 400, 0));
    CHECK(f.pilot.Sum().tries == 1 && f.pilot.Sum().tries_kept == 0 && f.quota == quota::kNormal);
    uint32_t wait = 0;
    while (f.step(-10) != PilotWhy::Lowered && wait < 1000) ++wait;
    CHECK(wait <= 2 * kMeasureWindows + 2);
    Plant g(200000, 200000);
    g.pilot.Start(true, 9);
    g.run(1800, 0);
    CHECK(g.pilot.Sum().tries >= 5 && g.pilot.Sum().tries_kept == 0 && g.pilot.Sum().confirmed == 0);
    CHECK(g.pilot.Sum().reverted >= g.pilot.Sum().tries - 1);
    // No program drawing: no tries; the rule wanting a change: none either
    Plant n(0, 0);
    n.pilot.Start(true, 4);
    n.run(900, 0);
    CHECK(n.pilot.Sum().tries == 0 && n.changes == 0);
    Plant b(150000, 400000);                    // no background work to hold back
    b.pilot.Start(true, 4);
    b.background = false;
    b.run(900, 0);
    CHECK(b.pilot.Sum().tries == 0 && b.changes == 0);
    Plant r(150000, 400000);
    r.pilot.Start(true, 4);
    r.run(900, -10);
    CHECK(r.pilot.Sum().tries == 0);
    // A program much faster 5 points lower: the try stays, as the rule's would
    Plant k(150000, 400000);
    k.pilot.Start(true, 2);
    for (uint32_t i = 0; i < 1800 && !k.pilot.Sum().tries_kept; ++i) {
        k.step(0);
        k.best = k.quota < quota::kNormal ? 100000 : 150000;   // steeper under 100%
        k.worst = k.quota < quota::kNormal ? 300000 : 400000;
    }
    CHECK(k.pilot.Sum().tries_kept == 1 && k.quota == 950);
    // Off unless asked for
    Plant o(150000, 400000);
    o.run(900, 0);
    CHECK(o.pilot.Sum().tries == 0 && o.changes == 0 && !o.pilot.Exploring());
}

static void pilot_safety() {
    const auto lowered = [](Plant& d) { return d.confirmed(100, -10); };
    // The signal goes: normal after kLostWindows, and no renewal before that
    Plant a(150000, 400000);
    CHECK(lowered(a));
    a.signal = false;
    for (uint32_t i = 1; i < kLostWindows; ++i) CHECK(a.step(-10) == PilotWhy::NoSignal && a.last.kind == PilotAction::Nothing);
    CHECK(a.step(-10) == PilotWhy::NoSignal && a.last.kind == PilotAction::Normal && a.quota == quota::kNormal);
    // Windows of uneven length, up to five in a row (seen in QEMU): left out
    Plant h(150000, 400000);
    for (uint32_t i = 0; i < 400; ++i) { h.partial = i % 11 < 5; h.step(-10); CHECK(h.lease_end == 0 || h.quota == quota::kNormal || h.t < h.lease_end); }
    CHECK(h.quota <= 500 && h.pilot.Sum().confirmed >= 2);
    // With nothing else for long, back to normal before the lease runs out
    Plant j(150000, 400000);
    CHECK(lowered(j));
    j.partial = true;
    for (uint32_t i = 1; i < kPartialWindows; ++i) CHECK(j.step(-10) == PilotWhy::NoSignal && j.last.kind == PilotAction::Nothing && j.quota < quota::kNormal);
    CHECK(j.step(-10) == PilotWhy::NoSignal && j.last.kind == PilotAction::Normal && j.quota == quota::kNormal);
    // The load changes, or the program stops drawing: what was measured is no use
    Plant b(150000, 400000);
    CHECK(lowered(b));
    b.ready += 4;
    CHECK(b.until(PilotWhy::LoadChanged, 12, 0) && b.quota == quota::kNormal);
    Plant c(150000, 400000);
    CHECK(lowered(c));
    c.worst = 0;
    c.step(0);
    CHECK(c.quota < quota::kNormal);            // one window without frames is not enough
    c.step(0);
    CHECK(c.quota == quota::kNormal && c.pilot.Why() == PilotWhy::LoadChanged);
    // Background work gets nothing done
    Plant e(150000, 400000);
    CHECK(lowered(e));
    e.progress = false;
    CHECK(e.until(PilotWhy::NoProgress, 2, 0) && e.quota == quota::kNormal);
    // Someone else changes the quota, or it lapses
    Plant f(150000, 400000);
    CHECK(lowered(f));
    f.quota = quota::kNormal;
    CHECK(f.step(-10) == PilotWhy::External && f.quota == quota::kNormal);
    // While the signal is good, the lease never runs out
    Plant g(150000, 400000);
    CHECK(lowered(g));
    g.run(60, 0);                               // the last change down proves itself, or is taken back
    const uint32_t kept = g.quota, changes = g.changes;
    g.run(200, 0);
    CHECK(kept < quota::kNormal && g.quota == kept && g.changes == changes);
    // A step over its time budget is no signal
    Pilot p;
    p.Start();
    Record r;
    r.input = Input::Ok; r.quota_permille = 1000; r.frame_us = 100000;
    Proposal late; late.proposed = true; late.delta_pp = -10; late.outcome = Outcome::Dropped;
    CHECK(p.Step(r, late).kind == PilotAction::Nothing && p.Why() == PilotWhy::NoSignal);
}

// Background tasks held back by the quota show up as ready ones (measured with
// 4 vCPU: 10 at 100%, up to 14 below). It is not another load.
static void pilot_own_effect() {
    for (uint32_t cpus = 1; cpus <= 8; ++cpus) {
        Plant d(150000, 400000);
        d.cpus = cpus; d.ready = 10; d.throttled_show = true;
        for (uint32_t i = 0; i < 400; ++i) CHECK(d.step(-10) != PilotWhy::LoadChanged);
        CHECK(d.quota <= 500);
        d.ready += 2 * cpus + kReadyChange;     // and a real one is still seen
        CHECK(d.until(PilotWhy::LoadChanged, 12, 0) && d.quota == quota::kNormal);
    }
}

// Bursts of background load: no endless up and down
static void pilot_bursts() {
    Plant d(150000, 400000);
    for (uint32_t i = 0; i < 60; ++i) { d.ready = i % 2 ? 6 : 12; d.run(30, -10); }
    CHECK(d.pilot.Sum().reverted >= 1 && d.pilot.Sum().reverted <= 10);
}

// ---- GPU or CPU for a model file (#278) -------------------------------------

struct Placed {
    Placement p;
    PlaceInput in;
    PlaceWhy why = PlaceWhy::NoModel;
    bool retry = false;
    Where step() { return p.Choose(in, why, retry); }
};

static PlaceInput place_input(GpuSide gpu, bool cpu_ok, bool worth, bool busy) {
    PlaceInput in;
    in.gpu = gpu; in.cpu_ok = cpu_ok; in.worth = worth; in.busy = busy;
    return in;
}

static void place_auto() {
    // Small: the CPU, however free the GPU
    {
        Placed t;
        t.in = place_input(GpuSide::Ready, true, false, false);
        for (int i = 0; i < 50; ++i) CHECK(t.step() == Where::Cpu && t.why == PlaceWhy::Small);
        CHECK(t.p.Sum().changes == 0 && t.p.Sum().cpu == 50);
    }
    // Worth it and free: the CPU until kToGpuWindows in a row
    {
        Placed t;
        t.in = place_input(GpuSide::Ready, true, true, false);
        for (uint32_t i = 1; i < kToGpuWindows; ++i) CHECK(t.step() == Where::Cpu && t.why == PlaceWhy::Waiting);
        CHECK(t.step() == Where::Gpu && t.why == PlaceWhy::Free);
        CHECK(t.p.Sum().changes == 1 && t.p.Sum().to_gpu == 1);
        // One busy window is not enough to leave; kToCpuWindows are
        t.in.busy = true;
        for (uint32_t i = 1; i < kToCpuWindows; ++i) CHECK(t.step() == Where::Gpu && t.why == PlaceWhy::Free);
        CHECK(t.step() == Where::Cpu && t.why == PlaceWhy::Busy);
        CHECK(t.step() == Where::Cpu && t.why == PlaceWhy::Busy);
        // Back only after kToGpuWindows free ones
        t.in.busy = false;
        for (uint32_t i = 1; i < kToGpuWindows; ++i) CHECK(t.step() == Where::Cpu && t.why == PlaceWhy::Waiting);
        CHECK(t.step() == Where::Gpu);
        CHECK(t.p.Sum().changes == 3 && t.p.Sum().to_gpu == 2 && t.p.Sum().busy == kToCpuWindows + 1);
    }
    // Hysteresis: a GPU busy every other window never makes it switch
    for (int start = 0; start < 2; ++start) {
        Placed t;
        t.in = place_input(GpuSide::Ready, true, true, false);
        for (uint32_t i = 0; i < (start ? kToGpuWindows : 1u); ++i) t.step();
        const Where at = t.p.Current();
        const uint32_t changes = t.p.Sum().changes;
        for (int i = 0; i < 200; ++i) {
            t.in.busy = i % 2 == 0;
            CHECK(t.step() == at);
        }
        CHECK(t.p.Sum().changes == changes);
    }
    // No usable GPU: the CPU, with the GPU's reason
    const GpuSide sides[] = { GpuSide::NoDevice, GpuSide::Loading, GpuSide::NoRoom, GpuSide::Wrong, GpuSide::Failed, GpuSide::Lost };
    const PlaceWhy whys[] = { PlaceWhy::NoDevice, PlaceWhy::Loading, PlaceWhy::NoRoom, PlaceWhy::Wrong, PlaceWhy::Failed, PlaceWhy::Lost };
    for (int k = 0; k < 6; ++k) {
        Placed t;
        t.in = place_input(sides[k], true, true, false);
        for (int i = 0; i < 10; ++i) CHECK(t.step() == Where::Cpu && t.why == whys[k]);
        t.in.cpu_ok = false;            // and too slow for the CPU: not run
        CHECK(t.step() == Where::None && t.why == whys[k]);
    }
    // Too slow for the CPU: nothing until the GPU has been free long enough
    {
        Placed t;
        t.in = place_input(GpuSide::Ready, false, true, false);
        for (uint32_t i = 1; i < kToGpuWindows; ++i) CHECK(t.step() == Where::None && t.why == PlaceWhy::Waiting);
        CHECK(t.step() == Where::Gpu);
        t.in.busy = true;
        t.step();
        CHECK(t.step() == Where::None && t.why == PlaceWhy::Busy);
        CHECK(t.p.Sum().none == kToGpuWindows);
    }
}

static void place_forced() {
    // cpu: even with the GPU free and worth it
    Placed t;
    t.p.SetMode(RunMode::Cpu);
    t.in = place_input(GpuSide::Ready, true, true, false);
    for (int i = 0; i < 20; ++i) CHECK(t.step() == Where::Cpu && t.why == PlaceWhy::Forced);
    t.in.cpu_ok = false;                // too slow: not run, and not moved to the GPU
    CHECK(t.step() == Where::None && t.why == PlaceWhy::CpuTooSlow);
    // gpu: at once, busy or not
    Placed g;
    g.p.SetMode(RunMode::Gpu);
    g.in = place_input(GpuSide::Ready, true, false, true);
    for (int i = 0; i < 20; ++i) CHECK(g.step() == Where::Gpu && g.why == PlaceWhy::Forced);
    // Without a GPU nothing runs: no silent change to the CPU
    g.in.gpu = GpuSide::NoDevice;
    CHECK(g.step() == Where::None && g.why == PlaceWhy::NoDevice);
    g.in.gpu = GpuSide::Ready;
    CHECK(g.step() == Where::Gpu);
    PlaceWhy why;
    CHECK(g.p.Fallback(GpuFail::Error, true, why) == Where::None && why == PlaceWhy::Failed);
    CHECK(g.p.Fallback(GpuFail::Busy, true, why) == Where::None && why == PlaceWhy::Busy);
    // Back to auto: the hysteresis from the start
    g.p.SetMode(RunMode::Auto);
    g.in = place_input(GpuSide::Ready, true, true, false);
    CHECK(g.step() == Where::Cpu && g.why == PlaceWhy::Waiting);
}

static void place_failures() {
    Placed t;
    t.in = place_input(GpuSide::Ready, true, true, false);
    for (uint32_t i = 0; i < kToGpuWindows; ++i) t.step();
    CHECK(t.p.Current() == Where::Gpu);
    // Mid-inference: computed on the CPU at once
    PlaceWhy why;
    CHECK(t.p.Fallback(GpuFail::Error, true, why) == Where::Cpu && why == PlaceWhy::Failed);
    CHECK(t.p.Sum().failures == 1 && t.p.Sum().gpu == 0 && t.p.Sum().cpu == kToGpuWindows);
    // Tried again after kRetryWindows, then twice as long, up to the most
    uint32_t wait = kRetryWindows;
    for (int round = 0; round < 7; ++round) {
        t.in.gpu = GpuSide::Failed;
        uint32_t windows = 0;
        do {
            CHECK(t.step() == Where::Cpu && t.why == PlaceWhy::Failed);
            ++windows;
        } while (!t.retry && windows < 1000);
        CHECK(windows == wait);
        t.in.gpu = GpuSide::Ready;
        for (uint32_t i = 0; i < kToGpuWindows; ++i) t.step();
        CHECK(t.p.Current() == Where::Gpu);
        t.p.Fallback(GpuFail::Error, true, why);
        wait = wait * 2 > kMaxRetryWindows ? kMaxRetryWindows : wait * 2;
    }
    CHECK(t.p.Sum().retries == 7 && t.p.Sum().failures == 8);
    // A reload that fails waits longer again
    t.p.LoadFailed();
    t.in.gpu = GpuSide::Failed;
    uint32_t windows = 0;
    do { t.step(); ++windows; } while (!t.retry && windows < 1000);
    CHECK(windows == kMaxRetryWindows && t.p.Sum().failures == 9);
    // Lost: never again
    Placed l;
    l.in = place_input(GpuSide::Ready, true, true, false);
    for (uint32_t i = 0; i < kToGpuWindows; ++i) l.step();
    CHECK(l.p.Fallback(GpuFail::Lost, true, why) == Where::Cpu && why == PlaceWhy::Lost);
    l.in.gpu = GpuSide::Lost;
    for (int i = 0; i < 2000; ++i) { CHECK(l.step() == Where::Cpu && l.why == PlaceWhy::Lost); CHECK(!l.retry); }
    // Too slow for the CPU and failed: the rule decides
    Placed s;
    s.in = place_input(GpuSide::Ready, false, true, false);
    for (uint32_t i = 0; i < kToGpuWindows; ++i) s.step();
    CHECK(s.p.Fallback(GpuFail::Error, false, why) == Where::None);
    // Late or no lock: busy, and the free windows count again
    Placed b;
    b.in = place_input(GpuSide::Ready, true, true, false);
    for (uint32_t i = 0; i < kToGpuWindows; ++i) b.step();
    CHECK(b.p.Fallback(GpuFail::Busy, true, why) == Where::Cpu && why == PlaceWhy::Busy);
    CHECK(b.p.Sum().failures == 0 && b.p.Sum().busy == 1);
    for (uint32_t i = 1; i < kToGpuWindows; ++i) CHECK(b.step() == Where::Cpu);
    CHECK(b.step() == Where::Gpu);
}

// The engine with a model file run outside it
struct FakeExternal final : ExternalModel {
    cpumodel::Status status = cpumodel::Status::Loading;
    uint32_t calls = 0;
    cpumodel::Status Status() const override { return status; }
    uint32_t Version() const override { return 7; }
    uint8_t Trained() const override { return 0; }
    cpumodel::Decision Infer(const float f[cpumodel::kInputs], Record& out) override {
        ++calls;
        cpumodel::Decision d;
        d.status = cpumodel::Status::Ok;
        d.proposed = true;
        d.delta_pp = f[0] > 50.0f ? -5 : 5;
        out.run = Where::Gpu;
        out.place = PlaceWhy::Free;
        out.wait_us = 1234;
        return d;
    }
};

static void external_model() {
    Run t;
    t.e.LoadModel(td::kWeights, sizeof td::kWeights, td::kInfo);
    FakeExternal x;
    t.e.SetExternal(&x);
    // Loading: neither it nor the built-in model proposes
    Record& r = t.step(kVeryHighFrameUs + 1000);
    CHECK(r.rule.proposed && !r.model.proposed && x.calls == 0);
    CHECK(r.model_status == cpumodel::Status::Loading && r.model_version == 7 && r.run == Where::None);
    CHECK(t.e.ModelStatus() == cpumodel::Status::Loading);
    x.status = cpumodel::Status::Ok;
    t.step(kVeryHighFrameUs + 1000);
    CHECK(x.calls == 1 && t.r.model.proposed && t.r.model.delta_pp == -5 && t.r.run == Where::Gpu &&
          t.r.place == PlaceWhy::Free && t.r.wait_us == 1234 && t.r.model_status == cpumodel::Status::Ok);
    // Not without a usable sample
    Sample old = sample(t.seq + 1, kMiddle);
    t.e.Step(&old, old.end_us + kMaxAgeUs + 1, t.r);
    CHECK(x.calls == 1 && t.r.input == Input::Stale);
    t.seq = old.seq;
    // Back to the built-in model
    t.e.SetExternal(nullptr);
    t.step(kVeryHighFrameUs + 1000);
    CHECK(x.calls == 1 && t.r.model.proposed && t.r.model_status == cpumodel::Status::Ok && t.r.run == Where::None);
}

int main() {
    pilot_gains();
    pilot_no_gain();
    pilot_safety();
    pilot_explores();
    pilot_own_effect();
    pilot_bursts();
    unusable_samples();
    rule_lowers();
    rule_raises();
    rule_settles();
    models();
    activity();
    budget_and_trace();
    place_auto();
    place_forced();
    place_failures();
    external_model();
    std::printf("cpu adaptive: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
