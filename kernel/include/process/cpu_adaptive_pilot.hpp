// The adaptive CPU service's active mode (#83, kernel/docs/cpu_adaptive.md):
// given what the rule or the model proposes, when to really change the
// background quota, and when to take it back. While the model learns (#475),
// it also tries, now and then, a change of its own around the rule's choice.
//
// Plain C++ with no kernel calls, like the engine: the host tests build it as
// it is. It only decides; the service's thread asks the quota's control.
#ifndef KOS_PROCESS_CPU_ADAPTIVE_PILOT_HPP
#define KOS_PROCESS_CPU_ADAPTIVE_PILOT_HPP

#include <process/cpu_adaptive.hpp>

namespace kos { namespace process { namespace adaptive {

// Decided before measuring (#83). A window is a telemetry sample, one second.
constexpr uint32_t kMeasureWindows = 5;      // averaged for each measurement
constexpr uint32_t kMaxTrial = 6;            // changes down before the gain must show
constexpr uint32_t kTrialMeasures = 3;       // and measurements without another change
constexpr uint32_t kMinGainPercent = 10;     // frame time gained, to keep a lower quota
constexpr uint32_t kMinProgressPercent = 25; // of the background work done at 100%
constexpr uint32_t kLostWindows = 3;         // without a proposal: back to normal
constexpr uint32_t kPartialWindows = 7;      // the same for windows of uneven length, which still arrive:
                                             // less than the 10 s lease, not renewed meanwhile
constexpr uint32_t kReadyChange = 2;         // ready tasks, on average: the load is another one. One more
                                             // per CPU under a reduced quota, see SameLoad()
constexpr uint32_t kWishWindows = 6;         // how long a proposal is remembered
constexpr uint32_t kHoldWindows = 30;        // no lowering after taking a change back...
constexpr uint32_t kMaxHoldWindows = 480;    // ...doubled each time, up to this
constexpr uint32_t kSteadyWindows = 60;      // this long after a confirmed gain: the hold starts again at 30

// Exploration (#475, kernel/docs/cpu_learning_signal.md), decided before measuring
constexpr int32_t kExploreStep = 5;          // percentage points, never more
constexpr uint32_t kExploreGap = 30;         // windows between tries, at least
constexpr uint32_t kExplorePermille = 100;   // chance of a try at each window it is allowed

enum class PilotWhy : uint8_t {
    Off,           // only observing
    Measuring,     // collecting windows at the quota in force
    Holding,       // nothing to change
    Lowered, Raised,
    Confirmed,     // the lower quota made the program faster: kept
    Waiting,       // a change was taken back: no lowering for a while
    Returning,     // on its way back to the last confirmed quota
    Unconfirmed,   // no gain: taken back
    NoSignal,      // no usable sample or proposal
    LoadChanged,   // what was measured no longer applies
    NoProgress,    // background work was held back too much
    External,      // the quota is not the one it set: it lapsed, or someone changed it
    Refused,       // the quota's control said no
};

struct PilotAction {
    enum Kind : uint8_t { Nothing, Renew, Change, Normal } kind = Nothing;
    int32_t delta_pp = 0;          // Change
};

struct PilotTotals {
    uint32_t lowered = 0, raised = 0, confirmed = 0, reverted = 0, refused = 0;
    uint32_t tries = 0, tries_kept = 0;     // exploration: changes tried, and lowerings that stayed
};

class Pilot {
public:
    // explore: try changes of its own (#475); seed: of their randomness, not 0
    void Start(bool explore = false, uint32_t seed = 1) {
        *this = Pilot{};
        why_ = PilotWhy::Measuring;
        explore_ = explore;
        rng_ = seed ? seed : 1;
    }
    // One step of the engine, and the proposal of whoever is in charge
    PilotAction Step(const Record& r, const Proposal& p);
    // Whether the control did it, and the quota it left (permille)
    void Done(const PilotAction& a, bool accepted, uint32_t quota);
    PilotWhy Why() const { return why_; }
    // Whether the change of the last Done() was a try of its own
    bool Tried() const { return tried_; }
    bool Exploring() const { return explore_; }
    const PilotTotals& Sum() const { return totals_; }

private:
    struct Measure {
        uint32_t n = 0;
        uint64_t frame = 0, units = 0;        // sums over n windows
        uint32_t ready = 0;
    };
    PilotAction ToNormal(PilotWhy why);
    PilotAction TakeBack();
    PilotAction Keep() const;
    void Hold();
    bool SameLoad(const Measure& m, uint32_t cpus) const;
    void Explore(bool drawing, bool background);
    uint32_t Random();

    PilotWhy why_ = PilotWhy::Off;
    uint32_t expected_ = quota::kNormal;     // the quota it believes is in force
    Measure now_, anchor_;                   // anchor_: at the last quota known to be good
    uint32_t anchor_quota_ = quota::kNormal;
    uint32_t floor_ = quota::kMin;           // lower than this, background work got too little
    uint64_t normal_units_ = 0;              // background work at 100%, over a measurement
    uint32_t trial_ = 0, trial_measures_ = 0;
    uint32_t skip_ = 0, lost_ = 0, stalled_ = 0, flips_ = 0;
    uint32_t hold_ = 0, next_hold_ = kHoldWindows, steady_ = 0;
    int32_t wish_ = 0;
    uint32_t wish_age_ = 0;
    bool drawing_ = false, returning_ = false, reanchor_ = true;
    bool proven_ = false;                    // a gain confirmed since the last change taken back
    bool explore_ = false;
    uint32_t rng_ = 1, since_try_ = 0;
    bool trying_ = false;                    // wish_ is a try, not yet made
    bool try_ = false;                       // the lowering on trial is a try
    bool tried_ = false;
    PilotTotals totals_;
};

const char* Name(PilotWhy v);

}}}  // namespace kos::process::adaptive

#endif
