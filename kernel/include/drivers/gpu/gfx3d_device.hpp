#ifndef KOS_DRIVERS_GPU_GFX3D_DEVICE_HPP
#define KOS_DRIVERS_GPU_GFX3D_DEVICE_HPP

// The 3D device libgfx3d asks in KOs: the virtio-gpu (#51). See
// kernel/docs/gfx3d.md#backends.

#include <common/types.hpp>

struct g3d_device;      // libgfx3d/g3d_device.h

namespace kos { namespace drivers { namespace gpu { namespace gfx3d_device {

// Always there: query() says what state the virtio-gpu is in
const g3d_device* Get();
// Offers it to the kernel's copy of libgfx3d and logs what programs will
// use. Once, after the virtio-gpu driver started (or did not)
void Install();
// A program ended: frees the 3D contexts it left open
void ProcessExit(kos::common::uint32_t space);
// Frees the contexts of threads that were killed. From the window manager
void Service();

}}}} // namespace kos::drivers::gpu::gfx3d_device

#endif
