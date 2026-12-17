// Drawing with VirGL (#48): command streams and the boot triangle. See
// include/drivers/gpu/virgl_draw.hpp and kernel/docs/virtio_gpu.md.

#include <drivers/gpu/virgl_draw.hpp>
#include <drivers/gpu/virtio_gpu_proto.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

uint32_t F32(int32_t n, uint32_t shift) {
    if (n == 0) return 0;
    const uint32_t sign = n < 0 ? 0x80000000u : 0;
    uint32_t m = n < 0 ? 0u - (uint32_t)n : (uint32_t)n;
    uint32_t e = 127 + 23 - shift;
    while (m >= (1u << 24)) { m >>= 1; ++e; }
    while (m < (1u << 23)) { m <<= 1; --e; }
    return sign | (e << 23) | (m & 0x7FFFFFu);
}

bool CommandStream::Begin(uint32_t command, uint32_t object, uint32_t dwords) {
    if (overflow_ || dwords > virgl_cmd::kMaxPayload || cap_ - n_ < dwords + 1) {
        overflow_ = true;
        return false;
    }
    Dw(virgl_cmd::Header(command, object, dwords));
    return true;
}

void CommandStream::CreateBlend(uint32_t handle) {
    if (!Begin(virgl_cmd::CREATE_OBJECT, virgl_cmd::OBJ_BLEND, 11)) return;
    Dw(handle);
    Dw(0);                                          // one state for all targets, no dithering
    Dw(0);                                          // logic op, unused
    for (uint32_t i = 0; i < 8; ++i) Dw(i == 0 ? virgl_cmd::BLEND_WRITE_RGBA : 0);
}

void CommandStream::CreateRasterizer(uint32_t handle) {
    if (!Begin(virgl_cmd::CREATE_OBJECT, virgl_cmd::OBJ_RASTERIZER, 9)) return;
    Dw(handle);
    Dw(virgl_cmd::RS_DEPTH_CLIP | virgl_cmd::RS_HALF_PIXEL_CENTER);     // cull none, fill both
    Dw(F32(1));                                     // point size
    Dw(0);                                          // point sprites
    Dw(0);                                          // line stipple, clip planes
    Dw(F32(1));                                     // line width
    Dw(0);                                          // polygon offset: units, scale, clamp
    Dw(0);
    Dw(0);
}

void CommandStream::CreateDsa(uint32_t handle) {
    if (!Begin(virgl_cmd::CREATE_OBJECT, virgl_cmd::OBJ_DSA, 5)) return;
    Dw(handle);
    for (uint32_t i = 0; i < 4; ++i) Dw(0);
}

void CommandStream::CreateShader(uint32_t handle, uint32_t stage, const char* tgsi) {
    uint32_t bytes = 0;
    while (tgsi[bytes]) ++bytes;
    ++bytes;                                        // its NUL travels too
    const uint32_t words = (bytes + 3) / 4;
    if (!Begin(virgl_cmd::CREATE_OBJECT, virgl_cmd::OBJ_SHADER, 5 + words)) return;
    Dw(handle);
    Dw(stage);
    Dw(bytes);                                      // whole: no continuation
    Dw(virgl_cmd::kShaderTokens);
    Dw(0);                                          // no stream output
    for (uint32_t w = 0; w < words; ++w) {
        uint32_t v = 0;
        for (uint32_t b = 0; b < 4 && w * 4 + b < bytes; ++b) {
            v |= (uint32_t)(uint8_t)tgsi[w * 4 + b] << (8 * b);
        }
        Dw(v);
    }
}

void CommandStream::CreateVertexElements(uint32_t handle, const VertexElement* e, uint32_t count) {
    if (count > virgl_cmd::kMaxPayload / 4) { overflow_ = true; return; }
    if (!Begin(virgl_cmd::CREATE_OBJECT, virgl_cmd::OBJ_VERTEX_ELEMENTS, 1 + 4 * count)) return;
    Dw(handle);
    for (uint32_t i = 0; i < count; ++i) {
        Dw(e[i].offset);
        Dw(0);                                      // per vertex, not per instance
        Dw(0);                                      // vertex buffer 0
        Dw(e[i].format);
    }
}

void CommandStream::CreateSurface(uint32_t handle, uint32_t resource, uint32_t format) {
    if (!Begin(virgl_cmd::CREATE_OBJECT, virgl_cmd::OBJ_SURFACE, 5)) return;
    Dw(handle);
    Dw(resource);
    Dw(format);
    Dw(0);                                          // level
    Dw(0);                                          // layers
}

