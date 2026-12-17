// Host tests of <kos/gfx3d.h> drawing with VirGL (virgl_gfx3d, #51): the
// whole library over the simulated virtio-gpu and its renderer.
//   cmake --build <build> --target virtio_tests
//
// The program's side is the public API only. The device comes to the
// library as in a KOs program, through g3d_system_device().

#include "scene_renderer.hpp"
#include <drivers/gpu/virgl_gfx3d.hpp>
#include <g3d_device.h>

#include <algorithm>
#include <memory>

constexpr uint32_t W = 72, H = 54, kPad = 5;        // a stride of its own

// What src/drivers/gpu/gfx3d_device.cpp does, without locks or scheduler
static struct Os {
    SceneRig* rig = nullptr;
    Gfx3dTable* table = nullptr;
    uint32_t space = 0x1000, thread = 7;
    uint32_t stage = G3D_STAGE_READY_3D;
    int queries = 0, opens = 0;
} g_os;

static void Query(g3d_device_status_t* out) {
    ++g_os.queries;
    *out = g3d_device_status_t{};
    out->stage = g_os.rig->g3d.Lost() ? (uint32_t)G3D_STAGE_FAILED : g_os.stage;
    out->caps = out->stage == G3D_STAGE_READY_3D ? KOS_G3D_CAPS_REQUIRED : 0;
    out->max_size = 1024;
    std::strcpy(out->name, "virtio-gpu (virgl)");
}
static int32_t Open(const kos_g3d_target_t* t, uint32_t depth, uint32_t* h) {
    ++g_os.opens;
    return g_os.table->Open(g_os.rig->g3d, *t, depth, g_os.space, g_os.thread, h) == Gpu3dResult::Ok ? KOS_GFX_OK : KOS_GFX_E_NO_MEMORY;
}
static void Close(uint32_t h) { g_os.table->Close(g_os.rig->g3d, h, g_os.space); }
static int32_t Clear(uint32_t h, uint32_t flags, uint32_t color) {
    Gfx3dContext* c = g_os.table->Find(h, g_os.space);
    if (!c || c->Clear(g_os.rig->g3d, flags, color) != Gpu3dResult::Ok) return KOS_GFX_E_DEVICE_LOST;
    c->Cleared(flags, color);
    return KOS_GFX_OK;
}
static int32_t Draw(uint32_t h, const g3d_device_draw_t* d) {
    Gfx3dContext* c = g_os.table->Find(h, g_os.space);
    const SceneDraw s = { d->mvp, d->cull, d->texture, d->vertices, d->vertex_count, d->indices, d->index_count };
    if (!c) return KOS_GFX_E_DEVICE_LOST;
    c->TakePixels();
    if (c->Draw(g_os.rig->g3d, s) != Gpu3dResult::Ok || c->ReadBack(g_os.rig->g3d) != Gpu3dResult::Ok) return KOS_GFX_E_DEVICE_LOST;
    c->GivePixels();
    return KOS_GFX_OK;
}
static const g3d_device_t g_dev = { G3D_DEVICE_INTERFACE, Query, Open, Close, Clear, Draw, nullptr };
extern "C" const g3d_device_t* g3d_system_device(void) { return g_os.rig ? &g_dev : nullptr; }

struct Machine : SceneRig {
    Gfx3dTable table;
    Machine() { g_os = Os(); g_os.rig = this; g_os.table = &table; }
    ~Machine() { g_os.rig = nullptr; }
};

// ---------------------------------------------------------------- a program

