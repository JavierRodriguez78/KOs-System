// Host tests of matrix products with VirGL (#273) and of weights kept
// only on the device (#275), against a simulated
// virtio-gpu whose "shader" is the product itself, fed only by what the
// command stream bound. The real shader only runs in QEMU (gpucompute).
//   cmake --build <build> --target virtio_tests

#include "fake_virgl.hpp"
#include <drivers/gpu/virgl_compute.hpp>
#include <drivers/gpu/virgl_memory.hpp>

#include <algorithm>
#include <cmath>

struct Shader {
    FakeGpu& gpu;
    std::map<uint32_t, std::vector<uint32_t>> obj;
    uint32_t views[2] = {}, samplers = 0, surface = 0, texels = 0, shaders = 0;
    float vp[2] = {}, vx = 0;
    int draws = 0, bad = 0;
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
            }
        } else if (cmd == virgl_cmd::BIND_SHADER) shaders |= 1u << p[1];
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
            w->width != texels || x->width != texels || w->height != y->width * 4) { ++bad; return; }
        const float *wf = (const float*)w->host.data(), *xf = (const float*)x->host.data();
        float* yf = (float*)y->host.data();
        const uint32_t from = (uint32_t)(vx - vp[0]) * 4, to = (uint32_t)(vx + vp[0]) * 4;
        weights += (u64)(to - from) * texels * 4;
        most = std::max(most, weights);
        for (uint32_t r = from; r < to; ++r) {
            float s = 0;
            for (uint32_t i = 0; i < texels * 4; ++i) s += wf[r * texels * 4 + i] * xf[i];
            yf[r] = std::fmax(s, 0.0f);
        }
    }
};

// VirtioGpuDriver::With3d
static Gpu3d* g_with = nullptr;
static int g_steps = 0;
static Gpu3dResult With(Gpu3dResult (*step)(Gpu3d&, void*), void* arg) { ++g_steps; return step(*g_with, arg); }

struct Model {
    uint32_t side;
    std::vector<std::vector<float>> w;
    static void Rows(void* ctx, uint32_t layer, uint32_t row, uint32_t rows, float* out) {
        const Model& m = *(const Model*)ctx;
        std::memcpy(out, &m.w[layer][(size_t)row * m.side], (size_t)rows * m.side * 4);
    }
};
constexpr uint32_t kRoom = Gpu3d::kMaxDeviceBytes;

