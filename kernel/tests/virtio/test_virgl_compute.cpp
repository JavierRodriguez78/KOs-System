// Host tests of matrix products with VirGL (#273), against a simulated
// virtio-gpu whose "shader" is the product itself, fed only by what the
// command stream bound. The real shader only runs in QEMU (gpucompute).
//   cmake --build <build> --target virtio_tests

#include "fake_virgl.hpp"
#include <drivers/gpu/virgl_compute.hpp>

#include <algorithm>
#include <cmath>

struct Shader {
    FakeGpu& gpu;
    std::map<uint32_t, std::vector<uint32_t>> obj;
    uint32_t views[2] = {}, samplers = 0, surface = 0, texels = 0, shaders = 0;
    float vp[2] = {};
    int draws = 0, bad = 0;
    explicit Shader(FakeGpu& g) : gpu(g) {
        gpu.on_submit = [this](uint32_t ctx, const uint32_t* d, uint32_t n) {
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
            }
        } else if (cmd == virgl_cmd::BIND_SHADER) shaders |= 1u << p[1];
        else if (cmd == virgl_cmd::SET_VIEWPORT_STATE) { std::memcpy(vp, p + 1, 4); std::memcpy(vp + 1, p + 5, 4); }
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
        if (!w || !x || !y || x == y || samplers != 2 || shaders != 3 || vp[0] * 2 != (float)y->width || vp[1] != 0.5f ||
            w->width != texels || x->width != texels || w->height != y->width * 4) { ++bad; return; }
        const float *wf = (const float*)w->host.data(), *xf = (const float*)x->host.data();
        float* yf = (float*)y->host.data();
        for (uint32_t r = 0; r < w->height; ++r) {
            float s = 0;
            for (uint32_t i = 0; i < texels * 4; ++i) s += wf[r * texels * 4 + i] * xf[i];
            yf[r] = std::fmax(s, 0.0f);
        }
    }
};

static void Fill(LayerProduct& p, uint32_t side, uint32_t layers, const float** w, uint32_t salt) {
    uint32_t seed = side + layers + salt * 1000;
    auto next = [&] { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / 8388608.0f - 1.0f; };
    for (uint32_t k = 0; k < layers; ++k) {
        float* d = p.Weights(k);
        for (uint32_t i = 0; i < side * side; ++i) d[i] = next() * std::sqrt(6.0f / (float)side);
        w[k] = d;
    }
    for (uint32_t i = 0; i < side; ++i) p.Input()[i] = next() * 0.5f + 0.5f;
}

static void Products() {
    for (uint32_t side : { 4u, 8u, 12u, 64u, 256u }) {
        for (uint32_t layers : { 1u, 2u, 3u, 6u }) {
            Rig rig;
            Shader sh(rig.gpu);
            LayerProduct p;
            EXPECT(p.Open(rig.g3d, side, layers) == Gpu3dResult::Ok);
            const float* w[6] = {};
            // With few rows all of them may be cut to 0, which would prove nothing
            std::vector<float> work(2 * side);
            for (uint32_t salt = 0;; ++salt) {
                Fill(p, side, layers, w, salt);
                const float* y = LayerProductCpu(w, side, layers, p.Input(), work.data());
                if (*std::max_element(y, y + side) > 0) break;
            }
            for (uint32_t k = 0; k < layers; ++k) EXPECT(p.UploadWeights(rig.g3d, k) == Gpu3dResult::Ok);
            for (int again = 0; again < 2; ++again) {           // another input, the same weights
                EXPECT(p.Start(rig.g3d) == Gpu3dResult::Ok && p.Wait(rig.g3d) == Gpu3dResult::Ok && p.Read(rig.g3d) == Gpu3dResult::Ok);
                const float* want = LayerProductCpu(w, side, layers, p.Input(), work.data());
                float most = 0, off = 0;
                for (uint32_t i = 0; i < side; ++i) { most = std::fmax(most, want[i]); off = std::fmax(off, std::fabs(p.Output()[i] - want[i])); }
                EXPECT(most > 0 && off <= most * 1e-4f);
                p.Input()[0] *= 1.0009765625f;
            }
            EXPECT(sh.bad == 0 && sh.draws == (int)layers * 2);
            p.Close(rig.g3d);
            EXPECT(rig.Clean() && rig.gpu.protocol_errors == 0);
        }
    }
    // By hand: the negative row is cut to 0
    const float w[16] = { 1, 2, 0, 0, -1, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 1 }, x[4] = { 1, 2, 3, 4 };
    const float* layers[1] = { w };
    float work[8];
    const float* y = LayerProductCpu(layers, 4, 1, x, work);
    EXPECT(y[0] == 5 && y[1] == 0 && y[2] == 9 && y[3] == 4);
}

