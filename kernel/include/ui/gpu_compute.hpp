#ifndef KOS_UI_GPU_COMPUTE_HPP
#define KOS_UI_GPU_COMPUTE_HPP
#include <kos/gpu_compute_command.h>
namespace kos::process { class Scheduler; }

namespace kos { namespace ui {

// The "gpucompute" shell command (#273): matrix products on the virtual GPU
// and on the CPU, checked against each other and timed, from 128 parameters
// to 6 million. One line for each size, also to the serial log.
// Modes, its argument: "memory" (#275): instead, models of 24 and 96 MiB whose
// weights are only on the device: the memory they take on each side, hundreds
// of inferences, a refusal for lack of room, and many loads.
// "posted" (#276): inferences sent without waiting, given up and cancelled.
// "latency 0" or "1": a thread that computes in alternate blocks, in one
// order or the other, for tools/gpu_async_latency.py.
// "model" (#277): model files' shapes from today's 101 parameters to a
// million, on the device and on the CPU: scores, decisions, what moved, times.
// False for another mode.
void PumpProtectedGpuCompute(kos::process::Scheduler& scheduler, uint32_t child);
bool RunGpuCompute(const char* mode, void (*sink)(void* ctx, const char* line), void* ctx);

}} // namespace kos::ui

#endif
