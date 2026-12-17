#ifndef KOS_DRIVERS_GPU_VIRTIO_DISPLAY_HPP
#define KOS_DRIVERS_GPU_VIRTIO_DISPLAY_HPP

// The desktop drawn by the virtio-gpu (#52): Presenter (virgl_present.hpp)
// connected to the driver, the compositor and the programs' 3D contexts.
// Only when the virtio-gpu has 3D and is the display KOs booted on (QEMU:
// -vga none -device virtio-vga-gl): as a second device nobody would see it.
// See kernel/docs/virtio_gpu.md#the-desktop-on-the-device.
//
// Open, Present and Refresh are the window manager's. The rest is for any
// thread; MoveCursor for interrupts too.

#include <common/types.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_display {

using kos::common::int32_t;
using kos::common::uint32_t;

constexpr uint32_t kMaxSurfaces = 16;
// A program's 3D frame on the screen: a gfx3d_device handle, never a pointer
// nor a resource id. Its newest frame is looked up when the screen is drawn
struct Surface { uint32_t x, y, w, h, handle; };

// The device takes the screen, or (false) leaves it as it was. framebuffer:
// the physical address of the one KOs booted with. cursor: 0xAARRGGBB, every
// pixel opaque or 0
bool Open(uint32_t width, uint32_t height, uint32_t framebuffer,
          const uint32_t* cursor, uint32_t cursor_w, uint32_t cursor_h, uint32_t hot_x, uint32_t hot_y);
bool Active();

// pixels: width x height, 0xAARRGGBB multiplied by alpha, over the surfaces
// (the first is the lowest). Only what changed is sent. False: the device
// does not draw the desktop (any more: the screen is the framebuffer again)
bool Present(const uint32_t* pixels, const Surface* surfaces, uint32_t count);
// The same with the pixels of the last Present, if a surface or the pointer
// changed. False only when that Present must be done again some other way
bool Refresh(const Surface* surfaces, uint32_t count);
void SurfaceChanged();
void MoveCursor(int32_t x, int32_t y);

// The VirGL context the surfaces must be shared with, 0: none. With the 3D
// lock held
uint32_t ContextLocked();

struct Stats {
    uint32_t frames;            // times the screen was drawn
    uint32_t refreshes;         // of them, without any desktop pixel sent
    uint32_t uploads;           // parts of the desktop sent
    uint32_t upload_kib;
    const char* why;            // not Active(): why not
};
Stats GetStats();

}}}} // namespace kos::drivers::gpu::virtio_display

#endif
