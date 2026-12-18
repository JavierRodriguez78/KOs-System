// Host tests of depth, culling and textures with VirGL (virgl_scene, #50),
// against a simulated virtio-gpu whose renderer is its own, in floating
// point, and libgfx3d as the reference.
//   cmake --build <build> --target virtio_tests

#include "scene_renderer.hpp"

static std::vector<uint32_t> g_work(SceneCheck::kWorkBytes / 4);

static void test_scene() {
    std::printf("the scene, device against CPU\n");
    SceneRig t;
    SceneReport r;
    EXPECT(SceneTest(t.g3d, g_work.data(), &r));
    std::printf("  same %u, moved %u, wrong %u, drawn %u (%s%s)\n", r.same, r.moved, r.wrong, r.drawn,
                Gpu3dResultName(r.result), r.step ? r.step : "");
    EXPECT(r.draws == 4 && t.r.draws == 4 && t.r.dropped == 0 && t.r.bad == 0);
    EXPECT(r.same + r.moved + r.wrong == SceneCheck::kWidth * SceneCheck::kHeight);
    EXPECT(t.Clean() && t.gpu.protocol_errors == 0);
    t.mem.scattered = true;
    EXPECT(SceneTest(t.g3d, g_work.data(), &r) && t.Clean() && t.r.bad == 0);
    // All the way round
    SceneCheck c;
    EXPECT(c.Open(t.g3d, g_work.data()) == Gpu3dResult::Ok);
    uint32_t most = 0, worst = 0;
    for (int32_t angle = 0; angle < 2 * KOS_G3D_TURN; angle += 1777) {
        c.DrawCpu(angle);
        EXPECT(c.DrawDevice(t.g3d, angle) == Gpu3dResult::Ok && c.ReadDevice(t.g3d) == Gpu3dResult::Ok);
        c.Compare(&r);
        EXPECT(r.result == Gpu3dResult::Ok);
        if (r.result != Gpu3dResult::Ok) std::printf("  angle %d: moved %u, wrong %u at %u,%u got %06x want %06x\n", angle, r.moved, r.wrong, r.bad_x, r.bad_y, r.got, r.want);
        if (r.moved > most) most = r.moved;
        if (r.wrong > worst) worst = r.wrong;
    }
    std::printf("  at most %u pixels moved, %u wrong\n", most, worst);
    EXPECT(most < 60 && worst <= 2);                // far from the limits
    // Enough frames to fill the vertex buffer more than once
    for (int i = 0; i < 160; ++i) EXPECT(c.DrawDevice(t.g3d, 0) == Gpu3dResult::Ok);
    EXPECT(t.gpu.overwritten == 0);
    c.Close(t.g3d);
    EXPECT(t.Clean());
}

static void test_wrong() {
    std::printf("drawing that goes wrong is found\n");
    struct Fault { const char* name; bool SceneRenderer::* flag; };
    const Fault faults[] = {
        { "no depth test", &SceneRenderer::no_depth_test }, { "depth reversed", &SceneRenderer::depth_reversed },
        { "cull swapped", &SceneRenderer::cull_swapped }, { "affine textures", &SceneRenderer::affine },
        { "linear filter", &SceneRenderer::linear_filter }, { "no repeat", &SceneRenderer::clamp },
        { "u and v swapped", &SceneRenderer::swap_uv }, { "red and blue swapped", &SceneRenderer::swap_rb },
        { "no texture", &SceneRenderer::no_texture }, { "no matrix", &SceneRenderer::ignore_constants },
        { "depth not cleared", &SceneRenderer::no_clear_depth }, { "a pixel to the right", &SceneRenderer::shift_x },
        { "color in perspective", &SceneRenderer::color_perspective }, { "a triangle short", &SceneRenderer::skip_last },
        { "texture not tinted", &SceneRenderer::no_tint },
    };
    for (const Fault& f : faults) {
        SceneRig t;
        t.r.*f.flag = true;
        SceneReport r;
        const bool ok = SceneTest(t.g3d, g_work.data(), &r);
        std::printf("  %-22s moved %5u, wrong %5u%s\n", f.name, r.moved, r.wrong, ok ? "  NOT FOUND" : "");
        // Far from the limits too
        EXPECT(r.wrong > 10 * SceneCheck::kMaxWrong || r.moved > 2 * SceneCheck::kWidth * SceneCheck::kHeight / SceneCheck::kMovedShare);
        EXPECT(!ok && r.result == Gpu3dResult::Mismatch && !std::strcmp(r.step, "compare") && t.Clean());
    }
    SceneRig t;
    t.gpu.on_submit = nullptr;                  // takes everything, does nothing
    SceneReport r;
    EXPECT(!SceneTest(t.g3d, g_work.data(), &r) && !std::strcmp(r.step, "compare"));
}

