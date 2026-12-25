// The learned weights on disk (#477, kernel/docs/cpu_weights.md): the
// training's candidates (#476) kept as model files of format 2 (KOSM, #274),
// replaced so that a power cut leaves the old version or the new one, never a
// mix, with the previous version kept to go back to.
//
// Plain C++ with no kernel calls: the host tests build it as it is.
#ifndef KOS_PROCESS_CPU_WEIGHTS_HPP
#define KOS_PROCESS_CPU_WEIGHTS_HPP

#include <process/cpu_experience.hpp>
#include <process/cpu_model_file.hpp>

namespace kos { namespace process { namespace weights {

using kos::common::uint8_t;
using kos::common::uint32_t;
using kos::common::int32_t;

// The 6-8-5 model as a file: the header, 12 normalisation values and 101 parameters
constexpr uint32_t kFileBytes = cpumodel::kHeaderBytes + 4 * (2 * cpumodel::kInputs + cpumodel::kParams);
static_assert(kFileBytes == 516, "a 6-8-5 model file");

constexpr const char* kLearned = "/var/lib/cpuadapt/learned.mdl";
constexpr const char* kPrevious = "/var/lib/cpuadapt/previous.mdl";
constexpr const char* kTemporary = "/var/lib/cpuadapt/learned.tmp";

void Encode(const cpumodel::Model& m, uint8_t out[kFileBytes]);
// The 404 bytes of format 1 (cpumodel::Load's), from a model
void Raw(const cpumodel::Model& m, uint8_t out[cpumodel::kWeightBytes]);
// Every check of a model file (#274), and the 6-8-5 shape
cpumodel::Status Decode(const uint8_t* bytes, uint32_t n, cpumodel::Model& out);
// The file's CRC-32 (its header's checksum field)
uint32_t Checksum(const uint8_t bytes[kFileBytes]);

// Which weights the service has, and where they came from
enum class Source : uint8_t { Test, Learned, Previous };
const char* Name(Source s);

struct Loaded {
    Source source = Source::Test;
    uint32_t model_version = 0;
    uint32_t checksum = 0;                         // of the file; 0 for the test weights
    cpumodel::Status learned = cpumodel::Status::NoModel;   // why each file was or was not taken
    cpumodel::Status previous = cpumodel::Status::NoModel;
    bool recovered = false;                        // a replacement cut short was finished at boot
};

// Writes `m` as the learned weights; the learned ones before become the
// previous. Steps, each of which a cut can stop:
//   1. the temporary file, written whole and read back;
//   2. the previous file removed;
//   3. the learned file renamed to the previous;
//   4. the temporary file renamed to the learned.
// False if a step failed: what is on disk is still a valid set (Recover).
bool Save(experience::Files& f, const cpumodel::Model& m);
// At boot, before Load: finishes a replacement cut after step 3 (no learned
// file, a whole temporary one), and removes a temporary file left otherwise.
bool Recover(experience::Files& f);
// The learned weights; if they cannot be used, the previous; if neither,
// false and the caller keeps the test weights. `out` set when true.
bool Load(experience::Files& f, cpumodel::Model& out, Loaded& how);
// Back to the previous weights: they are saved as the learned, so that the
// ones now learned become the previous (going back twice comes back).
// False when there are no valid previous weights.
bool Rollback(experience::Files& f, cpumodel::Model& out);

}}}  // namespace kos::process::weights

#endif
