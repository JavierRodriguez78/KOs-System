#ifndef KOS_DRIVERS_GPU_VMSVGA_HPP
#define KOS_DRIVERS_GPU_VMSVGA_HPP

#include <common/types.hpp>
#include <graphics/gpu_accel.hpp>

// VMware SVGA II driver (QEMU `-vga vmware`, VMware, VirtualBox VMSVGA).
//
// Once the SVGA mode is enabled the device stops tracking framebuffer writes:
// the guest draws into VRAM and tells the host which rectangles changed with
// UpdateRect(). Fill/copy run on the host and the cursor is composed by the
// host (hardware cursor), so it moves without redrawing the frame.
namespace kos {
namespace drivers {
namespace gpu {
namespace vmsvga {

// SVGA_REG_CAPABILITIES bits used by the driver.
constexpr kos::common::uint32_t kCapRectFill     = 0x00000001u;
constexpr kos::common::uint32_t kCapRectCopy     = 0x00000002u;
constexpr kos::common::uint32_t kCapCursor       = 0x00000020u;
constexpr kos::common::uint32_t kCapCursorBypass = 0x00000040u;

// Enable SVGA mode at width x height x 32bpp. Returns false (leaving the
// device in legacy VGA/VBE mode) if the device misbehaves.
bool Initialize(const kos::gfx::gpu::GpuDeviceInfo& dev,
                kos::common::uint32_t width,
                kos::common::uint32_t height);

bool IsReady();
kos::common::uint32_t Capabilities();

// Mode actually programmed into the device.
kos::common::uint32_t FramebufferPhys();
kos::common::uint32_t Pitch();

// Queue a screen refresh for a rectangle the CPU wrote into VRAM.
void UpdateRect(kos::common::uint32_t x, kos::common::uint32_t y,
                kos::common::uint32_t w, kos::common::uint32_t h);

// Host-side 2D operations on the visible framebuffer. Return false when the
// device lacks the capability (caller must fall back to the CPU).
bool FillRect(kos::common::uint32_t x, kos::common::uint32_t y,
              kos::common::uint32_t w, kos::common::uint32_t h,
              kos::common::uint32_t color);
bool CopyRect(kos::common::uint32_t src_x, kos::common::uint32_t src_y,
              kos::common::uint32_t dst_x, kos::common::uint32_t dst_y,
              kos::common::uint32_t w, kos::common::uint32_t h);

// Kick the device so queued commands are processed now. Non-blocking.
void Flush();

// Hardware cursor. `argb` is width*height pixels; alpha 0 = transparent.
// Width is rounded up to 32 internally. Returns false if unsupported.
bool DefineCursor(const kos::common::uint32_t* argb,
                  kos::common::uint32_t width, kos::common::uint32_t height,
                  kos::common::uint32_t hot_x, kos::common::uint32_t hot_y);
bool HasHardwareCursor();
// Safe to call from interrupt context.
void MoveCursor(kos::common::int32_t x, kos::common::int32_t y, bool visible);

} // namespace vmsvga
} // namespace gpu
} // namespace drivers
} // namespace kos

#endif // KOS_DRIVERS_GPU_VMSVGA_HPP