static void Fill(LayerProduct& p, uint32_t side, uint32_t layers, Model& m, const float** w, uint32_t salt) {
    m.side = side;
    m.w.assign(layers, std::vector<float>((size_t)side * side));
    uint32_t seed = side + layers + salt * 1000;
    auto next = [&] { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / 8388608.0f - 1.0f; };
    for (uint32_t k = 0; k < layers; ++k) {
        float* d = m.w[k].data();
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
            g_with = &rig.g3d;
            Model m;
            const float* w[6] = {};
            // With few rows all of them may be cut to 0, which would prove nothing
            std::vector<float> work(2 * side);
            for (uint32_t salt = 0;; ++salt) {
                Fill(p, side, layers, m, w, salt);
                const float* y = LayerProductCpu(w, side, layers, p.Input(), work.data());
                if (*std::max_element(y, y + side) > 0) break;
            }
            for (uint32_t k = 0; k < layers; ++k) {
                EXPECT(p.Start(rig.g3d) == Gpu3dResult::BadArgs);       // not all loaded yet
                EXPECT(p.LoadWeights(With, k, Model::Rows, &m, kRoom) == Gpu3dResult::Ok);
            }
            EXPECT(p.LoadWeights(With, 0, Model::Rows, &m, kRoom) == Gpu3dResult::BadArgs);     // twice
            for (const auto& r : rig.gpu.res)                           // no guest memory behind them
                EXPECT(r.second.backing.empty() == (r.second.target == virgl_hw::TARGET_TEXTURE_2D && r.second.height == side));
            std::vector<float> work3(3 * side);
            const float* made = LayerProductCpu(Model::Rows, &m, side, layers, p.Input(), work3.data());
            const float* kept = LayerProductCpu(w, side, layers, p.Input(), work.data());
            EXPECT(std::equal(made, made + side, kept));
            for (int again = 0; again < 2; ++again) {           // another input, the same weights
                EXPECT(p.Start(rig.g3d) == Gpu3dResult::Ok && p.Wait(rig.g3d) == Gpu3dResult::Ok && p.Read(rig.g3d) == Gpu3dResult::Ok);
                const float* want = LayerProductCpu(w, side, layers, p.Input(), work.data());
                float most = 0, off = 0;
                for (uint32_t i = 0; i < side; ++i) { most = std::fmax(most, want[i]); off = std::fmax(off, std::fabs(p.Output()[i] - want[i])); }
                EXPECT(most > 0 && off <= most * 1e-4f);
                p.Input()[0] *= 1.0009765625f;
            }
            for (uint32_t k = 0; k < layers; ++k) EXPECT(p.CheckWeights(With, k) == Gpu3dResult::Ok);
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
    for (auto a : { std::pair<uint32_t, uint32_t>{ 0, 1 }, { 6, 1 }, { 2052, 1 }, { 8, 0 }, { 8, 7 } })
        EXPECT(p.Open(rig.g3d, a.first, a.second) == Gpu3dResult::BadArgs);
    EXPECT(rig.gpu.log.empty());
    EXPECT(p.Start(rig.g3d) == Gpu3dResult::BadContext && p.LoadWeights(With, 0, Model::Rows, nullptr, kRoom) == Gpu3dResult::BadContext &&
           p.CheckWeights(With, 0) == Gpu3dResult::BadContext);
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
            else EXPECT(r == Gpu3dResult::Refused && !q.Input() && !q.Output());
            EXPECT(f.Clean());
        }
    }
    // Lost while it waits
    Rig l;
    Shader sh(l.gpu);
    LayerProduct q;
    EXPECT(q.Open(l.g3d, 16, 2) == Gpu3dResult::Ok);
    Model m2;
    const float* w2[6];
    Fill(q, 16, 2, m2, w2, 0);
    g_with = &l.g3d;
    for (uint32_t k = 0; k < 2; ++k) EXPECT(q.LoadWeights(With, k, Model::Rows, &m2, kRoom) == Gpu3dResult::Ok);
    l.gpu.hang = cmd::TRANSFER_FROM_HOST_3D;
    EXPECT(q.Start(l.g3d) == Gpu3dResult::Ok && q.Read(l.g3d) == Gpu3dResult::Lost && l.g3d.Lost());
    EXPECT(q.Start(l.g3d) == Gpu3dResult::Lost);
    q.Close(l.g3d);
    EXPECT(!q.Input() && q.Open(l.g3d, 16, 2) == Gpu3dResult::Lost);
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

