#ifndef KOS_DRIVERS_GPU_VIRGL_DRAW_HPP
#define KOS_DRIVERS_GPU_VIRGL_DRAW_HPP

// Drawing with VirGL (#48): the command stream SUBMIT_3D carries, and the
// triangle the driver draws at boot. See kernel/docs/virtio_gpu.md#drawing.
//
// Pure protocol logic over Gpu3d, like virgl_resources. No floating point
// is executed: floats in the stream are built from integers (F32).

#include <common/types.hpp>
#include <drivers/gpu/virgl_resources.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

using kos::common::int32_t;
using kos::common::int64_t;

// The bits of the IEEE single n / 2^shift (|n| <= 2^24: exact)
uint32_t F32(int32_t n, uint32_t shift = 0);

// Writes VirGL commands into the caller's buffer. One that does not fit is
// left out whole and Overflowed() stays true: do not submit it then.
// Object handles are chosen by the caller, non-zero, one space per context.
class CommandStream {
public:
    CommandStream(uint32_t* buf, uint32_t capacity) : buf_(buf), cap_(capacity) {}
    const uint32_t* Data() const { return buf_; }
    uint32_t Count() const { return n_; }
    bool Overflowed() const { return overflow_; }

    // One color target: no blending, all four channels written
    void CreateBlend(uint32_t handle);
    // Filled triangles, both faces, pixel centers at .5, depth clipping
    void CreateRasterizer(uint32_t handle);
    // No depth, stencil or alpha test
    void CreateDsa(uint32_t handle);
    // TGSI text. stage: virgl_cmd::SHADER_*
    void CreateShader(uint32_t handle, uint32_t stage, const char* tgsi);
    // Attributes in vertex buffer 0; offsets in bytes
    struct VertexElement { uint32_t offset, format; };
    void CreateVertexElements(uint32_t handle, const VertexElement* e, uint32_t count);
    // A color texture seen as a render target (level 0)
    void CreateSurface(uint32_t handle, uint32_t resource, uint32_t format);

    void Bind(uint32_t object_type, uint32_t handle);
    void BindShader(uint32_t handle, uint32_t stage);
    void SetFramebuffer(uint32_t color_surface, uint32_t depth_surface);
    // The whole width x height target, y up in NDC: y = +1 is row 0
    void SetViewport(uint32_t width, uint32_t height);
    void SetVertexBuffer(uint32_t resource, uint32_t stride, uint32_t offset);
    // r, g, b, a: F32 bits
    void ClearColor(const uint32_t rgba[4]);
    void DrawTriangles(uint32_t first_vertex, uint32_t vertex_count);

private:
    bool Begin(uint32_t command, uint32_t object, uint32_t dwords);
    void Dw(uint32_t v) { buf_[n_++] = v; }

    uint32_t* buf_;
    uint32_t cap_;
    uint32_t n_ = 0;
    bool overflow_ = false;
};

// The check the driver runs at boot (#48). In a context of its own:
//  1. set the state up and clear a color target: every pixel read back must
//     be the background (so nothing but the draw can make the triangle);
//  2. send one DRAW_VBO with three vertices, red, green and blue;
//  3. read back and look at every pixel: inside, the interpolated color;
//     outside, the background; those within a pixel of an edge are not judged.
// The guest copy is overwritten before each read-back. The CPU writes the
// three vertices and judges pixels: it never draws one.
struct DrawReport {
    Gpu3dResult result;
    const char* step;           // what failed ("open", "create", "upload", "clear",
                                // "clear-check", "draw", "draw-check", "close", "leak"), or nullptr
    uint32_t width, height;
    uint32_t submits, draws;    // command buffers and DRAW_VBO commands the device took
    uint32_t inside, outside, edge;     // pixels checked in step 3
    uint32_t center;            // the color at the triangle's centroid, 0xAARRGGBB
    uint32_t background;        // and at the top right corner
    uint32_t bad_x, bad_y;      // "*-check": the first wrong pixel, what came back and what was expected
    uint32_t got, want;
};

bool DrawTest(Gpu3d& gpu, DrawReport* out);

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