struct Program {
    std::vector<uint32_t> color = std::vector<uint32_t>((W + kPad) * H, 0xEE112233u);
    std::vector<uint32_t> depth = std::vector<uint32_t>(W * H);
    kos_g3d_target_t target = { color.data(), W, H, (W + kPad) * 4 };
    kos_g3d_context_t ctx;
    kos_g3d_backend_info_t info;
    uint32_t texels[16];
    kos_g3d_texture_t texture = { texels, 4, 4, 16 };
    Program() {
        std::memset(&ctx, 0, sizeof ctx);
        for (uint32_t i = 0; i < 16; ++i) texels[i] = ((i ^ (i >> 2)) & 1) ? 0xF0E040 : 0x1030A0 + i * 0x040404;
    }
    Program(const Program&) = delete;
    ~Program() { kos_g3d_destroy(&ctx); }
    int32_t Init(uint32_t mode, bool with_depth = true) {
        const kos_g3d_options_t o = { sizeof o, mode, 0 };
        std::memset(&info, 0, sizeof info);
        info.struct_size = sizeof info;
        const int32_t r = kos_g3d_init_ex(&ctx, &target, with_depth ? depth.data() : nullptr, W * H * 4, &o, &info);
        if (r != KOS_GFX_OK) return r;
        kos_g3d_mat4_t m;
        kos_g3d_mat4_perspective(&m, KOS_G3D_DEG(55), KOS_FX_RATIO(W, H), KOS_FX_ONE, KOS_FX_INT(20));
        kos_g3d_set_projection(&ctx, &m);
        kos_g3d_mat4_translate(&m, 0, 0, -KOS_FX_INT(4));
        kos_g3d_set_view(&ctx, &m);
        return r;
    }
    int32_t DrawPart(int part) {
        constexpr kos_fx A = KOS_FX_ONE, B = -KOS_FX_ONE;
        static const kos_g3d_vertex_t quad[4] = {
            { B, A, 0, 0, 0, 0xFF0000 }, { B, B, 0, 0, A, 0x00FF00 }, { A, B, 0, A, A, 0x0000FF }, { A, A, 0, A, 0, 0xFFFFFF } };
        static const uint16_t idx[6] = { 0, 1, 2, 0, 2, 3 };
        static const kos_g3d_vertex_t tri[3] = {
            { -2 * A, B, A / 2, 0, 0, 0x20FF80 }, { 2 * A, B / 2, A / 2, 0, 0, 0xFF8020 }, { 0, A, -A, 0, 0, 0x8020FF } };
        kos_g3d_mat4_t m;
        if (part == 0) {
            kos_g3d_mat4_rotate_y(&m, KOS_G3D_DEG(35));
            kos_g3d_set_model(&ctx, &m);
            kos_g3d_set_texture(&ctx, &texture);
            return kos_g3d_draw_indexed(&ctx, quad, 4, idx, 6);
        }
        kos_g3d_mat4_identity(&m);
        kos_g3d_set_model(&ctx, &m);
        kos_g3d_set_texture(&ctx, nullptr);
        return kos_g3d_draw_triangles(&ctx, tri, 3);
    }
    int32_t Frame() {
        int32_t r = kos_g3d_clear(&ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, 0x182840);
        for (int p = 0; p < 2 && r == KOS_GFX_OK; ++p) r = DrawPart(p);
        return r;
    }
    uint32_t Backend() {
        info.struct_size = sizeof info;
        return kos_g3d_backend_info(&ctx, &info) == KOS_GFX_OK ? info.backend : 99;
    }
    uint32_t& At(uint32_t x, uint32_t y) { return color[y * (W + kPad) + x]; }
};

// Pixels that differ by more than 3 a channel from the other's and from its
// neighbours there. One or two are where two faces and two texels meet
static uint32_t Wrong(Program& a, Program& b) {
    auto near = [](uint32_t p, uint32_t q) {
        for (int s = 0; s < 24; s += 8) if (std::abs((int)(p >> s & 255) - (int)(q >> s & 255)) > 3) return false;
        return true;
    };
    uint32_t wrong = 0;
    for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
        bool ok = false;
        for (uint32_t v = y ? y - 1 : 0; v <= y + 1 && v < H; ++v)
            for (uint32_t u = x ? x - 1 : 0; u <= x + 1 && u < W; ++u) ok = ok || near(a.At(x, y), b.At(u, v));
        wrong += !ok;
    }
    return wrong;
}
static bool PadKept(Program& p) {
    for (uint32_t y = 0; y < H; ++y) for (uint32_t x = W; x < W + kPad; ++x) if (p.At(x, y) != 0xEE112233u) return false;
    return true;
}