// Weights: no guest memory of their own, only what another lends them
static void Loans() {
    for (bool scattered : { false, true }) {
        Rig rig;
        rig.mem.scattered = scattered;
        const uint32_t c = rig.Open(), other = rig.Open();
        uint32_t w = 0, stage = 0, small = 0, away = 0;
        EXPECT(rig.g3d.CreateResource(c, ResourceKind::Vertex, 8192, 1, &stage) == Gpu3dResult::Ok);
        const uint32_t ram = rig.g3d.GetStats().bytes;
        EXPECT(rig.g3d.CreateResource(c, ResourceKind::Weights, 64, 64, &w) == Gpu3dResult::Ok);      // 64 KiB, 1 KiB a row
        EXPECT(rig.g3d.GetStats().bytes == ram && rig.mem.LiveBytes() == ram && rig.g3d.GetStats().device_bytes == 8192 + 65536);
        EXPECT(!rig.g3d.Data(c, w) && rig.gpu.res[w].backing.empty());
        EXPECT(rig.g3d.CreateResource(c, ResourceKind::Vertex, 1000, 1, &small) == Gpu3dResult::Ok);
        EXPECT(rig.g3d.CreateResource(other, ResourceKind::Vertex, 8192, 1, &away) == Gpu3dResult::Ok);

        const Region top = { 0, 0, 64, 8 }, next = { 0, 8, 64, 8 };
        const size_t sent = rig.gpu.log.size();
        EXPECT(rig.g3d.Upload(c, w, &top) == Gpu3dResult::BadArgs && rig.g3d.Download(c, w, &top) == Gpu3dResult::BadArgs);
        EXPECT(rig.g3d.Stage(c, stage, w) == Gpu3dResult::BadResource && rig.g3d.Stage(c, w, w) == Gpu3dResult::BadResource);
        EXPECT(rig.g3d.Stage(c, w, away) == Gpu3dResult::BadResource && rig.g3d.Stage(other, w, away) == Gpu3dResult::BadResource);
        EXPECT(rig.g3d.Stage(c, w, small) == Gpu3dResult::BadArgs);     // not even a row
        EXPECT(rig.g3d.Stage(99, w, stage) == Gpu3dResult::BadContext && rig.g3d.Unstage(c, w) == Gpu3dResult::BadResource);
        EXPECT(rig.gpu.log.size() == sent);

        EXPECT(rig.g3d.Stage(c, w, stage) == Gpu3dResult::Ok && rig.g3d.Stage(c, w, stage) == Gpu3dResult::BadArgs);
        const Region over = { 0, 0, 64, 9 }, part = { 1, 0, 63, 1 }, out = { 0, 60, 64, 8 };
        for (const Region* g : { &over, &part, &out, (const Region*)nullptr }) EXPECT(rig.g3d.Upload(c, w, g) == Gpu3dResult::BadArgs);
        uint8_t* d = rig.g3d.Data(c, stage);
        std::memset(d, 1, 8192);
        EXPECT(rig.g3d.Upload(c, w, &top) == Gpu3dResult::Ok);
        std::memset(d, 2, 8192);
        EXPECT(rig.g3d.Upload(c, w, &next) == Gpu3dResult::Ok);
        EXPECT(rig.g3d.Unstage(c, w) == Gpu3dResult::Ok && rig.g3d.Upload(c, w, &top) == Gpu3dResult::BadArgs);
        std::memset(d, 3, 8192);                                        // no longer the device's business
        EXPECT(rig.g3d.Stage(c, w, stage) == Gpu3dResult::Ok);
        EXPECT(rig.g3d.Download(c, w, &top) == Gpu3dResult::Ok && d[0] == 1 && d[8191] == 1);
        EXPECT(rig.g3d.Download(c, w, &next) == Gpu3dResult::Ok && d[0] == 2 && d[8191] == 2);

        // The lender goes first: the loan ends before its memory is freed
        EXPECT(rig.g3d.DestroyResource(c, stage) == Gpu3dResult::Ok && rig.gpu.res[w].backing.empty());
        EXPECT(rig.g3d.Unstage(c, w) == Gpu3dResult::BadResource);
        rig.g3d.CloseContext(c);
        rig.g3d.CloseContext(other);
        EXPECT(rig.Clean() && rig.gpu.protocol_errors == 0 && rig.mem.bad_frees == 0);
    }
    {   // A loan refused leaves none
        Rig rig;
        const uint32_t c = rig.Open();
        uint32_t w = 0, stage = 0;
        rig.g3d.CreateResource(c, ResourceKind::Vertex, 4096, 1, &stage);
        rig.g3d.CreateResource(c, ResourceKind::Weights, 16, 16, &w);
        rig.gpu.refuse = cmd::RESOURCE_ATTACH_BACKING;
        EXPECT(rig.g3d.Stage(c, w, stage) == Gpu3dResult::Refused && rig.g3d.Unstage(c, w) == Gpu3dResult::BadResource);
        EXPECT(rig.g3d.Stage(c, w, stage) == Gpu3dResult::Ok);
        // Its end refused: still lent, so the lender's memory is never freed
        rig.gpu.refuse = cmd::RESOURCE_DETACH_BACKING;
        rig.gpu.refuse_skip = 0;
        EXPECT(rig.g3d.DestroyResource(c, stage) == Gpu3dResult::Refused);
        EXPECT(rig.mem.live.size() == 1 && rig.g3d.GetStats().abandoned_bytes == 4096 && rig.g3d.GetStats().bytes == 0);
        rig.g3d.CloseContext(c);
        EXPECT(rig.gpu.res.empty() && rig.mem.bad_frees == 0);
    }
    {   // The borrower cannot be destroyed: the same
        Rig rig;
        const uint32_t c = rig.Open();
        uint32_t w = 0, stage = 0;
        rig.g3d.CreateResource(c, ResourceKind::Vertex, 4096, 1, &stage);
        rig.g3d.CreateResource(c, ResourceKind::Weights, 16, 16, &w);
        EXPECT(rig.g3d.Stage(c, w, stage) == Gpu3dResult::Ok);
        rig.gpu.refuse = cmd::RESOURCE_UNREF;
        EXPECT(rig.g3d.DestroyResource(c, w) == Gpu3dResult::Refused && rig.g3d.GetStats().stuck == 1);
        EXPECT(rig.g3d.DestroyResource(c, stage) == Gpu3dResult::Ok);
        EXPECT(rig.mem.live.size() == 1 && rig.g3d.GetStats().abandoned_bytes == 4096);
    }
}

