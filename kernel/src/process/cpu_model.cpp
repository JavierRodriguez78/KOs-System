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
    if (s.frame_us == kNone) out[2] = 0.0f;
    else out[2] = s.frame_us >= 1000000u ? 1000.0f : (float)s.frame_us / 1000.0f;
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
    for (uint32_t o = 0; o < kOutputs; ++o) {
        float acc = m.b2[o];
        for (uint32_t j = 0; j < kHidden; ++j) acc += m.w2[o][j] * h[j];
        if (!Finite(acc)) { d.status = Status::NotFiniteOutput; return d; }
        d.scores[o] = acc;
    }
    Choose(d);
    return d;
}

void Choose(Decision& d) {
    float best = d.scores[0];
    for (uint32_t o = 1; o < kOutputs; ++o)
        if (d.scores[o] > best) best = d.scores[o];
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
}

static float size_of(float v) { return v < 0.0f ? -v : v; }

static int32_t scaled(float v, float most, float full) {
    return most > 0.0f ? (int32_t)(v / most * full) : 0;
}

bool Explain(const Model& m, const float features[kInputs], Activity& out) {
    out = Activity{};
    const Decision d = Infer(m, features);
    if (!d.proposed) return false;
    float x[kInputs], h[kHidden], first[kHidden][kInputs], second[kOutputs][kHidden];
    float most_x = 0.0f, most_h = 0.0f, most_first = 0.0f, most_second = 0.0f;
    for (uint32_t i = 0; i < kInputs; ++i) {
        x[i] = (features[i] - m.info.norm.mean[i]) / m.info.norm.scale[i];
        if (size_of(x[i]) > most_x) most_x = size_of(x[i]);
    }
    for (uint32_t j = 0; j < kHidden; ++j) {
        float acc = m.b1[j];
        for (uint32_t i = 0; i < kInputs; ++i) {
            first[j][i] = m.w1[j][i] * x[i];
            acc += first[j][i];
            if (size_of(first[j][i]) > most_first) most_first = size_of(first[j][i]);
        }
        h[j] = acc > 0.0f ? acc : 0.0f;
        if (h[j] > most_h) most_h = h[j];
    }
    float low = d.scores[0], high = d.scores[0];
    for (uint32_t o = 0; o < kOutputs; ++o) {
        if (d.scores[o] < low) low = d.scores[o];
        if (d.scores[o] > high) high = d.scores[o];
        for (uint32_t j = 0; j < kHidden; ++j) {
            second[o][j] = m.w2[o][j] * h[j];
            if (size_of(second[o][j]) > most_second) most_second = size_of(second[o][j]);
        }
    }
    // A difference of finite scores can still overflow
    if (!Finite(high - low) || !Finite(most_first) || !Finite(most_second)) return false;
    for (uint32_t i = 0; i < kInputs; ++i) out.input[i] = (uint8_t)scaled(size_of(x[i]), most_x, 255.0f);
    for (uint32_t j = 0; j < kHidden; ++j) {
        out.hidden[j] = (uint8_t)scaled(h[j], most_h, 255.0f);
        for (uint32_t i = 0; i < kInputs; ++i) out.in_hidden[j][i] = (int8_t)scaled(first[j][i], most_first, 127.0f);
    }
    for (uint32_t o = 0; o < kOutputs; ++o) {
        out.output[o] = (uint8_t)scaled(d.scores[o] - low, high - low, 255.0f);
        for (uint32_t j = 0; j < kHidden; ++j) out.hidden_out[o][j] = (int8_t)scaled(second[o][j], most_second, 127.0f);
    }
    out.action = (uint8_t)d.action;
    return true;
}

const char* StatusName(Status v) {
    using S = Status;
    switch (v) {
        case S::Ok: return "ok";
        case S::NoModel: return "no-model";
        case S::BadSize: return "bad-size";
        case S::BadVersion: return "bad-version";
        case S::NotFinite: return "not-finite";
        case S::BadNormalization: return "bad-normalization";
        case S::IncompleteInput: return "incomplete-input";
        case S::NotFiniteInput: return "not-finite-input";
        case S::NotFiniteOutput: return "not-finite-output";
        case S::Truncated: return "truncated";
        case S::ReadError: return "read-error";
        case S::BadMagic: return "bad-magic";
        case S::BadType: return "bad-type";
        case S::BadShape: return "bad-shape";
        case S::TooLarge: return "too-large";
        case S::BadChecksum: return "bad-checksum";
        case S::NoMemory: return "no-memory";
        case S::Loading: return "loading";
        case S::NotRun: return "not-run";
    }
    return "?";
}

}}}  // namespace kos::process::cpumodel
