// The desktop put together by the device (#52): see
// include/drivers/gpu/virgl_present.hpp and kernel/docs/virtio_gpu.md.

#include <drivers/gpu/virgl_present.hpp>
#include <drivers/gpu/virtio_gpu_proto.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

namespace {

enum : uint32_t { kBlend = 1, kRaster, kDsa, kVs, kFs, kElements, kSampler, kScreen, kCheck, kView };

// A quad from (0, 0) to (1, 1), moved and sized by constants: its corners
// are its texture coordinates too
const char kVertexShader[] =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "DCL CONST[0..1]\n"
    "  0: MAD OUT[0], IN[0], CONST[0], CONST[1]\n"
    "  1: MOV OUT[1], IN[0]\n"
    "  2: END\n";
const char kFragmentShader[] =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\n"
    "DCL SVIEW[0], 2D, FLOAT\n"
    "  0: TEX OUT[0], IN[0], SAMP[0], 2D\n"
    "  1: END\n";

constexpr uint32_t kVertexBytes = 16;           // x y 0 1
constexpr uint32_t kQuadVertices = 6;
constexpr uint32_t kSetupDwords = 320;
constexpr uint32_t kQuadDwords = 40;            // Draw() writes 37
constexpr uint32_t kCheckW = 32, kCheckH = 16;

const uint32_t kBlack[4] = { 0, 0, 0, 0x3F800000u };

} // namespace

Gpu3dResult Presenter::Fail(Gpu3d& gpu, Gpu3dResult r, const char* step) {
    Close(gpu);
    step_ = step;
    return r;
}

Gpu3dResult Presenter::Texture(Gpu3d& gpu, uint32_t w, uint32_t h, const uint32_t* pixels, uint32_t* res) {
    Gpu3dResult r = gpu.CreateResource(ctx_, ResourceKind::Color, w, h, res);
    if (r != Gpu3dResult::Ok) return r;
    uint32_t* to = (uint32_t*)gpu.Data(ctx_, *res);     // zeroed
    for (uint32_t i = 0; pixels && i < w * h; ++i) to[i] = pixels[i];
    return gpu.Upload(ctx_, *res);
}

// The view is made and destroyed in the same stream: a program's frame may
// be gone before the next one, and its resource id be another's by then
void Presenter::Draw(CommandStream& s, const Quad& q, uint32_t width, uint32_t height) const {
    const int32_t w = (int32_t)width, h = (int32_t)height;
    // Pixels to clip space with a common divisor, w * h, in place of fractions
    const uint32_t c[8] = {
        F32(2 * (int32_t)q.at.w * h), F32(-2 * (int32_t)q.at.h * w), F32(1), F32(w * h),
        F32((2 * q.at.x - w) * h), F32((h - 2 * q.at.y) * w), 0, 0,
    };
    s.CreateSamplerView(kView, q.at.resource ? q.at.resource : black_, q.over);
    s.SetSamplerView(kView);
    s.SetConstants(virgl_cmd::SHADER_VERTEX, c, 8);
    s.DrawTriangles(0, kQuadVertices);
    s.DestroyObject(virgl_cmd::OBJ_SAMPLER_VIEW, kView);
}

