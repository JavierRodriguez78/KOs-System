// The adaptive CPU model (#79): a 6 -> 8 -> 5 perceptron that, from one
// telemetry sample, scores five changes to the background CPU quota.
// kernel/docs/cpu_model.md describes the inputs, the weights' layout and
// the decision rules.
//
// Plain C++ with fixed buffers and no kernel calls: the host tests build it
// as it is. In KOs it uses the x87 FPU, which the scheduler saves per
// thread: call it from a thread, never from an interrupt handler. It only
// proposes; it changes nothing in the scheduler.
#ifndef KOS_PROCESS_CPU_MODEL_HPP
#define KOS_PROCESS_CPU_MODEL_HPP

#include <process/cpu_telemetry.hpp>

namespace kos { namespace process { namespace cpumodel {

using kos::common::uint8_t;
using kos::common::int8_t;
using kos::common::uint32_t;
using kos::common::int32_t;

constexpr uint32_t kInputs = 6, kHidden = 8, kOutputs = 5;
// 48 + 8 + 40 + 5 = 101 parameters, 404 bytes. (Issue #79 says "105 ... 420",
// but its own sum is 101: the 6 -> 8 -> 5 shape decides.)
constexpr uint32_t kParams = kInputs * kHidden + kHidden + kHidden * kOutputs + kOutputs;
constexpr uint32_t kWeightBytes = kParams * 4;
static_assert(kParams == 101 && kWeightBytes == 404, "the model is 101 FP32 parameters");

constexpr uint32_t kFormatVersion = 1;    // the layout of the 404 bytes
constexpr uint32_t kFeatureVersion = 2;   // which inputs, in which units and order (1: input p95 as input 2)

// The five outputs, in order: percentage points added to the quota in force
enum class Action : uint8_t { Minus10 = 0, Minus5 = 1, Keep = 2, Plus5 = 3, Plus10 = 4 };
constexpr int32_t kDeltaPp[kOutputs] = { -10, -5, 0, 5, 10 };
// Scores this close to the best count as a tie, settled in this order:
// keep the quota, then the smaller change, then the lower quota
constexpr float kTieEpsilon = 1e-5f;
constexpr Action kTieOrder[kOutputs] = { Action::Keep, Action::Minus5, Action::Plus5,
                                         Action::Minus10, Action::Plus10 };

enum class Status : uint8_t {
    Ok,
    NoModel,           // nothing loaded, or the load failed
    BadSize,           // the weights are not exactly 404 bytes
    BadVersion,        // format or feature version not the one built in
    NotFinite,         // a weight, bias or normalization value is NaN or infinite
    BadNormalization,  // a scale of zero or below
    IncompleteInput,   // the sample's window is incomplete or a signal is missing
    NotFiniteInput,
    NotFiniteOutput,
    // Model files (format 2, cpu_model_file.hpp, #274)
    Truncated,         // the file ends before its header or its weights do
    ReadError,         // the disk could not be read
    BadMagic,          // not a KOs model file
    BadType,           // unknown data type, activation or normalization
    BadShape,          // layer count, a width, or the inputs or outputs not the built-in ones
    TooLarge,          // more parameters than kMaxParams
    BadChecksum,       // the CRC-32 does not match
    NoMemory,          // the storage given is too small for the model
    // Model files in the adaptive service (#278)
    Loading,           // being read, or checked on the GPU
    NotRun,            // neither the CPU nor the GPU may run it now: see the record's place
};

// Inputs are normalised as (x - mean) / scale before the first layer
struct Normalization {
    float mean[kInputs];
    float scale[kInputs];
};

struct ModelInfo {
    uint32_t format_version;
    uint32_t feature_version;
    uint32_t model_version;   // which training run made the weights (#81)
    uint8_t trained;          // 0: test weights, never for deciding
    Normalization norm;
};

struct Model {
    bool valid = false;
    ModelInfo info{};
    float w1[kHidden][kInputs];
    float b1[kHidden];
    float w2[kOutputs][kHidden];
    float b2[kOutputs];
};

struct Decision {
    Status status = Status::NoModel;
    bool proposed = false;    // false: no change is proposed (see status)
    Action action = Action::Keep;
    int32_t delta_pp = 0;
    float scores[kOutputs] = {};
};

// The 404 bytes, little-endian FP32 with no header, in this order:
// w1 (hidden-major: w1[h][i]), b1, w2 (output-major: w2[o][h]), b2.
// `out` is valid only when Ok is returned.
Status Load(const uint8_t* bytes, uint32_t size, const ModelInfo& info, Model& out);

// The inputs (feature version 2) from a telemetry sample:
//   0 CPU use, %                     3 free RAM, % of the total
//   1 ready tasks per CPU            4 background CPU, % of all ticks
//   2 frame time of the program in use, ms (0 when none draws, at most 1000)
//                                    5 background quota in force, %
// IncompleteInput when the window is incomplete, a signal is missing, or
// there is no quota yet.
Status Features(const telemetry::Sample& s, float out[kInputs]);

// Scores the five actions and picks one (ties: kTieOrder). Without a valid
// model or with non-finite inputs or outputs, nothing is proposed.
Decision Infer(const Model& m, const float features[kInputs]);

// Picks the action from d.scores (all finite) by kTieOrder and marks the
// decision proposed. Shared by Infer and the model files' InferNet.
void Choose(Decision& d);

// One inference in small integers, to show it. Only relative sizes: each
// layer's nodes and connections are scaled to its own largest.
struct Activity {
    uint8_t input[kInputs] = {};          // size of the normalised input, 0-255
    uint8_t hidden[kHidden] = {};         // 0: the ReLU let nothing through
    uint8_t output[kOutputs] = {};        // from the lowest score to the highest
    int8_t in_hidden[kHidden][kInputs] = {};    // what each connection added: weight x value,
    int8_t hidden_out[kOutputs][kHidden] = {};  // -127 to 127
    uint8_t action = 0;                   // the output chosen
};
// False, and `out` empty, when Infer proposes nothing for these inputs
bool Explain(const Model& m, const float features[kInputs], Activity& out);

bool Finite(float v);
const char* StatusName(Status v);

}}}  // namespace kos::process::cpumodel

#endif
