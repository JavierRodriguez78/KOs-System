// Host tests of the desktop put together by the device (virgl_present, #52):
// programs' 3D frames, the desktop over them and the pointer, against the
// simulated virtio-gpu and a renderer of its own.
//   cmake --build <build> --target virtio_tests
//
// The programs draw through <kos/gfx3d.h>'s contexts (Gfx3dTable), with
// scene_renderer.hpp. The screen is what the simulated display shows.

#include "scene_renderer.hpp"
#include <drivers/gpu/virgl_gfx3d.hpp>
#include <drivers/gpu/virgl_present.hpp>

#include <algorithm>

constexpr uint32_t W = 160, H = 100;                // the screen
constexpr uint32_t CW = 3, CH = 4;
static const uint32_t kCursor[CW * CH] = { 0xFFFFFFFF, 0, 0, 0xFFFFFFFF, 0xFF000000, 0, 0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0, 0 };

// The presenter's commands: textured quads, aligned to the axes, blended
struct DesktopRenderer {
    struct Object { uint32_t type; std::vector<uint32_t> d; };
    FakeGpu& gpu;
    std::map<uint32_t, Object> objects;
    std::map<uint32_t, uint32_t> bound;
    uint32_t color = 0, view = 0, sampler = 0, vb = 0, shaders = 0;
    float vp[6] = {};
    std::vector<float> c;
    int bad = 0, quads = 0, missing = 0;
    // Faults
    bool no_blend = false, flipped = false, ignore_alpha_one = false, dropped = false;

