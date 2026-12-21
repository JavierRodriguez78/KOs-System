#ifndef KOS_DRIVERS_GPU_MODEL_GPU_HPP
#define KOS_DRIVERS_GPU_MODEL_GPU_HPP

// Whether the device may run models (#277): checked once after boot, in a
// thread of its own, with CheckModels (virgl_model.hpp). Until it has
// passed, and for ever if it failed, models run on the CPU only. See
// kernel/docs/gpu_compute.md#models-on-the-gpu.

#include <drivers/gpu/virgl_model.hpp>

namespace kos { namespace drivers { namespace gpu { namespace modelgpu {

using kos::common::uint32_t;

enum class State : uint32_t {
    NotChecked,     // the check has not started
    Checking,
    Ready,          // the device's scores were the CPU's: models may run there
    NoDevice,       // no 3D device, or no float textures
    Failed,         // see Report()
};

// Starts the check in a thread (once; later calls do nothing)
void StartCheck();
State GetState();
bool Ready();
const char* StateName(State s);
// The check's report, once it has ended
const virtio_gpu::ModelCheckReport& Report();
// One line for gpuinfo
void Describe(char* out, uint32_t size);

}}}} // namespace kos::drivers::gpu::modelgpu

#endif
