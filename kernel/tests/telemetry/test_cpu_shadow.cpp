// Host tests of the shadow evaluation (#478), on made-up data:
//   cmake --build <build> --target telemetry_tests
#include <process/cpu_shadow.hpp>
#include <process/cpu_learn.hpp>
#include <process/cpu_model_testdata.hpp>
#include <cstdio>
#include <vector>

using namespace kos::process;
using namespace kos::process::shadow;
using experience::Entry;

static int g_checks = 0, g_failed = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failed; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// A model that proposes `pp` whatever its inputs: no weights, one bias
static cpumodel::Model constant(int32_t pp) {
    cpumodel::Model m;
    CHECK(cpumodel::Load(cpumodel::testdata::kWeights, sizeof cpumodel::testdata::kWeights,
                         cpumodel::testdata::kInfo, m) == cpumodel::Status::Ok);
    for (auto& row : m.w2) for (float& w : row) w = 0.0f;
    for (uint32_t o = 0; o < cpumodel::kOutputs; ++o) m.b2[o] = cpumodel::kDeltaPp[o] == pp ? 1.0f : 0.0f;
    return m;
}

static Entry record(uint32_t number, uint32_t boot, uint32_t seq, int8_t rule) {
    Entry e;
    e.number = number;
    e.boot = boot;
    e.seq = seq;
    e.cpus = 1;
    e.charge = experience::Charge::Rule;
    e.rule_pp = rule;
    e.model_pp = 0;
    e.cpu_permille = 900;
    e.background_permille = 400;
    e.quota_permille = 1000;
    e.ready_tasks = 2;
    e.frame_us = 30000;
    e.ram_free_kib = 100000;
    e.ram_total_kib = 500000;
    e.frames = 30;
    return e;
}

static void evaluate() {
    std::vector<Entry> e;
    std::vector<int8_t> labels;
    for (uint32_t i = 0; i < 400; ++i) {
        // boot 3 until seq 100 of boot 4, then the weights' records
        const uint32_t boot = i < 200 ? 3 : 4;
        e.push_back(record(1000 + i, boot, i % 200, 0));
        labels.push_back(-5);
    }
    labels[300] = learn::kNoLabel;                       // not scored
    e[301].rule_pp = experience::kNoProposal;            // not scored
    e[302].frame_us = experience::kNone;                 // no inputs: not scored... or scored without a frame
    const cpumodel::Model m = constant(-5);
    const Since since{4, 100};
    Score s = Evaluate(e.data(), (uint32_t)e.size(), labels.data(), m, since, 0);
    CHECK(s.last_number == 1399);
    CHECK(s.scored >= 97 && s.scored <= 98);             // records 300..399 but two or three
    CHECK(s.rule_err_milli == 1000 && s.model_err_milli == 0 && s.agree == 0);
    // After the last one: nothing new
    Score again = Evaluate(e.data(), (uint32_t)e.size(), labels.data(), m, since, s.last_number);
    CHECK(again.scored == 0 && again.last_number == 1399);
    // The rule right, the model 10 points off
    const cpumodel::Model far = constant(5);
    Score w = Evaluate(e.data(), (uint32_t)e.size(), labels.data(), far, Since{0, 0}, 0);
    CHECK(w.scored >= 397 && w.rule_err_milli == 1000 && w.model_err_milli == 2000);
    const cpumodel::Model same = constant(0);
    Score a = Evaluate(e.data(), (uint32_t)e.size(), labels.data(), same, Since{0, 0}, 0);
    CHECK(a.agree == a.scored && a.rule_err_milli == a.model_err_milli);
}

static Score score(uint32_t rule, uint32_t model, uint32_t n = 300) {
    Score s;
    s.scored = n;
    s.rule_err_milli = rule;
    s.model_err_milli = model;
    return s;
}

// The evaluations a caller makes, handing the quota over and back on events
struct Run {
    Judge j;
    bool in_charge = false;
    uint32_t changes = 0;
    Event step(const Score& s, uint32_t confirmed = 1, uint32_t reverted = 0) {
        const Event ev = j.Step(s, in_charge, confirmed, reverted);
        if (ev == Event::TakeControl) { in_charge = true; j.Changed(true, j.LastWhy()); ++changes; }
        if (ev == Event::GiveBack) { in_charge = false; j.Changed(false, j.LastWhy()); ++changes; }
        return ev;
    }
};

