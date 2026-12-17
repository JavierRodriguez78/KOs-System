// Host tests of VirGL drawing (#48): the command stream and the boot
// triangle, against a simulated virtio-gpu with a small renderer.
//   cmake --build <build> --target virtio_tests
//
// The renderer reads the stream as virglrenderer does: it checks every
// command's length, keeps objects per context, and reads the vertices from
// the buffer's host copy. A draw with state missing (no shaders, no
// framebuffer, no color mask, ...) draws nothing, and like QEMU nobody is
// told. Its rasterizer is its own, in floating point.

#include "fake_virgl.hpp"
#include <drivers/gpu/virgl_draw.hpp>

#include <cmath>
#include <string>

static float AsFloat(uint32_t bits) { float f; std::memcpy(&f, &bits, 4); return f; }

struct Renderer {
    FakeGpu& gpu;
    struct Object { uint32_t type; std::vector<uint32_t> d; };     // d: payload after the handle
    std::map<uint32_t, Object> objects;
    std::map<uint32_t, uint32_t> bound;        // object type -> handle
    uint32_t shader[2] = {};
    uint32_t color_surface = 0;
    float vp[6] = {};
    uint32_t vb[3] = {};                       // stride, offset, resource
    int draws = 0, dropped = 0, clears = 0, bad = 0;
    // Faults
    bool ignore_draws = false, ignore_clears = false, flip_y = false, swap_rb = false, draw_twice_as_big = false;
    bool ignore_colors = false;

    explicit Renderer(FakeGpu& g) : gpu(g) {
        gpu.on_submit = [this](uint32_t ctx, const uint32_t* d, uint32_t n) { Run(ctx, d, n); };
    }

    FakeGpu::Res* Target(uint32_t ctx) {
        auto s = objects.find(color_surface);
        if (s == objects.end() || s->second.type != virgl_cmd::OBJ_SURFACE) return nullptr;
        return Attached(ctx, s->second.d[0], virgl_hw::BIND_RENDER_TARGET);
    }
    FakeGpu::Res* Attached(uint32_t ctx, uint32_t id, uint32_t bind) {
        auto r = gpu.res.find(id);
        if (r == gpu.res.end() || !r->second.in.count(ctx) || !(r->second.bind & bind)) return nullptr;
        return &r->second;
    }
    static void Put(FakeGpu::Res& t, uint32_t x, uint32_t y, const float* rgba, uint32_t mask) {
        uint8_t* p = &t.host[(size_t)(y * t.width + x) * 4];
        const int at[4] = { 2, 1, 0, 3 };
        for (int c = 0; c < 4; ++c) {
            const float v = rgba[c] < 0 ? 0 : rgba[c] > 1 ? 1 : rgba[c];
            if (mask & (1u << c)) p[at[c]] = (uint8_t)std::lround(v * 255);
        }
    }

