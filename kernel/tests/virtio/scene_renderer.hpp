// A simulated VirGL renderer behind fake_virgl's device: depth, culling,
// constants and textures, in floating point, with its own code. Used by
// test_virgl_scene.cpp and test_virgl_gfx3d.cpp.
//
// It keeps objects and state per context, refuses malformed commands, and
// draws nothing when something is missing. What a shader does is told from
// its text: a TEX instruction, a MUL after it (the texel times the color),
// how the color is interpolated.

#ifndef KOS_TESTS_SCENE_RENDERER_HPP
#define KOS_TESTS_SCENE_RENDERER_HPP

#include "fake_virgl.hpp"
#include <drivers/gpu/virgl_scene.hpp>

#include <cmath>
#include <string>

inline float AsFloat(uint32_t bits) { float f; std::memcpy(&f, &bits, 4); return f; }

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
    bool no_tint = false;                       // MUL ignored: textures as they are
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
        if (!contexts.count(ctx) || contexts[ctx].born != gpu.born[ctx]) {
            contexts[ctx] = State();
            contexts[ctx].born = gpu.born[ctx];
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
        const bool tint = tex && fs.find("MUL ") != std::string::npos && !no_tint;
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
                    for (int c = 0; c < 4; ++c) o[r] += static_cast<double>(ignore_constants ? (r == c) : s.constants[r * 4 + c]) * static_cast<double>(pos[c]);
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
            for (size_t i = 1; i + 1 < poly.size(); ++i) Fill(s, *t, zb, tx, poly[0], poly[i], poly[i + 1], rs, dsa, noperspective, tint);
        }
    }
    void Fill(State&, FakeGpu::Res& t, FakeGpu::Res* zb, FakeGpu::Res* tx, const V& a, const V& b, const V& c,
              uint32_t rs, uint32_t dsa, bool noperspective, bool tint) {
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
                if (tint) {
                    const double* m = noperspective ? w : q;
                    for (int ch = 0; ch < 3; ++ch) out[ch] *= m[0] * a.c[ch] + m[1] * b.c[ch] + m[2] * c.c[ch];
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

#endif
