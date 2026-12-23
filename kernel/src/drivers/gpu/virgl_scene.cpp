// gfx3d's drawing with VirGL (#50): depth, culling and textures. See
// include/drivers/gpu/virgl_scene.hpp and kernel/docs/virtio_gpu.md.

#include <drivers/gpu/virgl_scene.hpp>
#include <kos/gfx_scene_reference.h>
#include <drivers/gpu/virtio_gpu_proto.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

namespace {

// Handles of the objects in the context
enum : uint32_t {
    kBlend = 1, kDsa, kVs, kFsColor, kFsTexture, kElements, kSampler, kColorSurface, kDepthSurface,
    kSecondSurface, kFsModulate,
    kRaster,                                    // + KOS_G3D_CULL_*: three of them
    kView = kRaster + 3,                        // + texture slot
};

// Position by the matrix in CONST[0..3], one row each
const char kVertexShader[] =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL IN[2]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "DCL OUT[2], GENERIC[1]\n"
    "DCL CONST[0..3]\n"
    "  0: DP4 OUT[0].x, IN[0], CONST[0]\n"
    "  1: DP4 OUT[0].y, IN[0], CONST[1]\n"
    "  2: DP4 OUT[0].z, IN[0], CONST[2]\n"
    "  3: DP4 OUT[0].w, IN[0], CONST[3]\n"
    "  4: MOV OUT[1], IN[1]\n"
    "  5: MOV OUT[2], IN[2]\n"
    "  6: END\n";
// gfx3d interpolates colors across the screen, textures in perspective
const char kColorShader[] =
    "FRAG\n"
    "DCL IN[0], GENERIC[1], LINEAR\n"
    "DCL OUT[0], COLOR\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: END\n";
const char kTextureShader[] =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\n"
    "DCL SVIEW[0], 2D, FLOAT\n"
    "  0: TEX OUT[0], IN[0], SAMP[0], 2D\n"
    "  1: END\n";
// KOS_G3D_TEXTURE_MODULATE: the texel times the color, interpolated on the
// screen like gfx3d's (LINEAR), channel by channel
const char kModulateShader[] =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL IN[1], GENERIC[1], LINEAR\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\n"
    "DCL SVIEW[0], 2D, FLOAT\n"
    "DCL TEMP[0]\n"
    "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n"
    "  1: MUL OUT[0], TEMP[0], IN[1]\n"
    "  2: END\n";

constexpr uint32_t kVertexBytes = 24;           // x y z, u v: floats; r g b a: bytes
constexpr uint32_t kVertexWords = kVertexBytes / 4;
constexpr uint32_t kSetupDwords = 400;
// gfx3d draws what lies on the far plane; a 24-bit buffer cleared to 1
// would reject it as not nearer
constexpr uint32_t kFarGap = 20;

// Repeats taken off a triangle's coordinates on one axis, so that a float
// keeps their fraction however far they go
int32_t Repeats(int32_t a, int32_t b, int32_t c) {
    int32_t m = a < b ? a : b;
    if (c < m) m = c;
    return (m >> KOS_FX_SHIFT) * 65536;
}

} // namespace

