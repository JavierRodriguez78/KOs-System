// Training the CPU model inside KOs (#476, kernel/docs/cpu_learn.md): from
// the experiences on disk (#474), labelled with the learning signal (#475),
// mini-batch gradient descent on the 6-8-5 model (#79).
//
// Plain C++ with fixed buffers and no kernel calls, like the model: the host
// tests build it as it is, and tools/cpu_learn.py is its independent
// reference. In KOs it uses the x87 FPU, saved per thread (#84): call it from
// a thread. Weights it makes are only candidates: they decide nothing until
// the shadow evaluation (#478) says so.
#ifndef KOS_PROCESS_CPU_LEARN_HPP
#define KOS_PROCESS_CPU_LEARN_HPP

#include <process/cpu_experience.hpp>
#include <process/cpu_model.hpp>

namespace kos { namespace process { namespace learn {

using kos::common::uint8_t;
using kos::common::int8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::int32_t;
using kos::common::uint64_t;

// Decided before measuring (cpu_learn.md)
constexpr uint32_t kWindow = 2048;          // the newest records it learns from: 34 minutes
constexpr uint32_t kMinRows = 256;          // labelled rows, at least
constexpr uint32_t kMinClasses = 2;         // different labels, at least
constexpr uint32_t kMaxBadPercent = 10;     // damaged records among those read, at most
constexpr uint32_t kBatch = 64;
constexpr uint32_t kEpochs = 30;
constexpr double kRate = 0.01;              // Adam, falling linearly to kRate / kEpochs
constexpr double kDecay = 1e-4;             // weight decay, as #81
constexpr double kBeta1 = 0.9, kBeta2 = 0.999, kEpsilon = 1e-8;
// The signal's numbers (#475, from #81)
constexpr double kFrameSlack = 1.10;
constexpr double kMinProgress = 0.25;
constexpr uint32_t kBlock = 5;              // kMeasureWindows: loads are told apart over blocks
constexpr uint32_t kReadyChange = 2;        // kReadyChange
// The normalisation of #81's model, which the trained weights keep
constexpr float kMean[cpumodel::kInputs] = { 50.0f, 1.0f, 100.0f, 50.0f, 30.0f, 50.0f };
constexpr float kScale[cpumodel::kInputs] = { 30.0f, 1.5f, 100.0f, 30.0f, 30.0f, 30.0f };

constexpr int8_t kNoLabel = -128;

// e^x for x <= 0, the same operations as tools/cpu_learn.py's exp_neg
double ExpNeg(double x);
double Sqrt(double x);

// ---- The signal (#475): the label of each record -----------------------------
// Splits records sorted by number into loads, as the pilot tells loads apart:
// load_of[i], 0, 1, 2... Returns the number of loads.
uint32_t Loads(const experience::Entry* e, uint32_t n, uint16_t* load_of);
// labels[i]: -10, -5, 0, +5, +10, or kNoLabel when its load has no
// observation at 100%. Returns the number of loads.
uint32_t Label(const experience::Entry* e, uint32_t n, int8_t* labels, uint16_t* load_of);
// The model's inputs from a record, as cpumodel::Features gives them from a sample
cpumodel::Status Features(const experience::Entry& e, float out[cpumodel::kInputs]);

// ---- Rows ------------------------------------------------------------------------
struct Row {
    float f[cpumodel::kInputs];   // as Features gives them, not normalised
    double weight;                // every load weighs the same, and every label over all
    uint8_t label;                // the action's index, cpumodel::Action
};

enum class Status : uint8_t {
    Idle,          // nothing done yet
    Reading,
    Training,
    Done,          // a candidate is ready
    NoData,        // fewer than kMinRows labelled rows, or fewer than kMinClasses labels
    BadData,       // over kMaxBadPercent of the records read were damaged
    NotFinite,     // a weight became NaN or infinite: nothing kept
    NoStore,       // the experiences could not be read
};
const char* Name(Status s);

struct Dataset {
    uint32_t records = 0, bad = 0, loads = 0, labelled = 0, rows = 0, classes = 0;
    uint32_t by_label[cpumodel::kOutputs] = {};
};
// Rows from records sorted by number; checks the minimums. `rows` holds kWindow.
Status Build(const experience::Entry* e, uint32_t n, uint32_t bad, Row* rows, Dataset& d);

// ---- Reading the newest records --------------------------------------------------
// The newest `max` valid records of the store, sorted by number. `bad`: the
// damaged ones met among those read. -1 when no segment could be read.
int32_t ReadNewest(experience::Files& f, experience::Entry* out, uint32_t max, uint32_t& bad);

// ---- Training --------------------------------------------------------------------
constexpr uint32_t kParams = cpumodel::kParams;
// Offsets in the parameters, the model's own layout
constexpr uint32_t kB1 = cpumodel::kInputs * cpumodel::kHidden;
constexpr uint32_t kW2 = kB1 + cpumodel::kHidden;
constexpr uint32_t kB2 = kW2 + cpumodel::kHidden * cpumodel::kOutputs;

class Trainer {
public:
    // Starts over on these rows (kept by the caller until done)
    void Start(const Row* rows, uint32_t n, uint32_t seed);
    // One batch. False when there is nothing more to do: Done() or Failed()
    bool Step();
    bool Done() const { return done_; }
    bool Failed() const { return failed_; }
    uint32_t Epoch() const { return epoch_; }
    uint32_t Batches() const { return t_; }
    uint32_t TotalBatches() const { return kEpochs * ((n_ + kBatch - 1) / kBatch); }
    const double* Params() const { return p_; }
    // The weights as a model (FP32), trained = 1; false unless Done()
    bool Weights(cpumodel::Model& out, uint32_t model_version) const;
private:
    const Row* rows_ = nullptr;
    uint32_t n_ = 0, at_ = 0, epoch_ = 0, t_ = 0, rng_ = 1;
    bool done_ = false, failed_ = false;
    double b1t_ = 1.0, b2t_ = 1.0;          // kBeta1^t, kBeta2^t
    double p_[kParams], m_[kParams], v_[kParams];
    uint16_t order_[kWindow];
    uint32_t Random();
    void Shuffle();
};

// The share of rows whose label the model picks (ties as cpumodel::Infer)
double Accuracy(const cpumodel::Model& m, const Row* rows, uint32_t n);

}}}  // namespace kos::process::learn

#endif
