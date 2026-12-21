#ifndef KOS_TESTS_COMPUTE_SHADER_SIM_HPP
#define KOS_TESTS_COMPUTE_SHADER_SIM_HPP

// The matrix product's fragment shader as a simulated device would run it
// (#273, #277): fed only by what the command stream bound, and with or
// without the max as the bound shader's text says. Shared by the host tests
// of LayerProduct and ModelProduct.

#include "fake_virgl.hpp"
#include <drivers/gpu/virgl_draw.hpp>

#include <algorithm>
#include <cmath>

struct Shader {
    FakeGpu& gpu;
    std::map<uint32_t, std::vector<uint32_t>> obj;
    uint32_t views[2] = {}, samplers = 0, surface = 0, texels = 0, shaders = 0, fragment = 0;
    std::map<uint32_t, bool> linear;        // fragment shaders: without the max
    float vp[2] = {}, vx = 0;
    int draws = 0, bad = 0;
    bool always_max = false;                // a device that gets the linear shader wrong
    u64 weights = 0, most = 0;              // used by this submit, and the most by any
    explicit Shader(FakeGpu& g) : gpu(g) {
        gpu.on_submit = [this](uint32_t ctx, const uint32_t* d, uint32_t n) {
            weights = 0;
            for (uint32_t i = 0; i < n; i += (d[i] >> 16) + 1) One(ctx, d[i] & 0xFF, d[i] >> 8 & 0xFF, d + i + 1, d[i] >> 16);
        };
    }
    FakeGpu::Res* Of(uint32_t ctx, uint32_t handle, uint32_t bind) {
        auto o = obj.find(handle);
        if (o == obj.end() || o->second[1] != virgl_hw::FORMAT_R32G32B32A32_FLOAT + (bind == virgl_hw::BIND_SAMPLER_VIEW ? 2u << 24 : 0)) return nullptr;
        auto r = gpu.res.find(o->second[0]);
        return r != gpu.res.end() && r->second.in.count(ctx) && (r->second.bind & bind) ? &r->second : nullptr;
    }
    void One(uint32_t ctx, uint32_t cmd, uint32_t type, const uint32_t* p, uint32_t len) {
        if (cmd == virgl_cmd::CREATE_OBJECT) {
            obj[p[0]].assign(p + 1, p + len);
            if (type == virgl_cmd::OBJ_SHADER) {
                const char* t = (const char*)(p + 5);
                if (std::strlen(t) + 1 != p[2]) ++bad;
                if (p[1] == virgl_cmd::SHADER_FRAGMENT && (p[3] < 600 || !std::strstr(t, "TXF") || !std::strstr(t, "30: END"))) ++bad;
                if (p[1] == virgl_cmd::SHADER_FRAGMENT) {
                    const bool max = std::strstr(t, "29: MAX OUT[0], TEMP[0], IMM[1]") != nullptr;
                    if (max == (std::strstr(t, "29: MOV OUT[0], TEMP[0]") != nullptr)) ++bad;   // one or the other
                    linear[p[0]] = !max;
                }
            }
        } else if (cmd == virgl_cmd::BIND_SHADER) {
            shaders |= 1u << p[1];
            if (p[1] == virgl_cmd::SHADER_FRAGMENT) fragment = p[0];
        }
        else if (cmd == virgl_cmd::SET_VIEWPORT_STATE) { std::memcpy(vp, p + 1, 4); std::memcpy(vp + 1, p + 5, 4); std::memcpy(&vx, p + 4, 4); }
        else if (cmd == virgl_cmd::SET_CONSTANT_BUFFER) texels = p[2];
        else if (cmd == virgl_cmd::BIND_SAMPLER_STATES) samplers = len - 2;
        else if (cmd == virgl_cmd::SET_FRAMEBUFFER_STATE) surface = p[2];
        else if (cmd == virgl_cmd::SET_SAMPLER_VIEWS) { if (len != 4) ++bad; else { views[0] = p[2]; views[1] = p[3]; } }
        else if (cmd == virgl_cmd::DRAW_VBO) Draw(ctx);
    }
    void Draw(uint32_t ctx) {
        ++draws;
        FakeGpu::Res* w = Of(ctx, views[0], virgl_hw::BIND_SAMPLER_VIEW);
        FakeGpu::Res* x = Of(ctx, views[1], virgl_hw::BIND_SAMPLER_VIEW);
        FakeGpu::Res* y = Of(ctx, surface, virgl_hw::BIND_RENDER_TARGET);
        if (!w || !x || !y || x == y || samplers != 2 || shaders != 3 || vx - vp[0] < 0 || vx + vp[0] > (float)y->width || vp[1] != 0.5f ||
            w->width != texels || x->width != texels || w->height != y->width * 4 || !linear.count(fragment)) { ++bad; return; }
        const bool cut = always_max || !linear[fragment];
        const float *wf = (const float*)w->host.data(), *xf = (const float*)x->host.data();
        float* yf = (float*)y->host.data();
        const uint32_t from = (uint32_t)(vx - vp[0]) * 4, to = (uint32_t)(vx + vp[0]) * 4;
        weights += (u64)(to - from) * texels * 4;
        most = std::max(most, weights);
        for (uint32_t r = from; r < to; ++r) {
            float s = 0;
            for (uint32_t i = 0; i < texels * 4; ++i) s += wf[r * texels * 4 + i] * xf[i];
            yf[r] = cut ? std::fmax(s, 0.0f) : s;
        }
    }
};

#endif