    explicit DesktopRenderer(FakeGpu& g) : gpu(g) {}
    FakeGpu::Res* Attached(uint32_t ctx, uint32_t id) {
        auto r = gpu.res.find(id);
        return r == gpu.res.end() || !r->second.in.count(ctx) ? nullptr : &r->second;
    }
    void Run(uint32_t ctx, const uint32_t* d, uint32_t n) {
        for (uint32_t i = 0; i < n; i += (d[i] >> 16) + 1)
            if (!One(ctx, d[i] & 0xFF, (d[i] >> 8) & 0xFF, d + i + 1, d[i] >> 16)) { ++bad; return; }
    }
    bool One(uint32_t ctx, uint32_t cmd, uint32_t obj, const uint32_t* p, uint32_t len) {
        auto is = [&](uint32_t h, uint32_t t) { return objects.count(h) && objects[h].type == t; };
        switch (cmd) {
            case 1:
                if (!p[0] || objects.count(p[0])) return false;
                if ((obj == 6 || obj == 8) && !Attached(ctx, p[1])) { ++missing; return false; }
                objects[p[0]] = { obj, std::vector<uint32_t>(p + 1, p + len) };
                return true;
            case 2: if (!is(p[0], obj)) return false; bound[obj] = p[0]; return true;
            case 3: if (!is(p[0], obj)) return false; objects.erase(p[0]); return true;
            case 4: for (int k = 0; k < 6; ++k) vp[k] = AsFloat(p[1 + k]); return true;
            case 5: if (p[0] != 1 || p[1] || !is(p[2], 8)) return false; color = objects[p[2]].d[0]; return true;
            case 6: if (p[0] != 16 || p[1] || !Attached(ctx, p[2])) return false; vb = p[2]; return true;
            case 7: {
                FakeGpu::Res* t = Attached(ctx, color);
                if (!t || p[0] != 4 || len != 8) return false;
                for (size_t i = 0; i < t->host.size(); ++i) t->host[i] = i % 4 == 3 ? 255 : 0;
                return true;
            }
            case 8: return Quad(ctx, p);
            case 10: if (!is(p[2], 6)) return false; view = p[2]; return true;
            case 12: if (len != 10 || p[0]) return false; c.clear(); for (int k = 0; k < 8; ++k) c.push_back(AsFloat(p[2 + k])); return true;
            case 18: if (!is(p[2], 7)) return false; sampler = p[2]; return true;
            case 31: if (!is(p[0], 4)) return false; shaders |= 1u << p[1]; return true;
        }
        return false;
    }
    bool Quad(uint32_t ctx, const uint32_t* p) {
        FakeGpu::Res* t = Attached(ctx, color);
        if (!t || p[0] || p[1] != 6 || p[2] != 4 || c.size() != 8 || shaders != 3 || !sampler || !objects.count(view) ||
            !bound[1] || !bound[2] || !bound[3] || !bound[5]) return false;
        FakeGpu::Res* v = Attached(ctx, vb);
        FakeGpu::Res* x = Attached(ctx, objects[view].d[0]);
        if (!v || !x || !(x->bind & virgl_hw::BIND_SAMPLER_VIEW)) { ++missing; return false; }
        if (dropped) return true;
        ++quads;
        float vx[24];
        std::memcpy(vx, v->host.data(), sizeof vx);
        float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, top = 0;
        for (int i = 0; i < 6; ++i) {
            float o[4];
            for (int k = 0; k < 4; ++k) o[k] = vx[4 * i + k] * c[(size_t)k] + c[(size_t)(4 + k)];
            if (o[3] <= 0 || o[2] != 0) return false;
            const float sx = o[0] / o[3] * vp[0] + vp[3], sy = o[1] / o[3] * vp[1] + vp[4];
            if (vx[4 * i + 1] == 0) top = sy;
            x0 = std::min(x0, sx); x1 = std::max(x1, sx); y0 = std::min(y0, sy); y1 = std::max(y1, sy);
        }
        const uint32_t blend = objects[bound[1]].d[2], swizzle = objects[view].d[4];
        const bool over = (blend & 1) && ((blend >> 4) & 31) == 1 && ((blend >> 9) & 31) == 0x13 && !no_blend;
        const bool alpha = ((swizzle >> 9) & 7) == 3 || ignore_alpha_one;
        // The host keeps a scanout's rows bottom up, and shows them so: `host`
        // here holds them as they are shown
        const bool scanout = t->flags & virgl_hw::RESOURCE_Y_0_TOP;
        for (uint32_t y = 0; y < t->height; ++y) for (uint32_t px = 0; px < t->width; ++px) {
            const float cx = px + .5f, cy = y + .5f;
            if (cx < x0 || cx >= x1 || cy < y0 || cy >= y1) continue;
            const uint32_t tx = std::min(x->width - 1, (uint32_t)((cx - x0) / (x1 - x0) * x->width));
            uint32_t ty = std::min(x->height - 1, (uint32_t)((cy - y0) / (y1 - y0) * x->height));
            if ((top != y0) != flipped) ty = x->height - 1 - ty;
            const uint8_t* s = &x->host[((size_t)ty * x->width + tx) * 4];
            uint8_t* d = &t->host[((size_t)(scanout ? t->height - 1 - y : y) * t->width + px) * 4];
            const int a = alpha ? s[3] : 255;
            for (int k = 0; k < 4; ++k) {
                const int sv = k == 3 ? a : s[k];
                d[k] = (uint8_t)std::min(255, over ? sv + (d[k] * (255 - a) + 127) / 255 : sv);
            }
        }
        return true;
    }
};

struct Screen : SceneRig {
    DesktopRenderer desk;
    Presenter presenter;
    Gfx3dTable table;
    uint32_t desktop_ctx = 1;                       // the first context opened
    Screen() : desk(gpu) {
        gpu.on_submit = [this](uint32_t ctx, const uint32_t* d, uint32_t n) {
            if (ctx == desktop_ctx) desk.Run(ctx, d, n); else r.Run(ctx, d, n);
        };
    }
    Gpu3dResult Open() { return presenter.Open(g3d, W, H, 0, kCursor, CW, CH); }
    uint32_t At(uint32_t x, uint32_t y) const { return gpu.screen[y * W + x] & 0xFFFFFF; }
    bool Quiet() const {
        if (r.bad || r.dropped || desk.bad || desk.missing || gpu.protocol_errors || gpu.overwritten)
            std::printf("  %d %d %d %d %d %d\n", r.bad, r.dropped, desk.bad, desk.missing, gpu.protocol_errors, gpu.overwritten);
        return !r.bad && !r.dropped && !desk.bad && !desk.missing && !gpu.protocol_errors && !gpu.overwritten;
    }
};

