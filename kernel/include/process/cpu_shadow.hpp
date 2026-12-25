// The shadow evaluation (#478, kernel/docs/cpu_shadow.md): the learned
// weights against the rule, scored with the learning signal (#475) on what
// really happened, and when the model may take the background quota or must
// give it back.
//
// Plain C++ with no kernel calls: the host tests build it as it is. Scoring
// uses the model (the FPU): call it from a thread.
#ifndef KOS_PROCESS_CPU_SHADOW_HPP
#define KOS_PROCESS_CPU_SHADOW_HPP

#include <process/cpu_experience.hpp>
#include <process/cpu_model.hpp>

namespace kos { namespace process { namespace shadow {

using kos::common::uint8_t;
using kos::common::int8_t;
using kos::common::uint32_t;
using kos::common::int32_t;
using kos::common::uint64_t;

// Decided before measuring (cpu_shadow.md)
constexpr uint32_t kEvalSeconds = 300;       // between evaluations
constexpr uint32_t kMinScored = 120;         // new scored records for a verdict, at least
constexpr uint32_t kTakeMarginMilli = 100;   // the model's error this much lower (1/1000 step) to win
constexpr uint32_t kWins = 3;                // wins in a row to take the quota...
constexpr uint32_t kMaxWins = 24;            // ...doubled after each giving back, up to this
constexpr uint32_t kLosses = 2;              // losses in a row, in charge, to give it back
constexpr uint32_t kMaxUnconfirmed = 2;      // in charge: changes taken back in one evaluation, with no gain kept
constexpr uint32_t kRetrainEvaluations = 12; // in shadow without a win: a new candidate is due

// Records written from here on are out of the weights' sample
struct Since {
    uint32_t boot = 0;           // the store's boot (Entry::boot)
    uint32_t seq = 0;            // the telemetry sample (Entry::seq), at or after
    bool Has(const experience::Entry& e) const { return e.boot > boot || (e.boot == boot && e.seq >= seq); }
};

struct Score {
    uint32_t scored = 0;                  // records scored
    uint32_t rule_err_milli = 0;          // mean |proposal - label| in steps of 5 points, x1000
    uint32_t model_err_milli = 0;
    uint32_t agree = 0;                   // the model proposed what the rule did
    uint32_t last_number = 0;             // the newest record scored; the next evaluation starts after it
};

// Records sorted by number and their labels (learn::Label over all of them).
// Scores those with Since, a number above `after`, a label, the rule's
// proposal, and inputs the model proposes for: the rule's recorded proposal
// against the model's, inferred again from the record's inputs.
Score Evaluate(const experience::Entry* e, uint32_t n, const int8_t* labels, const cpumodel::Model& m,
               const Since& since, uint32_t after);

enum class Verdict : uint8_t { None, Waiting, Win, Tie, Loss };
enum class Event : uint8_t { None, TakeControl, GiveBack };
enum class Why : uint8_t {
    None,
    Better,        // it won kWins (or more) evaluations in a row: it takes the quota
    Worse,         // in charge, it lost kLosses in a row: it gives it back
    NoGain,        // in charge, the pilot took back changes and kept no gain
    Failed,        // the model stopped loading or running
    NewWeights,    // other weights: they start in shadow
};
const char* Name(Verdict v);
const char* Name(Why w);

class Judge {
public:
    // Other weights: in shadow, streaks from zero. The number of times
    // the quota was given back stays: it is about this boot's flapping.
    void Reset();
    // One evaluation. in_charge: the model has the quota. confirmed and
    // reverted: the pilot's gains kept and changes taken back since the last
    // evaluation. The caller hands the quota over or back on an event, and
    // tells the judge with InCharge().
    Event Step(const Score& s, bool in_charge, uint32_t confirmed, uint32_t reverted);
    // The quota changed hands, for this reason
    void Changed(bool to_model, Why why);

    Verdict Last() const { return last_; }
    Why LastWhy() const { return why_; }
    uint32_t Wins() const { return wins_; }
    uint32_t Losses() const { return losses_; }
    uint32_t Need() const;                     // wins in a row it needs now
    uint32_t Evaluations() const { return evaluations_; }
    uint32_t Takes() const { return takes_; }
    uint32_t Gives() const { return gives_; }
    // A new candidate is worth training: in shadow, and the weights lost the
    // last evaluation or went kRetrainEvaluations without a win
    bool RetrainDue(bool in_charge) const;

private:
    Verdict last_ = Verdict::None;
    Why why_ = Why::None;
    uint32_t wins_ = 0, losses_ = 0, evaluations_ = 0, since_win_ = 0;
    uint32_t takes_ = 0, gives_ = 0;
};

}}}  // namespace kos::process::shadow

#endif