    size_t contexts_seen = 0;
    void Run(uint32_t ctx, const uint32_t* d, uint32_t n) {
        // A new context (one at a time here) starts with no objects or state
        if (gpu.count(cmd::CTX_CREATE) != contexts_seen) {
            contexts_seen = gpu.count(cmd::CTX_CREATE);
            objects.clear();
            bound.clear();
            shader[0] = shader[1] = color_surface = 0;
        }
        for (uint32_t i = 0; i < n;) {
            const uint32_t cmd = d[i] & 0xFF, obj = (d[i] >> 8) & 0xFF, len = d[i] >> 16;
            if (len > n - i - 1) { ++bad; return; }
            if (!One(ctx, cmd, obj, d + i + 1, len)) { ++bad; return; }
            i += len + 1;
        }
    }
    bool One(uint32_t ctx, uint32_t cmd, uint32_t obj, const uint32_t* p, uint32_t len) {
        switch (cmd) {
            case 1: {
                if (len < 1 || p[0] == 0 || objects.count(p[0])) return false;
                switch (obj) {
                    case 1: if (len != 11) return false; break;
                    case 2: if (len != 9) return false; break;
                    case 3: if (len != 5) return false; break;
                    case 4: {
                        if (len < 6 || p[1] > 1 || (p[2] >> 31) || p[4] != 0) return false;
                        const uint32_t bytes = p[2];
                        if ((bytes + 3) / 4 != len - 5) return false;
                        const char* t = (const char*)(p + 5);
                        if (t[bytes - 1] != 0 || std::strlen(t) + 1 != bytes) return false;
                        if (std::strncmp(t, p[1] ? "FRAG\n" : "VERT\n", 5) || !std::strstr(t, "END")) return false;
                        break;
                    }
                    case 5: if (len < 5 || (len - 1) % 4) return false; break;
                    case 8:
                        if (len != 5 || !Attached(ctx, p[1], virgl_hw::BIND_RENDER_TARGET)) return false;
                        break;
                    default: return false;
                }
                objects[p[0]] = { obj, std::vector<uint32_t>(p + 1, p + len) };
                return true;
            }
            case 2:
                if (len != 1 || !objects.count(p[0]) || objects[p[0]].type != obj) return false;
                bound[obj] = p[0];
                return true;
            case 31:
                if (len != 2 || p[1] > 1 || !objects.count(p[0]) || objects[p[0]].type != 4 ||
                    objects[p[0]].d[0] != p[1]) return false;
                shader[p[1]] = p[0];
                return true;
            case 4:
                if (len != 7 || p[0] != 0) return false;
                for (int k = 0; k < 6; ++k) vp[k] = AsFloat(p[1 + k]);
                return true;
            case 5:
                if (len != 2 + p[0] || p[0] != 1 || p[1] != 0 || !objects.count(p[2])) return false;
                color_surface = p[2];
                return true;
            case 6:
                if (len != 3 || !Attached(ctx, p[2], virgl_hw::BIND_VERTEX_BUFFER)) return false;
                for (int k = 0; k < 3; ++k) vb[k] = p[k];
                return true;
            case 7: {
                if (len != 8 || p[0] != 4) return false;
                FakeGpu::Res* t = Target(ctx);
                if (!t) return false;
                ++clears;
                if (ignore_clears) return true;
                const float c[4] = { AsFloat(p[1]), AsFloat(p[2]), AsFloat(p[3]), AsFloat(p[4]) };
                for (uint32_t y = 0; y < t->height; ++y)
                    for (uint32_t x = 0; x < t->width; ++x) Put(*t, x, y, c, 15);
                return true;
            }
            case 8:
                if (len != 12) return false;
                if (!ignore_draws) Draw(ctx, p);
                return true;
        }
        return false;
    }

    void Draw(uint32_t ctx, const uint32_t* p) {
        FakeGpu::Res* t = Target(ctx);
        FakeGpu::Res* b = Attached(ctx, vb[2], virgl_hw::BIND_VERTEX_BUFFER);
        const uint32_t start = p[0], count = p[1];
        if (!t || !b || !shader[0] || !shader[1] || !bound[1] || !bound[2] || !bound[3] || !bound[5] ||
            p[2] != 4 || p[3] != 0 || p[4] != 1 || count % 3) { ++dropped; return; }
        const uint32_t mask = objects[bound[1]].d[2] >> 27 & 15;
        const std::vector<uint32_t>& el = objects[bound[5]].d;
        if (el.size() != 8 || el[3] != 31 || el[7] != 31) { ++dropped; return; }
        ++draws;
        for (uint32_t v = 0; v < count; v += 3) {
            float px[3], py[3], col[3][4];
            for (uint32_t k = 0; k < 3; ++k) {
                float a[2][4];
                for (uint32_t e = 0; e < 2; ++e) {
                    const size_t off = vb[1] + (size_t)(start + v + k) * vb[0] + el[e * 4];
                    if (off + 16 > b->host.size()) { ++bad; return; }
                    std::memcpy(a[e], &b->host[off], 16);
                }
                const float s = draw_twice_as_big ? 2.0f : 1.0f;
                px[k] = a[0][0] * s / a[0][3] * vp[0] + vp[3];
                py[k] = a[0][1] * s / a[0][3] * (flip_y ? -vp[1] : vp[1]) + vp[4];
                std::memcpy(col[k], a[1], 16);
                if (swap_rb) std::swap(col[k][0], col[k][2]);
                if (ignore_colors) for (float& f : col[k]) f = 1;
            }
            const float area = (px[1] - px[0]) * (py[2] - py[0]) - (py[1] - py[0]) * (px[2] - px[0]);
            for (uint32_t y = 0; y < t->height; ++y) for (uint32_t x = 0; x < t->width; ++x) {
                const float cx = x + 0.5f, cy = y + 0.5f;
                float w[3];
                bool in = area != 0;
                for (int k = 0; k < 3; ++k) {
                    const int i = (k + 1) % 3, j = (k + 2) % 3;
                    w[k] = ((px[j] - px[i]) * (cy - py[i]) - (py[j] - py[i]) * (cx - px[i])) / area;
                    in = in && w[k] >= 0;
                }
                if (!in) continue;
                float c[4];
                for (int q = 0; q < 4; ++q) c[q] = w[0] * col[0][q] + w[1] * col[1][q] + w[2] * col[2][q];
                Put(*t, x, y, c, mask);
            }
        }
    }
};