// A program whose frames are one color, with a mark in the top left corner
struct Window {
    Screen& s;
    uint32_t handle = 0, w, h;
    std::vector<uint32_t> pixels;
    kos_g3d_target_t target;
    Window(Screen& sc, uint32_t width, uint32_t height, Frames frames = Frames::OnDevice, uint32_t space = 1)
        : s(sc), w(width), h(height), pixels(width * height, 0xAA55AA55u), target{ pixels.data(), w, h, w * 4 } {
        EXPECT(s.table.Open(s.g3d, target, true, space, space, &handle, frames, s.presenter.Context()) == Gpu3dResult::Ok);
        EXPECT(s.table.Find(handle, space)->Front() == 0 && s.table.Front(handle) == 0);
    }
    Gfx3dContext& Ctx(uint32_t space = 1) { return *s.table.Find(handle, space); }
    void Draw(uint32_t color, uint32_t space = 1) {
        constexpr kos_fx O = KOS_FX_ONE, N = -O;
        const kos_g3d_vertex_t mark[3] = { { N, O, 0, 0, 0, 0xFFFFFF }, { N, 0, 0, 0, 0, 0xFFFFFF }, { 0, O, 0, 0, 0, 0xFFFFFF } };
        kos_g3d_mat4_t id;
        kos_g3d_mat4_identity(&id);
        const SceneDraw d = { &id, KOS_G3D_CULL_NONE, nullptr, mark, 3, nullptr, 0 };
        Gfx3dContext& c = Ctx(space);
        EXPECT(c.Clear(s.g3d, 3, color) == Gpu3dResult::Ok);
        c.Cleared(3, color);
        c.TakePixels();
        EXPECT(c.Draw(s.g3d, d) == Gpu3dResult::Ok);
    }
    void Frame(uint32_t color) { Draw(color); EXPECT(Ctx().Swap(s.g3d) == Gpu3dResult::Ok); }
    Layer At(int32_t x, int32_t y) const { return { x, y, w, h, s.table.Front(handle) }; }
};

// The desktop's pixels, with a hole where nothing covers the surfaces
static void Fill(Screen& s, int x, int y, int w, int h, uint32_t argb) {
    for (int j = std::max(0, y); j < std::min<int>(H, y + h); ++j)
        for (int i = std::max(0, x); i < std::min<int>(W, x + w); ++i) s.presenter.Desktop()[j * (int)W + i] = argb;
}
static void Show(Screen& s, std::vector<Layer> layers, int cx = 150, int cy = 90) {
    const Region all = { 0, 0, W, H };
    EXPECT(s.presenter.Upload(s.g3d, all) == Gpu3dResult::Ok);
    EXPECT(s.presenter.Compose(s.g3d, layers.data(), (uint32_t)layers.size(), cx, cy) == Gpu3dResult::Ok);
    EXPECT(s.presenter.Show(s.g3d, all) == Gpu3dResult::Ok);
}

