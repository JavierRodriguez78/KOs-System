// The adaptive service's model file (#278): loaded from the disk, checked on
// the GPU, and run on the GPU or the CPU as Placement chooses
// (cpu_model_place.hpp). kernel/docs/cpu_adaptive.md#gpu-or-cpu.
//
// A thread of its own (cpu-model-load) reads the file, times it on the CPU,
// loads it on the GPU and compares the GPU's scores with the CPU's. The
// inferences run in the service's thread: on the GPU without waiting, with
// TryWith3d and sleeps in between, and on the CPU if the GPU fails midway.
// A model too slow for the CPU keeps no copy in RAM once on the GPU: a
// reload reads the file again.
#ifndef KOS_PROCESS_CPU_MODEL_RUNNER_HPP
#define KOS_PROCESS_CPU_MODEL_RUNNER_HPP

#include <process/cpu_adaptive.hpp>

namespace kos { namespace process { namespace adaptive { namespace filemodel {

constexpr uint32_t kPathMax = 96;
constexpr uint32_t kGpuLimitUs = 300000;      // an inference on the GPU after this is late

// The model file, as the engine sees it (Engine::SetExternal)
ExternalModel& Model();

// From the service's thread only
bool Load(const char* path);      // false: the last load has not ended yet; try again
void Clear();                     // a load in progress ends by itself
void SetMode(RunMode m);          // from any thread: at the next inference
void InjectFault();               // the next inference on the GPU loses the device midway (testing)

struct Info {
    char path[kPathMax] = {};
    cpumodel::Status status = cpumodel::Status::NoModel;
    RunMode mode = RunMode::Auto;
    Where where = Where::None;        // the last inference's
    PlaceWhy why = PlaceWhy::NoModel;
    GpuSide gpu = GpuSide::NoDevice;
    bool cpu_ok = false, worth = false;
    uint32_t params = 0;
    uint32_t ram_bytes = 0;           // the model's copy in RAM, with the scratch
    uint32_t gpu_bytes = 0;           // its weights on the device
    uint32_t cpu_us = 0;              // one inference on the CPU, timed when loaded
    uint32_t gpu_us = 0;              // the CPU's time in one on the GPU
    uint32_t gpu_wait_us = 0;         // the last one on the GPU, from sending it to its scores
    uint32_t busy_permille = 0;       // KOs's other 3D work in the last window
    // Who draws for the device on the host (#280): software (llvmpipe: the
    // host's CPU), reported (a name that may be a GPU, not proven) or unknown.
    // "On the GPU" means on the virtual device, whichever of these it is.
    const char* host = "-";
    PlaceTotals totals;
};
void Get(Info& out);
void Format(const Info& i, char* out, uint32_t size);

}}}}  // namespace kos::process::adaptive::filemodel

#endif