struct DrawRig : Rig {
    Renderer r;
    DrawRig() : r(gpu) {}
};

static void test_f32() {
    std::printf("floats from integers\n");
    int wrong = 0;
    for (int n = -70000; n <= 70000; n += 7)
        for (uint32_t s = 0; s <= 12; ++s) wrong += AsFloat(F32(n, s)) != std::ldexp((float)n, -(int)s);
    EXPECT(wrong == 0);
    EXPECT(F32(0) == 0 && F32(1) == 0x3F800000u && F32(-1) == 0xBF800000u && F32(1, 1) == 0x3F000000u);
    EXPECT(AsFloat(F32(1 << 24)) == 16777216.0f && AsFloat(F32(INT32_MIN)) == -2147483648.0f);
}

static void test_stream() {
    std::printf("command streams\n");
    uint32_t buf[32];
    CommandStream s(buf, 32);
    s.Bind(virgl_cmd::OBJ_BLEND, 9);
    EXPECT(s.Count() == 2 && buf[0] == (2u | 1u << 8 | 1u << 16) && buf[1] == 9);
    s.SetViewport(128, 64);
    EXPECT(s.Count() == 10 && AsFloat(buf[4]) == 64 && AsFloat(buf[5]) == -32 && AsFloat(buf[6]) == 0.5f &&
           AsFloat(buf[7]) == 64 && AsFloat(buf[8]) == 32 && AsFloat(buf[9]) == 0.5f);
    s.DrawTriangles(3, 6);
    EXPECT(s.Count() == 23 && buf[10] == (8u | 12u << 16) && buf[11] == 3 && buf[12] == 6 && buf[13] == 4);
    EXPECT(buf[15] == 1 && buf[20] == 3 && buf[21] == 8);
    // Text: its NUL counted, padded with zeros
    CommandStream t(buf, 32);
    t.CreateShader(5, virgl_cmd::SHADER_FRAGMENT, "FRAG");
    EXPECT(t.Count() == 8 && buf[0] == (1u | 4u << 8 | 7u << 16) && buf[3] == 5);
    EXPECT(std::memcmp(buf + 6, "FRAG\0\0\0\0", 8) == 0);
    // Exactly full, then one that does not fit: left out, and it stays so
    uint32_t small[4] = { 0, 0, 0, 0x77777777u };
    CommandStream f(small, 3);
    f.BindShader(1, 0);
    EXPECT(f.Count() == 3 && !f.Overflowed());
    f.Bind(1, 1);
    EXPECT(f.Count() == 3 && f.Overflowed() && small[3] == 0x77777777u);
    CommandStream g(small, 2);
    g.BindShader(1, 0);
    g.Bind(1, 1);                               // would fit, but the stream is already incomplete
    EXPECT(g.Count() == 0 && g.Overflowed());
    CommandStream h(buf, 32);
    h.CreateVertexElements(1, nullptr, 0x40000000u);
    EXPECT(h.Count() == 0 && h.Overflowed());
}