static void test_open() {
    std::printf("taking the screen\n");
    {
        Screen s;
        EXPECT(s.Open() == Gpu3dResult::Ok && s.presenter.Context() == 1 && s.gpu.scanout && s.Quiet());
        EXPECT(std::all_of(s.gpu.screen.begin(), s.gpu.screen.end(), [](uint32_t p) { return (p & 0xFFFFFF) == 0; }));
        EXPECT(s.gpu.res[s.gpu.scanout].backing.empty());               // the CPU cannot read the screen
        EXPECT(s.g3d.GetStats().resources == 5);                        // nothing of the check is left
        s.presenter.Close(s.g3d);
        EXPECT(s.Clean() && !s.gpu.scanout && s.presenter.Context() == 0);
    }
    // A renderer that gets it wrong never takes the screen
    for (bool DesktopRenderer::* fault : { &DesktopRenderer::no_blend, &DesktopRenderer::flipped,
                                           &DesktopRenderer::ignore_alpha_one, &DesktopRenderer::dropped }) {
        Screen s;
        s.desk.*fault = true;
        EXPECT(s.Open() == Gpu3dResult::Mismatch && !std::strcmp(s.presenter.FailedStep(), "check"));
        EXPECT(s.gpu.count(cmd::SET_SCANOUT) == 0 && s.Clean());
    }
    // Any command refused or unanswered: nothing is kept
    for (uint32_t type : { cmd::CTX_CREATE, cmd::RESOURCE_CREATE_3D, cmd::RESOURCE_ATTACH_BACKING, cmd::CTX_ATTACH_RESOURCE,
                           cmd::TRANSFER_TO_HOST_3D, cmd::SUBMIT_3D, cmd::TRANSFER_FROM_HOST_3D, cmd::SET_SCANOUT, cmd::RESOURCE_FLUSH })
        for (bool hang : { false, true }) for (uint32_t skip = 0; skip < 8; ++skip) {
            Screen s;
            (hang ? s.gpu.hang : s.gpu.refuse) = type;
            (hang ? s.gpu.hang_skip : s.gpu.refuse_skip) = skip;
            const Gpu3dResult r = s.Open();
            if (s.gpu.count(type) <= skip) { EXPECT(r == Gpu3dResult::Ok); continue; }
            EXPECT(r != Gpu3dResult::Ok && s.presenter.Context() == 0 && s.g3d.GetStats().contexts == 0 && s.presenter.FailedStep());
            if (!hang) EXPECT(s.Clean());
        }
    Screen s;
    EXPECT(s.presenter.Open(s.g3d, 0, H, 0, kCursor, CW, CH) == Gpu3dResult::BadArgs);
    EXPECT(s.presenter.Open(s.g3d, W, 4096, 0, kCursor, CW, CH) == Gpu3dResult::BadArgs);
    EXPECT(s.presenter.Open(s.g3d, W, H, 0, nullptr, CW, CH) == Gpu3dResult::BadArgs && s.gpu.log.empty());
    const Layer none = {};
    EXPECT(s.presenter.Compose(s.g3d, &none, 1, 0, 0) == Gpu3dResult::BadContext);
}