static void test_modes() {
    std::printf("modes\n");
    Program cpu;
    EXPECT(cpu.Init(KOS_G3D_MODE_SOFTWARE) == KOS_GFX_OK && cpu.Frame() == KOS_GFX_OK);
    {
        Machine m;
        for (uint32_t mode : { KOS_G3D_MODE_AUTO, KOS_G3D_MODE_HARDWARE }) {
            Program p;
            EXPECT(p.Init(mode) == KOS_GFX_OK && p.info.backend == KOS_G3D_BACKEND_DEVICE);
            EXPECT(p.info.reason == KOS_G3D_REASON_DEVICE_READY && !std::strcmp(p.info.device_name, "virtio-gpu (virgl)"));
            const int before = m.r.draws;
            EXPECT(p.Frame() == KOS_GFX_OK && m.r.draws == before + 2);         // the device drew it
            EXPECT(Wrong(p, cpu) <= 2 && PadKept(p) && (p.At(0, 0) >> 24) == 0);
            // A second frame starts clean
            EXPECT(p.Frame() == KOS_GFX_OK && Wrong(p, cpu) <= 2);
        }
        EXPECT(m.Clean() && m.table.Count() == 0 && m.r.bad == 0 && m.r.dropped == 0 && m.gpu.protocol_errors == 0 && m.gpu.overwritten == 0);
        const int asked = g_os.queries;
        Program s;
        EXPECT(s.Init(KOS_G3D_MODE_SOFTWARE) == KOS_GFX_OK && s.info.backend == KOS_G3D_BACKEND_CPU && s.Frame() == KOS_GFX_OK);
        EXPECT(g_os.queries == asked && s.color == cpu.color);
    }
    // Every state that is not ready: the CPU, or an error
    const struct { uint32_t stage, reason; } states[] = {
        { G3D_STAGE_ABSENT, KOS_G3D_REASON_NO_DEVICE }, { G3D_STAGE_FOUND, KOS_G3D_REASON_NOT_STARTED },
        { G3D_STAGE_FAILED, KOS_G3D_REASON_NOT_STARTED }, { G3D_STAGE_DISPLAY_ONLY, KOS_G3D_REASON_DISPLAY_ONLY } };
    for (const auto& st : states) {
        Machine m;
        g_os.stage = st.stage;
        Program a, h;
        EXPECT(a.Init(KOS_G3D_MODE_AUTO) == KOS_GFX_OK && a.info.backend == KOS_G3D_BACKEND_CPU && a.info.reason == st.reason);
        EXPECT(a.Frame() == KOS_GFX_OK && a.color == cpu.color);
        EXPECT(h.Init(KOS_G3D_MODE_HARDWARE) == KOS_GFX_E_UNAVAILABLE && h.info.backend == KOS_G3D_BACKEND_NONE && h.info.reason == st.reason);
        EXPECT(h.Frame() == KOS_GFX_E_INVALID && g_os.opens == 0 && m.gpu.log.empty());
    }
    Program none;                                   // no device at all
    EXPECT(none.Init(KOS_G3D_MODE_AUTO) == KOS_GFX_OK && none.info.reason == KOS_G3D_REASON_NO_DEVICE);
}