// A 32 x 32 target, seen straight on: x, y in -1..1, z in 0..1
static kos_g3d_mat4_t Identity() { kos_g3d_mat4_t m; kos_g3d_mat4_identity(&m); return m; }
static uint32_t At(const Scene3d& s, uint32_t x, uint32_t y) {
    uint32_t stride = 0, v;
    const uint8_t* p = s.Pixels(&stride);
    std::memcpy(&v, p + y * stride + x * 4, 4);
    return v & 0xFFFFFF;
}
static std::vector<kos_g3d_vertex_t> Quad(kos_fx z, uint32_t color, kos_fx u0 = 0, kos_fx u1 = KOS_FX_ONE) {
    const kos_fx a = -KOS_FX_ONE, b = KOS_FX_ONE;
    const kos_g3d_vertex_t tl = { a, b, z, u0, 0, color }, bl = { a, a, z, u0, KOS_FX_ONE, color },
                           br = { b, a, z, u1, KOS_FX_ONE, color }, tr = { b, b, z, u1, 0, color };
    return { tl, bl, br, tl, br, tr };
}
static SceneDraw Plain(const kos_g3d_mat4_t& m, const std::vector<kos_g3d_vertex_t>& v, const kos_g3d_texture_t* t = nullptr,
                       uint32_t cull = KOS_G3D_CULL_BACK) {
    return { &m, cull, t, v.data(), (uint32_t)v.size(), nullptr, 0 };
}

