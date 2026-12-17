// Host tests of depth, culling and textures with VirGL (virgl_scene, #50),
// against a simulated virtio-gpu whose renderer is its own, in floating
// point, and libgfx3d as the reference.
//   cmake --build <build> --target virtio_tests
//
// The renderer keeps objects and state per context, refuses malformed
// commands, and draws nothing when something is missing. What a shader does
// is told from its text: a TEX instruction, how the color is interpolated.

#include "fake_virgl.hpp"
#include <drivers/gpu/virgl_scene.hpp>

#include <cmath>
#include <string>

static float AsFloat(uint32_t bits) { float f; std::memcpy(&f, &bits, 4); return f; }

struct SceneRenderer {
    struct Object { uint32_t type; std::vector<uint32_t> d; std::string text; };
    struct State {
        std::map<uint32_t, Object> objects;
        std::map<uint32_t, uint32_t> bound;
        uint32_t shader[2] = {}, color = 0, depth = 0, view = 0, sampler = 0;
        float vp[6] = {};
        uint32_t vb[3] = {};
        std::vector<float> constants;
        size_t born = 0;
    };
    FakeGpu& gpu;
    std::map<uint32_t, State> contexts;
    int draws = 0, dropped = 0, bad = 0;
    uint32_t max_vertices = 0;
    // Faults
    bool no_depth_test = false, depth_reversed = false, no_cull = false, cull_swapped = false, affine = false;
    bool linear_filter = false, clamp = false, swap_uv = false, swap_rb = false, no_texture = false;
    bool ignore_constants = false, no_clear_depth = false, shift_x = false, color_perspective = false, skip_last = false;