static void test_windows() {
    std::printf("two windows: overlap, movement, closing\n");
    Screen s;
    EXPECT(s.Open() == Gpu3dResult::Ok);
    Window a(s, 60, 40), b(s, 50, 30);
    const uint32_t kWall = 0xFF204060, kMenu = 0xFFE0E0E0;
    a.Frame(0x800000);
    b.Frame(0x008000);
    // a at 10,10; b over it at 40,30; a menu over both; a shadow over a
    auto desktop = [&](int ax, int ay, int bx, int by, bool b_open = true) {
        Fill(s, 0, 0, W, H, kWall);
        Fill(s, ax, ay, 60, 40, 0);
        Fill(s, ax, ay + 35, 60, 2, 0x80000000u);
        if (b_open) Fill(s, bx, by, 50, 30, 0);
        Fill(s, 45, 5, 10, 40, kMenu);
    };
    desktop(10, 10, 40, 30);
    const size_t reads = s.gpu.count(cmd::TRANSFER_FROM_HOST_3D);
    Show(s, { a.At(10, 10), b.At(40, 30) });
    EXPECT(s.At(0, 0) == 0x204060 && s.At(11, 11) == 0xFFFFFF && s.At(65, 12) == 0x800000);     // the wall, a's mark, a
    EXPECT(s.At(41, 46) == 0xFFFFFF - 0 || s.At(41, 31) == 0xFFFFFF);                           // b's mark over a
    EXPECT(s.At(85, 55) == 0x008000 && s.At(50, 20) == 0xE0E0E0 && s.At(50, 40) == 0xE0E0E0);
    EXPECT(s.At(38, 45) >> 16 >= 0x3E && s.At(38, 45) >> 16 <= 0x41);                           // darkened, not black
    EXPECT(s.At(150, 90) == 0xFFFFFF && s.At(151, 90) == 0x204060 && s.At(151, 91) == 0);       // the pointer
    // New frames, without a pixel from the CPU
    const size_t sent = s.gpu.count(cmd::TRANSFER_TO_HOST_3D);
    a.Frame(0x0000C0);
    const size_t vertices = s.gpu.count(cmd::TRANSFER_TO_HOST_3D) - sent;
    Layer both[2] = { a.At(10, 10), b.At(40, 30) };
    EXPECT(s.presenter.Compose(s.g3d, both, 2, 150, 90) == Gpu3dResult::Ok);
    EXPECT(s.At(65, 12) == 0x800000);                                                           // not shown yet
    const Region part = { 10, 10, 60, 40 };
    EXPECT(s.presenter.Show(s.g3d, part) == Gpu3dResult::Ok && s.At(65, 12) == 0x0000C0 && s.At(85, 55) == 0x008000);
    EXPECT(vertices == 1 && s.gpu.count(cmd::TRANSFER_TO_HOST_3D) == sent + 1);
    // A frame half drawn is not seen
    a.Draw(0xC0C000);
    both[0] = a.At(10, 10);
    EXPECT(s.presenter.Compose(s.g3d, both, 2, 150, 90) == Gpu3dResult::Ok && s.presenter.Show(s.g3d, part) == Gpu3dResult::Ok);
    EXPECT(s.At(65, 12) == 0x0000C0);
    EXPECT(a.Ctx().Swap(s.g3d) == Gpu3dResult::Ok);
    // Moved, a partly off the screen, now over b: nothing left behind
    Fill(s, 0, 0, W, H, kWall);
    Fill(s, 30, 40, 50, 30, 0);
    Fill(s, -20, 70, 60, 40, 0);
    Fill(s, 125, 5, 60, 40, 0);
    Show(s, { b.At(30, 40), a.At(-20, 70), a.At(125, 5) }, -1, 0);
    EXPECT(s.At(65, 12) == 0x204060 && s.At(78, 68) == 0x008000 && s.At(20, 99) == 0xC0C000 && s.At(36, 72) == 0xC0C000);
    EXPECT(s.At(159, 40) == 0xC0C000 && s.At(0, 1) == 0x000000 && s.At(0, 5) == 0x204060);
    // b's program ends; its window is still there: black, not a
    const uint32_t gone = b.handle;
    s.table.Close(s.g3d, gone, 1);
    EXPECT(s.table.Front(gone) == 0);
    Show(s, { a.At(10, 10), b.At(40, 30) }, 150, 90);
    desktop(10, 10, 40, 30);
    Show(s, { a.At(10, 10), b.At(40, 30) }, 150, 90);
    EXPECT(s.At(60, 32) == 0 && s.At(85, 55) == 0 && s.At(38, 20) == 0xC0C000);
    // Another program gets its slot and its resource ids: the old handle
    // does not show it
    Window d(s, 50, 30);
    d.Frame(0xC000C0);
    EXPECT((d.handle & 0xFF) == (gone & 0xFF) && d.handle != gone && s.table.Front(gone) == 0 && s.table.Front(d.handle));
    desktop(10, 10, 40, 30, false);
    Show(s, { a.At(10, 10) });
    EXPECT(s.At(85, 55) == 0x204060 && s.At(60, 32) == 0xC0C000);
    EXPECT(s.gpu.count(cmd::TRANSFER_FROM_HOST_3D) == reads && s.Quiet());                      // never read
    EXPECT(std::all_of(a.pixels.begin(), a.pixels.end(), [](uint32_t p) { return p == 0xAA55AA55u; }));
    s.table.CloseSpace(s.g3d, 1);
    EXPECT(s.g3d.GetStats().resources == 5 && s.g3d.GetStats().contexts == 1);
    s.presenter.Close(s.g3d);
    EXPECT(s.Clean());
}

