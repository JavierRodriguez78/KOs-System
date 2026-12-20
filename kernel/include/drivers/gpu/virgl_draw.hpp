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
// The same for a wider n, rounded towards zero
uint32_t F32Wide(int64_t n, uint32_t shift);

// Writes VirGL commands into the caller's buffer. One that does not fit is
// left out whole and Overflowed() stays true: do not submit it then.
// Object handles are chosen by the caller, non-zero, one space per context.
class CommandStream {
public:
    CommandStream(uint32_t* buf, uint32_t capacity) : buf_(buf), cap_(capacity) {}
    const uint32_t* Data() const { return buf_; }
    uint32_t Count() const { return n_; }
    bool Overflowed() const { return overflow_; }

    // One color target, all four channels written. over: what is drawn is
    // laid over the target by its alpha, which its color is already
    // multiplied by; else it replaces it
    void CreateBlend(uint32_t handle, bool over = false);
    // Filled triangles, pixel centers at .5, depth clipping. cull: 0 (both
    // faces drawn), RS_CULL_BACK or RS_CULL_FRONT; the front is the face
    // seen counter-clockwise on screen
    void CreateRasterizer(uint32_t handle, uint32_t cull = 0);
    // No stencil or alpha test. depth: draw where strictly nearer, and
    // store the new depth; else no depth test
    void CreateDsa(uint32_t handle, bool depth = false);
    // TGSI text. stage: virgl_cmd::SHADER_*
    // tokens: room for the parsed shader, more for a long one
    void CreateShader(uint32_t handle, uint32_t stage, const char* tgsi, uint32_t tokens = 0);
    // Attributes in vertex buffer 0; offsets in bytes
    struct VertexElement { uint32_t offset, format; };
    void CreateVertexElements(uint32_t handle, const VertexElement* e, uint32_t count);
    // A BGRA8 texture a shader reads: its color, and its alpha or 1
    void CreateSamplerView(uint32_t handle, uint32_t resource, bool alpha = false);
    // The same for a ResourceKind::Float, all four channels
    void CreateFloatView(uint32_t handle, uint32_t resource);
    // Nearest texel, repeating, no mipmaps
    void CreateSampler(uint32_t handle);
    // A texture seen as a render target or depth buffer (level 0)
    void CreateSurface(uint32_t handle, uint32_t resource, uint32_t format);

    void DestroyObject(uint32_t object_type, uint32_t handle);

    void Bind(uint32_t object_type, uint32_t handle);
    // The fragment shader's texture and sampler 0
    void SetSamplerView(uint32_t handle) { SetSamplerViews(&handle, 1); }
    void BindSampler(uint32_t handle) { BindSamplers(handle, 1); }
    // Textures 0 on, and one sampler for the first `count`
    void SetSamplerViews(const uint32_t* handles, uint32_t count);
    void BindSamplers(uint32_t handle, uint32_t count);
    // The stage's CONST[0] on: dwords of F32 bits, 4 per constant
    void SetConstants(uint32_t stage, const uint32_t* dwords, uint32_t count);
    void BindShader(uint32_t handle, uint32_t stage);
    void SetFramebuffer(uint32_t color_surface, uint32_t depth_surface);
    // The whole width x height target, y up in NDC: y = +1 is row 0. Depth
    // z / w from -1..1 to 0..1, or to 0..1 - 2^-far_gap when far_gap is
    // given: then the far plane itself is nearer than a cleared buffer.
    // scanout: for a ResourceKind::Scanout, whose rows the host keeps
    // bottom up; it turns transfers over for such a target, but not drawing
    void SetViewport(uint32_t width, uint32_t height, uint32_t far_gap = 0, bool scanout = false, uint32_t x = 0);
    void SetVertexBuffer(uint32_t resource, uint32_t stride, uint32_t offset);
    // r, g, b, a: F32 bits
    void ClearColor(const uint32_t rgba[4]) { Clear(1u << 2, rgba); }
    // buffers: CLEAR_COLOR0 and CLEAR_DEPTH (to 1, the farthest)
    void Clear(uint32_t buffers, const uint32_t rgba[4]);
    void DrawTriangles(uint32_t first_vertex, uint32_t vertex_count);

private:
    void SamplerView(uint32_t handle, uint32_t resource, uint32_t format, uint32_t swizzle);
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

// The triangle "gputri" shows on the desktop (#49): it turns, and every
// frame is drawn by the device and copied back for the window. That copy is
// a diagnostic path, not the fast one (#52). Frame by frame the caller can
// leave the DRAW_VBO out: all the rest, copies included, stays the same, so
// what then goes missing is what the device rasterizes.
class TurningTriangle {
public:
    static constexpr uint32_t kWidth = 320, kHeight = 240;

    // A context with its target, vertices and state. On failure nothing is kept
    Gpu3dResult Open(Gpu3d& gpu);
    void Close(Gpu3d& gpu);
    uint32_t Context() const { return ctx_; }

    // Vertices for an angle (its cosine and sine, 16.16), clear, then one
    // DRAW_VBO if `draw`. Returns when the device has finished.
    Gpu3dResult Render(Gpu3d& gpu, int32_t cos, int32_t sin, bool draw);
    // The target -> Pixels(): the diagnostic copy, kReadBackBytes of them
    Gpu3dResult ReadBack(Gpu3d& gpu);
    static constexpr uint32_t kReadBackBytes = kWidth * kHeight * 4;
    // B8G8R8A8, rows kWidth * 4 bytes apart, top row first. Valid until Close
    const uint8_t* Pixels() const { return pixels_; }
    uint32_t Draws() const { return draws_; }       // DRAW_VBO commands the device took

    // What the last ReadBack holds: pixels that are not background, and
    // whether they are right (with a triangle: its area within 3% and the
    // mix of its three colors at the center; without: none at all)
    struct Seen { uint32_t pixels; uint32_t center; bool right; };
    Seen Look(bool triangle) const;
    static constexpr uint32_t kArea = 11972;        // 3 * sqrt(3) / 4 * 96^2

private:
    uint32_t ctx_ = 0, color_ = 0, vertices_ = 0;
    uint32_t draws_ = 0;
    uint8_t* pixels_ = nullptr;
    uint8_t* corners_ = nullptr;
};

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