    explicit SceneRenderer(FakeGpu& g) : gpu(g) {
        gpu.on_submit = [this](uint32_t ctx, const uint32_t* d, uint32_t n) { Run(ctx, d, n); };
    }
    FakeGpu::Res* Attached(uint32_t ctx, uint32_t id, uint32_t bind) {
        auto r = gpu.res.find(id);
        if (r == gpu.res.end() || !r->second.in.count(ctx) || !(r->second.bind & bind)) return nullptr;
        return &r->second;
    }
    FakeGpu::Res* Surface(State& s, uint32_t ctx, uint32_t handle, uint32_t bind) {
        auto o = s.objects.find(handle);
        if (o == s.objects.end() || o->second.type != 8) return nullptr;
        return Attached(ctx, o->second.d[0], bind);
    }
    void Run(uint32_t ctx, const uint32_t* d, uint32_t n) {
        const size_t created = gpu.count(cmd::CTX_CREATE);
        if (!contexts.count(ctx) || (contexts[ctx].born != created && gpu.contexts.size() == 1)) {
            contexts[ctx] = State();
            contexts[ctx].born = created;
        }
        for (uint32_t i = 0; i < n;) {
            const uint32_t len = d[i] >> 16;
            if (len > n - i - 1 || !One(contexts[ctx], ctx, d[i] & 0xFF, (d[i] >> 8) & 0xFF, d + i + 1, len)) {
                ++bad;
                return;
            }
            i += len + 1;
        }
    }
    bool One(State& s, uint32_t ctx, uint32_t cmd, uint32_t obj, const uint32_t* p, uint32_t len) {
        auto is = [&](uint32_t h, uint32_t type) { return s.objects.count(h) && s.objects[h].type == type; };
        switch (cmd) {
            case 1: {
                if (!len || !p[0] || s.objects.count(p[0])) return false;
                Object o = { obj, std::vector<uint32_t>(p + 1, p + len), "" };
                const uint32_t want[9] = { 0, 11, 9, 5, 0, 13, 6, 9, 5 };
                if (obj > 8 || obj == 0 || (obj != 4 && len != want[obj])) return false;
                if (obj == 4) {
                    if (len < 6 || p[1] > 1 || (p[2] + 3) / 4 != len - 5 || p[4]) return false;
                    o.text = std::string((const char*)(p + 5));
                    if (o.text.size() + 1 != p[2]) return false;
                }
                if (obj == 6 && (!Attached(ctx, p[1], virgl_hw::BIND_SAMPLER_VIEW) || p[2] != (1u | 2u << 24) ||
                                 p[3] || p[4])) return false;
                if (obj == 8) {
                    FakeGpu::Res* r = Attached(ctx, p[1], virgl_hw::BIND_RENDER_TARGET | virgl_hw::BIND_DEPTH_STENCIL);
                    if (!r || r->format != p[2] || p[3] || p[4]) return false;
                }
                s.objects[p[0]] = o;
                return true;
            }
            case 2: if (len != 1 || !is(p[0], obj)) return false; s.bound[obj] = p[0]; return true;
            case 3: if (len != 1 || !is(p[0], obj)) return false; s.objects.erase(p[0]); return true;
            case 4:
                if (len != 7 || p[0]) return false;
                for (int k = 0; k < 6; ++k) s.vp[k] = AsFloat(p[1 + k]);
                return true;
            case 5:
                if (len != 3 || p[0] != 1 || !is(p[2], 8) || (p[1] && !is(p[1], 8))) return false;
                s.depth = p[1]; s.color = p[2];
                return true;
            case 6:
                if (len != 3 || !Attached(ctx, p[2], virgl_hw::BIND_VERTEX_BUFFER)) return false;
                for (int k = 0; k < 3; ++k) s.vb[k] = p[k];
                return true;
            case 7: {
                if (len != 8 || !p[0] || (p[0] & ~5u)) return false;
                FakeGpu::Res* c = Surface(s, ctx, s.color, virgl_hw::BIND_RENDER_TARGET);
                FakeGpu::Res* z = Surface(s, ctx, s.depth, virgl_hw::BIND_DEPTH_STENCIL);
                double depth;
                std::memcpy(&depth, p + 5, 8);
                if (p[0] & 4) {
                    if (!c) return false;
                    for (size_t i = 0; i < c->host.size(); i += 4)
                        for (int k = 0; k < 4; ++k) c->host[i + (k == 3 ? 3 : 2 - k)] = (uint8_t)std::lround(AsFloat(p[1 + k]) * 255);
                }
                if ((p[0] & 1) && !no_clear_depth) {
                    if (!z) return false;
                    for (size_t i = 0; i < z->host.size(); i += 4) { const float f = (float)depth; std::memcpy(&z->host[i], &f, 4); }
                }
                return true;
            }
            case 8: if (len != 12) return false; Draw(s, ctx, p); return true;
            case 10: if (len != 3 || p[0] != 1 || p[1] || !is(p[2], 6)) return false; s.view = p[2]; return true;
            case 12:
                if (len != 18 || p[0] != 0) return false;
                s.constants.clear();
                for (int k = 0; k < 16; ++k) s.constants.push_back(AsFloat(p[2 + k]));
                return true;
            case 18: if (len != 3 || p[0] != 1 || p[1] || !is(p[2], 7)) return false; s.sampler = p[2]; return true;
            case 31: if (len != 2 || p[1] > 1 || !is(p[0], 4) || s.objects[p[0]].d[0] != p[1]) return false;
                s.shader[p[1]] = p[0];
                return true;
        }
        return false;
    }

    struct V { double x, y, z, w, sx, sy, sz; double uv[2], c[4]; };