static void test_submit() {
    std::printf("submit\n");
    DrawRig t;
    const uint32_t c = t.Open();
    std::vector<uint32_t> d(Gpu3d::kMaxSubmitDwords + 1, 0);       // NOPs
    uint32_t seen = 0;
    t.gpu.on_submit = [&](uint32_t, const uint32_t*, uint32_t n) { seen = n; };
    EXPECT(t.g3d.Submit(c, d.data(), Gpu3d::kMaxSubmitDwords) == Gpu3dResult::Ok && seen == Gpu3d::kMaxSubmitDwords);
    const size_t sent = t.gpu.log.size();
    EXPECT(t.g3d.Submit(c, d.data(), Gpu3d::kMaxSubmitDwords + 1) == Gpu3dResult::BadArgs);
    EXPECT(t.g3d.Submit(c, d.data(), 0) == Gpu3dResult::BadArgs);
    EXPECT(t.g3d.Submit(c, nullptr, 4) == Gpu3dResult::BadArgs);
    EXPECT(t.g3d.Submit(c + 1, d.data(), 4) == Gpu3dResult::BadContext);
    d[0] = virgl_cmd::Header(virgl_cmd::DRAW_VBO, 0, 12);
    EXPECT(t.g3d.Submit(c, d.data(), 12) == Gpu3dResult::BadArgs);          // cut
    d[0] = virgl_cmd::Header(virgl_cmd::DRAW_VBO, 0, 0xFFFF);
    EXPECT(t.g3d.Submit(c, d.data(), 100) == Gpu3dResult::BadArgs);
    EXPECT(t.gpu.log.size() == sent && t.g3d.GetStats().submits == 1 && t.g3d.GetStats().draws == 0);
    // Draws are counted by command, not by a payload that looks like one
    d[0] = d[13] = virgl_cmd::Header(virgl_cmd::DRAW_VBO, 0, 12);
    d[1] = virgl_cmd::DRAW_VBO;
    EXPECT(t.g3d.Submit(c, d.data(), 26) == Gpu3dResult::Ok && t.g3d.GetStats().draws == 2);
    // Refused: not counted
    t.gpu.refuse = cmd::SUBMIT_3D;
    EXPECT(t.g3d.Submit(c, d.data(), 26) == Gpu3dResult::Refused && t.g3d.GetStats().draws == 2);
    // Silence: lost
    t.gpu.hang = cmd::SUBMIT_3D;
    EXPECT(t.g3d.Submit(c, d.data(), 26) == Gpu3dResult::Lost && t.g3d.Lost());
    EXPECT(t.g3d.Submit(c, d.data(), 26) == Gpu3dResult::Lost);
    Gpu3d none;
    EXPECT(none.Submit(1, d.data(), 26) == Gpu3dResult::NotReady);
}

static void test_triangle() {
    std::printf("the boot triangle\n");
    DrawRig t;
    DrawReport r;
    EXPECT(DrawTest(t.g3d, &r));
    if (r.result != Gpu3dResult::Ok)
        std::printf("  %s at %s: %u,%u got %08x want %08x\n", Gpu3dResultName(r.result), r.step, r.bad_x, r.bad_y, r.got, r.want);
    EXPECT(r.result == Gpu3dResult::Ok && r.step == nullptr);
    // One draw sent, and one draw done by the device
    EXPECT(r.draws == 1 && r.submits == 2 && t.r.draws == 1 && t.r.clears == 1 && t.r.dropped == 0 && t.r.bad == 0);
    EXPECT(r.inside + r.outside + r.edge == r.width * r.height);
    EXPECT(r.inside > 2000 && r.outside > 4000 && r.edge < 600);
    EXPECT(r.center != r.background && r.background >> 24 == 0xFF);
    EXPECT(t.Clean() && t.gpu.protocol_errors == 0);
    // Again on the same device, with scattered memory
    t.mem.scattered = true;
    EXPECT(DrawTest(t.g3d, &r) && r.draws == 1 && t.r.draws == 2 && t.r.bad == 0 && t.Clean());
}

