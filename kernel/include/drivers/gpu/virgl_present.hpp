#ifndef KOS_DRIVERS_GPU_VIRGL_PRESENT_HPP
#define KOS_DRIVERS_GPU_VIRGL_PRESENT_HPP

// The desktop put together by the device (#52): what is on the screen is
// drawn by the GPU into a scanout, from
//   1. the programs' 3D frames, where they were drawn (no copy to memory);
//   2. over them the desktop, drawn by the CPU and sent as a texture, only
//      where it changed. It is transparent where a 3D frame shows;
//   3. the mouse pointer.
// See kernel/docs/virtio_gpu.md#the-desktop-on-the-device.
//
// Protocol logic over Gpu3d, as virgl_draw. No floating point is executed.

#include <drivers/gpu/virgl_draw.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

// A 3D frame on the screen, in pixels. resource 0: its program is gone or
// has shown nothing yet, so the place is black
struct Layer {
    int32_t  x, y;
    uint32_t w, h;
    uint32_t resource;          // shared with Presenter::Context()
};

class Presenter {
public:
    static constexpr uint32_t kMaxLayers = 16;
    static constexpr uint32_t kMaxCursor = 64;

    // The scanout starts showing the desktop, black. Before that the same
    // drawing is done in a small target that can be read back, and checked:
    // a device that gets it wrong never takes the screen. cursor:
    // 0xAARRGGBB, its color multiplied by its alpha. On failure nothing is kept
    Gpu3dResult Open(Gpu3d& gpu, uint32_t width, uint32_t height, uint32_t scanout,
                     const uint32_t* cursor, uint32_t cursor_w, uint32_t cursor_h);
    void Close(Gpu3d& gpu);
    uint32_t Context() const { return ctx_; }           // 0: closed
    uint32_t Width() const { return width_; }
    uint32_t Height() const { return height_; }
    const char* FailedStep() const { return step_; }    // of Open

    // The desktop's pixels, 0xAARRGGBB multiplied by alpha: change them,
    // then Upload the part
    uint32_t* Desktop() { return desktop_pixels_; }
    Gpu3dResult Upload(Gpu3d& gpu, const Region& part);
    // Draws the whole screen: layers (first at the bottom), desktop, cursor
    Gpu3dResult Compose(Gpu3d& gpu, const Layer* layers, uint32_t count, int32_t cursor_x, int32_t cursor_y);
    // Shows a part of what was drawn
    Gpu3dResult Show(Gpu3d& gpu, const Region& part);

private:
    struct Quad { Layer at; bool over; };   // over: with its alpha, else opaque
    void Draw(CommandStream& s, const Quad& q, uint32_t width, uint32_t height) const;
    Gpu3dResult Texture(Gpu3d& gpu, uint32_t w, uint32_t h, const uint32_t* pixels, uint32_t* res);
    Gpu3dResult Check(Gpu3d& gpu);
    Gpu3dResult Fail(Gpu3d& gpu, Gpu3dResult r, const char* step);

    uint32_t ctx_ = 0, width_ = 0, height_ = 0;
    uint32_t scanout_ = 0, desktop_ = 0, cursor_ = 0, black_ = 0, vertices_ = 0;
    uint32_t cursor_w_ = 0, cursor_h_ = 0;
    uint32_t* desktop_pixels_ = nullptr;
    const char* step_ = nullptr;
};

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