void CommandStream::Bind(uint32_t object_type, uint32_t handle) {
    if (!Begin(virgl_cmd::BIND_OBJECT, object_type, 1)) return;
    Dw(handle);
}

void CommandStream::BindShader(uint32_t handle, uint32_t stage) {
    if (!Begin(virgl_cmd::BIND_SHADER, 0, 2)) return;
    Dw(handle);
    Dw(stage);
}

void CommandStream::SetFramebuffer(uint32_t color_surface, uint32_t depth_surface) {
    if (!Begin(virgl_cmd::SET_FRAMEBUFFER_STATE, 0, 3)) return;
    Dw(1);
    Dw(depth_surface);
    Dw(color_surface);
}

void CommandStream::SetViewport(uint32_t width, uint32_t height) {
    if (!Begin(virgl_cmd::SET_VIEWPORT_STATE, 0, 7)) return;
    Dw(0);                                          // first viewport
    Dw(F32((int32_t)width, 1));                     // scale
    Dw(F32(-(int32_t)height, 1));
    Dw(F32(1, 1));
    Dw(F32((int32_t)width, 1));                     // translate
    Dw(F32((int32_t)height, 1));
    Dw(F32(1, 1));
}

void CommandStream::SetVertexBuffer(uint32_t resource, uint32_t stride, uint32_t offset) {
    if (!Begin(virgl_cmd::SET_VERTEX_BUFFERS, 0, 3)) return;
    Dw(stride);
    Dw(offset);
    Dw(resource);
}

void CommandStream::ClearColor(const uint32_t rgba[4]) {
    if (!Begin(virgl_cmd::CLEAR, 0, 8)) return;
    Dw(virgl_cmd::CLEAR_COLOR0);
    for (uint32_t i = 0; i < 4; ++i) Dw(rgba[i]);
    Dw(0);                                          // depth, a double: 1.0
    Dw(0x3FF00000u);
    Dw(0);                                          // stencil
}

void CommandStream::DrawTriangles(uint32_t first_vertex, uint32_t vertex_count) {
    if (!Begin(virgl_cmd::DRAW_VBO, 0, 12)) return;
    Dw(first_vertex);
    Dw(vertex_count);
    Dw(virgl_cmd::PRIM_TRIANGLES);
    Dw(0);                                          // not indexed
    Dw(1);                                          // instances
    Dw(0);                                          // index bias
    Dw(0);                                          // first instance
    Dw(0);                                          // primitive restart, its index
    Dw(0);
    Dw(first_vertex);                               // lowest and highest vertex used
    Dw(first_vertex + (vertex_count ? vertex_count - 1 : 0));
    Dw(0);                                          // count from stream output
}