// Their limits, apart from those of the guest's memory
static void Limits() {
    Rig rig;
    const uint32_t c = rig.Open();
    uint32_t id = 0, n = 0;
    EXPECT(rig.g3d.CreateResource(c, ResourceKind::Weights, 2048, 2049, &id) == Gpu3dResult::BadArgs);     // over 64 MiB
    for (; n < 8 && rig.g3d.CreateResource(c, ResourceKind::Weights, 2048, 2048, &id) == Gpu3dResult::Ok; ++n) {}
    EXPECT(n == 4 && rig.g3d.GetStats().device_bytes == Gpu3d::kMaxDeviceBytes && rig.g3d.GetStats().bytes == 0);
    EXPECT(rig.g3d.CreateResource(c, ResourceKind::Weights, 1, 1, &id) == Gpu3dResult::NoMemory);
    // The desktop is not refused for what models take
    EXPECT(rig.g3d.CreateResource(c, ResourceKind::Color, 1920, 1080, &id) == Gpu3dResult::Ok);
    EXPECT(rig.g3d.CreateResource(c, ResourceKind::Weights, 1, 1, &id) == Gpu3dResult::NoMemory);
    rig.g3d.CloseContext(c);
    EXPECT(rig.Clean() && rig.gpu.protocol_errors == 0);

    const auto room = [](uint32_t free_kib) { return WeightsAllowance(HostMemory{ 6u << 20, free_kib }); };
    EXPECT(room(kMemoryUnknown) == Gpu3d::kMaxDeviceBytes && room(5u << 20) == Gpu3d::kMaxDeviceBytes);
    EXPECT(room(0) == 0 && room(kMemoryReserveKib) == 0 && room(kMemoryReserveKib + 1) == 1024);
    EXPECT(room(kMemoryReserveKib + (16u << 10)) == 16u << 20);
}