static void test_shared_buffer() {
    std::printf("the program's own pixels\n");
    Machine m;
    Program gpu, cpu;
    EXPECT(gpu.Init(KOS_G3D_MODE_HARDWARE) == KOS_GFX_OK && cpu.Init(KOS_G3D_MODE_SOFTWARE) == KOS_GFX_OK);
    for (Program* p : { &gpu, &cpu }) {
        // A background painted by hand, never cleared
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) p->At(x, y) = x * 0x030000 + y * 0x0400;
        EXPECT(p->DrawPart(0) == KOS_GFX_OK);
        for (uint32_t x = 0; x < W; ++x) p->At(x, 20) = p->At(x, 21) = p->At(x, 22) = 0xFF00FF;      // over it
        EXPECT(p->DrawPart(1) == KOS_GFX_OK);
    }
    EXPECT(Wrong(gpu, cpu) <= 2 && gpu.At(0, 21) == 0xFF00FF && gpu.At(60, 0) == 60 * 0x030000u);
    // Only what changed goes to the device
    gpu.At(3, 40) = 0x123456;
    EXPECT(gpu.DrawPart(1) == KOS_GFX_OK && gpu.At(3, 40) == 0x123456);
    const size_t before = m.gpu.count(cmd::TRANSFER_TO_HOST_3D);
    EXPECT(gpu.DrawPart(1) == KOS_GFX_OK && m.gpu.count(cmd::TRANSFER_TO_HOST_3D) == before + 1);    // the vertices
    // Clearing the depth alone keeps the picture
    const auto kept = gpu.color;
    EXPECT(kos_g3d_clear(&gpu.ctx, KOS_G3D_CLEAR_DEPTH, 0xFFFFFF) == KOS_GFX_OK && gpu.color == kept);
    EXPECT(kos_g3d_draw_triangles(&gpu.ctx, nullptr, 0) == KOS_GFX_OK);
    // Without a depth buffer: in order, as the CPU
    EXPECT(gpu.Init(KOS_G3D_MODE_HARDWARE, false) == KOS_GFX_OK && cpu.Init(KOS_G3D_MODE_SOFTWARE, false) == KOS_GFX_OK);
    EXPECT(gpu.Frame() == KOS_GFX_OK && cpu.Frame() == KOS_GFX_OK && Wrong(gpu, cpu) <= 2 && m.table.Count() == 1);
}

static void test_open_fails() {
    std::printf("the device cannot open a context\n");
    Program cpu;
    EXPECT(cpu.Init(KOS_G3D_MODE_SOFTWARE) == KOS_GFX_OK && cpu.Frame() == KOS_GFX_OK);
    for (uint32_t type : { cmd::CTX_CREATE, cmd::RESOURCE_CREATE_3D, cmd::RESOURCE_ATTACH_BACKING, cmd::CTX_ATTACH_RESOURCE, cmd::SUBMIT_3D })
        for (bool hang : { false, true }) for (uint32_t mode : { KOS_G3D_MODE_AUTO, KOS_G3D_MODE_HARDWARE }) {
            Machine m;
            (hang ? m.gpu.hang : m.gpu.refuse) = type;
            Program p;
            const int32_t r = p.Init(mode);
            EXPECT(p.info.reason == KOS_G3D_REASON_OPEN_FAILED && m.table.Count() == 0 && m.g3d.GetStats().contexts == 0);
            if (mode == KOS_G3D_MODE_HARDWARE) EXPECT(r == KOS_GFX_E_UNAVAILABLE && p.info.backend == KOS_G3D_BACKEND_NONE);
            else EXPECT(r == KOS_GFX_OK && p.info.backend == KOS_G3D_BACKEND_CPU && p.Frame() == KOS_GFX_OK && p.color == cpu.color);
        }
    // All contexts taken: the next program gets the CPU, until one ends
    Machine m;
    std::vector<std::unique_ptr<Program>> many;
    for (uint32_t i = 0; i < Gfx3dTable::kMax; ++i) {
        many.push_back(std::unique_ptr<Program>(new Program));
        EXPECT(many[i]->Init(KOS_G3D_MODE_HARDWARE) == KOS_GFX_OK);
    }
    Program p;
    EXPECT(p.Init(KOS_G3D_MODE_AUTO) == KOS_GFX_OK && p.info.backend == KOS_G3D_BACKEND_CPU && p.info.reason == KOS_G3D_REASON_OPEN_FAILED);
    for (auto& q : many) EXPECT(q->Frame() == KOS_GFX_OK && Wrong(*q, cpu) <= 2);
    many.pop_back();
    EXPECT(p.Init(KOS_G3D_MODE_AUTO) == KOS_GFX_OK && p.info.backend == KOS_G3D_BACKEND_DEVICE);
    many.clear();
    kos_g3d_destroy(&p.ctx);
    EXPECT(m.Clean());
}

