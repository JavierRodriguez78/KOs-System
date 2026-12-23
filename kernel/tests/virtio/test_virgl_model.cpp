// Host tests of model files run on the device (#277), against the simulated
// virtio-gpu of the matrix products: shapes, scores against the CPU's
// InferNet, decisions, what goes up and down, refusals and the boot check.
// The real shaders only run in QEMU (gpucompute model).
//   cmake --build <build> --target virtio_tests

#include "compute_shader_sim.hpp"
#include <drivers/gpu/virgl_model.hpp>

#include <vector>

namespace cm = kos::process::cpumodel;

static Gpu3d* g_with = nullptr;
static Gpu3dResult With(Gpu3dResult (*step)(Gpu3d&, void*), void* arg) { return step(*g_with, arg); }
constexpr uint32_t kRoom = Gpu3d::kMaxDeviceBytes;

struct Made {
    std::vector<float> storage;
    cm::Net net;
    bool Make(std::initializer_list<uint32_t> widths, uint32_t seed) {
        std::vector<uint32_t> w(widths);
        uint32_t params = 0;
        for (size_t l = 1; l < w.size(); ++l) params += w[l - 1] * w[l] + w[l];
        storage.assign(2 * cm::kInputs + params, 0);
        return MakeTestNet(w.data(), (uint32_t)w.size(), seed, storage.data(), (uint32_t)storage.size(), net);
    }
    cm::Decision Cpu(const float* f) const {
        std::vector<float> scratch(net.header.ScratchFloats());
        return cm::InferNet(net, f, scratch.data(), (uint32_t)scratch.size());
    }
};

static void Shapes() {
    Made m;
    EXPECT(m.Make({ 6, 8, 5 }, 1));
    ModelShape s;
    EXPECT(ShapeOf(m.net.header, s));
    EXPECT(s.layers == 4 && s.widths[0] == 8 && s.widths[1] == 8 && s.widths[2] == 8 && s.widths[3] == 12 && s.widths[4] == 8);
    EXPECT(s.linear == (1u | 2u | 8u));
    EXPECT(ModelWidth(5) == 8 && ModelWidth(6) == 8 && ModelWidth(7) == 8 && ModelWidth(8) == 12 && ModelWidth(1024) == 1028);
    EXPECT(m.Make({ 6, 5 }, 1) && ShapeOf(m.net.header, s) && s.layers == 3 && s.linear == 7u);
    EXPECT(m.Make({ 6, 16, 16, 16, 16, 16, 16, 16, 5 }, 1) && ShapeOf(m.net.header, s) && s.layers == 10 && s.linear == (3u | 1u << 9));
    // Made-up models: only valid shapes
    EXPECT(!m.Make({ 7, 8, 5 }, 1) && !m.Make({ 6, 8, 4 }, 1) && !m.Make({ 6, 0, 5 }, 1) && !m.Make({ 6, 1025, 5 }, 1));
    EXPECT(!m.Make({ 6 }, 1) && !m.Make({ 6, 8, 8, 8, 8, 8, 8, 8, 8, 5 }, 1));
    float tiny[4];
    const uint32_t w[3] = { 6, 8, 5 };
    EXPECT(!MakeTestNet(w, 3, 1, tiny, 4, m.net) && !m.net.valid);
    cm::FileHeader bad;
    EXPECT(!ShapeOf(bad, s));
}

// One inference waiting, with what crossed to and from the device
static cm::Decision Waited(Rig& rig, ModelProduct& p, const float* f, int* reads, int* writes, uint32_t* read_width) {
    rig.gpu.reads.clear();
    rig.gpu.writes.clear();
    EXPECT(p.SetInput(f));
    EXPECT(p.Start(rig.g3d) == Gpu3dResult::Ok && p.Read(rig.g3d) == Gpu3dResult::Ok);
    *reads = *writes = 0;
    *read_width = 0;
    for (auto& r : rig.gpu.reads) { *reads += r.second; *read_width = rig.gpu.res[r.first].width; }
    for (auto& w : rig.gpu.writes) *writes += w.second;
    return p.Decide();
}