static void test_many_frames() {
    std::printf("many frames and windows\n");
    Screen s;
    EXPECT(s.Open() == Gpu3dResult::Ok);
    const Gpu3d::Stats before = s.g3d.GetStats();
    for (uint32_t round = 0; round < 4; ++round) {
        std::vector<Window> ws;
        for (uint32_t i = 0; i < Gfx3dTable::kMax; ++i) ws.emplace_back(s, 16, 12);
        Fill(s, 0, 0, W, H, 0);
        for (uint32_t f = 0; f < 5; ++f) {
            std::vector<Layer> l;
            for (uint32_t i = 0; i < ws.size(); ++i) {
                if (i != f) ws[i].Frame(0x010000 * (i + 1) + f * 16 + round + 1);
                l.push_back(ws[i].At((int)(i * 18), 20));
            }
            Show(s, l);
            for (uint32_t i = 0; i < ws.size(); ++i) {
                const uint32_t last = i == f ? f - 1 : f;
                EXPECT(s.At(i * 18 + 15, 31) == (i == f && f == 0 ? 0 : 0x010000 * (i + 1) + last * 16 + round + 1));
            }
        }
        for (Window& w : ws) s.table.Close(s.g3d, w.handle, 1);
        EXPECT(s.g3d.GetStats().resources == before.resources && s.g3d.GetStats().bytes == before.bytes);
    }
    std::vector<Layer> most(Presenter::kMaxLayers + 1, Layer{ 0, 0, 4, 4, 0 });
    EXPECT(s.presenter.Compose(s.g3d, most.data(), Presenter::kMaxLayers, 0, 0) == Gpu3dResult::Ok);
    EXPECT(s.presenter.Compose(s.g3d, most.data(), Presenter::kMaxLayers + 1, 0, 0) == Gpu3dResult::BadArgs);
    EXPECT(s.Quiet());
}

static void test_copied() {
    std::printf("frames read back once, where the desktop is another device's\n");
    Screen s;
    s.desktop_ctx = 99;
    Window a(s, 40, 30, Frames::Copied);
    a.Draw(0x123456);
    a.Draw(0x654321);
    EXPECT(s.gpu.count(cmd::TRANSFER_FROM_HOST_3D) == 0 && a.pixels[0] == 0xAA55AA55u);
    EXPECT(a.Ctx().ReadBack(s.g3d) == Gpu3dResult::Ok);
    a.Ctx().GivePixels();
    EXPECT(s.gpu.count(cmd::TRANSFER_FROM_HOST_3D) == 1 && a.pixels[0] == 0xFFFFFF && a.pixels[40 * 30 - 1] == 0x654321);
    EXPECT(a.Ctx().Front() == 0 && a.Ctx().Where() == Frames::Copied && s.Quiet());
    EXPECT(a.Ctx().Swap(s.g3d) == Gpu3dResult::BadArgs);            // it has one target
    uint32_t h = 0;                                                 // no desktop to show it
    EXPECT(s.table.Open(s.g3d, a.target, true, 1, 1, &h, Frames::OnDevice, 0) == Gpu3dResult::BadArgs && !h);
    EXPECT(s.table.Open(s.g3d, a.target, true, 1, 1, &h, Frames::OnDevice, 31) == Gpu3dResult::BadContext && !h);
    s.table.CloseSpace(s.g3d, 1);
    EXPECT(s.Clean());
}