Gpu3dResult Scene3d::Open(Gpu3d& gpu, uint32_t width, uint32_t height, bool with_depth, uint32_t share_with) {
    *this = Scene3d();
    width_ = width;
    Gpu3dResult r = gpu.OpenContext("kos-gfx3d", &ctx_);
    if (r != Gpu3dResult::Ok) { ctx_ = 0; return r; }
    r = gpu.CreateResource(ctx_, ResourceKind::Color, width, height, &color_);
    if (r == Gpu3dResult::Ok && share_with) {
        r = gpu.CreateResource(ctx_, ResourceKind::Color, width, height, &other_);
        if (r == Gpu3dResult::Ok) r = gpu.Share(ctx_, color_, share_with);
        if (r == Gpu3dResult::Ok) r = gpu.Share(ctx_, other_, share_with);
    }
    if (r == Gpu3dResult::Ok && with_depth) r = gpu.CreateResource(ctx_, ResourceKind::Depth, width, height, &depth_);
    if (r == Gpu3dResult::Ok) r = gpu.CreateResource(ctx_, ResourceKind::Vertex, kBatch * kVertexBytes, 1, &vertices_);
    if (r == Gpu3dResult::Ok) {
        pixels_ = gpu.Data(ctx_, color_, nullptr, &stride_);
        batch_ = gpu.Data(ctx_, vertices_);
        uint32_t buf[kSetupDwords];
        CommandStream s(buf, kSetupDwords);
        s.CreateBlend(kBlend);
        s.Bind(virgl_cmd::OBJ_BLEND, kBlend);
        s.CreateRasterizer(kRaster + KOS_G3D_CULL_NONE);
        s.CreateRasterizer(kRaster + KOS_G3D_CULL_BACK, virgl_cmd::RS_CULL_BACK);
        s.CreateRasterizer(kRaster + KOS_G3D_CULL_FRONT, virgl_cmd::RS_CULL_FRONT);
        s.CreateDsa(kDsa, with_depth);
        s.Bind(virgl_cmd::OBJ_DSA, kDsa);
        s.CreateShader(kVs, virgl_cmd::SHADER_VERTEX, kVertexShader);
        s.BindShader(kVs, virgl_cmd::SHADER_VERTEX);
        s.CreateShader(kFsColor, virgl_cmd::SHADER_FRAGMENT, kColorShader);
        s.CreateShader(kFsTexture, virgl_cmd::SHADER_FRAGMENT, kTextureShader);
        s.CreateShader(kFsModulate, virgl_cmd::SHADER_FRAGMENT, kModulateShader);
        const CommandStream::VertexElement elements[3] = {
            { 0, virgl_hw::FORMAT_R32G32B32_FLOAT },
            { 12, virgl_hw::FORMAT_R32G32_FLOAT },
            { 20, virgl_hw::FORMAT_R8G8B8A8_UNORM },
        };
        s.CreateVertexElements(kElements, elements, 3);
        s.Bind(virgl_cmd::OBJ_VERTEX_ELEMENTS, kElements);
        s.CreateSampler(kSampler);
        s.BindSampler(kSampler);
        s.CreateSurface(kColorSurface, color_, virgl_hw::FORMAT_B8G8R8A8_UNORM);
        if (with_depth) s.CreateSurface(kDepthSurface, depth_, virgl_hw::FORMAT_S8_UINT_Z24_UNORM);
        if (other_) s.CreateSurface(kSecondSurface, other_, virgl_hw::FORMAT_B8G8R8A8_UNORM);
        s.SetFramebuffer(kColorSurface, with_depth ? (uint32_t)kDepthSurface : 0);
        s.SetViewport(width, height, kFarGap);
        s.SetVertexBuffer(vertices_, kVertexBytes, 0);
        r = s.Overflowed() ? Gpu3dResult::BadArgs : gpu.Submit(ctx_, s.Data(), s.Count());
    }
    // As kos_g3d_init: the first frame starts with the depth clear
    if (r == Gpu3dResult::Ok && with_depth) r = Clear(gpu, KOS_G3D_CLEAR_DEPTH, 0);
    if (r != Gpu3dResult::Ok) Close(gpu);
    return r;
}

void Scene3d::Close(Gpu3d& gpu) {
    if (ctx_) gpu.CloseContext(ctx_);           // with its resources
    *this = Scene3d();
}

Gpu3dResult Scene3d::Swap(Gpu3d& gpu) {
    if (!ctx_) return Gpu3dResult::BadContext;
    if (!other_) return Gpu3dResult::BadArgs;
    uint32_t buf[8];
    CommandStream s(buf, 8);
    s.SetFramebuffer(second_ ? kColorSurface : kSecondSurface, depth_ ? (uint32_t)kDepthSurface : 0);
    const Gpu3dResult r = gpu.Submit(ctx_, s.Data(), s.Count());
    if (r != Gpu3dResult::Ok) return r;
    front_ = color_;
    color_ = other_;
    other_ = front_;
    second_ = !second_;
    return r;
}

Gpu3dResult Scene3d::Clear(Gpu3d& gpu, uint32_t flags, uint32_t color) {
    if (!ctx_) return Gpu3dResult::BadContext;
    uint32_t buffers = 0, rgba[4];
    if (flags & KOS_G3D_CLEAR_COLOR) buffers |= virgl_cmd::CLEAR_COLOR0;
    if ((flags & KOS_G3D_CLEAR_DEPTH) && depth_) buffers |= virgl_cmd::CLEAR_DEPTH;
    if (!buffers) return Gpu3dResult::Ok;
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t c = (color >> (16 - 8 * i)) & 0xFF;
        rgba[i] = F32((int32_t)((c << 24) / 255), 24);
    }
    rgba[3] = F32(1);
    uint32_t buf[16];
    CommandStream s(buf, 16);
    s.Clear(buffers, rgba);
    return gpu.Submit(ctx_, s.Data(), s.Count());
}

