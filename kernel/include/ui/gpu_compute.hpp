#ifndef KOS_UI_GPU_COMPUTE_HPP
#define KOS_UI_GPU_COMPUTE_HPP

namespace kos { namespace ui {

// The "gpucompute" shell command (#273): matrix products on the virtual GPU
// and on the CPU, checked against each other and timed, from 128 parameters
// to 6 million. One line for each size, also to the serial log.
void RunGpuCompute(void (*sink)(void* ctx, const char* line), void* ctx);

}} // namespace kos::ui

#endif
