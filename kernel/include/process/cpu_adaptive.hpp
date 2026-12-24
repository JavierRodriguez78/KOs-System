// The adaptive CPU service's decisions (#82, kernel/docs/cpu_adaptive.md):
// from each telemetry sample, what a fixed rule and the model (#79) would do
// with the background CPU quota, and a bounded trace of it.
//
// Plain C++ with fixed buffers and no kernel calls: the host tests build it
// as it is. Nothing here can change the quota: the active mode (#83) decides in
// cpu_adaptive_pilot.cpp, and the thread is in cpu_adaptive_service.cpp.
#ifndef KOS_PROCESS_CPU_ADAPTIVE_HPP
#define KOS_PROCESS_CPU_ADAPTIVE_HPP

#include <process/cpu_model.hpp>
#include <process/cpu_model_place.hpp>
#include <process/cpu_quota.hpp>
#include <process/cpu_telemetry.hpp>

namespace kos { namespace process { namespace adaptive {

using kos::common::uint8_t;
using kos::common::uint32_t;
using kos::common::int32_t;
using kos::common::uint64_t;

// ---- Bounds --------------------------------------------------------------------
constexpr uint32_t kMaxAgeUs = 1500000;      // an older sample says nothing about now
constexpr uint32_t kStepBudgetUs = 2000;     // the most one step may take
constexpr uint32_t kMaxOverBudget = 5;       // consecutive steps over it: the service stops
constexpr uint32_t kTraceSize = 64;          // records kept; the oldest are overwritten

// ---- The rule's thresholds, chosen from the training scenarios (#81) --------------
constexpr uint32_t kHighFrameUs = 40000;     // frame time at or above: too slow
constexpr uint32_t kVeryHighFrameUs = 100000;  // at or above: the larger step
constexpr uint32_t kLowFrameUs = 20000;      // at or below (or nothing drawing): calm. Between: hold
constexpr uint32_t kHighWindows = 2;         // consecutive windows before lowering
constexpr uint32_t kLowWindows = 5;          // and before raising
constexpr uint32_t kSettleWindows = 5;       // after a change: the control's 5 s cooldown
constexpr uint32_t kMinBackground = 50;      // permille: with less, background work is not the cause
constexpr uint32_t kProgressTicks = 5;       // background ticks that must show some work done

enum class Input : uint8_t {
    Ok,
    None,          // no sample yet
    Stale,         // too old, or already used
    Incomplete,    // partial window or a missing signal
};

enum class Why : uint8_t {
    NoSignal,      // no usable sample: nothing proposed
    Hold,          // between thresholds, or not for long enough yet
    Settling,      // the last change is too recent
    Slow,          // the program in use draws too slowly: lower
    Calm,          // it is fine, or nothing draws: raise
    Progress,      // background work ran and got nothing done: raise
    Floor,         // too slow, but the quota is at its minimum
    NotBackground, // too slow, but background work is not using the CPU
    Normal,        // calm and already at 100%
};

enum class Outcome : uint8_t {
    None,          // no change proposed
    Observed,      // a change proposed, and only recorded
    Applied,       // the active mode did it (#83); never while observing
    Rejected,      // a change with no room left: below the floor or above 100%
    Dropped,       // the step went over its time budget
};

struct Proposal {
    bool proposed = false;         // false: no recommendation at all
    int32_t delta_pp = 0;          // -10, -5, 0, +5, +10
    Outcome outcome = Outcome::None;
};

// Thresholds with hysteresis. Deterministic: integers only.
struct Rule {
    uint32_t high = 0, low = 0;    // consecutive windows
    uint32_t settle = 0;           // windows left before another change
    int32_t last_quota = -1;