static void Inferences() {
    for (auto widths : { std::initializer_list<uint32_t>{ 6, 8, 5 }, { 6, 5 }, { 6, 1, 5 }, { 6, 3, 7, 5 }, { 6, 48, 48, 48, 5 },
                         { 6, 100, 30, 5 }, { 6, 16, 16, 16, 16, 16, 16, 16, 5 }, { 6, 300, 5 } }) {
        for (uint32_t seed = 1; seed <= 3; ++seed) {
            Rig rig;
            Shader sh(rig.gpu);
            g_with = &rig.g3d;
            Made m;
            EXPECT(m.Make(widths, seed));
            ModelProduct p;
            EXPECT(p.Open(rig.g3d, m.net) == Gpu3dResult::Ok && p.IsOpen());
            EXPECT(p.Open(rig.g3d, m.net) == Gpu3dResult::BadArgs);             // twice
            EXPECT(p.Load(With, kRoom) == Gpu3dResult::Ok);
            // The weights have no guest memory behind them
            uint32_t weights = 0;
            for (const auto& r : rig.gpu.res)
                if (r.second.target == virgl_hw::TARGET_TEXTURE_2D && r.second.height > 1) { ++weights; EXPECT(r.second.backing.empty()); }
            EXPECT(weights == p.Product().Layers() && p.DeviceBytes() > 0 && p.DeviceBytes() <= rig.g3d.GetStats().device_bytes);
            // Nor does the stage they came through (#280): only the vectors' small buffers stay
            EXPECT(rig.g3d.GetStats().bytes < 64 * 1024 && rig.g3d.GetStats().bytes < LayerProduct::kStageBytes / 4);
            // The model may go now
            Made copy = m;
            copy.net.data = copy.storage.data();
            std::fill(m.storage.begin(), m.storage.end(), 99.0f);
            uint32_t proposed = 0;
            for (uint32_t i = 0; i < 12; ++i) {
                float f[cm::kInputs];
                MakeTestFeatures(seed * 50 + i, f);
                int reads, writes;
                uint32_t width;
                const cm::Decision gpu = Waited(rig, p, f, &reads, &writes, &width);
                const cm::Decision cpu = copy.Cpu(f);
                const ScoreCompare c = CompareScores(gpu, cpu);
                EXPECT(c.agree && c.error_e9 < 10000);              // 1e-5 of the largest score
                EXPECT(gpu.proposed && gpu.status == cm::Status::Ok && gpu.action == cpu.action);
                proposed += gpu.proposed;
                // Up: the input. Down: the scores, eight floats (two texels)
                EXPECT(writes == 1 && reads == 1 && width == ModelWidth(cm::kOutputs) / 4);
            }
            const LayerProduct::Traffic& t = p.Product().GetTraffic();
            EXPECT(proposed == 12 && t.inferences == 12 && t.uploads == 12 && t.downloads == 12 && t.download_bytes == 12 * 32);
            // Without waiting: the same scores
            float f[cm::kInputs];
            MakeTestFeatures(seed * 7, f);
            EXPECT(p.SetInput(f) && p.Begin(rig.g3d, 0, 1000000) == Gpu3dResult::Ok);
            Gpu3dResult r = Gpu3dResult::Pending;
            for (int i = 0; i < 100 && r == Gpu3dResult::Pending; ++i) r = p.Step(rig.g3d, 1);
            EXPECT(r == Gpu3dResult::Ok && CompareScores(p.Decide(), copy.Cpu(f)).agree);
            EXPECT(t.uploads == 13 && t.downloads == 13);
            EXPECT(sh.bad == 0 && rig.gpu.protocol_errors == 0);
            p.Close(rig.g3d);
            EXPECT(!p.IsOpen() && rig.Clean());
        }
    }
}

static void Refusals() {
    Rig rig;
    Shader sh(rig.gpu);
    g_with = &rig.g3d;
    Made m;
    EXPECT(m.Make({ 6, 64, 64, 5 }, 4));
    ModelProduct p;
    // Not loaded, not open, not valid
    cm::Net none;
    EXPECT(p.Open(rig.g3d, none) == Gpu3dResult::BadArgs && !p.IsOpen() && rig.gpu.log.empty());
    EXPECT(p.Load(With, kRoom) == Gpu3dResult::BadContext);
    EXPECT(p.Decide().status == cm::Status::NoModel && !p.Decide().proposed);
    float f[cm::kInputs];
    MakeTestFeatures(3, f);
    EXPECT(!p.SetInput(f));
    // No room: nothing kept
    EXPECT(p.Open(rig.g3d, m.net) == Gpu3dResult::Ok);
    EXPECT(p.Load(With, 20000) == Gpu3dResult::NoMemory);
    EXPECT(p.SetInput(f) && p.Start(rig.g3d) == Gpu3dResult::BadArgs);      // not all loaded
    p.Close(rig.g3d);
    EXPECT(rig.Clean());
    // A feature that is not finite: nothing is sent, nothing proposed, as on the CPU
    EXPECT(p.Open(rig.g3d, m.net) == Gpu3dResult::Ok && p.Load(With, kRoom) == Gpu3dResult::Ok);
    rig.gpu.writes.clear();
    f[2] = __builtin_nanf("");
    EXPECT(!p.SetInput(f) && p.Start(rig.g3d) == Gpu3dResult::BadArgs && p.Begin(rig.g3d, 0, 1000) == Gpu3dResult::BadArgs);
    EXPECT(rig.gpu.writes.empty());
    const cm::Decision d = p.Decide();
    EXPECT(!d.proposed && d.status == cm::Status::NotFiniteInput && m.Cpu(f).status == cm::Status::NotFiniteInput);
    f[2] = __builtin_inff();
    EXPECT(!p.SetInput(f) && p.Decide().status == cm::Status::NotFiniteInput);
    p.Close(rig.g3d);
    // Scores that are not finite: nothing proposed, as on the CPU
    for (size_t i = 2 * cm::kInputs; i < m.storage.size(); ++i) m.storage[i] = 3e30f;
    MakeTestFeatures(8, f);
    EXPECT(p.Open(rig.g3d, m.net) == Gpu3dResult::Ok && p.Load(With, kRoom) == Gpu3dResult::Ok);
    EXPECT(p.SetInput(f) && p.Start(rig.g3d) == Gpu3dResult::Ok && p.Read(rig.g3d) == Gpu3dResult::Ok);
    const cm::Decision inf = p.Decide();
    EXPECT(!inf.proposed && inf.status == cm::Status::NotFiniteOutput && m.Cpu(f).status == cm::Status::NotFiniteOutput);
    EXPECT(CompareScores(inf, m.Cpu(f)).agree);
    p.Close(rig.g3d);
    EXPECT(rig.Clean() && sh.bad == 0);
}