static void judge() {
    // Worse, or even, never takes the quota
    {
        Run r;
        for (int i = 0; i < 500; ++i) r.step(score(600, 700 + (i % 3) * 50));
        CHECK(!r.in_charge && r.changes == 0 && r.j.Last() == Verdict::Loss);
        for (int i = 0; i < 500; ++i) r.step(score(600, 600 - (i % 2) * 99));        // inside the margin
        CHECK(!r.in_charge && r.changes == 0 && r.j.Last() == Verdict::Tie);
    }
    // Clearly better: after kWins evaluations, not before
    {
        Run r;
        for (uint32_t i = 0; i + 1 < kWins; ++i) CHECK(r.step(score(800, 400)) == Event::None);
        CHECK(r.step(score(800, 400)) == Event::TakeControl && r.in_charge && r.j.LastWhy() == Why::Better);
        // Still better in charge: keeps it
        for (int i = 0; i < 50; ++i) CHECK(r.step(score(800, 400)) == Event::None);
        // Worse: one loss is not enough, kLosses are
        CHECK(r.step(score(500, 700)) == Event::None && r.in_charge);
        CHECK(r.step(score(500, 700)) == Event::GiveBack && !r.in_charge && r.j.LastWhy() == Why::Worse);
        // Again: it needs twice as many wins
        CHECK(r.j.Need() == 2 * kWins);
        for (uint32_t i = 0; i + 1 < 2 * kWins; ++i) CHECK(r.step(score(800, 400)) == Event::None);
        CHECK(r.step(score(800, 400)) == Event::TakeControl);
    }
    // A tie breaks a streak of wins
    {
        Run r;
        r.step(score(800, 400));
        r.step(score(800, 400));
        r.step(score(800, 750));
        CHECK(r.j.Wins() == 0 && !r.in_charge);
    }
    // Too few records: no verdict, streaks kept
    {
        Run r;
        r.step(score(800, 400));
        r.step(score(800, 400));
        CHECK(r.step(score(0, 0, kMinScored - 1)) == Event::None && r.j.Last() == Verdict::Waiting && r.j.Wins() == 2);
        CHECK(r.step(score(800, 400)) == Event::TakeControl);
        // In charge: changes taken back and no gain kept, whatever the score
        CHECK(r.step(score(800, 400), 0, kMaxUnconfirmed) == Event::GiveBack && r.j.LastWhy() == Why::NoGain);
        // A change taken back with a gain kept is the pilot's normal work
        CHECK(r.step(score(800, 400), 1, kMaxUnconfirmed) == Event::None);
    }
    // No flapping: scores around the margin, at random
    {
        Run r;
        uint32_t x = 478;
        const int n = 2000;
        for (int i = 0; i < n; ++i) {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            const uint32_t model = 400 + x % 300;            // the rule at 600: wins, ties and losses
            r.step(score(600, model));
        }
        // Take k needs kWins * 2^(k-1) wins (up to kMaxWins): with n evaluations, few changes
        uint32_t bound = 0, used = 0;
        for (uint32_t k = 0; used <= (uint32_t)n; ++k) {
            uint32_t need = kWins;
            for (uint32_t i = 0; i < k && need < kMaxWins; ++i) need *= 2;
            used += (need < kMaxWins ? need : kMaxWins) + kLosses;
            bound += 2;
        }
        std::printf("cpu shadow: %u changes of control in %d evaluations at the margin (bound %u)\n", r.changes, n, bound);
        CHECK(r.changes <= bound);
        CHECK(r.j.Need() == kMaxWins || r.changes < 10);
    }
    // New weights: streaks from zero, the giving back kept
    {
        Run r;
        r.step(score(800, 400)); r.step(score(800, 400)); r.step(score(800, 400));
        r.step(score(500, 700)); r.step(score(500, 700));
        CHECK(r.j.Gives() == 1 && r.j.Takes() == 1);
        r.step(score(800, 400));
        r.j.Reset();
        CHECK(r.j.Wins() == 0 && r.j.Need() == 2 * kWins && r.j.Last() == Verdict::None);
        r.j.Changed(false, Why::NewWeights);
        CHECK(r.j.Gives() == 1);
    }
    // When a new candidate is due
    {
        Run r;
        CHECK(!r.j.RetrainDue(false));
        r.step(score(500, 700));
        CHECK(r.j.RetrainDue(false) && !r.j.RetrainDue(true));
        Run t;
        for (uint32_t i = 0; i < kRetrainEvaluations; ++i) t.step(score(600, 550));   // ties
        CHECK(t.j.RetrainDue(false));
        Run w;
        w.step(score(800, 400));
        CHECK(!w.j.RetrainDue(false));
    }
}

int main() {
    evaluate();
    judge();
    std::printf("cpu shadow: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