Gpu3dResult Presenter::Open(Gpu3d& gpu, uint32_t width, uint32_t height, uint32_t scanout,
                            const uint32_t* cursor, uint32_t cursor_w, uint32_t cursor_h) {
    *this = Presenter();
    if (!width || !height || width > 2048 || height > 2048 || !cursor || !cursor_w || !cursor_h ||
        cursor_w > kMaxCursor || cursor_h > kMaxCursor) return Gpu3dResult::BadArgs;
    Gpu3dResult r = gpu.OpenContext("kos-desktop", &ctx_);
    if (r != Gpu3dResult::Ok) { ctx_ = 0; step_ = "open"; return r; }
    width_ = width;
    height_ = height;
    cursor_w_ = cursor_w;
    cursor_h_ = cursor_h;
    r = gpu.CreateResource(ctx_, ResourceKind::Scanout, width, height, &scanout_);
    if (r == Gpu3dResult::Ok) r = Texture(gpu, width, height, nullptr, &desktop_);
    if (r == Gpu3dResult::Ok) r = Texture(gpu, cursor_w, cursor_h, cursor, &cursor_);
    if (r == Gpu3dResult::Ok) r = Texture(gpu, 1, 1, nullptr, &black_);
    if (r == Gpu3dResult::Ok) r = gpu.CreateResource(ctx_, ResourceKind::Vertex, kQuadVertices * kVertexBytes, 1, &vertices_);
    if (r == Gpu3dResult::Ok) {
        uint32_t* v = (uint32_t*)gpu.Data(ctx_, vertices_);
        static const uint8_t corner[kQuadVertices][2] = { {0, 0}, {0, 1}, {1, 1}, {0, 0}, {1, 1}, {1, 0} };
        for (uint32_t i = 0; i < kQuadVertices; ++i) {
            v[4 * i] = F32(corner[i][0]);
            v[4 * i + 1] = F32(corner[i][1]);
            v[4 * i + 2] = 0;
            v[4 * i + 3] = F32(1);
        }
        r = gpu.Upload(ctx_, vertices_);
    }
    if (r != Gpu3dResult::Ok) return Fail(gpu, r, "create");
    desktop_pixels_ = (uint32_t*)gpu.Data(ctx_, desktop_);

    uint32_t buf[kSetupDwords];
    CommandStream s(buf, kSetupDwords);
    s.CreateBlend(kBlend, true);
    s.Bind(virgl_cmd::OBJ_BLEND, kBlend);
    s.CreateRasterizer(kRaster);
    s.Bind(virgl_cmd::OBJ_RASTERIZER, kRaster);
    s.CreateDsa(kDsa);
    s.Bind(virgl_cmd::OBJ_DSA, kDsa);
    s.CreateShader(kVs, virgl_cmd::SHADER_VERTEX, kVertexShader);
    s.BindShader(kVs, virgl_cmd::SHADER_VERTEX);
    s.CreateShader(kFs, virgl_cmd::SHADER_FRAGMENT, kFragmentShader);
    s.BindShader(kFs, virgl_cmd::SHADER_FRAGMENT);
    const CommandStream::VertexElement corner = { 0, virgl_hw::FORMAT_R32G32B32A32_FLOAT };
    s.CreateVertexElements(kElements, &corner, 1);
    s.Bind(virgl_cmd::OBJ_VERTEX_ELEMENTS, kElements);
    s.CreateSampler(kSampler);
    s.BindSampler(kSampler);
    s.SetVertexBuffer(vertices_, kVertexBytes, 0);
    s.CreateSurface(kScreen, scanout_, virgl_hw::FORMAT_B8G8R8A8_UNORM);
    r = s.Overflowed() ? Gpu3dResult::BadArgs : gpu.Submit(ctx_, s.Data(), s.Count());
    if (r != Gpu3dResult::Ok) return Fail(gpu, r, "setup");

    r = Check(gpu);
    if (r != Gpu3dResult::Ok) return Fail(gpu, r, "check");

    CommandStream t(buf, kSetupDwords);
    t.SetFramebuffer(kScreen, 0);
    t.SetViewport(width, height, 0, true);
    t.Clear(virgl_cmd::CLEAR_COLOR0, kBlack);
    r = gpu.Submit(ctx_, t.Data(), t.Count());
    if (r == Gpu3dResult::Ok) r = gpu.SetScanout(ctx_, scanout_, scanout);
    if (r == Gpu3dResult::Ok) r = gpu.Flush(ctx_, scanout_);
    if (r != Gpu3dResult::Ok) return Fail(gpu, r, "scanout");
    return r;
}

