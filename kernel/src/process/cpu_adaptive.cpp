// The adaptive CPU service's decisions (#82). No kernel calls: the host
// tests (telemetry_tests) build this file as it is.
#include <process/cpu_adaptive.hpp>

namespace kos { namespace process { namespace adaptive {

namespace {

// A change that the quota's bounds would leave at nothing is rejected
void settle_outcome(Proposal& p, int32_t quota_permille) {
    if (!p.proposed || p.delta_pp == 0) return;
    const bool no_room = p.delta_pp < 0 ? quota_permille <= (int32_t)quota::kMin
                                        : quota_permille >= (int32_t)quota::kMax;
    p.outcome = no_room ? Outcome::Rejected : Outcome::Observed;
}

void count(Tally& t, const Proposal& p) {
    if (!p.proposed) return;
    if (p.outcome == Outcome::Dropped) ++t.dropped;
    else if (p.outcome == Outcome::Rejected) ++t.rejected;
    else if (p.delta_pp < 0) ++t.lower;
    else if (p.delta_pp > 0) ++t.raise;
    else ++t.keep;
}

}  // namespace

int32_t Rule::Step(const telemetry::Sample& s, Why& why) {
    // Whoever changed the quota, the windows before say nothing about it
    if (last_quota >= 0 && s.quota_permille != last_quota) {
        high = low = 0;
        settle = kSettleWindows;
    }
    last_quota = s.quota_permille;

    // No program drawing in the active window: nobody is waiting
    const bool drawing = s.frame_us != telemetry::kNone;
    const bool slow = drawing && s.frame_us >= kHighFrameUs;
    const bool calm = !drawing || s.frame_us <= kLowFrameUs;
    high = slow ? high + 1 : 0;
    low = calm ? low + 1 : 0;

    if (settle) { --settle; why = Why::Settling; return 0; }

    const int32_t quota = s.quota_permille;
    const int32_t floor = (int32_t)quota::kMin, normal = (int32_t)quota::kNormal;
    int32_t delta = 0;
    if (quota < normal && s.background_ticks >= kProgressTicks && s.background_units == 0) {
        why = Why::Progress;
        delta = 5;
    } else if (high >= kHighWindows) {
        if (s.background_permille < kMinBackground) why = Why::NotBackground;
        else if (quota <= floor) why = Why::Floor;
        else {
            why = Why::Slow;
            delta = s.frame_us >= kVeryHighFrameUs && quota - 100 >= floor ? -10 : -5;
        }
    } else if (low >= kLowWindows) {
        if (quota >= normal) why = Why::Normal;
        else { why = Why::Calm; delta = 5; }
    } else {
        why = Why::Hold;
    }
    if (delta) { high = low = 0; settle = kSettleWindows; }
    return delta;
}

cpumodel::Status Engine::LoadModel(const uint8_t* bytes, uint32_t size, const cpumodel::ModelInfo& info) {
    model_status_ = cpumodel::Load(bytes, size, info, model_);
    return model_status_;
}

void Engine::ClearModel() {
    model_.valid = false;
    model_status_ = cpumodel::Status::NoModel;
}

void Engine::Step(const telemetry::Sample* s, uint64_t now_us, Record& out) {
    out = Record{};
    ++totals_.steps;
    out.model_status = ModelStatus();
    if (external_) {
        out.model_version = external_->Version();
        out.model_trained = external_->Trained();
    } else if (model_.valid) {
        out.model_version = model_.info.model_version;
        out.model_trained = model_.info.trained;
    }

    float features[cpumodel::kInputs];
    if (s && s->seq) {
        out.seq = s->seq;
        const uint64_t age = now_us >= s->end_us ? now_us - s->end_us : ~(uint64_t)0;
        const uint64_t age_ms = age / 1000u;
        out.age_ms = age_ms > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)age_ms;
        out.cpus = (uint8_t)s->cpus;
        out.cpu_permille = s->cpu_permille;
        out.ready_tasks = s->ready_tasks;
        out.input_events = s->input_events;
        out.input_p95_us = s->input_p95_us;
        out.frames = s->frames;
        out.frame_us = s->frame_us;
        out.ram_free_kib = s->ram_free_kib;
        out.ram_total_kib = s->ram_total_kib;
        out.background_permille = s->background_permille;
        out.background_units = s->background_units;
        out.quota_permille = s->quota_permille;
        if (age > kMaxAgeUs || s->seq == last_seq_) out.input = Input::Stale;
        else if (cpumodel::Features(*s, features) != cpumodel::Status::Ok) out.input = Input::Incomplete;
        else out.input = Input::Ok;
    }

