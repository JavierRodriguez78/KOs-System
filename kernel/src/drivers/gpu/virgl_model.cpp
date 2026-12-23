// Model files on the device (#277). See include/drivers/gpu/virgl_model.hpp
// and kernel/docs/gpu_compute.md#models-on-the-gpu.

#include <drivers/gpu/virgl_model.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

namespace {

constexpr uint32_t kNormLayers = 2;     // (x - mean), then x / scale

// Where layer l's weights start in the Net's data
const float* LayerData(const cm::Net& net, uint32_t l) {
    const float* p = net.data + 2 * cm::kInputs;
    for (uint32_t k = 0; k < l; ++k) p += net.header.widths[k] * net.header.widths[k + 1] + net.header.widths[k + 1];
    return p;
}

float Abs(float v) { return v < 0 ? -v : v; }

} // namespace

bool ShapeOf(const cm::FileHeader& h, ModelShape& out) {
    out = ModelShape{};
    if (h.layers == 0 || h.layers > cm::kMaxLayers || h.widths[0] != cm::kInputs || h.widths[h.layers] != cm::kOutputs) return false;
    out.layers = kNormLayers + h.layers;
    out.widths[0] = out.widths[1] = out.widths[2] = ModelWidth(cm::kInputs);
    for (uint32_t l = 1; l <= h.layers; ++l) {
        if (h.widths[l] == 0 || ModelWidth(h.widths[l]) > LayerProduct::kMaxSide) return false;
        out.widths[kNormLayers + l] = ModelWidth(h.widths[l]);
    }
    // The normalization and the scores without the max
    out.linear = 1u | 2u | 1u << (out.layers - 1);
    return true;
}

Gpu3dResult ModelProduct::Open(Gpu3d& gpu, const cm::Net& net) {
    if (IsOpen()) return Gpu3dResult::BadArgs;
    if (!net.valid || !net.data || !ShapeOf(net.header, shape_)) return Gpu3dResult::BadArgs;
    const Gpu3dResult r = product_.Open(gpu, shape_.widths, shape_.layers, shape_.linear);
    if (r != Gpu3dResult::Ok) return r;
    net_ = &net;
    input_ = cm::Status::NoModel;
    return r;
}

void ModelProduct::Close(Gpu3d& gpu) {
    product_.Close(gpu);
    net_ = nullptr;
    shape_ = ModelShape{};
    input_ = cm::Status::NoModel;
}

uint32_t ModelProduct::DeviceBytes() const {
    uint32_t n = 0;
    for (uint32_t k = 0; k < product_.Layers(); ++k) n += product_.LayerBytes(k);
    return n;
}

// Rows of product `layer`, Width(layer) floats each: see the header
void ModelProduct::Rows(void* ctx, uint32_t layer, uint32_t row, uint32_t rows, float* out) {
    const ModelProduct& m = *(const ModelProduct*)ctx;
    const cm::Net& net = *m.net_;
    const uint32_t cols = m.product_.Width(layer);
    for (uint32_t j = row; j < row + rows; ++j, out += cols) {
        for (uint32_t i = 0; i < cols; ++i) out[i] = 0;
        if (layer < kNormLayers) {
            // Input i at column i, its 1 at column kInputs
            if (j < cm::kInputs) {
                if (layer == 0) { out[j] = 1; out[cm::kInputs] = -net.Mean()[j]; }
                else out[j] = 1 / net.Scale()[j];
            } else if (j == cm::kInputs) {
                out[cm::kInputs] = 1;
            }
            continue;
        }
        const uint32_t l = layer - kNormLayers;
        const uint32_t in = net.header.widths[l], outs = net.header.widths[l + 1];
        if (j < outs) {
            const float* w = LayerData(net, l);
            for (uint32_t i = 0; i < in; ++i) out[i] = w[j * in + i];
            out[in] = w[in * outs + j];                       // the bias, times the 1
        } else if (j == outs) {
            out[in] = 1;                                      // the 1 for the next layer
        }
    }
}

Gpu3dResult ModelProduct::Load(LayerProduct::Run run, uint32_t allowance) {
    if (!IsOpen() || !net_) return Gpu3dResult::BadContext;
    Gpu3dResult r = Gpu3dResult::Ok;
    for (uint32_t k = 0; k < product_.Layers() && r == Gpu3dResult::Ok; ++k) {
        r = product_.LoadWeights(run, k, Rows, this, allowance);
        if (r == Gpu3dResult::Ok) allowance -= product_.LayerBytes(k);
    }
    product_.FreeStage(run);              // the weights keep no RAM: nor does their stage (#280)
    return r;
}