static void test_rules() {
    std::printf("depth, culling and clears\n");
    const kos_g3d_mat4_t m = Identity();
    SceneRig t;
    Scene3d s;
    EXPECT(s.Clear(t.g3d, 3, 0) == Gpu3dResult::BadContext && s.ReadBack(t.g3d) == Gpu3dResult::BadContext);
    EXPECT(s.Open(t.g3d, 32, 32, true) == Gpu3dResult::Ok);
    auto draw = [&](kos_fx z, uint32_t color, uint32_t cull = KOS_G3D_CULL_BACK) {
        const auto q = Quad(z, color);
        EXPECT(s.Draw(t.g3d, Plain(m, q, nullptr, cull)) == Gpu3dResult::Ok && s.ReadBack(t.g3d) == Gpu3dResult::Ok);
        return At(s, 16, 16);
    };
    EXPECT(s.Clear(t.g3d, KOS_G3D_CLEAR_COLOR, 0x123456) == Gpu3dResult::Ok);
    // On the far plane: drawn, as gfx3d does; then nearer; equal and farther are not
    EXPECT(draw(KOS_FX_ONE, 0x010203) == 0x010203);
    EXPECT(draw(KOS_FX_HALF, 0xAABBCC) == 0xAABBCC);
    EXPECT(draw(KOS_FX_HALF, 0x111111) == 0xAABBCC && draw(KOS_FX_ONE, 0x111111) == 0xAABBCC);
    EXPECT(draw(0, 0xFFFFFF) == 0xFFFFFF);
    // Color alone, depth alone
    EXPECT(s.Clear(t.g3d, KOS_G3D_CLEAR_COLOR, 0x00FF7F) == Gpu3dResult::Ok);
    EXPECT(draw(KOS_FX_HALF, 0x222222) == 0x00FF7F);
    EXPECT(s.Clear(t.g3d, KOS_G3D_CLEAR_DEPTH, 0xFFFFFF) == Gpu3dResult::Ok);
    EXPECT(draw(KOS_FX_HALF, 0x222222) == 0x222222);
    // Counter-clockwise faces the viewer
    EXPECT(s.Clear(t.g3d, 3, 0) == Gpu3dResult::Ok);
    EXPECT(draw(KOS_FX_HALF, 0x333333, KOS_G3D_CULL_FRONT) == 0);
    EXPECT(draw(KOS_FX_HALF, 0x333333, KOS_G3D_CULL_NONE) == 0x333333);
    auto bad = Plain(m, Quad(0, 0));
    const auto keep = Quad(0, 0);
    bad.vertices = keep.data();
    bad.cull = 3;
    EXPECT(s.Draw(t.g3d, bad) == Gpu3dResult::BadArgs);
    bad.cull = 0; bad.vertex_count = 4;
    EXPECT(s.Draw(t.g3d, bad) == Gpu3dResult::BadArgs);
    bad.vertex_count = 0;
    EXPECT(s.Draw(t.g3d, bad) == Gpu3dResult::Ok);
    s.Close(t.g3d);
    EXPECT(t.Clean());
    // Without a depth buffer: in order
    EXPECT(s.Open(t.g3d, 32, 32, false) == Gpu3dResult::Ok && t.g3d.GetStats().resources == 2);
    EXPECT(s.Clear(t.g3d, KOS_G3D_CLEAR_DEPTH, 0) == Gpu3dResult::Ok);
    EXPECT(draw(0, 0x444444) == 0x444444 && draw(KOS_FX_ONE, 0x555555) == 0x555555);
    s.Close(t.g3d);
    EXPECT(t.Clean() && t.r.bad == 0 && t.r.dropped == 0 && t.gpu.protocol_errors == 0);
}