    void Reset() { *this = Rule{}; }
    int32_t Step(const telemetry::Sample& s, Why& why);   // `s` must be usable
};

// One step. Counts and times only, like the samples.
struct Record {
    uint32_t seq = 0;              // the sample's; 0: there was none
    uint32_t age_ms = 0;
    Input input = Input::None;
    uint8_t cpus = 0;
    uint8_t model_trained = 0;
    uint8_t pilot = 0;             // PilotWhy; 0: only observing
    uint8_t explored = 0;          // the pilot changed the quota at this step as a try (#475)
    cpumodel::Status model_status = cpumodel::Status::NoModel;
    Why why = Why::NoSignal;
    uint32_t model_version = 0;
    // The sample's signals, in its units
    uint32_t cpu_permille = telemetry::kNone, ready_tasks = 0, input_events = 0;
    uint32_t input_p95_us = telemetry::kNone, frames = 0, frame_us = telemetry::kNone;
    uint32_t ram_free_kib = 0, ram_total_kib = 0;
    uint32_t background_permille = telemetry::kNone, background_units = 0;
    int32_t quota_permille = -1;
    Proposal rule, model;
    uint32_t cost_us = 0;
    // A model file (#278): where it ran and why; Where::None with the built-in model
    Where run = Where::None;
    PlaceWhy place = PlaceWhy::NoModel;
    uint32_t wait_us = 0;          // spent waiting for the GPU: not the CPU's cost
    uint32_t gpu_busy_permille = 0;   // KOs's other 3D work in the window before
};

// A model file run outside the engine, on the CPU or the GPU (#278,
// cpu_model_runner.hpp). While one is set the built-in model is not used.
class ExternalModel {
public:
    virtual cpumodel::Status Status() const = 0;  // Ok once loaded
    virtual uint32_t Version() const = 0;
    virtual uint8_t Trained() const = 0;
    // One inference; fills in the record's run, place and wait_us
    virtual cpumodel::Decision Infer(const float features[cpumodel::kInputs], Record& out) = 0;
protected:
    ~ExternalModel() = default;
};

struct Tally { uint32_t lower = 0, raise = 0, keep = 0, rejected = 0, dropped = 0; };

struct Totals {
    uint32_t steps = 0;
    uint32_t stale = 0, incomplete = 0;      // steps without a usable sample
    Tally rule, model;
    uint32_t both = 0, agree = 0;            // both proposed; and the same change
    uint32_t over_budget = 0, max_cost_us = 0;
    uint64_t cost_us = 0;
};

class Engine {
public:
    // Loads a model; a failed load leaves none, and its reason in the records
    cpumodel::Status LoadModel(const uint8_t* bytes, uint32_t size, const cpumodel::ModelInfo& info);
    void ClearModel();
    // A model file in place of the built-in model; null: back to it
    void SetExternal(ExternalModel* m) { external_ = m; }
    // Forgets the rule's history (the service was stopped); keeps the totals
    void Restart() { rule_.Reset(); over_run_ = 0; }

    // `s` is the newest sample, or null without one
    void Step(const telemetry::Sample* s, uint64_t now_us, Record& out);
    // The step's cost, which closes its record. Over the budget its
    // proposals are dropped; false after kMaxOverBudget in a row: stop.
    bool Charge(Record& r, uint32_t cost_us);

    const Totals& Sum() const { return totals_; }
    cpumodel::Status ModelStatus() const { return external_ ? external_->Status() : model_status_; }
    const cpumodel::Model& GetModel() const { return model_; }

private:
    Rule rule_;
    cpumodel::Model model_;
    ExternalModel* external_ = nullptr;
    cpumodel::Status model_status_ = cpumodel::Status::NoModel;
    uint32_t last_seq_ = 0;
    uint32_t over_run_ = 0;
    Totals totals_;
};

// The last kTraceSize records
class Trace {
public:
    void Push(const Record& r) { records_[next_ % kTraceSize] = r; ++next_; }
    uint32_t Copy(Record* out, uint32_t max) const;      // oldest first
private:
    Record records_[kTraceSize];
    uint32_t next_ = 0;
};

const char* Name(Input v);
const char* Name(Why v);
const char* Name(Outcome v);
const char* Name(cpumodel::Status v);

}}}  // namespace kos::process::adaptive

#endif