static void Faults() {
    Rig rig;
    LayerProduct p;
    for (auto a : { std::pair<uint32_t, uint32_t>{ 0, 1 }, { 6, 1 }, { 1028, 1 }, { 8, 0 }, { 8, 7 } })
        EXPECT(p.Open(rig.g3d, a.first, a.second) == Gpu3dResult::BadArgs);
    EXPECT(rig.gpu.log.empty());
    EXPECT(p.Start(rig.g3d) == Gpu3dResult::BadContext && p.UploadWeights(rig.g3d, 0) == Gpu3dResult::BadArgs);
    // Refused at each step: nothing is left behind
    for (uint32_t c : { cmd::CTX_CREATE, cmd::RESOURCE_CREATE_3D, cmd::RESOURCE_ATTACH_BACKING, cmd::CTX_ATTACH_RESOURCE,
                        cmd::TRANSFER_TO_HOST_3D, cmd::SUBMIT_3D }) {
        for (uint32_t skip : { 0u, 3u }) {
            Rig f;
            f.gpu.refuse = c;
            f.gpu.refuse_skip = skip;
            LayerProduct q;
            const Gpu3dResult r = q.Open(f.g3d, 16, 2);
            if (r == Gpu3dResult::Ok) { EXPECT(skip == 3); q.Close(f.g3d); }
            else EXPECT(r == Gpu3dResult::Refused && !q.Weights(0) && !q.Input() && !q.Output());
            EXPECT(f.Clean());
        }
    }
    // Lost while it waits
    Rig l;
    Shader sh(l.gpu);
    LayerProduct q;
    EXPECT(q.Open(l.g3d, 16, 2) == Gpu3dResult::Ok);
    l.gpu.hang = cmd::TRANSFER_FROM_HOST_3D;
    EXPECT(q.Start(l.g3d) == Gpu3dResult::Ok && q.Read(l.g3d) == Gpu3dResult::Lost && l.g3d.Lost());
    EXPECT(q.Start(l.g3d) == Gpu3dResult::Lost);
    q.Close(l.g3d);
    EXPECT(!q.Weights(0) && q.Open(l.g3d, 16, 2) == Gpu3dResult::Lost);
    // No memory for the weights
    Rig m;
    m.mem.fail_alloc = true;
    EXPECT(q.Open(m.g3d, 16, 1) == Gpu3dResult::NoMemory && m.Clean());
}

// A part of a float texture: 16 bytes a pixel
static void Regions() {
    Rig rig;
    const uint32_t c = rig.Open();
    uint32_t id = 0, bytes = 0, stride = 0;
    EXPECT(rig.g3d.CreateResource(c, ResourceKind::Float, 10, 4, &id) == Gpu3dResult::Ok);
    EXPECT(rig.g3d.Data(c, id, &bytes, &stride) && bytes == 640 && stride == 160);
    const Region part = { 3, 2, 4, 1 };
    EXPECT(rig.g3d.Upload(c, id, &part) == Gpu3dResult::Ok && rig.gpu.last_transfer.offset == 2 * 160 + 3 * 16 && rig.gpu.last_transfer.stride == 160);
    EXPECT(rig.g3d.CreateResource(c, ResourceKind::Float, 1024, 1024, &id) == Gpu3dResult::BadArgs);    // 16 MiB
    rig.g3d.CloseContext(c);
    EXPECT(rig.Clean() && rig.gpu.protocol_errors == 0);
}

int main() {
    Products();
    Faults();
    Regions();
    std::printf("virgl compute: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