// An opaque frame of four colors, scaled up, over another, partly off the
// target, and over them a desktop with a hole, a half transparent column and its own colors
Gpu3dResult Presenter::Check(Gpu3d& gpu) {
    uint32_t over[kCheckW * kCheckH], target = 0, below = 0, above = 0;
    static const uint32_t frame[4] = { 0x00C02010, 0x0020C010, 0x001020C0, 0x00C0C0C0 };   // its alpha is ignored
    for (uint32_t y = 0; y < kCheckH; ++y) for (uint32_t x = 0; x < kCheckW; ++x)
        over[y * kCheckW + x] = x < 8 ? 0xFF000000u | x << 19 | y << 4 : x < 12 ? 0x80000000u : 0;
    Gpu3dResult r = Texture(gpu, 2, 2, frame, &below);
    if (r == Gpu3dResult::Ok) r = Texture(gpu, kCheckW, kCheckH, over, &above);
    if (r == Gpu3dResult::Ok) r = gpu.CreateResource(ctx_, ResourceKind::Color, kCheckW, kCheckH, &target);
    if (r != Gpu3dResult::Ok) return r;
    uint32_t buf[200];
    CommandStream s(buf, 200);
    s.CreateSurface(kCheck, target, virgl_hw::FORMAT_B8G8R8A8_UNORM);
    s.SetFramebuffer(kCheck, 0);
    s.SetViewport(kCheckW, kCheckH);
    s.Clear(virgl_cmd::CLEAR_COLOR0, kBlack);
    const Layer back = { 0, 0, kCheckW, kCheckH, below };
    const Layer at = { 4, -4, 20, 16, below }, all = { 0, 0, kCheckW, kCheckH, above };     // x 4..23, y 0..11
    Draw(s, { back, false }, kCheckW, kCheckH);
    Draw(s, { at, false }, kCheckW, kCheckH);
    Draw(s, { all, true }, kCheckW, kCheckH);
    r = s.Overflowed() ? Gpu3dResult::BadArgs : gpu.Submit(ctx_, s.Data(), s.Count());
    if (r == Gpu3dResult::Ok) r = gpu.Download(ctx_, target);
    if (r != Gpu3dResult::Ok) return r;
    const uint32_t* got = (const uint32_t*)gpu.Data(ctx_, target);
    for (uint32_t y = 0; y < kCheckH; ++y) for (uint32_t x = 0; x < kCheckW; ++x) {
        uint32_t want = frame[(y >= kCheckH / 2 ? 2 : 0) + (x >= kCheckW / 2 ? 1 : 0)];
        if (x >= 4 && x < 24 && y < 12) want = frame[(y >= 4 ? 2 : 0) + (x >= 14 ? 1 : 0)];
        if (x < 8) want = over[y * kCheckW + x] & 0xFFFFFFu;
        else if (x < 12) want = (want >> 1) & 0x7F7F7Fu;        // 127 / 255 of it
        for (uint32_t k = 0; k < 24; k += 8) {
            const int32_t d = (int32_t)(got[y * kCheckW + x] >> k & 0xFF) - (int32_t)(want >> k & 0xFF);
            if (d < -2 || d > 2) return Gpu3dResult::Mismatch;
        }
    }
    CommandStream t(buf, 200);
    t.SetFramebuffer(kScreen, 0);
    t.DestroyObject(virgl_cmd::OBJ_SURFACE, kCheck);
    r = gpu.Submit(ctx_, t.Data(), t.Count());
    const uint32_t done[3] = { target, below, above };
    for (uint32_t i = 0; i < 3; ++i) {
        const Gpu3dResult d = gpu.DestroyResource(ctx_, done[i]);
        if (r == Gpu3dResult::Ok) r = d;
    }
    return r;
}

void Presenter::Close(Gpu3d& gpu) {
    if (ctx_) gpu.CloseContext(ctx_);           // with its resources: the scanout shows nothing
    *this = Presenter();
}

Gpu3dResult Presenter::Upload(Gpu3d& gpu, const Region& part) {
    if (!ctx_) return Gpu3dResult::BadContext;
    return gpu.Upload(ctx_, desktop_, &part);
}

Gpu3dResult Presenter::Compose(Gpu3d& gpu, const Layer* layers, uint32_t count, int32_t cursor_x, int32_t cursor_y) {
    if (!ctx_) return Gpu3dResult::BadContext;
    if (count > kMaxLayers) return Gpu3dResult::BadArgs;
    uint32_t buf[16 + kQuadDwords * (kMaxLayers + 2)];
    CommandStream s(buf, sizeof buf / 4);
    s.Clear(virgl_cmd::CLEAR_COLOR0, kBlack);
    for (uint32_t i = 0; i < count; ++i) Draw(s, { layers[i], false }, width_, height_);
    Draw(s, { { 0, 0, width_, height_, desktop_ }, true }, width_, height_);
    Draw(s, { { cursor_x, cursor_y, cursor_w_, cursor_h_, cursor_ }, true }, width_, height_);
    return s.Overflowed() ? Gpu3dResult::BadArgs : gpu.Submit(ctx_, s.Data(), s.Count());
}

Gpu3dResult Presenter::Show(Gpu3d& gpu, const Region& part) {
    if (!ctx_) return Gpu3dResult::BadContext;
    return gpu.Flush(ctx_, scanout_, &part);
}

}}}} // namespace kos::drivers::gpu::virtio_gpu