// A device that answers OK but does not draw right is always found out
template <class F> static DrawReport Faulty(F f) {
    DrawRig t;
    f(t);
    DrawReport r;
    EXPECT(!DrawTest(t.g3d, &r) && r.result == Gpu3dResult::Mismatch && r.step);
    EXPECT(t.Clean() && t.gpu.protocol_errors == 0);
    return r;
}

static void test_wrong_drawing() {
    std::printf("drawing that goes wrong\n");
    DrawReport r = Faulty([](DrawRig& t) { t.r.ignore_draws = true; });
    EXPECT(!std::strcmp(r.step, "draw-check") && r.want != r.got && r.draws == 1 && r.got == r.background);
    r = Faulty([](DrawRig& t) { t.r.ignore_clears = true; });
    EXPECT(!std::strcmp(r.step, "clear-check") && r.draws == 0 && r.got == 0);
    r = Faulty([](DrawRig& t) { t.gpu.on_submit = nullptr; });       // takes commands, does nothing
    EXPECT(!std::strcmp(r.step, "clear-check"));
    Faulty([](DrawRig& t) { t.r.flip_y = true; });
    Faulty([](DrawRig& t) { t.r.swap_rb = true; });
    Faulty([](DrawRig& t) { t.r.draw_twice_as_big = true; });
    Faulty([](DrawRig& t) { t.r.ignore_colors = true; });
    Faulty([](DrawRig& t) { t.gpu.corrupt_download = true; });
}

static void test_errors() {
    std::printf("refusals and silence at every command\n");
    const uint32_t types[] = { cmd::CTX_CREATE, cmd::RESOURCE_CREATE_3D, cmd::RESOURCE_ATTACH_BACKING,
                               cmd::CTX_ATTACH_RESOURCE, cmd::TRANSFER_TO_HOST_3D, cmd::SUBMIT_3D,
                               cmd::TRANSFER_FROM_HOST_3D, cmd::CTX_DETACH_RESOURCE, cmd::RESOURCE_UNREF,
                               cmd::CTX_DESTROY };
    for (uint32_t type : types) for (uint32_t skip = 0; skip < 2; ++skip) {
        if (skip && (type == cmd::CTX_CREATE || type == cmd::CTX_DESTROY || type == cmd::TRANSFER_TO_HOST_3D)) continue;
        {
            DrawRig t;
            t.gpu.refuse = type;
            t.gpu.refuse_skip = skip;
            DrawReport r;
            EXPECT(!DrawTest(t.g3d, &r) && r.result == Gpu3dResult::Refused && r.step);
            EXPECT(t.g3d.GetStats().last_command == type && !t.g3d.Lost());
            EXPECT(t.g3d.GetStats().contexts == 0 && t.g3d.GetStats().resources == 0);
            if (type == cmd::SUBMIT_3D) EXPECT(!std::strcmp(r.step, skip ? "draw" : "clear") && r.draws == 0);
        }
        {
            DrawRig t;
            t.gpu.hang = type;
            t.gpu.hang_skip = skip;
            DrawReport r;
            EXPECT(!DrawTest(t.g3d, &r) && r.result == Gpu3dResult::Lost && r.step && t.g3d.Lost());
            EXPECT(t.gpu.log.back() == type);
            EXPECT(t.g3d.GetStats().contexts == 0 && t.mem.LiveBytes() == t.g3d.GetStats().abandoned_bytes);
        }
    }
    DrawRig t;
    t.mem.fail_alloc = true;
    DrawReport r;
    EXPECT(!DrawTest(t.g3d, &r) && r.result == Gpu3dResult::NoMemory && !std::strcmp(r.step, "create") && t.Clean());
}