namespace {

// Handles of the test's objects
enum : uint32_t { kBlend = 1, kRaster, kDsa, kVs, kFs, kElements, kSurface };

// Position and color go through; the color is interpolated
const char kVertexShader[] =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: MOV OUT[1], IN[1]\n"
    "  2: END\n";
const char kFragmentShader[] =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: END\n";

// The target: powers of two, so the vertices below are exact in NDC, and not
// square, so swapped sides show. The triangle has no symmetry, so a flipped
// axis shows too.
constexpr uint32_t kWidth = 128, kHeight = 64;
constexpr uint32_t kWidthLog2 = 7, kHeightLog2 = 6;
struct Corner { int32_t x, y; uint8_t r, g, b; };   // pixels, y down
constexpr Corner kCorner[3] = {
    { 40, 6, 255, 0, 0 },
    { 12, 52, 0, 255, 0 },
    { 116, 58, 0, 0, 255 },
};
constexpr uint32_t kVertexBytes = 32;               // x y z w r g b a

// Background (1/4, 0, 1/2, 1): 63.75 and 127.5 round either way
constexpr uint32_t kBackground = 0xFF400080u;
constexpr int32_t kTolerance = 4;                   // per channel, of 255
constexpr uint8_t kPoison = 0xA5;

void Zero(void* p, uint32_t n) {
    uint8_t* b = (uint8_t*)p;
    for (uint32_t i = 0; i < n; ++i) b[i] = 0;
}

// B8G8R8A8 in memory, 0xAARRGGBB as a little-endian word
uint32_t Pixel(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool Near(uint32_t a, uint32_t b) {
    for (uint32_t s = 0; s < 32; s += 8) {
        const int32_t d = (int32_t)((a >> s) & 0xFF) - (int32_t)((b >> s) & 0xFF);
        if (d > kTolerance || d < -kTolerance) return false;
    }
    return true;
}

// Where a pixel center is, from the three edge functions (in half pixels)
enum class Where { Inside, Outside, Edge };
Where Classify(uint32_t px, uint32_t py, uint32_t* want) {
    const int32_t x = 2 * (int32_t)px + 1, y = 2 * (int32_t)py + 1;
    int32_t e[3], area = 0;
    bool outside = false, edge = false;
    for (int i = 0; i < 3; ++i) {
        // Opposite to corner i, positive towards it
        const Corner& a = kCorner[(i + 1) % 3];
        const Corner& b = kCorner[(i + 2) % 3];
        const int32_t dx = 2 * (b.x - a.x), dy = 2 * (b.y - a.y);
        e[i] = dy * (x - 2 * a.x) - dx * (y - 2 * a.y);
        area += e[i];
        // Within a pixel (two halves) of the edge's line?
        const int64_t near2 = 4 * ((int64_t)dx * dx + (int64_t)dy * dy);
        if ((int64_t)e[i] * e[i] < near2) edge = true;
        else if (e[i] < 0) outside = true;
    }
    if (outside) return Where::Outside;
    if (edge) return Where::Edge;
    uint32_t rgb[3] = {};
    for (int i = 0; i < 3; ++i) {
        rgb[0] += (uint32_t)e[i] * kCorner[i].r;
        rgb[1] += (uint32_t)e[i] * kCorner[i].g;
        rgb[2] += (uint32_t)e[i] * kCorner[i].b;
    }
    const uint32_t a = (uint32_t)area;
    for (uint32_t& c : rgb) c = (c + a / 2) / a;
    *want = 0xFF000000u | rgb[0] << 16 | rgb[1] << 8 | rgb[2];
    return Where::Inside;
}

bool Wrong(DrawReport* out, uint32_t x, uint32_t y, uint32_t got, uint32_t want) {
    out->bad_x = x;
    out->bad_y = y;
    out->got = got;
    out->want = want;
    return false;
}

// Every pixel of the target; triangle: expected there, or background only
bool Check(const uint8_t* data, uint32_t stride, bool triangle, DrawReport* out) {
    for (uint32_t y = 0; y < kHeight; ++y) {
        for (uint32_t x = 0; x < kWidth; ++x) {
            const uint32_t got = Pixel(data + y * stride + x * 4);
            uint32_t want = kBackground;
            if (triangle) {
                const Where w = Classify(x, y, &want);
                if (w == Where::Edge) { ++out->edge; continue; }
                if (w == Where::Inside) ++out->inside; else ++out->outside;
            }
            if (!Near(got, want)) return Wrong(out, x, y, got, want);
        }
    }
    return true;
}

void FillVertices(uint8_t* data) {
    uint32_t* v = (uint32_t*)data;
    for (const Corner& c : kCorner) {
        *v++ = F32(2 * c.x - (int32_t)kWidth, kWidthLog2);
        *v++ = F32((int32_t)kHeight - 2 * c.y, kHeightLog2);
        *v++ = 0;
        *v++ = F32(1);
        *v++ = F32(c.r ? 1 : 0);
        *v++ = F32(c.g ? 1 : 0);
        *v++ = F32(c.b ? 1 : 0);
        *v++ = F32(1);
    }
}

// Set up, clear, check; draw, check. Returns Ok, or names the step
Gpu3dResult Run(Gpu3d& gpu, uint32_t ctx, DrawReport* out) {
    Gpu3dResult r;
    uint32_t color = 0, vertices = 0, bytes = 0, stride = 0;
    out->step = "create";
    r = gpu.CreateResource(ctx, ResourceKind::Color, kWidth, kHeight, &color);
    if (r != Gpu3dResult::Ok) return r;
    r = gpu.CreateResource(ctx, ResourceKind::Vertex, 3 * kVertexBytes, 1, &vertices);
    if (r != Gpu3dResult::Ok) return r;
    uint8_t* pixels = gpu.Data(ctx, color, &bytes, &stride);
    FillVertices(gpu.Data(ctx, vertices));
    out->step = "upload";
    r = gpu.Upload(ctx, vertices);
    if (r != Gpu3dResult::Ok) return r;

    out->step = "clear";
    uint32_t buf[256];
    CommandStream setup(buf, sizeof buf / sizeof buf[0]);
    setup.CreateBlend(kBlend);
    setup.Bind(virgl_cmd::OBJ_BLEND, kBlend);
    setup.CreateRasterizer(kRaster);
    setup.Bind(virgl_cmd::OBJ_RASTERIZER, kRaster);
    setup.CreateDsa(kDsa);
    setup.Bind(virgl_cmd::OBJ_DSA, kDsa);
    setup.CreateShader(kVs, virgl_cmd::SHADER_VERTEX, kVertexShader);
    setup.BindShader(kVs, virgl_cmd::SHADER_VERTEX);
    setup.CreateShader(kFs, virgl_cmd::SHADER_FRAGMENT, kFragmentShader);
    setup.BindShader(kFs, virgl_cmd::SHADER_FRAGMENT);
    const CommandStream::VertexElement elements[2] = {
        { 0, virgl_hw::FORMAT_R32G32B32A32_FLOAT },
        { 16, virgl_hw::FORMAT_R32G32B32A32_FLOAT },
    };
    setup.CreateVertexElements(kElements, elements, 2);
    setup.Bind(virgl_cmd::OBJ_VERTEX_ELEMENTS, kElements);
    setup.CreateSurface(kSurface, color, virgl_hw::FORMAT_B8G8R8A8_UNORM);
    setup.SetFramebuffer(kSurface, 0);
    setup.SetViewport(kWidth, kHeight);
    setup.SetVertexBuffer(vertices, kVertexBytes, 0);
    const uint32_t background[4] = { F32(1, 2), F32(0), F32(1, 1), F32(1) };
    setup.ClearColor(background);
    if (setup.Overflowed()) return Gpu3dResult::BadArgs;
    r = gpu.Submit(ctx, setup.Data(), setup.Count());
    if (r != Gpu3dResult::Ok) return r;
    for (uint32_t i = 0; i < bytes; ++i) pixels[i] = kPoison;
    r = gpu.Download(ctx, color);
    if (r != Gpu3dResult::Ok) return r;
    out->step = "clear-check";
    if (!Check(pixels, stride, false, out)) return Gpu3dResult::Mismatch;

    out->step = "draw";
    CommandStream draw(buf, sizeof buf / sizeof buf[0]);
    draw.DrawTriangles(0, 3);
    r = gpu.Submit(ctx, draw.Data(), draw.Count());
    if (r != Gpu3dResult::Ok) return r;
    for (uint32_t i = 0; i < bytes; ++i) pixels[i] = kPoison;
    r = gpu.Download(ctx, color);
    if (r != Gpu3dResult::Ok) return r;
    out->step = "draw-check";
    const uint32_t cx = (uint32_t)(kCorner[0].x + kCorner[1].x + kCorner[2].x) / 3;
    const uint32_t cy = (uint32_t)(kCorner[0].y + kCorner[1].y + kCorner[2].y) / 3;
    out->center = Pixel(pixels + cy * stride + cx * 4);
    out->background = Pixel(pixels + (kWidth - 1) * 4);
    if (!Check(pixels, stride, true, out)) return Gpu3dResult::Mismatch;
    out->step = nullptr;
    return Gpu3dResult::Ok;
}

} // namespace

bool DrawTest(Gpu3d& gpu, DrawReport* out) {
    Zero(out, sizeof *out);
    out->width = kWidth;
    out->height = kHeight;
    const Gpu3d::Stats before = gpu.GetStats();
    uint32_t ctx = 0;
    out->step = "open";
    out->result = gpu.OpenContext("kos-draw-test", &ctx);
    if (out->result != Gpu3dResult::Ok) return false;
    out->result = Run(gpu, ctx, out);
    const Gpu3dResult closed = gpu.CloseContext(ctx);       // frees everything
    const Gpu3d::Stats& after = gpu.GetStats();
    out->submits = after.submits - before.submits;
    out->draws = after.draws - before.draws;
    if (out->result != Gpu3dResult::Ok) return false;
    if (closed != Gpu3dResult::Ok) {
        out->result = closed;
        out->step = "close";
    } else if (after.resources != before.resources || after.bytes != before.bytes ||
               after.contexts != before.contexts) {
        out->result = Gpu3dResult::Mismatch;
        out->step = "leak";
    }
    return out->result == Gpu3dResult::Ok;
}

}}}} // namespace kos::drivers::gpu::virtio_gpu