    if (out.input != Input::Ok) {              // no signal, no recommendation
        if (out.input == Input::Incomplete) ++totals_.incomplete; else ++totals_.stale;
        rule_.Reset();
        if (out.seq) last_seq_ = out.seq;
        return;
    }
    // Windows missed in between: "consecutive" starts again
    if (last_seq_ && s->seq != last_seq_ + 1) rule_.Reset();
    last_seq_ = s->seq;

    out.rule.proposed = true;
    out.rule.delta_pp = rule_.Step(*s, out.why);
    settle_outcome(out.rule, s->quota_permille);

    const bool external = external_ && external_->Status() == cpumodel::Status::Ok;
    if (external || (!external_ && model_.valid)) {
        const cpumodel::Decision d = external ? external_->Infer(features, out) : cpumodel::Infer(model_, features);
        out.model_status = d.status;
        out.model.proposed = d.proposed;
        out.model.delta_pp = d.delta_pp;
        settle_outcome(out.model, s->quota_permille);
    }
}

bool Engine::Charge(Record& r, uint32_t cost_us) {
    r.cost_us = cost_us;
    totals_.cost_us += cost_us;
    if (cost_us > totals_.max_cost_us) totals_.max_cost_us = cost_us;
    const bool over = cost_us > kStepBudgetUs;
    if (over) {
        ++totals_.over_budget;
        ++over_run_;
        if (r.rule.proposed) r.rule.outcome = Outcome::Dropped;
        if (r.model.proposed) r.model.outcome = Outcome::Dropped;
    } else {
        over_run_ = 0;
    }
    count(totals_.rule, r.rule);
    count(totals_.model, r.model);
    if (!over && r.rule.proposed && r.model.proposed) {
        ++totals_.both;
        if (r.rule.delta_pp == r.model.delta_pp) ++totals_.agree;
    }
    return over_run_ < kMaxOverBudget;
}

uint32_t Trace::Copy(Record* out, uint32_t max) const {
    const uint32_t have = next_ < kTraceSize ? next_ : kTraceSize;
    const uint32_t n = max < have ? max : have;
    for (uint32_t i = 0; i < n; ++i) out[i] = records_[(next_ - n + i) % kTraceSize];
    return n;
}

const char* Name(Input v) {
    switch (v) {
        case Input::Ok: return "ok";
        case Input::None: return "none";
        case Input::Stale: return "stale";
        case Input::Incomplete: return "incomplete";
    }
    return "?";
}

const char* Name(Why v) {
    switch (v) {
        case Why::NoSignal: return "no-signal";
        case Why::Hold: return "hold";
        case Why::Settling: return "settling";
        case Why::Slow: return "slow";
        case Why::Calm: return "calm";
        case Why::Progress: return "progress";
        case Why::Floor: return "floor";
        case Why::NotBackground: return "not-background";
        case Why::Normal: return "normal";
    }
    return "?";
}

const char* Name(Outcome v) {
    switch (v) {
        case Outcome::None: return "none";
        case Outcome::Observed: return "observed";
        case Outcome::Applied: return "applied";
        case Outcome::Rejected: return "rejected";
        case Outcome::Dropped: return "dropped";
    }
    return "?";
}

const char* Name(cpumodel::Status v) {
    using S = cpumodel::Status;
    switch (v) {
        case S::Ok: return "ok";
        case S::NoModel: return "no-model";
        case S::BadSize: return "bad-size";
        case S::BadVersion: return "bad-version";
        case S::NotFinite: return "not-finite";
        case S::BadNormalization: return "bad-normalization";
        case S::IncompleteInput: return "incomplete-input";
        case S::NotFiniteInput: return "not-finite-input";
        case S::NotFiniteOutput: return "not-finite-output";
        case S::Truncated: return "truncated";
        case S::ReadError: return "read-error";
        case S::BadMagic: return "bad-magic";
        case S::BadType: return "bad-type";
        case S::BadShape: return "bad-shape";
        case S::TooLarge: return "too-large";
        case S::BadChecksum: return "bad-checksum";
        case S::NoMemory: return "no-memory";
        case S::Loading: return "loading";
        case S::NotRun: return "not-run";
    }
    return "?";
}

}}}  // namespace kos::process::adaptive