Gpu3dResult Scene3d::Drop(Gpu3d& gpu, uint32_t slot) {
    uint32_t buf[4];
    CommandStream s(buf, 4);
    s.DestroyObject(virgl_cmd::OBJ_SAMPLER_VIEW, kView + slot);     // it holds the texture
    Gpu3dResult r = gpu.Submit(ctx_, s.Data(), s.Count());
    const Gpu3dResult freed = gpu.DestroyResource(ctx_, textures_[slot].resource);
    textures_[slot] = Texture{};
    return r != Gpu3dResult::Ok ? r : freed;
}

Gpu3dResult Scene3d::Use(Gpu3d& gpu, const kos_g3d_texture_t& t, uint32_t* slot) {
    uint32_t at = kTextures, oldest = 0;
    for (uint32_t i = 0; i < kTextures; ++i) {
        const Texture& x = textures_[i];
        if (x.resource && x.source == t.pixels && x.width == t.width && x.height == t.height && x.stride == t.stride) at = i;
        if (x.used < textures_[oldest].used) oldest = i;            // a free one is 0
    }
    Gpu3dResult r;
    bool changed = false;
    if (at == kTextures) {
        at = oldest;
        if (textures_[at].resource) {
            r = Drop(gpu, at);
            if (r != Gpu3dResult::Ok) return r;
        }
        Texture n = { 0, t.pixels, t.width, t.height, t.stride, 0 };
        r = gpu.CreateResource(ctx_, ResourceKind::Color, t.width, t.height, &n.resource);
        // No room: the textures not in use now make way, one by one
        for (uint32_t i = 0; i < kTextures && r == Gpu3dResult::NoMemory; ++i) {
            if (!textures_[i].resource) continue;
            const Gpu3dResult d = Drop(gpu, i);
            if (d != Gpu3dResult::Ok) return d;
            r = gpu.CreateResource(ctx_, ResourceKind::Color, t.width, t.height, &n.resource);
        }
        if (r != Gpu3dResult::Ok) return r;
        uint32_t buf[8];
        CommandStream s(buf, 8);
        s.CreateSamplerView(kView + at, n.resource);
        r = gpu.Submit(ctx_, s.Data(), s.Count());
        if (r != Gpu3dResult::Ok) { gpu.DestroyResource(ctx_, n.resource); return r; }
        textures_[at] = n;
        changed = true;
    }
    uint32_t bytes = 0, stride = 0;
    uint8_t* copy = gpu.Data(ctx_, textures_[at].resource, &bytes, &stride);
    if (!copy) return gpu.Lost() ? Gpu3dResult::Lost : Gpu3dResult::BadResource;
    for (uint32_t y = 0; y < t.height; ++y) {
        const uint32_t* from = (const uint32_t*)((const uint8_t*)t.pixels + y * t.stride);
        uint32_t* to = (uint32_t*)(copy + y * stride);
        for (uint32_t x = 0; x < t.width; ++x) {
            if (to[x] == from[x]) continue;
            to[x] = from[x];
            changed = true;
        }
    }
    if (changed) {
        r = gpu.Upload(ctx_, textures_[at].resource);
        if (r != Gpu3dResult::Ok) { if (!gpu.Lost()) Drop(gpu, at); return r; }     // the copy is ahead of the device
        ++uploads_;
    }
    textures_[at].used = ++clock_;
    *slot = at;
    return Gpu3dResult::Ok;
}