static void test_textures() {
    std::printf("textures\n");
    const kos_g3d_mat4_t m = Identity();
    SceneRig t;
    Scene3d s;
    EXPECT(s.Open(t.g3d, 32, 32, false) == Gpu3dResult::Ok);
    const uint32_t base = t.g3d.GetStats().resources;
    // 2 x 2 with a wide stride and rubbish in the top byte and the gap
    uint32_t px[8] = { 0xFF102030, 0x00405060, 0xDEADBEEF, 0xDEADBEEF, 0x80708090, 0x01A0B0C0, 0xDEADBEEF, 0xDEADBEEF };
    const kos_g3d_texture_t tex = { px, 2, 2, 16 };
    const auto q = Quad(0, 0);
    auto show = [&](const std::vector<kos_g3d_vertex_t>& v, const kos_g3d_texture_t& x) {
        EXPECT(s.Draw(t.g3d, Plain(m, v, &x)) == Gpu3dResult::Ok && s.ReadBack(t.g3d) == Gpu3dResult::Ok);
    };
    show(q, tex);
    EXPECT(At(s, 4, 4) == 0x102030 && At(s, 28, 4) == 0x405060 && At(s, 4, 28) == 0x708090 && At(s, 28, 28) == 0xA0B0C0);
    EXPECT(s.TextureUploads() == 1);
    show(q, tex);
    EXPECT(s.TextureUploads() == 1);                // unchanged: not sent again
    px[1] = 0x00ABCDEF;                             // changed in place: gfx3d would show it
    show(q, tex);
    EXPECT(s.TextureUploads() == 2 && At(s, 28, 4) == 0xABCDEF);
    px[2] = 1;                                      // the gap between rows does not matter
    show(q, tex);
    EXPECT(s.TextureUploads() == 2);
    // Far repeats, both signs: the same picture as near zero
    for (int32_t r : { 1, -1, 30000, -30000 }) {
        show(Quad(0, 0, KOS_FX_INT(r), KOS_FX_INT(r) + KOS_FX_ONE), tex);
        EXPECT(At(s, 4, 4) == 0x102030 && At(s, 28, 4) == 0xABCDEF && At(s, 15, 28) == 0x708090 && At(s, 16, 28) == 0xA0B0C0);
    }
    // More textures than are kept: the oldest goes, nothing piles up
    std::vector<std::vector<uint32_t>> many(9);
    for (int round = 0; round < 3; ++round) for (uint32_t i = 0; i < 9; ++i) {
        many[i].assign(16, 0x010101u * (i + 1));
        const kos_g3d_texture_t x = { many[i].data(), 4, 4, 16 };
        show(q, x);
        EXPECT(At(s, 10, 10) == 0x010101u * (i + 1) && t.g3d.GetStats().resources <= base + Scene3d::kTextures);
    }
    s.Close(t.g3d);
    EXPECT(t.Clean() && t.r.bad == 0 && t.r.dropped == 0 && t.gpu.protocol_errors == 0);
    // The largest: several fill the budget, and older ones make way
    EXPECT(s.Open(t.g3d, 1024, 1024, true) == Gpu3dResult::Ok);
    std::vector<uint32_t> big(1024 * 1024);
    uint32_t others = 0, ctx = 0;
    EXPECT(t.g3d.OpenContext("other", &ctx) == Gpu3dResult::Ok);
    while (t.g3d.CreateResource(ctx, ResourceKind::Color, 1024, 1024, &others) == Gpu3dResult::Ok &&
           t.g3d.GetStats().bytes < Gpu3d::kMaxTotalBytes - (9u << 20)) {}
    for (uint32_t i = 0; i < 4; ++i) {
        // The same texels seen with another stride are another texture
        const kos_g3d_texture_t x = { big.data() + i, 512, 1024, 4096 };
        EXPECT(s.Draw(t.g3d, Plain(m, q, &x)) == Gpu3dResult::Ok);
        const kos_g3d_texture_t y = { big.data(), 1024, 1024, 4096 };
        EXPECT(s.Draw(t.g3d, Plain(m, q, &y)) == Gpu3dResult::Ok);
    }
    s.Close(t.g3d);
    t.g3d.CloseContext(ctx);
    EXPECT(t.Clean() && t.r.bad == 0 && t.r.dropped == 0);
}

static void test_batches() {
    std::printf("many triangles\n");
    const kos_g3d_mat4_t m = Identity();
    SceneRig t;
    Scene3d s;
    EXPECT(s.Open(t.g3d, 8, 8, true) == Gpu3dResult::Ok && s.Clear(t.g3d, 3, 0) == Gpu3dResult::Ok);
    // Tiny ones out of sight, and the quad in the last two triangles
    std::vector<kos_g3d_vertex_t> v(Scene3d::kBatch * 2, kos_g3d_vertex_t{ 0, 0, 0, 0, 0, 0 });
    for (const auto& q : Quad(0, 0x0A0B0C)) v.push_back(q);
    EXPECT(s.Draw(t.g3d, Plain(m, v)) == Gpu3dResult::Ok && s.ReadBack(t.g3d) == Gpu3dResult::Ok);
    EXPECT(s.Draws() == 3 && t.r.draws == 3 && t.r.max_vertices == Scene3d::kBatch && At(s, 4, 4) == 0x0A0B0C);
    // Indexed: the same quad from 4 corners
    const auto q = Quad(0, 0x0D0E0F);
    const std::vector<kos_g3d_vertex_t> four = { q[0], q[1], q[2], q[5] };
    const uint16_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    const SceneDraw d = { &m, KOS_G3D_CULL_BACK, nullptr, four.data(), 4, idx, 6 };
    EXPECT(s.Clear(t.g3d, 3, 0) == Gpu3dResult::Ok && s.Draw(t.g3d, d) == Gpu3dResult::Ok && s.ReadBack(t.g3d) == Gpu3dResult::Ok);
    EXPECT(t.gpu.overwritten == 0);
    EXPECT(At(s, 0, 0) == 0x0D0E0F && At(s, 7, 7) == 0x0D0E0F && At(s, 7, 0) == 0x0D0E0F);
    s.Close(t.g3d);
    EXPECT(t.Clean() && t.r.bad == 0);
}

