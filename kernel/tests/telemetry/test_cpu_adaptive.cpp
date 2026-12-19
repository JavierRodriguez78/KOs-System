// Host tests of the adaptive CPU service's decisions (#82):
//   cmake --build <build> --target telemetry_tests
#include <process/cpu_adaptive.hpp>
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

int main() {
    unusable_samples();
    rule_lowers();
    rule_raises();
    rule_settles();
    models();
    activity();
    budget_and_trace();
    std::printf("cpu adaptive: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