static void Compare() {
    cm::Decision a, b;
    a.status = b.status = cm::Status::Ok;
    a.proposed = b.proposed = true;
    const float s[5] = { 1.0f, 2.0f, 3.0f, 2.5f, -1.0f };
    for (int i = 0; i < 5; ++i) a.scores[i] = b.scores[i] = s[i];
    cm::Choose(a);
    cm::Choose(b);
    EXPECT(CompareScores(a, b).agree && CompareScores(a, b).error_e9 == 0);
    a.scores[0] += 3.0f * 2e-4f;                    // past the tolerance
    EXPECT(!CompareScores(a, b).agree);
    // A near tie: within the tolerance the action may change
    for (int i = 0; i < 5; ++i) a.scores[i] = b.scores[i] = s[i];
    b.scores[3] = 3.0f - 1e-4f;
    a.scores[3] = 3.0f + 1e-4f;
    cm::Choose(a);
    cm::Choose(b);
    EXPECT(a.action != b.action && CompareScores(a, b).agree);
    // Clearly ahead: it may not
    b.scores[3] = 2.0f;
    cm::Choose(b);
    a = b;
    a.action = cm::Action::Minus5;
    EXPECT(!CompareScores(a, b).agree);
    // Proposed on one side only
    cm::Decision none;
    EXPECT(!CompareScores(none, b).agree && CompareScores(none, none).agree);
    // Small scores: measured against kScoreFloor
    for (int i = 0; i < 5; ++i) a.scores[i] = b.scores[i] = s[i] * 1e-6f;
    cm::Choose(a);
    cm::Choose(b);
    a.scores[1] += 5e-8f;
    EXPECT(CompareScores(a, b).agree);
}

static void Check() {
    std::vector<float> storage(kCheckStorageFloats), scratch(kCheckScratchFloats);
    {
        Rig rig;
        Shader sh(rig.gpu);
        g_with = &rig.g3d;
        ModelProduct p;
        ModelCheckReport rep;
        EXPECT(CheckModels(With, p, kRoom, storage.data(), scratch.data(), &rep) == Gpu3dResult::Ok);
        EXPECT(rep.result == Gpu3dResult::Ok && rep.models == kCheckModels && rep.inferences == kCheckModels * kCheckInferences);
        EXPECT(rep.traffic_wrong == 0 && rep.error_e9 < 10000 && !rep.step);
        EXPECT(!p.IsOpen() && rig.Clean() && sh.bad == 0);
    }
    {
        // A device that computes the scores with the max: wrong, and said so
        Rig rig;
        Shader sh(rig.gpu);
        sh.always_max = true;
        g_with = &rig.g3d;
        ModelProduct p;
        ModelCheckReport rep;
        EXPECT(CheckModels(With, p, kRoom, storage.data(), scratch.data(), &rep) == Gpu3dResult::Mismatch);
        EXPECT(rep.step && std::strcmp(rep.step, "scores") == 0 && rig.Clean());
    }
    {
        // No room, or a device that refuses: not Ok, nothing left
        Rig rig;
        Shader sh(rig.gpu);
        g_with = &rig.g3d;
        ModelProduct p;
        ModelCheckReport rep;
        EXPECT(CheckModels(With, p, 100, storage.data(), scratch.data(), &rep) == Gpu3dResult::NoMemory);
        EXPECT(rep.step && std::strcmp(rep.step, "load") == 0 && rig.Clean());
        rig.gpu.refuse = cmd::SUBMIT_3D;
        rig.gpu.refuse_skip = 3;
        EXPECT(CheckModels(With, p, kRoom, storage.data(), scratch.data(), &rep) != Gpu3dResult::Ok);
        EXPECT(rep.result != Gpu3dResult::Ok && rep.step && !p.IsOpen());
    }
}

int main() {
    std::printf("model shapes\n");
    Shapes();
    std::printf("model inferences against the CPU\n");
    Inferences();
    std::printf("model refusals\n");
    Refusals();
    std::printf("score comparison\n");
    Compare();
    std::printf("boot check\n");
    Check();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