bool ModelProduct::SetInput(const float features[cm::kInputs]) {
    float* in = product_.Input();
    if (!in) { input_ = cm::Status::NoModel; return false; }
    for (uint32_t i = 0; i < cm::kInputs; ++i)
        if (!cm::Finite(features[i])) { input_ = cm::Status::NotFiniteInput; return false; }
    for (uint32_t i = 0; i < product_.Width(0); ++i) in[i] = 0;
    for (uint32_t i = 0; i < cm::kInputs; ++i) in[i] = features[i];
    in[cm::kInputs] = 1;
    input_ = cm::Status::Ok;
    return true;
}

Gpu3dResult ModelProduct::Start(Gpu3d& gpu) {
    if (input_ != cm::Status::Ok) return Gpu3dResult::BadArgs;
    return product_.Start(gpu);
}

Gpu3dResult ModelProduct::Begin(Gpu3d& gpu, uint32_t now_us, uint32_t limit_us) {
    if (input_ != cm::Status::Ok) return Gpu3dResult::BadArgs;
    return product_.Begin(gpu, now_us, limit_us);
}

cm::Decision ModelProduct::Decide() const {
    cm::Decision d;
    if (!IsOpen()) return d;                                  // NoModel
    if (input_ != cm::Status::Ok) { d.status = input_; return d; }
    const float* out = product_.Output();
    for (uint32_t o = 0; o < cm::kOutputs; ++o) {
        if (!cm::Finite(out[o])) { d.status = cm::Status::NotFiniteOutput; return d; }
        d.scores[o] = out[o];
    }
    cm::Choose(d);
    return d;
}

// --- The check ---

bool MakeTestNet(const uint32_t* widths, uint32_t count, uint32_t seed, float* storage, uint32_t storage_floats, cm::Net& out) {
    out = cm::Net{};
    if (!widths || count < 2 || count > cm::kMaxLayers + 1 || widths[0] != cm::kInputs || widths[count - 1] != cm::kOutputs) return false;
    cm::FileHeader& h = out.header;
    h.format_version = cm::kFileFormatVersion;
    h.feature_version = cm::kFeatureVersion;
    h.layers = count - 1;
    uint32_t params = 0;
    for (uint32_t l = 0; l < count; ++l) {
        if (widths[l] == 0 || (l && l < count - 1 && widths[l] > cm::kMaxWidth)) return false;
        h.widths[l] = widths[l];
        if (l) params += widths[l - 1] * widths[l] + widths[l];
    }
    if (params > cm::kMaxParams) return false;
    h.params = params;
    h.payload_bytes = 4 * h.StorageFloats();
    if (!storage || storage_floats < h.StorageFloats()) return false;
    uint32_t s = seed * 2654435761u + 1;
    const auto next = [&s] {                                  // -1 to 1
        s = s * 1664525u + 1013904223u;
        return (float)(int32_t)(s >> 8) * (1.0f / 8388608.0f) - 1.0f;
    };
    // The telemetry's sizes: percentages, a few tasks, frame times
    static const float kMean[cm::kInputs] = { 40, 1.5f, 16, 60, 10, 50 };
    static const float kScale[cm::kInputs] = { 25, 1, 12, 20, 8, 20 };
    float* p = storage;
    for (uint32_t i = 0; i < cm::kInputs; ++i) *p++ = kMean[i] + next() * 5;
    for (uint32_t i = 0; i < cm::kInputs; ++i) *p++ = kScale[i] * (1.25f + next() * 0.25f);
    for (uint32_t l = 0; l + 1 < count; ++l) {
        // Of a size that keeps the values' size from layer to layer
        float scale = 1;
        for (float x = 3.0f / (float)widths[l]; scale * scale > x;) scale *= 0.9f;
        for (uint32_t i = 0; i < widths[l] * widths[l + 1]; ++i) *p++ = next() * scale;
        for (uint32_t i = 0; i < widths[l + 1]; ++i) *p++ = next() * 0.1f;
    }
    out.data = storage;
    out.valid = true;
    return true;
}

void MakeTestFeatures(uint32_t seed, float out[cm::kInputs]) {
    uint32_t s = seed * 40503u + 7;
    const auto unit = [&s] { s = s * 1664525u + 1013904223u; return (float)(s >> 8) * (1.0f / 16777216.0f); };   // 0 to 1
    out[0] = unit() * 100;              // CPU use, %
    out[1] = unit() * 4;                // ready tasks per CPU
    out[2] = unit() * 40;               // frame time, ms
    out[3] = unit() * 100;              // free RAM, %
    out[4] = unit() * 30;               // background CPU, %
    out[5] = 10 + unit() * 80;          // the quota, %
}