Gpu3dResult Scene3d::Draw(Gpu3d& gpu, const SceneDraw& d) {
    if (!ctx_) return Gpu3dResult::BadContext;
    const uint32_t total = d.indices ? d.index_count : d.vertex_count;
    if (total == 0) return Gpu3dResult::Ok;
    if (d.cull > KOS_G3D_CULL_FRONT || total % 3) return Gpu3dResult::BadArgs;
    uint32_t slot = 0;
    if (d.texture) {
        const Gpu3dResult r = Use(gpu, *d.texture, &slot);
        if (r != Gpu3dResult::Ok) return r;
    }
    // gfx3d's view volume is 0 <= z <= w, the device's -w <= z <= w
    uint32_t matrix[16];
    for (uint32_t i = 0; i < 16; ++i) {
        const kos_fx m = d.mvp->m[i];
        matrix[i] = i / 4 == 2 ? F32Wide(2 * (int64_t)m - d.mvp->m[i + 4], KOS_FX_SHIFT) : F32(m, KOS_FX_SHIFT);
    }

    uint32_t n = 0;
    for (uint32_t first = 0; first < total; first += n) {
        // The host writes buffers without waiting for the GPU to read them:
        // each draw gets its own part, and the buffer is reused after a fence
        if (used_ == kBatch) {
            const Gpu3dResult r = gpu.Fence(ctx_);
            if (r != Gpu3dResult::Ok) return r;
            used_ = 0;
        }
        n = total - first < kBatch - used_ ? total - first : kBatch - used_;
        uint32_t* out = (uint32_t*)(batch_ + used_ * kVertexBytes);
        for (uint32_t i = first; i < first + n; i += 3) {
            const kos_g3d_vertex_t* v[3];
            for (uint32_t k = 0; k < 3; ++k) v[k] = &d.vertices[d.indices ? d.indices[i + k] : i + k];
            const int32_t ru = Repeats(v[0]->u, v[1]->u, v[2]->u), rv = Repeats(v[0]->v, v[1]->v, v[2]->v);
            for (uint32_t k = 0; k < 3; ++k, out += kVertexWords) {
                out[0] = F32(v[k]->x, KOS_FX_SHIFT);
                out[1] = F32(v[k]->y, KOS_FX_SHIFT);
                out[2] = F32(v[k]->z, KOS_FX_SHIFT);
                out[3] = F32Wide((int64_t)v[k]->u - ru, KOS_FX_SHIFT);
                out[4] = F32Wide((int64_t)v[k]->v - rv, KOS_FX_SHIFT);
                const uint32_t c = v[k]->color;                     // 0x00RRGGBB -> bytes r g b a
                out[5] = 0xFF000000u | (c & 0xFF) << 16 | (c & 0xFF00) | ((c >> 16) & 0xFF);
            }
        }
        const Region part = { used_ * kVertexBytes, 0, n * kVertexBytes, 1 };
        Gpu3dResult r = gpu.Upload(ctx_, vertices_, &part);
        if (r != Gpu3dResult::Ok) return r;
        uint32_t buf[64];
        CommandStream s(buf, 64);
        s.Bind(virgl_cmd::OBJ_RASTERIZER, kRaster + d.cull);
        s.BindShader(!d.texture ? kFsColor : d.modulate ? kFsModulate : kFsTexture, virgl_cmd::SHADER_FRAGMENT);
        if (d.texture) s.SetSamplerView(kView + slot);
        s.SetConstants(virgl_cmd::SHADER_VERTEX, matrix, 16);
        s.DrawTriangles(used_, n);
        used_ += n;
        if (s.Overflowed()) return Gpu3dResult::BadArgs;
        r = gpu.Submit(ctx_, s.Data(), s.Count());
        if (r != Gpu3dResult::Ok) return r;
        ++draws_;
    }
    return Gpu3dResult::Ok;
}

Gpu3dResult Scene3d::ReadBack(Gpu3d& gpu) {
    if (!ctx_) return Gpu3dResult::BadContext;
    return gpu.Download(ctx_, color_);
}

Gpu3dResult Scene3d::UploadRows(Gpu3d& gpu, uint32_t first, uint32_t count) {
    if (!ctx_) return Gpu3dResult::BadContext;
    const Region rows = { 0, first, width_, count };
    return gpu.Upload(ctx_, color_, &rows);
}

// ------------------------------------------------------------- the check

namespace {

static_assert(SceneCheck::kBootAngle==KOS_SCENE_BOOT_ANGLE, "shared scene boot angle");
bool Near(uint32_t a, uint32_t b) {
    for (uint32_t s = 0; s < 24; s += 8) {
        const int32_t d = (int32_t)((a >> s) & 0xFF) - (int32_t)((b >> s) & 0xFF);
        if (d > SceneCheck::kTolerance || d < -SceneCheck::kTolerance) return false;
    }
    return true;
}

} // namespace

Gpu3dResult SceneCheck::Open(Gpu3d& gpu, uint32_t* work) {
    cpu_ = work;
    return scene_.Open(gpu, kWidth, kHeight, true);
}

