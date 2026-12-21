// Where the adaptive service runs a model file (#278): on the GPU or on the
// CPU, chosen once per inference. kernel/docs/cpu_adaptive.md#gpu-or-cpu.
//
// Plain C++ with no kernel calls: the host tests build it as it is. The
// GPU is used when it is ready, holds the model, gave the CPU's scores for
// it, is not kept busy by KOs and saves CPU time; otherwise the CPU, if the
// model fits its time budget. Hysteresis keeps it from switching to and
// fro, and a GPU that fails is tried again later, less and less often.
#ifndef KOS_PROCESS_CPU_MODEL_PLACE_HPP
#define KOS_PROCESS_CPU_MODEL_PLACE_HPP

#include <common/types.hpp>

namespace kos { namespace process { namespace adaptive {

using kos::common::uint8_t;
using kos::common::uint32_t;

// Set before measuring
constexpr uint32_t kCpuMaxUs = 1000;         // a slower inference does not run on the CPU: half the step's budget
constexpr uint32_t kGpuGain = 2;             // the GPU must cost the CPU this many times less
constexpr uint32_t kBusyPermille = 250;      // KOs's other 3D work over this part of the time: busy
constexpr uint32_t kToGpuWindows = 5;        // free windows in a row before moving to the GPU
constexpr uint32_t kToCpuWindows = 2;        // busy windows in a row before leaving it
constexpr uint32_t kRetryWindows = 30;       // after a failure, doubled each time
constexpr uint32_t kMaxRetryWindows = 480;

enum class RunMode : uint8_t { Auto, Cpu, Gpu };     // cpu and gpu: forced, for diagnosis
enum class Where : uint8_t { None, Cpu, Gpu };       // None: the model is not run, the rule decides

// The GPU's side of a loaded model
enum class GpuSide : uint8_t {
    NoDevice,      // no 3D device, or its boot check did not pass
    Loading,       // weights going up, or checked against the CPU
    Ready,
    NoRoom,        // the weights do not fit in what the device may hold
    Wrong,         // its scores for this model were not the CPU's
    Failed,        // an inference failed: tried again later
    Lost,          // the device stopped answering: for ever
};

enum class PlaceWhy : uint8_t {
    NoModel,
    Forced,        // cpuadapt run cpu|gpu
    NoDevice, Loading, NoRoom, Wrong, Failed, Lost,     // the GPU's side, as above
    Small,         // the CPU computes it for less than the GPU would cost it
    Busy,          // KOs keeps the GPU busy, or the GPU was late
    Waiting,       // free, but not for long enough yet
    Free,          // on the GPU
    CpuTooSlow,    // the CPU would go over its time budget, and the GPU cannot take it
};

struct PlaceInput {
    GpuSide gpu = GpuSide::NoDevice;
    bool cpu_ok = false;           // the CPU holds the model and computes it within kCpuMaxUs
    bool worth = false;            // the GPU saves the CPU at least kGpuGain times its own cost
    bool busy = false;             // in the last window
};

// Why an inference on the GPU did not give scores
enum class GpuFail : uint8_t {
    Busy,          // the 3D lock was not free, or the result came after its deadline
    Error,         // the device refused or failed
    Lost,          // and stopped answering
};

struct PlaceTotals {
    uint32_t cpu = 0, gpu = 0, none = 0;     // inferences placed there
    uint32_t changes = 0, to_gpu = 0;        // where changed; and to the GPU
    uint32_t busy = 0, failures = 0, retries = 0;
};

class Placement {
public:
    void Reset() { *this = Placement{}; }
    void SetMode(RunMode m) { mode_ = m; }
    RunMode Mode() const { return mode_; }

    // Where the next inference runs. `retry`: load the model on the GPU
    // again, its wait after a failure is over
    Where Choose(const PlaceInput& in, PlaceWhy& why, bool& retry);
    // The GPU gave no scores for the inference Choose sent there: where to
    // compute it now instead (None in mode gpu: no silent change)
    Where Fallback(GpuFail f, bool cpu_ok, PlaceWhy& why);
    // Loading it on the GPU again failed: wait longer before the next try
    void LoadFailed() { ++totals_.failures; Wait(); }

    Where Current() const { return where_; }
    const PlaceTotals& Sum() const { return totals_; }

private:
    void Move(Where w);
    void Wait();
    RunMode mode_ = RunMode::Auto;
    Where where_ = Where::None;
    bool started_ = false;
    uint32_t free_ = 0, busy_ = 0;           // windows in a row
    uint32_t retry_left_ = 0, backoff_ = kRetryWindows;
    PlaceTotals totals_;
};

const char* Name(RunMode v);
const char* Name(Where v);
const char* Name(GpuSide v);
const char* Name(PlaceWhy v);

}}}  // namespace kos::process::adaptive

#endif
