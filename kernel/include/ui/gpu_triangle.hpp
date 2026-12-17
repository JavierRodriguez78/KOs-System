#pragma once

// "gputri" (#49): a window with a triangle the virtio-gpu draws with VirGL.
// See kernel/docs/virtio_gpu.md#showing-it-gputri.

namespace kos { namespace ui {

// Runs in the calling thread until the window is closed; a line at a time
// of what it finds goes to sink (and to the kernel log).
void RunGpuTriangle(void (*sink)(void* ctx, const char* line), void* ctx);

}}