static void test_errors() {
    std::printf("refusals and silence at every command\n");
    for (uint32_t type : { cmd::CTX_CREATE, cmd::RESOURCE_CREATE_3D, cmd::RESOURCE_ATTACH_BACKING, cmd::CTX_ATTACH_RESOURCE,
                           cmd::TRANSFER_TO_HOST_3D, cmd::SUBMIT_3D, cmd::TRANSFER_FROM_HOST_3D, cmd::CTX_DETACH_RESOURCE,
                           cmd::RESOURCE_UNREF, cmd::CTX_DESTROY }) {
        size_t times;
        { SceneRig t; SceneReport r; SceneTest(t.g3d, g_work.data(), &r); times = t.gpu.count(type); }
        EXPECT(times > 0);
        for (uint32_t skip = 0; skip < times; ++skip) {
            SceneRig t;
            t.gpu.refuse = type;
            t.gpu.refuse_skip = skip;
            SceneReport r;
            const bool ok = SceneTest(t.g3d, g_work.data(), &r);
            // A refused goodbye does not spoil the picture; a resource kept is a leak
            if (type != cmd::CTX_DESTROY && type != cmd::CTX_DETACH_RESOURCE) EXPECT(!ok && r.step);
            EXPECT(t.g3d.GetStats().contexts == 0 && t.g3d.GetStats().resources == 0 && !t.g3d.Lost());
            SceneRig h;
            h.gpu.hang = type;
            h.gpu.hang_skip = skip;
            SceneTest(h.g3d, g_work.data(), &r);
            EXPECT(h.g3d.Lost() && h.g3d.GetStats().contexts == 0 && h.mem.LiveBytes() == h.g3d.GetStats().abandoned_bytes);
        }
    }
    SceneRig t;
    t.mem.fail_alloc = true;
    SceneReport r;
    EXPECT(!SceneTest(t.g3d, g_work.data(), &r) && r.result == Gpu3dResult::NoMemory && !std::strcmp(r.step, "open") && t.Clean());
    // A texture that could not be sent is sent again at the next draw
    SceneRig u;
    Scene3d s;
    const kos_g3d_mat4_t m = Identity();
    uint32_t px = 0x112233;
    const kos_g3d_texture_t tex = { &px, 1, 1, 4 };
    const auto q = Quad(0, 0);
    EXPECT(s.Open(u.g3d, 8, 8, false) == Gpu3dResult::Ok);
    u.gpu.refuse = cmd::TRANSFER_TO_HOST_3D;
    EXPECT(s.Draw(u.g3d, Plain(m, q, &tex)) == Gpu3dResult::Refused);
    EXPECT(s.Draw(u.g3d, Plain(m, q, &tex)) == Gpu3dResult::Ok && s.ReadBack(u.g3d) == Gpu3dResult::Ok && At(s, 4, 4) == 0x112233);
    s.Close(u.g3d);
    EXPECT(u.Clean());
}

int main() {
    EXPECT(F32Wide(-((long long)3 << 33), 16) == F32(-3 * (1 << 17)) && F32Wide(65536, 16) == F32(1));
    test_scene();
    test_wrong();
    test_rules();
    test_textures();
    test_batches();
    test_errors();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