static void test_lost() {
    std::printf("the device is lost, or refuses\n");
    for (uint32_t type : { cmd::SUBMIT_3D, cmd::TRANSFER_TO_HOST_3D, cmd::RESOURCE_FLUSH }) for (bool hang : { false, true }) {
        Screen s;
        EXPECT(s.Open() == Gpu3dResult::Ok);
        Window a(s, 40, 30);
        a.Frame(0x112233);
        (hang ? s.gpu.hang : s.gpu.refuse) = type;
        const Region all = { 0, 0, W, H };
        const Layer l = a.At(0, 0);
        Gpu3dResult r = s.presenter.Upload(s.g3d, all);
        if (r == Gpu3dResult::Ok) r = s.presenter.Compose(s.g3d, &l, 1, 0, 0);
        if (r == Gpu3dResult::Ok) r = s.presenter.Show(s.g3d, all);
        EXPECT(r == (hang ? Gpu3dResult::Lost : Gpu3dResult::Refused));
        if (hang) {
            EXPECT(a.Ctx().Swap(s.g3d) == Gpu3dResult::Lost && s.table.Front(a.handle) == 0);
            EXPECT(s.presenter.Compose(s.g3d, &l, 1, 0, 0) == Gpu3dResult::Lost);
        }
        s.table.CloseSpace(s.g3d, 1);
        s.presenter.Close(s.g3d);
        EXPECT(s.g3d.GetStats().contexts == 0 && s.g3d.GetStats().resources == 0);
    }
}

static void test_calls() {
    std::printf("sharing and scanout arguments\n");
    Rig r;
    const uint32_t a = r.Open(), b = r.Open();
    uint32_t color = 0, screen = 0;
    EXPECT(r.g3d.CreateResource(a, ResourceKind::Color, 8, 8, &color) == Gpu3dResult::Ok);
    EXPECT(r.g3d.CreateResource(a, ResourceKind::Scanout, 8, 8, &screen) == Gpu3dResult::Ok);
    EXPECT(r.g3d.GetStats().bytes == 4096 && !r.g3d.Data(a, screen));
    EXPECT(r.g3d.Upload(a, screen) == Gpu3dResult::BadArgs && r.g3d.Download(a, screen) == Gpu3dResult::BadArgs);
    EXPECT(r.g3d.Share(a, color, b) == Gpu3dResult::Ok && r.gpu.res[color].in.count(b));
    EXPECT(r.g3d.Share(a, color, a) == Gpu3dResult::BadContext && r.g3d.Share(a, color, 9) == Gpu3dResult::BadContext);
    EXPECT(r.g3d.Share(b, color, a) == Gpu3dResult::BadResource);
    EXPECT(r.g3d.DestroyResource(b, color) == Gpu3dResult::BadResource && !r.g3d.Data(b, color));
    EXPECT(r.g3d.SetScanout(a, color, 0) == Gpu3dResult::BadResource && r.g3d.SetScanout(b, screen, 0) == Gpu3dResult::BadResource);
    EXPECT(r.g3d.SetScanout(a, screen, 16) == Gpu3dResult::BadArgs && r.g3d.SetScanout(a, screen, 1) == Gpu3dResult::Refused);
    EXPECT(r.g3d.SetScanout(a, screen, 0) == Gpu3dResult::Ok && r.gpu.scanout == screen);
    const Region out = { 4, 0, 5, 1 }, none = { 0, 0, 0, 1 }, in = { 4, 1, 4, 7 };
    EXPECT(r.g3d.Flush(a, screen, &out) == Gpu3dResult::BadArgs && r.g3d.Flush(a, screen, &none) == Gpu3dResult::BadArgs);
    EXPECT(r.g3d.Flush(a, color) == Gpu3dResult::BadResource && r.g3d.Flush(a, screen, &in) == Gpu3dResult::Ok);
    EXPECT(r.gpu.last_flush.x == 4 && r.gpu.last_flush.y == 1 && r.gpu.last_flush.height == 7 && !r.gpu.protocol_errors);
    EXPECT(r.g3d.CloseContext(a) == Gpu3dResult::Ok && r.g3d.CloseContext(b) == Gpu3dResult::Ok && r.Clean());
}

int main() {
    test_calls();
    test_open();
    test_windows();
    test_many_frames();
    test_copied();
    test_lost();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