static void test_loss() {
    std::printf("the device is lost in use\n");
    Program cpu;
    EXPECT(cpu.Init(KOS_G3D_MODE_SOFTWARE) == KOS_GFX_OK && cpu.Frame() == KOS_GFX_OK);
    const uint32_t types[] = { cmd::SUBMIT_3D, cmd::TRANSFER_TO_HOST_3D, cmd::TRANSFER_FROM_HOST_3D, cmd::RESOURCE_CREATE_3D };
    for (uint32_t type : types) for (bool hang : { false, true }) for (uint32_t skip = 0; skip < 4; ++skip)
        for (uint32_t mode : { KOS_G3D_MODE_AUTO, KOS_G3D_MODE_HARDWARE }) {
            Machine m;
            Program p;
            EXPECT(p.Init(mode) == KOS_GFX_OK);
            (hang ? m.gpu.hang : m.gpu.refuse) = type;
            (hang ? m.gpu.hang_skip : m.gpu.refuse_skip) = skip;
            int32_t r = KOS_GFX_OK;
            std::vector<uint32_t> last = p.color;
            for (int i = 0; i < 6 && r == KOS_GFX_OK; ++i) {
                last = p.color;
                r = kos_g3d_clear(&p.ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, 0x182840);
                for (int k = 0; k < 2 && r == KOS_GFX_OK; ++k) { last = p.color; r = p.DrawPart(k); }
            }
            if (type == cmd::RESOURCE_CREATE_3D && skip) { EXPECT(r == KOS_GFX_OK); continue; }      // one texture is created
            // The call that found out says so and draws nothing
            EXPECT(r == KOS_GFX_E_DEVICE_LOST && p.color == last);
            EXPECT(m.table.Count() == 0 && m.g3d.GetStats().contexts == 0);
            if (mode == KOS_G3D_MODE_AUTO) {
                EXPECT(p.Backend() == KOS_G3D_BACKEND_CPU && p.info.reason == KOS_G3D_REASON_DEVICE_LOST);
                EXPECT(p.Frame() == KOS_GFX_OK && p.color == cpu.color);
            } else {
                EXPECT(p.Backend() == KOS_G3D_BACKEND_DEVICE && p.info.reason == KOS_G3D_REASON_DEVICE_LOST);
                EXPECT(p.Frame() == KOS_GFX_E_DEVICE_LOST && p.DrawPart(1) == KOS_GFX_E_DEVICE_LOST && p.color == last);
                // A device that only refused one command can be opened again
                EXPECT(p.Init(mode) == (hang ? KOS_GFX_E_UNAVAILABLE : KOS_GFX_OK));
                if (hang) EXPECT(p.info.reason == KOS_G3D_REASON_NOT_STARTED);
            }
        }
}

static void test_owners() {
    std::printf("whose contexts they are\n");
    Machine m;
    const uint32_t ours = g_os.space;
    Program a, b;
    EXPECT(a.Init(KOS_G3D_MODE_HARDWARE) == KOS_GFX_OK);
    const uint32_t handle = a.ctx.device_handle;
    g_os.space = 0x2000; g_os.thread = 9;
    EXPECT(b.Init(KOS_G3D_MODE_HARDWARE) == KOS_GFX_OK && b.ctx.device_handle != handle);
    // Another program's handle: refused, and not closed
    EXPECT(Clear(handle, 3, 0) == KOS_GFX_E_DEVICE_LOST);
    Close(handle);
    Close(0); Close(0xFFFFFFFF); Close(0x109);
    EXPECT(m.table.Count() == 2 && !m.table.Find(0, g_os.space));
    // One ends without closing, the other's thread is killed
    m.table.CloseSpace(m.g3d, ours);
    EXPECT(m.table.Count() == 1 && m.table.Thread(0) == 0 && m.table.Thread(1) == 9 && m.table.Thread(99) == 0);
    EXPECT(b.Frame() == KOS_GFX_OK);
    m.table.CloseThread(m.g3d, 9);
    EXPECT(m.table.Count() == 0 && m.Clean());
    // Old handles do not reach who comes next in the same place
    g_os.space = ours;
    Program c;
    EXPECT(c.Init(KOS_G3D_MODE_HARDWARE) == KOS_GFX_OK && a.Frame() == KOS_GFX_E_DEVICE_LOST && c.Frame() == KOS_GFX_OK);
}

int main() {
    test_modes();
    test_shared_buffer();
    test_open_fails();
    test_loss();
    test_owners();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