// 256 x 256 x 4 bytes: 256 KiB a layer, 1024 x 1024: 4 MiB in 16 pieces
static void Loading() {
    Rig rig;
    g_with = &rig.g3d;
    LayerProduct p;
    Model m;
    const float* w[6];
    const uint32_t side = 1024, layer = side * side * 4;
    for (int again = 0; again < 3; ++again) {
        EXPECT(p.Open(rig.g3d, side, 2) == Gpu3dResult::Ok);
        Fill(p, side, 2, m, w, 0);
        const uint32_t ram = rig.mem.LiveBytes(), held = rig.g3d.GetStats().device_bytes;
        EXPECT(ram < LayerProduct::kStageBytes + 64 * 1024);
        g_steps = 0;
        EXPECT(p.LoadWeights(With, 0, Model::Rows, &m, layer) == Gpu3dResult::Ok);
        EXPECT(g_steps == 4 + 2 * 16);              // the desktop gets its turn between pieces
        EXPECT(rig.mem.LiveBytes() == ram && rig.g3d.GetStats().device_bytes == held + layer);
        // No room for the next: nothing is sent, the first stays
        const size_t sent = rig.gpu.log.size();
        EXPECT(p.LoadWeights(With, 1, Model::Rows, &m, layer - 1) == Gpu3dResult::NoMemory && rig.gpu.log.size() == sent);
        EXPECT(p.CheckWeights(With, 1) == Gpu3dResult::BadArgs && p.CheckWeights(With, 0) == Gpu3dResult::Ok);
        // The device has none, and does not say so
        rig.gpu.capacity = held + layer + layer / 2;
        EXPECT(p.LoadWeights(With, 1, Model::Rows, &m, kRoom) == Gpu3dResult::Mismatch);
        EXPECT(rig.g3d.GetStats().device_bytes == held + layer && rig.mem.LiveBytes() == ram);
        EXPECT(p.Start(rig.g3d) == Gpu3dResult::BadArgs);
        // With room again it loads; then one bit changes on the device
        rig.gpu.capacity = ~0ull;
        EXPECT(p.LoadWeights(With, 1, Model::Rows, &m, kRoom) == Gpu3dResult::Ok);
        for (auto& r : rig.gpu.res) if (r.second.height == side) { r.second.host[layer - 1] ^= 1; break; }
        EXPECT((p.CheckWeights(With, 0) == Gpu3dResult::Mismatch) != (p.CheckWeights(With, 1) == Gpu3dResult::Mismatch));
        p.Close(rig.g3d);
        EXPECT(rig.Clean() && rig.gpu.protocol_errors == 0);
    }
    // Refused or unanswered at each step of a load: only that layer is gone
    for (uint32_t c : { cmd::RESOURCE_CREATE_3D, cmd::CTX_ATTACH_RESOURCE, cmd::RESOURCE_ATTACH_BACKING, cmd::TRANSFER_TO_HOST_3D,
                        cmd::TRANSFER_FROM_HOST_3D, cmd::RESOURCE_DETACH_BACKING, cmd::SUBMIT_3D }) {
        for (bool hang : { false, true }) {
            Rig f;
            g_with = &f.g3d;
            LayerProduct q;
            EXPECT(q.Open(f.g3d, 16, 2) == Gpu3dResult::Ok);
            Fill(q, 16, 2, m, w, 0);
            EXPECT(q.LoadWeights(With, 0, Model::Rows, &m, kRoom) == Gpu3dResult::Ok);
            const uint32_t held = f.g3d.GetStats().device_bytes;
            (hang ? f.gpu.hang : f.gpu.refuse) = c;
            EXPECT(q.LoadWeights(With, 1, Model::Rows, &m, kRoom) == (hang ? Gpu3dResult::Lost : Gpu3dResult::Refused));
            if (!hang) {
                EXPECT(f.g3d.GetStats().device_bytes == held && q.CheckWeights(With, 0) == Gpu3dResult::Ok);
                EXPECT(q.LoadWeights(With, 1, Model::Rows, &m, kRoom) == Gpu3dResult::Ok);
            }
            q.Close(f.g3d);
            EXPECT(hang ? f.g3d.GetStats().device_bytes == 0 && f.g3d.GetStats().contexts == 0 : f.Clean());
            EXPECT(f.mem.bad_frees == 0);
        }
    }
}

static void Want(Model& m, uint32_t layers, LayerProduct& p, std::vector<float>& out) {
    std::vector<float> work(3 * m.side);
    const float* y = LayerProductCpu(Model::Rows, &m, m.side, layers, p.Input(), work.data());
    out.assign(y, y + m.side);
}
static bool Same(const LayerProduct& p, const std::vector<float>& want) {
    float most = 0, off = 0;
    for (size_t i = 0; i < want.size(); ++i) { most = std::fmax(most, want[i]); off = std::fmax(off, std::fabs(p.Output()[i] - want[i])); }
    return off <= most * 1e-4f;
}

