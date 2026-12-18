// The adaptive CPU model (#79): loading the weights, the inputs from a
// telemetry sample, and the inference. No kernel calls: kernel/tests/telemetry
// builds this file on the host as it is.
#include <process/cpu_model.hpp>

namespace kos { namespace process { namespace cpumodel {

namespace {

union Bits { uint32_t u; float f; };

float read_f32(const uint8_t* p) {
    Bits b;
    b.u = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    return b.f;
}

}  // namespace

bool Finite(float v) {
    Bits b;
    b.f = v;
    return (b.u & 0x7F800000u) != 0x7F800000u;
}

Status Load(const uint8_t* bytes, uint32_t size, const ModelInfo& info, Model& out) {
    out.valid = false;
    if (!bytes) return Status::NoModel;
    if (size != kWeightBytes) return Status::BadSize;
    if (info.format_version != kFormatVersion || info.feature_version != kFeatureVersion)
        return Status::BadVersion;
    for (uint32_t i = 0; i < kInputs; ++i) {
        if (!Finite(info.norm.mean[i]) || !Finite(info.norm.scale[i])) return Status::NotFinite;
        if (!(info.norm.scale[i] > 0.0f)) return Status::BadNormalization;
    }
    const uint8_t* p = bytes;
    float* const parts[] = { &out.w1[0][0], out.b1, &out.w2[0][0], out.b2 };
    const uint32_t counts[] = { kHidden * kInputs, kHidden, kOutputs * kHidden, kOutputs };
    for (uint32_t k = 0; k < 4; ++k)
        for (uint32_t i = 0; i < counts[k]; ++i, p += 4) {
            const float v = read_f32(p);
            if (!Finite(v)) return Status::NotFinite;
            parts[k][i] = v;
        }
    out.info = info;
    out.valid = true;
    return Status::Ok;
}

Status Features(const telemetry::Sample& s, float out[kInputs]) {
    using telemetry::kNone;
    if (!s.complete || s.cpus == 0 || s.cpu_permille == kNone || s.background_permille == kNone ||
        s.ram_total_kib == 0 || s.ram_free_kib > s.ram_total_kib || s.quota_permille < 0 ||
        s.quota_permille > 1000)
        return Status::IncompleteInput;
    out[0] = (float)s.cpu_permille / 10.0f;
    out[1] = (float)s.ready_tasks / (float)s.cpus;
    if (s.input_events == 0 || s.input_p95_us == kNone) out[2] = 0.0f;
    else out[2] = s.input_p95_us >= 1000000u ? 1000.0f : (float)s.input_p95_us / 1000.0f;
    out[3] = (float)s.ram_free_kib * 100.0f / (float)s.ram_total_kib;
    out[4] = (float)s.background_permille / 10.0f;
    out[5] = (float)s.quota_permille / 10.0f;
    return Status::Ok;
}

Decision Infer(const Model& m, const float features[kInputs]) {
    Decision d;
    if (!m.valid) return d;                                  // NoModel, nothing proposed
    float x[kInputs];
    for (uint32_t i = 0; i < kInputs; ++i) {
        if (!Finite(features[i])) { d.status = Status::NotFiniteInput; return d; }
        x[i] = (features[i] - m.info.norm.mean[i]) / m.info.norm.scale[i];
    }
    float h[kHidden];
    for (uint32_t j = 0; j < kHidden; ++j) {
        float acc = m.b1[j];
        for (uint32_t i = 0; i < kInputs; ++i) acc += m.w1[j][i] * x[i];
        h[j] = acc > 0.0f ? acc : 0.0f;                      // ReLU
    }
    float best = 0.0f;
    for (uint32_t o = 0; o < kOutputs; ++o) {
        float acc = m.b2[o];
        for (uint32_t j = 0; j < kHidden; ++j) acc += m.w2[o][j] * h[j];
        if (!Finite(acc)) { d.status = Status::NotFiniteOutput; return d; }
        d.scores[o] = acc;
        if (o == 0 || acc > best) best = acc;
    }
    // The first action in kTieOrder whose score is within kTieEpsilon of the best
    for (uint32_t k = 0; k < kOutputs; ++k) {
        const uint32_t o = (uint32_t)kTieOrder[k];
        if (best - d.scores[o] <= kTieEpsilon) {
            d.action = kTieOrder[k];
            d.delta_pp = kDeltaPp[o];
            break;
        }
    }
    d.status = Status::Ok;
    d.proposed = true;
    return d;
}

}}}  // namespace kos::process::cpumodel