void SceneCheck::Close(Gpu3d& gpu) {
    scene_.Close(gpu);
    cpu_ = nullptr;
}

Gpu3dResult SceneCheck::DrawDevice(Gpu3d& gpu, int32_t angle) {
    kos_scene_calls_t c;kos_scene_prepare(&c,angle);
    Gpu3dResult r = scene_.Clear(gpu, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, KOS_SCENE_BACKGROUND);
    for (uint32_t i = 0; i < KOS_SCENE_DRAWS && r == Gpu3dResult::Ok; ++i) {
        const auto& d=c.draw[i];
        const SceneDraw draw={d.mvp,d.cull,d.texture,d.vertices,d.vertex_count,d.indices,d.index_count,d.modulate!=0};
        r=scene_.Draw(gpu,draw);
    }
    return r;
}

void SceneCheck::DrawCpu(int32_t angle) {
    if (!cpu_) return;
    kos_scene_calls_t c;kos_scene_prepare(&c,angle);
    kos_g3d_context_t ctx;
    ctx.magic = 0;
    const kos_g3d_target_t target = { cpu_, kWidth, kHeight, kWidth * 4 };
    const kos_g3d_options_t software = { sizeof software, KOS_G3D_MODE_SOFTWARE, 0 };
    if (kos_g3d_init_ex(&ctx, &target, cpu_ + kWidth * kHeight, KOS_G3D_DEPTH_BYTES(kWidth, kHeight),
                        &software, nullptr) != KOS_GFX_OK) return;
    kos_scene_render(&ctx,&c,nullptr);
    kos_g3d_destroy(&ctx);
}

void SceneCheck::Compare(SceneReport* out) const {
    out->same = out->moved = out->wrong = out->drawn = 0;
    out->result = Gpu3dResult::Mismatch;
    out->step = "compare";
    uint32_t stride = 0;
    const uint8_t* device = scene_.Pixels(&stride);
    if (!device || !cpu_) return;
    for (uint32_t y = 0; y < kHeight; ++y) for (uint32_t x = 0; x < kWidth; ++x) {
        const uint32_t got = *(const uint32_t*)(device + y * stride + x * 4) & 0xFFFFFF;
        const uint32_t want = cpu_[y * kWidth + x] & 0xFFFFFF;
        if (want != KOS_SCENE_BACKGROUND) ++out->drawn;
        if (Near(got, want)) { ++out->same; continue; }
        bool neighbour = false;
        for (uint32_t ny = y ? y - 1 : 0; ny <= y + 1 && ny < kHeight; ++ny)
            for (uint32_t nx = x ? x - 1 : 0; nx <= x + 1 && nx < kWidth; ++nx)
                neighbour = neighbour || Near(got, cpu_[ny * kWidth + nx]);
        if (neighbour) { ++out->moved; continue; }
        if (!out->wrong++) { out->bad_x = x; out->bad_y = y; out->got = got; out->want = want; }
    }
    if (out->wrong <= kMaxWrong && out->moved <= kWidth * kHeight / kMovedShare && out->drawn > kWidth * kHeight / 4) {
        out->result = Gpu3dResult::Ok;
        out->step = nullptr;
    }
}

bool SceneTest(Gpu3d& gpu, uint32_t* work, SceneReport* out) {
    *out = SceneReport{};
    const Gpu3d::Stats before = gpu.GetStats();
    SceneCheck c;
    out->step = "open";
    out->result = c.Open(gpu, work);
    if (out->result != Gpu3dResult::Ok) return false;
    out->step = "draw";
    out->result = c.DrawDevice(gpu, SceneCheck::kBootAngle);
    if (out->result == Gpu3dResult::Ok) {
        out->step = "read";
        out->result = c.ReadDevice(gpu);
    }
    if (out->result == Gpu3dResult::Ok) {
        c.DrawCpu(SceneCheck::kBootAngle);
        c.Compare(out);
    }
    out->draws = c.Draws();
    c.Close(gpu);
    const Gpu3d::Stats& after = gpu.GetStats();
    if (out->result == Gpu3dResult::Ok &&
        (after.resources != before.resources || after.bytes != before.bytes || after.contexts != before.contexts ||
         after.stuck != before.stuck)) {
        out->result = Gpu3dResult::Mismatch;
        out->step = "leak";
    }
    return out->result == Gpu3dResult::Ok;
}

}}}} // namespace kos::drivers::gpu::virtio_gpu