ScoreCompare CompareScores(const cm::Decision& gpu, const cm::Decision& cpu) {
    ScoreCompare c;
    c.error_e9 = 1000000000;
    if (gpu.status != cpu.status || gpu.proposed != cpu.proposed) return c;
    if (!cpu.proposed) { c.error_e9 = 0; c.agree = true; return c; }
    float scale = kScoreFloor, off = 0;
    for (uint32_t o = 0; o < cm::kOutputs; ++o) if (Abs(cpu.scores[o]) > scale) scale = Abs(cpu.scores[o]);
    for (uint32_t o = 0; o < cm::kOutputs; ++o) {
        const float d = Abs(gpu.scores[o] - cpu.scores[o]);
        if (d > off) off = d;
    }
    const float limit = scale * kScoreTolerance;
    c.error_e9 = off > scale ? 1000000000 : (uint32_t)(off / scale * 1e9f);
    // The best's lead over the next, on the CPU: past the tolerance, the action must not change
    const float best = cpu.scores[(uint32_t)cpu.action];
    float next = -3.4e38f;
    for (uint32_t o = 0; o < cm::kOutputs; ++o)
        if (o != (uint32_t)cpu.action && cpu.scores[o] > next) next = cpu.scores[o];
    const bool must = best - next > 2 * limit;
    c.agree = off <= limit && (!must || gpu.action == cpu.action);
    return c;
}

namespace {

struct Check {
    ModelProduct* product;
    const cm::Net* net;
};
Gpu3dResult OpenStep(Gpu3d& g, void* a) { Check& c = *(Check*)a; return c.product->Open(g, *c.net); }
Gpu3dResult StartStep(Gpu3d& g, void* a) { return ((Check*)a)->product->Start(g); }
Gpu3dResult ReadStep(Gpu3d& g, void* a) { return ((Check*)a)->product->Read(g); }
Gpu3dResult CloseStep(Gpu3d& g, void* a) { ((Check*)a)->product->Close(g); return Gpu3dResult::Ok; }

} // namespace

Gpu3dResult CheckModels(LayerProduct::Run run, ModelProduct& product, uint32_t allowance,
                        float* storage, float* scratch, ModelCheckReport* out) {
    ModelCheckReport rep;
    static const uint32_t kSmall[] = { 6, 8, 5 }, kDeep[] = { 6, 48, 48, 48, 5 };
    static const uint32_t* const kWidths[kCheckModels] = { kSmall, kDeep };
    static const uint32_t kCounts[kCheckModels] = { 3, 5 };
    Gpu3dResult r = Gpu3dResult::Ok;
    for (uint32_t m = 0; m < kCheckModels && r == Gpu3dResult::Ok; ++m) {
        cm::Net net;
        if (!MakeTestNet(kWidths[m], kCounts[m], m + 1, storage, kCheckStorageFloats, net)) { r = Gpu3dResult::BadArgs; rep.step = "model"; break; }
        Check c = { &product, &net };
        r = run(OpenStep, &c);
        if (r != Gpu3dResult::Ok) { rep.step = "open"; break; }
        r = product.Load(run, allowance);
        if (r != Gpu3dResult::Ok) rep.step = "load";
        for (uint32_t i = 0; i < kCheckInferences && r == Gpu3dResult::Ok; ++i) {
            float f[cm::kInputs];
            MakeTestFeatures(m * 100 + i, f);
            const LayerProduct::Traffic before = product.Product().GetTraffic();
            if (!product.SetInput(f)) { r = Gpu3dResult::BadArgs; rep.step = "input"; break; }
            r = run(StartStep, &c);
            if (r == Gpu3dResult::Ok) r = run(ReadStep, &c);
            if (r != Gpu3dResult::Ok) { rep.step = "inference"; break; }
            const LayerProduct::Traffic& after = product.Product().GetTraffic();
            if (after.uploads - before.uploads != 1 || after.downloads - before.downloads != 1 ||
                after.download_bytes - before.download_bytes != ModelWidth(cm::kOutputs) * 4) ++rep.traffic_wrong;
            const cm::Decision gpu = product.Decide();
            const cm::Decision cpu = cm::InferNet(net, f, scratch, kCheckScratchFloats);
            const ScoreCompare sc = CompareScores(gpu, cpu);
            if (sc.error_e9 > rep.error_e9) rep.error_e9 = sc.error_e9;
            ++rep.inferences;
            if (!sc.agree || !cpu.proposed) { r = Gpu3dResult::Mismatch; rep.step = "scores"; }
        }
        run(CloseStep, &c);
        if (r == Gpu3dResult::Ok) ++rep.models;
    }
    if (r == Gpu3dResult::Ok && rep.traffic_wrong) { r = Gpu3dResult::Mismatch; rep.step = "traffic"; }
    rep.result = r;
    if (out) *out = rep;
    return r;
}

}}}} // namespace kos::drivers::gpu::virtio_gpu