// Posted work (#276): the product by parts, with nobody waiting
static void Posted() {
    for (auto z : { std::pair<uint32_t, uint32_t>{ 16, 1 }, { 64, 6 }, { 1024, 3 }, { 2048, 2 } }) {
        const uint32_t side = z.first, layers = z.second;
        Rig rig;
        Shader sh(rig.gpu);
        g_with = &rig.g3d;
        LayerProduct p;
        Model m;
        const float* w[6];
        std::vector<float> want;
        EXPECT(p.Begin(rig.g3d, 0, 1000) == Gpu3dResult::BadContext && p.Step(rig.g3d, 0) == Gpu3dResult::BadArgs);
        EXPECT(p.Open(rig.g3d, side, layers) == Gpu3dResult::Ok);
        EXPECT(p.Begin(rig.g3d, 0, 1000) == Gpu3dResult::BadArgs);      // not loaded
        Fill(p, side, layers, m, w, 1);
        for (uint32_t k = 0; k < layers; ++k) EXPECT(p.LoadWeights(With, k, Model::Rows, &m, kRoom) == Gpu3dResult::Ok);
        for (int again = 0; again < 2; ++again) {
            Want(m, layers, p, want);
            sh.most = 0;
            const size_t sent = rig.gpu.log.size();
            uint32_t now = 0xFFFFFFF0u;                                 // the clock wraps
            EXPECT(p.Begin(rig.g3d, now, 100000) == Gpu3dResult::Ok && p.Running());
            EXPECT(rig.gpu.log.size() == sent);                         // it waited for nothing
            EXPECT(p.Begin(rig.g3d, now, 100000) == Gpu3dResult::Busy && p.Start(rig.g3d) == Gpu3dResult::Busy);
            rig.gpu.hold = true;                                        // still computing
            for (int i = 0; i < 50; ++i) EXPECT(p.Step(rig.g3d, ++now) == Gpu3dResult::Pending);
            rig.gpu.hold = false;
            Gpu3dResult r = Gpu3dResult::Pending;
            for (int i = 0; i < 100 && r == Gpu3dResult::Pending; ++i) r = p.Step(rig.g3d, ++now);
            EXPECT(r == Gpu3dResult::Ok && !p.Running() && Same(p, want));
            EXPECT(rig.gpu.max_posted == LayerProduct::kInFlight && sh.most <= LayerProduct::kPartWeights && rig.gpu.posted.empty() && !rig.gpu.early_reads);
            p.Input()[0] += 0.5f;
        }
        // Waiting still works after it, with the whole viewport again
        Want(m, layers, p, want);
        EXPECT(p.Start(rig.g3d) == Gpu3dResult::Ok && p.Read(rig.g3d) == Gpu3dResult::Ok && Same(p, want) && sh.bad == 0);
        p.Close(rig.g3d);
        EXPECT(rig.Clean() && rig.gpu.protocol_errors == 0);
    }

    Model m;
    const float* w[6];
    struct Loaded : Rig {
        Shader sh;
        LayerProduct p;
        std::vector<float> first, second;
        Loaded(Model& model, const float** weights) : sh(gpu) {
            g_with = &g3d;
            EXPECT(p.Open(g3d, 64, 2) == Gpu3dResult::Ok);
            Fill(p, 64, 2, model, weights, 1);
            for (uint32_t k = 0; k < 2; ++k) EXPECT(p.LoadWeights(With, k, Model::Rows, &model, kRoom) == Gpu3dResult::Ok);
            Want(model, 2, p, first);
        }
        Gpu3dResult Finish(uint32_t now) {
            Gpu3dResult r = Gpu3dResult::Pending;
            for (int i = 0; i < 100 && r == Gpu3dResult::Pending; ++i) r = p.Step(g3d, now);
            return r;
        }
    };
    for (bool cancel : { false, true }) {
        // Given up, by its deadline or by its owner: what the device does
        // later is discarded, and the next one waits for it
        Loaded t(m, w);
        EXPECT(t.p.Begin(t.g3d, 100, 50) == Gpu3dResult::Ok);
        t.gpu.hold = true;
        EXPECT(t.p.Step(t.g3d, 149) == Gpu3dResult::Pending);
        if (cancel) t.p.Cancel();
        else EXPECT(t.p.Step(t.g3d, 150) == Gpu3dResult::Late);
        EXPECT(!t.p.Running() && t.p.Step(t.g3d, 151) == Gpu3dResult::BadArgs);
        for (int i = 0; i < 5; ++i) EXPECT(t.p.Begin(t.g3d, 200, 50) == Gpu3dResult::Busy && t.p.Start(t.g3d) == Gpu3dResult::Busy);
        // Others work meanwhile
        uint32_t c = 0;
        EXPECT(t.g3d.OpenContext("other", &c) == Gpu3dResult::Ok && t.g3d.Fence(c) == Gpu3dResult::Ok && t.g3d.CloseContext(c) == Gpu3dResult::Ok);
        t.gpu.hold = false;
        t.p.Input()[0] += 0.5f;
        Want(m, 2, t.p, t.second);
        EXPECT(t.p.Begin(t.g3d, 300, 50) == Gpu3dResult::Ok && t.Finish(301) == Gpu3dResult::Ok);
        EXPECT(Same(t.p, t.second) && !Same(t.p, t.first));
        t.p.Close(t.g3d);
        EXPECT(t.Clean() && t.gpu.protocol_errors == 0);
    }
    {   // Finished on the device, but asked for too late
        Loaded t(m, w);
        EXPECT(t.p.Begin(t.g3d, 0, 50) == Gpu3dResult::Ok);
        for (int i = 0; i < 3; ++i) t.p.Step(t.g3d, 1);
        EXPECT(!t.p.Running() || t.p.Step(t.g3d, 60) == Gpu3dResult::Late);
        t.p.Close(t.g3d);
    }
    {   // Closed with work on the device
        Loaded t(m, w);
        EXPECT(t.p.Begin(t.g3d, 0, 50) == Gpu3dResult::Ok);
        t.gpu.hold = true;
        t.p.Close(t.g3d);
        EXPECT(t.Clean() && t.gpu.protocol_errors == 0 && !t.p.Running() && t.mem.bad_frees == 0);
        t.gpu.hold = false;
        EXPECT(t.p.Open(t.g3d, 64, 1) == Gpu3dResult::Ok && t.p.LoadWeights(With, 0, Model::Rows, &m, kRoom) == Gpu3dResult::Ok);
        EXPECT(t.p.Begin(t.g3d, 0, 50) == Gpu3dResult::Ok && t.Finish(1) == Gpu3dResult::Ok && t.gpu.posted.empty());
        t.p.Close(t.g3d);
        EXPECT(t.Clean());
    }
    {   // No place for it: later, or past its deadline
        Loaded t(m, w);
        t.gpu.places = 0;
        EXPECT(t.p.Begin(t.g3d, 0, 50) == Gpu3dResult::Ok && t.p.Step(t.g3d, 1) == Gpu3dResult::Pending);
        t.gpu.places = 1;
        EXPECT(t.Finish(2) == Gpu3dResult::Ok && Same(t.p, t.first));
        t.gpu.places = 0;
        EXPECT(t.p.Begin(t.g3d, 0, 50) == Gpu3dResult::Ok && t.p.Step(t.g3d, 50) == Gpu3dResult::Late);
        t.gpu.places = 4;
        EXPECT(t.p.Begin(t.g3d, 0, 50) == Gpu3dResult::Ok && t.Finish(2) == Gpu3dResult::Ok);
        t.p.Close(t.g3d);
    }
    for (uint32_t c : { cmd::TRANSFER_TO_HOST_3D, cmd::SUBMIT_3D, cmd::TRANSFER_FROM_HOST_3D }) {
        {   // Refused: it fails, and the next one is right
            Loaded t(m, w);
            t.gpu.refuse = c;
            EXPECT(t.p.Begin(t.g3d, 0, 50) == Gpu3dResult::Ok && t.Finish(1) == Gpu3dResult::Refused && !t.p.Running());
            EXPECT(t.g3d.GetStats().last_command == c);
            EXPECT(t.p.Begin(t.g3d, 0, 50) == Gpu3dResult::Ok && t.Finish(1) == Gpu3dResult::Ok && Same(t.p, t.first));
            t.p.Close(t.g3d);
            EXPECT(t.Clean());
        }
        {   // Lost
            Loaded t(m, w);
            t.gpu.hang = c;
            EXPECT(t.p.Begin(t.g3d, 0, 50) == Gpu3dResult::Ok && t.Finish(1) == Gpu3dResult::Lost && !t.p.Running() && t.g3d.Lost());
            EXPECT(t.p.Begin(t.g3d, 0, 50) == Gpu3dResult::Lost);
            t.p.Close(t.g3d);
            EXPECT(t.g3d.GetStats().contexts == 0 && t.mem.bad_frees == 0);
        }
    }
    {   // A fence that does not come back with its answer
        Loaded t(m, w);
        t.gpu.no_fence_echo = true;
        EXPECT(t.p.Begin(t.g3d, 0, 50) == Gpu3dResult::Ok && t.Finish(1) == Gpu3dResult::BadFence);
    }
}

int main() {
    Posted();
    Products();
    Loans();
    Limits();
    Loading();
    Faults();
    Regions();
    std::printf("virgl compute: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
