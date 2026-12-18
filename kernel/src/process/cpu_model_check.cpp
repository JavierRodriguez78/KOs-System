// The CPU model's self-check (#79): the same code runs on the host
// (telemetry_tests) and in KOs (`cpumodel test`), so both are held to the
// Python reference's vectors and to the same rules. No kernel calls.
#include <process/cpu_model_check.hpp>
#include <process/cpu_model_testdata.hpp>

namespace kos { namespace process { namespace cpumodel {

namespace {

struct Run {
    CheckReport& r;
    void check(bool ok, uint32_t line) {
        ++r.checks;
        if (!ok) {
            ++r.failed;
            if (!r.first_failed_line) r.first_failed_line = line;
        }
    }
};
#define EXPECT(c) run.check((c), __LINE__)

float absf(float v) { return v < 0.0f ? -v : v; }

void put_f32(uint8_t* p, uint32_t bits) {
    p[0] = (uint8_t)bits; p[1] = (uint8_t)(bits >> 8); p[2] = (uint8_t)(bits >> 16); p[3] = (uint8_t)(bits >> 24);
}

uint32_t bits_of(float v) {
    union { float f; uint32_t u; } b;
    b.f = v;
    return b.u;
}

// A model with every weight zero and these output biases: its scores are
// the biases whatever the input, to check the tie rule
void constant_model(Model& m, const float b2[kOutputs]) {
    static uint8_t zero[kWeightBytes];
    for (uint32_t i = 0; i < kWeightBytes; ++i) zero[i] = 0;
    for (uint32_t o = 0; o < kOutputs; ++o) put_f32(zero + (kWeightBytes - 4 * kOutputs) + 4 * o, bits_of(b2[o]));
    (void)Load(zero, kWeightBytes, testdata::kInfo, m);
}

}  // namespace

void SelfCheck(CheckReport& report) {
    report = CheckReport{};
    Run run{report};
    static Model m;
    static uint8_t bytes[kWeightBytes];
    const float x0[kInputs] = { 50.0f, 1.0f, 40.0f, 50.0f, 30.0f, 50.0f };

    // The test weights load, and say they are not trained
    EXPECT(Load(testdata::kWeights, kWeightBytes, testdata::kInfo, m) == Status::Ok && m.valid);
    EXPECT(!m.info.trained && m.info.model_version == 0);

    // The reference vectors: every score within the tolerance, the same action
    for (uint32_t v = 0; v < testdata::kVectorCount; ++v) {
        const testdata::Vector& t = testdata::kVectors[v];
        const Decision d = Infer(m, t.features);
        EXPECT(d.status == Status::Ok && d.proposed);
        for (uint32_t o = 0; o < kOutputs; ++o) {
            const float err = absf(d.scores[o] - t.scores[o]);
            const uint32_t err_e9 = err >= 4.0f ? 0xFFFFFFFFu : (uint32_t)(err * 1e9f);
            if (err_e9 > report.max_error_e9) report.max_error_e9 = err_e9;
            EXPECT(err <= testdata::kTolerance);
        }
        EXPECT((uint8_t)d.action == t.action && d.delta_pp == kDeltaPp[t.action]);
        ++report.vectors;
        if ((uint8_t)d.action == t.action) ++report.actions_matched;
    }
    // Deterministic: the same input gives the same bits
    {
        const Decision a = Infer(m, testdata::kVectors[0].features), b = Infer(m, testdata::kVectors[0].features);
        bool same = a.action == b.action;
        for (uint32_t o = 0; o < kOutputs; ++o) same = same && bits_of(a.scores[o]) == bits_of(b.scores[o]);
        EXPECT(same);
    }

    // Loading refuses what it cannot trust, and leaves no model behind
    EXPECT(Load(nullptr, kWeightBytes, testdata::kInfo, m) == Status::NoModel && !m.valid);
    EXPECT(!Infer(m, x0).proposed && Infer(m, x0).status == Status::NoModel);
    EXPECT(Load(testdata::kWeights, kWeightBytes - 1, testdata::kInfo, m) == Status::BadSize && !m.valid);
    EXPECT(Load(testdata::kWeights, kWeightBytes + 4, testdata::kInfo, m) == Status::BadSize);
    {
        ModelInfo info = testdata::kInfo;
        info.format_version = kFormatVersion + 1;
        EXPECT(Load(testdata::kWeights, kWeightBytes, info, m) == Status::BadVersion && !m.valid);
        info = testdata::kInfo;
        info.feature_version = kFeatureVersion + 1;
        EXPECT(Load(testdata::kWeights, kWeightBytes, info, m) == Status::BadVersion);
        info = testdata::kInfo;
        info.norm.scale[3] = 0.0f;
        EXPECT(Load(testdata::kWeights, kWeightBytes, info, m) == Status::BadNormalization);
        info.norm.scale[3] = -1.0f;
        EXPECT(Load(testdata::kWeights, kWeightBytes, info, m) == Status::BadNormalization);
        info = testdata::kInfo;
        info.norm.mean[0] = Infinity();
        EXPECT(Load(testdata::kWeights, kWeightBytes, info, m) == Status::NotFinite);
        info = testdata::kInfo;
        info.norm.scale[5] = QuietNaN();
        EXPECT(Load(testdata::kWeights, kWeightBytes, info, m) == Status::NotFinite);
    }
    // A NaN or an infinity anywhere in the 404 bytes
    const uint32_t bad[] = { 0x7FC00000u /* NaN */, 0x7F800000u /* +inf */, 0xFF800000u /* -inf */, 0x7F800001u /* signalling NaN */ };
    const uint32_t where[] = { 0, 47, 48 + 7, 56 + 39, kParams - 1 };
    for (uint32_t b = 0; b < 4; ++b)
        for (uint32_t w = 0; w < 5; ++w) {
            for (uint32_t i = 0; i < kWeightBytes; ++i) bytes[i] = testdata::kWeights[i];
            put_f32(bytes + 4 * where[w], bad[b]);
            EXPECT(Load(bytes, kWeightBytes, testdata::kInfo, m) == Status::NotFinite && !m.valid);
        }

    // Inputs that are not finite: nothing proposed
    EXPECT(Load(testdata::kWeights, kWeightBytes, testdata::kInfo, m) == Status::Ok);
    for (uint32_t i = 0; i < kInputs; ++i) {
        float x[kInputs];
        for (uint32_t k = 0; k < kInputs; ++k) x[k] = x0[k];
        x[i] = (i & 1) ? Infinity() : QuietNaN();
        const Decision d = Infer(m, x);
        EXPECT(d.status == Status::NotFiniteInput && !d.proposed && d.delta_pp == 0);
    }
    // Scores that overflow: nothing proposed
    {
        for (uint32_t i = 0; i < kWeightBytes; ++i) bytes[i] = 0;
        for (uint32_t i = 0; i < kParams; ++i) put_f32(bytes + 4 * i, bits_of(3.0e38f));
        EXPECT(Load(bytes, kWeightBytes, testdata::kInfo, m) == Status::Ok);
        const Decision d = Infer(m, x0);
        EXPECT(d.status == Status::NotFiniteOutput && !d.proposed && d.delta_pp == 0);
    }

    // Ties: keep the quota, then the smaller change, then the lower quota
    {
        const float all_equal[kOutputs] = { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
        const float fives[kOutputs] = { 0.0f, 1.0f, 0.0f, 1.0f, 0.0f };
        const float tens[kOutputs] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };
        const float keep_and_ten[kOutputs] = { 0.0f, 0.0f, 1.0f, 0.0f, 1.0f };
        const float near[kOutputs] = { 0.0f, 0.0f, 1.0f, 0.0f, 1.0f + 5e-6f };   // within kTieEpsilon
        const float clear[kOutputs] = { 0.0f, 0.0f, 1.0f, 0.0f, 1.0f + 1e-3f };
        const float plus5[kOutputs] = { 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
        struct { const float* b2; Action want; } cases[] = {
            { all_equal, Action::Keep }, { fives, Action::Minus5 }, { tens, Action::Minus10 },
            { keep_and_ten, Action::Keep }, { near, Action::Keep }, { clear, Action::Plus10 },
            { plus5, Action::Plus5 },
        };
        for (const auto& c : cases) {
            constant_model(m, c.b2);
            const Decision d = Infer(m, x0);
            EXPECT(d.proposed && d.action == c.want && d.delta_pp == kDeltaPp[(uint32_t)c.want]);
        }
    }

    // The inputs from a telemetry sample
    {
        telemetry::Sample s;
        s.complete = true; s.cpus = 2; s.cpu_permille = 1000; s.ready_tasks = 4;
        s.input_events = 5; s.input_p95_us = 47900; s.ram_free_kib = 65536; s.ram_total_kib = 131072;
        s.background_permille = 710; s.quota_permille = 600;
        float f[kInputs];
        EXPECT(Features(s, f) == Status::Ok);
        EXPECT(f[0] == 100.0f && f[1] == 2.0f && absf(f[2] - 47.9f) < 1e-4f && f[3] == 50.0f &&
               absf(f[4] - 71.0f) < 1e-4f && f[5] == 60.0f);
        telemetry::Sample t = s;
        t.input_events = 0; t.input_p95_us = telemetry::kNone;
        EXPECT(Features(t, f) == Status::Ok && f[2] == 0.0f);          // no input: no latency
        t = s; t.input_p95_us = 5000000;
        EXPECT(Features(t, f) == Status::Ok && f[2] == 1000.0f);       // capped at 1 s
        t = s; t.complete = false;
        EXPECT(Features(t, f) == Status::IncompleteInput);
        t = s; t.quota_permille = -1;                                  // no quota yet (#78)
        EXPECT(Features(t, f) == Status::IncompleteInput);
        t = s; t.quota_permille = 1001;
        EXPECT(Features(t, f) == Status::IncompleteInput);
        t = s; t.cpu_permille = telemetry::kNone;
        EXPECT(Features(t, f) == Status::IncompleteInput);
        t = s; t.ram_total_kib = 0;
        EXPECT(Features(t, f) == Status::IncompleteInput);
        t = s; t.cpus = 0;
        EXPECT(Features(t, f) == Status::IncompleteInput);
    }
}

}}}  // namespace kos::process::cpumodel