static void test_turning() {
    std::printf("the turning triangle\n");
    DrawRig t;
    TurningTriangle tri;
    EXPECT(!tri.Look(false).right && tri.Render(t.g3d, 65536, 0, true) == Gpu3dResult::BadContext);
    EXPECT(tri.Open(t.g3d) == Gpu3dResult::Ok && tri.Context() && tri.Pixels());
    uint32_t drawn = 0;
    int wrong = 0;
    for (int deg = 0; deg < 360; deg += 5) {
        const int32_t c = (int32_t)std::lround(std::cos(deg * M_PI / 180) * 65536);
        const int32_t s = (int32_t)std::lround(std::sin(deg * M_PI / 180) * 65536);
        // Without the draw: no triangle, whatever the last frame held
        EXPECT(tri.Render(t.g3d, c, s, false) == Gpu3dResult::Ok && tri.ReadBack(t.g3d) == Gpu3dResult::Ok);
        TurningTriangle::Seen seen = tri.Look(false);
        wrong += !seen.right || seen.pixels != 0 || tri.Look(true).right || tri.Draws() != drawn;
        EXPECT(tri.Render(t.g3d, c, s, true) == Gpu3dResult::Ok && tri.ReadBack(t.g3d) == Gpu3dResult::Ok);
        seen = tri.Look(true);
        wrong += !seen.right || tri.Look(false).right || tri.Draws() != ++drawn;
    }
    EXPECT(wrong == 0 && (uint32_t)t.r.draws == drawn && t.r.bad == 0 && t.r.dropped == 0);
    // Angle 0 points right; 90 degrees, up (row 0 is the top)
    auto lit = [&](uint32_t x, uint32_t y) { return tri.Pixels()[(y * 320 + x) * 4 + 2] > 200; };
    EXPECT(tri.Render(t.g3d, 65536, 0, true) == Gpu3dResult::Ok && tri.ReadBack(t.g3d) == Gpu3dResult::Ok && lit(250, 120));
    EXPECT(tri.Render(t.g3d, 0, 65536, true) == Gpu3dResult::Ok && tri.ReadBack(t.g3d) == Gpu3dResult::Ok && lit(160, 30));
    // Draws ignored: found at once
    t.r.ignore_draws = true;
    EXPECT(tri.Render(t.g3d, 65536, 0, true) == Gpu3dResult::Ok && tri.ReadBack(t.g3d) == Gpu3dResult::Ok);
    EXPECT(!tri.Look(true).right && tri.Look(true).pixels == 0);
    tri.Close(t.g3d);
    tri.Close(t.g3d);
    EXPECT(t.Clean() && t.gpu.protocol_errors == 0 && !tri.Pixels());

    // Two at once, opened and closed many times: nothing left
    DrawRig m;
    bool ok = true;
    for (int i = 0; i < 40; ++i) {
        TurningTriangle a, b;
        ok = ok && a.Open(m.g3d) == Gpu3dResult::Ok && b.Open(m.g3d) == Gpu3dResult::Ok && a.Context() != b.Context();
        a.Close(m.g3d);
        b.Close(m.g3d);
        ok = ok && m.Clean();
    }
    EXPECT(ok && m.mem.allocs == m.mem.frees);

    // Opening it: refusal and silence at each command
    for (uint32_t type : { cmd::CTX_CREATE, cmd::RESOURCE_CREATE_3D, cmd::RESOURCE_ATTACH_BACKING,
                           cmd::CTX_ATTACH_RESOURCE, cmd::SUBMIT_3D }) {
        DrawRig r;
        r.gpu.refuse = type;
        EXPECT(tri.Open(r.g3d) == Gpu3dResult::Refused && !tri.Context() && r.Clean());
        DrawRig h;
        h.gpu.hang = type;
        EXPECT(tri.Open(h.g3d) == Gpu3dResult::Lost && !tri.Context() && h.g3d.GetStats().contexts == 0);
    }
    // Lost while turning: each step says so, and it still closes
    DrawRig l;
    EXPECT(tri.Open(l.g3d) == Gpu3dResult::Ok);
    l.gpu.hang = cmd::TRANSFER_TO_HOST_3D;
    EXPECT(tri.Render(l.g3d, 65536, 0, true) == Gpu3dResult::Lost && tri.ReadBack(l.g3d) == Gpu3dResult::Lost);
    tri.Close(l.g3d);
    EXPECT(l.g3d.GetStats().contexts == 0 && l.mem.LiveBytes() == l.g3d.GetStats().abandoned_bytes);
}

int main() {
    test_f32();
    test_stream();
    test_submit();
    test_triangle();
    test_wrong_drawing();
    test_errors();
    test_turning();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
