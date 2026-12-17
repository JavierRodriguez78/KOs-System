#pragma once

// "gpuscene" (#50): a window with the same scene drawn by the virtio-gpu
// (left) and by the CPU renderer (right), compared at every frame. See
// kernel/docs/virtio_gpu.md#depth-and-textures.

namespace kos { namespace ui {

// Runs in the calling thread until the window is closed; a line at a time
// of what it finds goes to sink (and to the kernel log).
void RunGpuScene(void (*sink)(void* ctx, const char* line), void* ctx);

}}
