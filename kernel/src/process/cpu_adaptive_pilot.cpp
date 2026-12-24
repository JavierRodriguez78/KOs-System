// The adaptive CPU service's active mode (#83). No kernel calls: the host
// tests (telemetry_tests) build this file as it is.
#include <process/cpu_adaptive_pilot.hpp>

namespace kos { namespace process { namespace adaptive {

void Pilot::Hold() {
    hold_ = next_hold_;
    next_hold_ = next_hold_ * 2 > kMaxHoldWindows ? kMaxHoldWindows : next_hold_ * 2;
    steady_ = 0;
    proven_ = false;
}

// xorshift32: no more is needed to pick when to try
uint32_t Pilot::Random() {
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return rng_;
}

// A try of its own (#475): ±5 points around what the rule leaves, only when
// nothing else is going on, the program in use is drawing, there is background
// work for the quota to hold back, and the rule wants no change. It goes
// through the pilot as a wish, like the rule's.
void Pilot::Explore(bool drawing, bool background) {
    if (since_try_ < kExploreGap) ++since_try_;
    if (trying_ && !wish_) trying_ = false;           // forgotten before it was made
    if (!explore_ || wish_ || returning_ || trial_ || !drawing || !background || since_try_ < kExploreGap) return;
    const bool reduced = expected_ < quota::kNormal;
    const bool down = expected_ >= floor_ + kExploreStep * 10 && !hold_;
    if (!down && !reduced) return;
    if (Random() % 1000 >= kExplorePermille) return;
    wish_ = down && (!reduced || Random() % 2) ? -kExploreStep : kExploreStep;
    wish_age_ = 0;
    trying_ = true;
    since_try_ = 0;
}

// The normal policy at once, and everything measured forgotten
PilotAction Pilot::ToNormal(PilotWhy why) {
    why_ = why;
    // A try that did not pay is no reason to hold the rule back
    if (expected_ < quota::kNormal) { ++totals_.reverted; if (!try_) Hold(); }
    trying_ = try_ = false;
    expected_ = anchor_quota_ = quota::kNormal;
    floor_ = quota::kMin;
    now_ = Measure{};
    trial_ = trial_measures_ = stalled_ = flips_ = lost_ = 0;
    skip_ = 1;
    wish_ = 0;
    returning_ = false;
    reanchor_ = true;
    PilotAction a;
    a.kind = PilotAction::Normal;
    return a;
}

// No gain: the last quota known to be good. From 100% that is at once; else
// in steps, as the control allows them.
PilotAction Pilot::TakeBack() {
    if (anchor_quota_ >= quota::kNormal) return ToNormal(PilotWhy::Unconfirmed);
    ++totals_.reverted;
    if (!try_) Hold();
    try_ = false;
    returning_ = true;
    trial_ = trial_measures_ = 0;
    wish_ = 0;
    why_ = PilotWhy::Unconfirmed;
    return Keep();
}

PilotAction Pilot::Keep() const {
    PilotAction a;
    if (expected_ < quota::kNormal) a.kind = PilotAction::Renew;
    return a;
}

// A reduced quota turns background tasks that were running into ready ones, up
// to one per CPU, and a sample may or may not catch them: that is the pilot's
// own effect, not another load.
bool Pilot::SameLoad(const Measure& m, uint32_t cpus) const {
    const uint32_t margin = kReadyChange + (expected_ < quota::kNormal ? cpus : 0);
    const uint32_t a = anchor_.ready, b = m.ready;      // both over kMeasureWindows
    return (a > b ? a - b : b - a) < margin * kMeasureWindows;
}

PilotAction Pilot::Step(const Record& r, const Proposal& p) {
    const bool reduced = expected_ < quota::kNormal;
    if (hold_) --hold_;

    if (r.input != Input::Ok || !p.proposed || p.outcome == Outcome::Dropped) {
        why_ = PilotWhy::NoSignal;
        // A window cut short or long by a busy computer: left out, no more
        const bool partial = r.input == Input::Incomplete;
        if (!partial) now_ = Measure{};
        // Not renewed meanwhile: the lease is the second safety net
        if (reduced && ++lost_ >= (partial ? kPartialWindows : kLostWindows)) return ToNormal(PilotWhy::NoSignal);
        return PilotAction{};
    }
    lost_ = 0;
    if (r.quota_permille != (int32_t)expected_) return ToNormal(PilotWhy::External);

    // Background work that runs and gets nothing done
    stalled_ = reduced && r.background_permille >= kMinBackground && r.background_units == 0 ? stalled_ + 1 : 0;
    if (stalled_ >= 2) return ToNormal(PilotWhy::NoProgress);

    if (p.delta_pp) { wish_ = p.delta_pp; wish_age_ = 0; trying_ = false; }
    else if (wish_ && ++wish_age_ >= kWishWindows) wish_ = 0;

    // A program starts or stops drawing: two windows, not one lost frame
    const bool drawing = r.frame_us != telemetry::kNone;
    Explore(drawing && drawing == drawing_,
            r.background_permille != telemetry::kNone && r.background_permille >= kMinBackground);
    if (drawing != drawing_) {
        now_ = Measure{};
        if (++flips_ < 2) { why_ = PilotWhy::Measuring; return Keep(); }
        drawing_ = drawing;
        flips_ = 0;
        reanchor_ = true;
        if (reduced) return ToNormal(PilotWhy::LoadChanged);
    }
    flips_ = 0;

    if (returning_) {
        if (expected_ >= anchor_quota_) {
            returning_ = false;
            reanchor_ = true;
            now_ = Measure{};
            skip_ = 1;
        } else {
            why_ = PilotWhy::Returning;
            PilotAction a;
            a.kind = PilotAction::Change;
            a.delta_pp = anchor_quota_ - expected_ >= 100 ? 10 : 5;
            return a;
        }
    }

    // The window in which the quota changed has some of each
    if (skip_) { --skip_; why_ = PilotWhy::Measuring; return Keep(); }
    ++now_.n;
    now_.frame += drawing ? r.frame_us : 0;
    now_.units += r.background_units;
    now_.ready += r.ready_tasks;
    if (reduced && proven_ && trial_ == 0 && ++steady_ >= kSteadyWindows) next_hold_ = kHoldWindows;
    if (now_.n < kMeasureWindows) { why_ = PilotWhy::Measuring; return Keep(); }

    const Measure m = now_;
    now_ = Measure{};
    why_ = PilotWhy::Holding;
    if (!reanchor_ && !SameLoad(m, r.cpus)) {
        if (reduced) return ToNormal(PilotWhy::LoadChanged);
        reanchor_ = true;
    }
    if (!reduced) normal_units_ = m.units;
    else if (m.units * 100 < normal_units_ * kMinProgressPercent) {
        // One step back up, and not below that again with this load
        floor_ = expected_ + 50;
        why_ = PilotWhy::NoProgress;
        PilotAction a;
        a.kind = PilotAction::Change;
        a.delta_pp = 5;
        return a;
    }

    if (reanchor_ || !reduced) {
        anchor_ = m;
        anchor_quota_ = expected_;
        reanchor_ = false;
        trial_ = trial_measures_ = 0;
    } else if (trial_) {
        if (m.frame * 100 <= anchor_.frame * (100 - kMinGainPercent)) {
            ++totals_.confirmed;
            if (try_) ++totals_.tries_kept;
            try_ = false;
            proven_ = true;
            why_ = PilotWhy::Confirmed;
            anchor_ = m;
            anchor_quota_ = expected_;
            trial_ = trial_measures_ = steady_ = 0;
        } else if (trial_ >= kMaxTrial || ++trial_measures_ >= (try_ ? 1u : kTrialMeasures)) {
            // A try lasts one measurement: then the rule decides again
            return TakeBack();
        }
    }

    const int32_t delta = wish_;
    const bool down = delta < 0 && drawing && expected_ > floor_;
    if (down && hold_) { why_ = PilotWhy::Waiting; return Keep(); }
    if (!down && !(delta > 0 && reduced)) return Keep();
    PilotAction a;
    a.kind = PilotAction::Change;
    a.delta_pp = down && expected_ < floor_ + 100 ? -5 : delta;
    return a;
}

void Pilot::Done(const PilotAction& a, bool accepted, uint32_t quota) {
    tried_ = false;
    if (a.kind != PilotAction::Change) return;
    // Too soon after the last change: it asks again after the next measurement
    if (!accepted) { ++totals_.refused; why_ = PilotWhy::Refused; return; }
    expected_ = quota;
    now_ = Measure{};
    skip_ = 1;
    wish_ = 0;
    tried_ = trying_ && !returning_;
    trying_ = false;
    if (tried_) { ++totals_.tries; since_try_ = 0; }
    if (a.delta_pp < 0) {
        ++totals_.lowered;
        // A try on top of a trial is judged as the trial is
        if (tried_ && !trial_) try_ = true;
        ++trial_;
        trial_measures_ = 0;
        why_ = PilotWhy::Lowered;
        return;
    }
    ++totals_.raised;
    if (returning_) return;
    // Raised by choice: what it gives up is not measured, and it does not
    // come back down at once
    if (why_ != PilotWhy::NoProgress) why_ = PilotWhy::Raised;
    steady_ = 0;
    if (hold_ < kHoldWindows) hold_ = kHoldWindows;
    // In the middle of a trial its gain still has to show
    if (trial_ && expected_ < anchor_quota_) return;
    trial_ = trial_measures_ = 0;
    reanchor_ = true;
}

const char* Name(PilotWhy v) {
    switch (v) {
        case PilotWhy::Off: return "off";
        case PilotWhy::Measuring: return "measuring";
        case PilotWhy::Holding: return "holding";
        case PilotWhy::Lowered: return "lowered";
        case PilotWhy::Raised: return "raised";
        case PilotWhy::Confirmed: return "confirmed";
        case PilotWhy::Waiting: return "waiting";
        case PilotWhy::Returning: return "returning";
        case PilotWhy::Unconfirmed: return "unconfirmed";
        case PilotWhy::NoSignal: return "no-signal";
        case PilotWhy::LoadChanged: return "load-changed";
        case PilotWhy::NoProgress: return "no-progress";
        case PilotWhy::External: return "external";
        case PilotWhy::Refused: return "refused";
    }
    return "?";
}

}}}  // namespace kos::process::adaptive