    void Draw(State& s, uint32_t ctx, const uint32_t* p) {
        FakeGpu::Res* t = Surface(s, ctx, s.color, virgl_hw::BIND_RENDER_TARGET);
        FakeGpu::Res* zb = Surface(s, ctx, s.depth, virgl_hw::BIND_DEPTH_STENCIL);
        FakeGpu::Res* b = Attached(ctx, s.vb[2], virgl_hw::BIND_VERTEX_BUFFER);
        if (!t || !b || !s.shader[0] || !s.shader[1] || !s.bound[1] || !s.bound[2] || !s.bound[3] || !s.bound[5] ||
            s.constants.size() != 16 || p[2] != 4 || p[3] || p[4] != 1 || p[1] % 3) { ++dropped; return; }
        const std::string& fs = s.objects[s.shader[1]].text;
        const bool tex = fs.find("TEX ") != std::string::npos;
        FakeGpu::Res* tx = nullptr;
        if (tex) {
            if (!s.sampler || !s.objects.count(s.view)) { ++dropped; return; }
            tx = Attached(ctx, s.objects[s.view].d[0], virgl_hw::BIND_SAMPLER_VIEW);
            if (!tx || s.objects[s.sampler].d[0] != 2u << 11) { ++dropped; return; }
        }
        const std::vector<uint32_t>& el = s.objects[s.bound[5]].d;
        if (el[3] != 30 || el[7] != 29 || el[11] != 67) { ++dropped; return; }
        const uint32_t rs = s.objects[s.bound[2]].d[0], dsa = s.objects[s.bound[3]].d[0];
        const bool noperspective = fs.find("LINEAR") != std::string::npos && !color_perspective;
        ++draws;
        gpu.busy.push_back({ s.vb[2], s.vb[1] + p[0] * s.vb[0], s.vb[1] + (p[0] + p[1]) * s.vb[0] });
        if (p[1] > max_vertices) max_vertices = p[1];
        const uint32_t count = skip_last ? p[1] - 3 : p[1];
        for (uint32_t k = 0; k < count; k += 3) {
            std::vector<V> poly;
            for (uint32_t i = 0; i < 3; ++i) {
                const size_t at = s.vb[1] + (size_t)(p[0] + k + i) * s.vb[0];
                if (at + 24 > b->host.size()) { ++bad; return; }
                float pos[4] = { 0, 0, 0, 1 }, uv[2];
                std::memcpy(pos, &b->host[at + el[0]], 12);
                std::memcpy(uv, &b->host[at + el[4]], 8);
                V v = {};
                double o[4] = {};
                for (int r = 0; r < 4; ++r)
                    for (int c = 0; c < 4; ++c) o[r] += (ignore_constants ? (r == c) : s.constants[r * 4 + c]) * pos[c];
                v.x = o[0]; v.y = o[1]; v.z = o[2]; v.w = o[3];
                v.uv[0] = uv[swap_uv]; v.uv[1] = uv[!swap_uv];
                for (int c = 0; c < 4; ++c) v.c[c] = b->host[at + el[8] + (size_t)c] / 255.0;
                poly.push_back(v);
            }
            // Clip to the near and far planes; the sides are cut by the target
            for (double side : { 1.0, -1.0 }) {
                std::vector<V> in;
                for (size_t i = 0; i < poly.size(); ++i) {
                    const V& u = poly[i]; const V& w = poly[(i + 1) % poly.size()];
                    const double du = u.w + side * u.z, dw = w.w + side * w.z;
                    if (du >= 0) in.push_back(u);
                    if ((du >= 0) != (dw >= 0)) {
                        const double f = du / (du - dw);
                        V m = u;
                        m.x += f * (w.x - u.x); m.y += f * (w.y - u.y); m.z += f * (w.z - u.z); m.w += f * (w.w - u.w);
                        for (int c = 0; c < 2; ++c) m.uv[c] += f * (w.uv[c] - u.uv[c]);
                        for (int c = 0; c < 4; ++c) m.c[c] += f * (w.c[c] - u.c[c]);
                        in.push_back(m);
                    }
                }
                poly = in;
            }
            if (poly.size() < 3) continue;
            for (V& v : poly) {
                v.sx = v.x / v.w * s.vp[0] + s.vp[3] + (shift_x ? 1 : 0);
                v.sy = v.y / v.w * s.vp[1] + s.vp[4];
                v.sz = v.z / v.w * s.vp[2] + s.vp[5];
            }
            for (size_t i = 1; i + 1 < poly.size(); ++i) Fill(s, *t, zb, tx, poly[0], poly[i], poly[i + 1], rs, dsa, noperspective);
        }
    }
    void Fill(State&, FakeGpu::Res& t, FakeGpu::Res* zb, FakeGpu::Res* tx, const V& a, const V& b, const V& c,
              uint32_t rs, uint32_t dsa, bool noperspective) {
        const V* v[3] = { &a, &b, &c };
        const double area = (b.sx - a.sx) * (c.sy - a.sy) - (b.sy - a.sy) * (c.sx - a.sx);
        if (area == 0) return;
        // y down: counter-clockwise as seen is negative
        bool front = (area < 0) == !!(rs & 1u << 15);
        if (cull_swapped) front = !front;
        if (!no_cull && ((rs & 1u << 8 && front) || (rs & 2u << 8 && !front))) return;
        for (uint32_t y = 0; y < t.height; ++y) for (uint32_t x = 0; x < t.width; ++x) {
            const double px = x + 0.5, py = y + 0.5;
            double w[3];
            bool in = true;
            for (int k = 0; k < 3; ++k) {
                const V& i = *v[(k + 1) % 3]; const V& j = *v[(k + 2) % 3];
                w[k] = ((j.sx - i.sx) * (py - i.sy) - (j.sy - i.sy) * (px - i.sx)) / area;
                in = in && w[k] >= 0;
            }
            if (!in) continue;
            const double z = w[0] * a.sz + w[1] * b.sz + w[2] * c.sz;
            const size_t at = (size_t)(y * t.width + x) * 4;
            if ((dsa & 1) && zb && !no_depth_test) {
                float old;
                std::memcpy(&old, &zb->host[at], 4);
                if (((dsa >> 2) & 7) != 1 || !(depth_reversed ? z > old : z < old)) continue;
                const float f = (float)z;
                if (dsa & 2) std::memcpy(&zb->host[at], &f, 4);
            }
            double q[3], sum = 0;
            for (int k = 0; k < 3; ++k) sum += q[k] = w[k] / v[k]->w;
            for (double& k : q) k /= sum;
            double out[3];
            if (tx && !no_texture) {
                const double* m = affine ? w : q;
                double u = m[0] * a.uv[0] + m[1] * b.uv[0] + m[2] * c.uv[0], vv = m[0] * a.uv[1] + m[1] * b.uv[1] + m[2] * c.uv[1];
                auto texel = [&](double tu, double tv, int ch) {
                    auto wrap = [&](double f, uint32_t n) {
                        const long long i = (long long)std::floor(f);
                        return clamp ? (uint32_t)(i < 0 ? 0 : i >= n ? n - 1 : i) : (uint32_t)(((i % n) + n) % n);
                    };
                    return tx->host[(size_t)(wrap(tv, tx->height) * tx->width + wrap(tu, tx->width)) * 4 + (size_t)(2 - ch)] / 255.0;
                };
                u *= tx->width; vv *= tx->height;
                for (int ch = 0; ch < 3; ++ch) {
                    if (!linear_filter) { out[ch] = texel(u, vv, ch); continue; }
                    const double fu = u - .5 - std::floor(u - .5), fv = vv - .5 - std::floor(vv - .5);
                    out[ch] = (1 - fv) * ((1 - fu) * texel(u - .5, vv - .5, ch) + fu * texel(u + .5, vv - .5, ch)) +
                              fv * ((1 - fu) * texel(u - .5, vv + .5, ch) + fu * texel(u + .5, vv + .5, ch));
                }
            } else {
                const double* m = noperspective ? w : q;
                for (int ch = 0; ch < 3; ++ch) out[ch] = m[0] * a.c[ch] + m[1] * b.c[ch] + m[2] * c.c[ch];
            }
            for (int ch = 0; ch < 3; ++ch) t.host[at + (size_t)(swap_rb ? ch : 2 - ch)] = (uint8_t)std::lround(std::min(1.0, std::max(0.0, out[ch])) * 255);
            t.host[at + 3] = 255;
        }
    }
};

struct SceneRig : Rig {
    SceneRenderer r;
    SceneRig() : r(gpu) {}
};
static std::vector<uint32_t> g_work(SceneCheck::kWorkBytes / 4);

static void test_scene() {
    std::printf("the scene, device against CPU\n");
    SceneRig t;
    SceneReport r;
    EXPECT(SceneTest(t.g3d, g_work.data(), &r));
    std::printf("  same %u, moved %u, wrong %u, drawn %u (%s%s)\n", r.same, r.moved, r.wrong, r.drawn,
                Gpu3dResultName(r.result), r.step ? r.step : "");
    EXPECT(r.draws == 3 && t.r.draws == 3 && t.r.dropped == 0 && t.r.bad == 0);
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
