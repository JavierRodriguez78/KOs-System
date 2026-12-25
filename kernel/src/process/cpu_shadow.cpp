// The shadow evaluation (#478). No kernel calls: the host tests
// (telemetry_tests) build this file as it is. kernel/docs/cpu_shadow.md.
#include <process/cpu_shadow.hpp>
#include <process/cpu_learn.hpp>

namespace kos { namespace process { namespace shadow {

namespace {

uint32_t steps_milli(int32_t a, int32_t b) {
    const int32_t d = a > b ? a - b : b - a;
    return (uint32_t)d * 1000u / 5u;          // points to steps of 5, x1000
}

}  // namespace

Score Evaluate(const experience::Entry* e, uint32_t n, const int8_t* labels, const cpumodel::Model& m,
               const Since& since, uint32_t after) {
    Score s;
    s.last_number = after;
    uint64_t rule = 0, model = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const experience::Entry& r = e[i];
        if (r.number > s.last_number) s.last_number = r.number;
        if (r.number <= after || !since.Has(r) || labels[i] == learn::kNoLabel ||
            r.rule_pp == experience::kNoProposal)
            continue;
        float f[cpumodel::kInputs];
        if (learn::Features(r, f) != cpumodel::Status::Ok) continue;
        const cpumodel::Decision d = cpumodel::Infer(m, f);
        if (!d.proposed) continue;
        ++s.scored;
        rule += steps_milli(r.rule_pp, labels[i]);
        model += steps_milli(d.delta_pp, labels[i]);
        if (d.delta_pp == r.rule_pp) ++s.agree;
    }
    if (s.scored) {
        s.rule_err_milli = (uint32_t)(rule / s.scored);
        s.model_err_milli = (uint32_t)(model / s.scored);
    }
    return s;
}

const char* Name(Verdict v) {
    switch (v) {
        case Verdict::None: return "none";
        case Verdict::Waiting: return "waiting";
        case Verdict::Win: return "win";
        case Verdict::Tie: return "tie";
        case Verdict::Loss: return "loss";
    }
    return "?";
}

const char* Name(Why w) {
    switch (w) {
        case Why::None: return "none";
        case Why::Better: return "better";
        case Why::Worse: return "worse";
        case Why::NoGain: return "no-gain";
        case Why::Failed: return "failed";
        case Why::NewWeights: return "new-weights";
    }
    return "?";
}

void Judge::Reset() {
    last_ = Verdict::None;
    wins_ = losses_ = evaluations_ = since_win_ = 0;
}

uint32_t Judge::Need() const {
    uint32_t need = kWins;
    for (uint32_t i = 0; i < gives_ && need < kMaxWins; ++i) need *= 2;
    return need < kMaxWins ? need : kMaxWins;
}

Event Judge::Step(const Score& s, bool in_charge, uint32_t confirmed, uint32_t reverted) {
    // Not gaining for real outweighs any score: the pilot measures the program
    if (in_charge && reverted >= kMaxUnconfirmed && confirmed == 0) {
        last_ = Verdict::Loss;
        ++evaluations_;
        ++losses_;
        wins_ = 0;
        why_ = Why::NoGain;
        return Event::GiveBack;
    }
    if (s.scored < kMinScored) {
        last_ = Verdict::Waiting;              // too little to say: streaks as they were
        return Event::None;
    }
    ++evaluations_;
    if (s.model_err_milli + kTakeMarginMilli <= s.rule_err_milli) {
        last_ = Verdict::Win;
        ++wins_;
        losses_ = 0;
        since_win_ = 0;
    } else if (s.model_err_milli > s.rule_err_milli) {
        last_ = Verdict::Loss;
        ++losses_;
        wins_ = 0;
        ++since_win_;
    } else {
        // Inside the margin: no win to count, no loss either
        last_ = Verdict::Tie;
        wins_ = 0;
        losses_ = 0;
        ++since_win_;
    }
    if (!in_charge && wins_ >= Need()) { why_ = Why::Better; return Event::TakeControl; }
    if (in_charge && losses_ >= kLosses) { why_ = Why::Worse; return Event::GiveBack; }
    return Event::None;
}

void Judge::Changed(bool to_model, Why why) {
    why_ = why;
    wins_ = losses_ = 0;
    if (to_model) ++takes_;
    else if (why != Why::NewWeights) ++gives_;      // new weights are no flapping
}

bool Judge::RetrainDue(bool in_charge) const {
    return !in_charge && (last_ == Verdict::Loss || since_win_ >= kRetrainEvaluations);
}

}}}  // namespace kos::process::shadow
