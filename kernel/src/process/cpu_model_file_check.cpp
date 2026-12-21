// The model files' self-check (#274): the same code runs on the host
// (telemetry_tests) and in KOs (`cpumodel test`), against the vectors of
// the Python reference (tools/cpu_model_ref.py). No kernel calls.
#include <process/cpu_model_file_check.hpp>
#include <process/cpu_model_check.hpp>
#include <process/cpu_model_testdata.hpp>

namespace kos { namespace process { namespace cpumodel {

namespace {

struct Run {
    FileCheckReport& r;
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

void put16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void put32(uint8_t* p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

uint32_t bits_of(float v) {
    union { float f; uint32_t u; } b;
    b.f = v;
    return b.u;
}

// A mutable copy of a test file, and its checksum made right again after a change
uint8_t g_file[sizeof testdata::kFileDeep];
uint32_t g_file_size = 0;

void copy(const uint8_t* bytes, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) g_file[i] = bytes[i];
    g_file_size = n;
}

void reseal() {
    put32(g_file + 52, 0);
    put32(g_file + 52, Crc32(0, g_file, g_file_size));
}

Status load_copy(float* storage, uint32_t floats, Net& net) {
    MemorySource src(g_file, g_file_size);
    return LoadNet(src, storage, floats, net);
}

// A file that is never in memory whole: a header, then values made on
// demand, read in parts of at most 1000 bytes. Its checksum is computed
// first by reading it the same way.
struct Synthetic {
    uint8_t head[kHeaderBytes];
    uint32_t total = 0;      // bytes
    uint32_t reads = 0;
    bool fail_at_half = false;

    static float value(uint32_t k) {
        if (k < kInputs) return 0.0f;                                  // mean
        if (k < 2 * kInputs) return 1.0f;                              // scale
        return (float)((int32_t)((k * 2654435761u) >> 22) - 512) / 65536.0f;   // small, of both signs
    }
    static int32_t read(void* ctx, uint32_t offset, uint8_t* out, uint32_t len) {
        Synthetic* s = static_cast<Synthetic*>(ctx);
        ++s->reads;
        if (s->fail_at_half && offset >= s->total / 2) return -1;
        if (offset >= s->total) return 0;
        if (len > 1000) len = 1000;
        if (len > s->total - offset) len = s->total - offset;
        for (uint32_t i = 0; i < len; ++i) {
            const uint32_t at = offset + i;
            if (at < kHeaderBytes) { out[i] = s->head[at]; continue; }
            const uint32_t bits = bits_of(value((at - kHeaderBytes) / 4));
            out[i] = (uint8_t)(bits >> (8 * ((at - kHeaderBytes) % 4)));
        }
        return (int32_t)len;
    }
    // widths: kInputs, the hidden ones, kOutputs. Without `seal` the
    // checksum is left 0: enough to check the header alone.
    void make(const uint32_t* widths, uint32_t layers, bool seal = true) {
        for (uint32_t i = 0; i < kHeaderBytes; ++i) head[i] = 0;
        for (uint32_t i = 0; i < 4; ++i) head[i] = kMagic[i];
        put16(head + 4, kFileFormatVersion);
        put16(head + 6, kHeaderBytes);
        put32(head + 8, kFeatureVersion);
        head[17] = (uint8_t)DataType::F32;
        head[18] = (uint8_t)Activation::ReLU;
        head[19] = (uint8_t)NormKind::MeanScale;
        head[20] = (uint8_t)layers;
        uint32_t params = 0;
        for (uint32_t l = 0; l <= layers; ++l) put16(head + 24 + 2 * l, widths[l]);
        for (uint32_t l = 0; l < layers; ++l) params += widths[l] * widths[l + 1] + widths[l + 1];
        put32(head + 44, params);
        put32(head + 48, 4 * (2 * kInputs + params));
        total = kHeaderBytes + 4 * (2 * kInputs + params);
        uint8_t part[1000];
        uint32_t crc = 0;
        for (uint32_t at = 0; seal && at < total;) {
            const int32_t n = read(this, at, part, sizeof part);
            crc = Crc32(crc, part, (uint32_t)n);
            at += (uint32_t)n;
        }
        put32(head + 52, crc);
        reads = 0;
    }
    Source source() {
        Source s;
        s.ctx = this;
        s.read = read;
        s.size = total;
        return s;
    }
};

void vectors(Run& run, const Net& net, const testdata::Vector* v, uint32_t count, float* scratch, uint32_t floats) {
    for (uint32_t k = 0; k < count; ++k) {
        const Decision d = InferNet(net, v[k].features, scratch, floats);
        run.check(d.status == Status::Ok && d.proposed, __LINE__);
        for (uint32_t o = 0; o < kOutputs; ++o) {
            const float err = absf(d.scores[o] - v[k].scores[o]);
            const uint32_t err_e9 = err >= 4.0f ? 0xFFFFFFFFu : (uint32_t)(err * 1e9f);
            if (err_e9 > run.r.max_error_e9) run.r.max_error_e9 = err_e9;
            run.check(err <= testdata::kTolerance, __LINE__);
        }
        run.check((uint8_t)d.action == v[k].action, __LINE__);
        ++run.r.vectors;
        if ((uint8_t)d.action == v[k].action) ++run.r.actions_matched;
    }
}

}  // namespace

void FileSelfCheck(FileCheckReport& report, float* storage, uint32_t storage_floats) {
    report = FileCheckReport{};
    Run run{report};
    if (!storage || storage_floats < kFileCheckFloats) { EXPECT(false); return; }
    // The model's own storage, then the scratch
    const uint32_t scratch_floats = 256;
    const uint32_t floats = storage_floats - scratch_floats;
    float* scratch = storage + floats;
    Net net;

    // CRC-32 as zlib.crc32
    EXPECT(Crc32(0, (const uint8_t*)"123456789", 9) == 0xCBF43926u);
    EXPECT(Crc32(Crc32(0, (const uint8_t*)"1234", 4), (const uint8_t*)"56789", 5) == 0xCBF43926u);

    // The 6-8-5 test weights converted: the reference vectors, and the same
    // scores as the built-in model
    {
        MemorySource src(testdata::kFile685, sizeof testdata::kFile685);
        EXPECT(LoadNet(src, storage, floats, net) == Status::Ok && net.valid);
        const FileHeader& h = net.header;
        EXPECT(h.layers == 2 && h.widths[0] == 6 && h.widths[1] == 8 && h.widths[2] == 5 && h.params == kParams);
        EXPECT(!h.trained && h.model_version == 0 && h.feature_version == kFeatureVersion);
        EXPECT(h.StorageFloats() == 12 + 101 && h.ScratchFloats() == 16 && h.FileBytes() == 516);
        vectors(run, net, testdata::kVectors, testdata::kVectorCount, scratch, scratch_floats);
        static Model fixed;
        EXPECT(Load(testdata::kWeights, kWeightBytes, testdata::kInfo, fixed) == Status::Ok);
        for (uint32_t v = 0; v < testdata::kVectorCount; ++v) {
            const Decision a = Infer(fixed, testdata::kVectors[v].features);
            const Decision b = InferNet(net, testdata::kVectors[v].features, scratch, scratch_floats);
            bool same = a.action == b.action;
            for (uint32_t o = 0; o < kOutputs; ++o) same = same && absf(a.scores[o] - b.scores[o]) <= 1e-6f;
            EXPECT(same);
        }
        // Deterministic: the same input gives the same bits
        const Decision a = InferNet(net, testdata::kVectors[1].features, scratch, scratch_floats);
        const Decision b = InferNet(net, testdata::kVectors[1].features, scratch, scratch_floats);
        bool same = a.action == b.action;
        for (uint32_t o = 0; o < kOutputs; ++o) same = same && bits_of(a.scores[o]) == bits_of(b.scores[o]);
        EXPECT(same);
    }
    // A deeper net, 6-16-12-5, and its own vectors
    {
        MemorySource src(testdata::kFileDeep, sizeof testdata::kFileDeep);
        EXPECT(LoadNet(src, storage, floats, net) == Status::Ok && net.valid);
        EXPECT(net.header.layers == 3 && net.header.widths[1] == 16 && net.header.widths[2] == 12 &&
               net.header.params == 381 && net.header.ScratchFloats() == 32);
        vectors(run, net, testdata::kDeepVectors, testdata::kDeepVectorCount, scratch, scratch_floats);
        // Too little scratch or storage: nothing proposed, nothing loaded
        const Decision d = InferNet(net, testdata::kDeepVectors[0].features, scratch, 31);
        EXPECT(d.status == Status::NoMemory && !d.proposed && d.delta_pp == 0);
        EXPECT(LoadNet(src, storage, 12 + 380, net) == Status::NoMemory && !net.valid);
        EXPECT(LoadNet(src, nullptr, floats, net) == Status::NoMemory && !net.valid);
        EXPECT(!InferNet(net, testdata::kDeepVectors[0].features, scratch, scratch_floats).proposed);
    }
    // A large net read in parts, never whole in memory: 6-128-128-5
    {
        static Synthetic s;
        const uint32_t w[] = { kInputs, 128, 128, kOutputs };
        s.make(w, 3);
        EXPECT(LoadNet(s.source(), storage, floats, net) == Status::Ok && net.header.params == 18053);
        report.large_params = net.header.params;
        report.large_reads = s.reads;
        EXPECT(s.reads >= s.total / 512);
        const float x[kInputs] = { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f };
        EXPECT(InferNet(net, x, scratch, scratch_floats).proposed);
        // A read that fails halfway leaves no model
        s.fail_at_half = true;
        EXPECT(LoadNet(s.source(), storage, floats, net) == Status::ReadError && !net.valid);
        s.fail_at_half = false;
        // The largest shapes: within the limit the header is accepted (the
        // storage given here is too small), beyond it refused
        const uint32_t most[] = { kInputs, 1000, 1000, kOutputs };          // 1,013,005 parameters
        s.make(most, 3, false);
        FileHeader h;
        EXPECT(ReadHeader(s.source(), h) == Status::Ok && h.params == 1013005 && h.params <= kMaxParams);
        EXPECT(LoadNet(s.source(), storage, floats, net) == Status::NoMemory && !net.valid);
        const uint32_t over[] = { kInputs, 1024, 1024, kOutputs };          // 1,061,893
        s.make(over, 3, false);
        EXPECT(ReadHeader(s.source(), h) == Status::TooLarge);
        const uint32_t deepest[] = { kInputs, 4, 4, 4, 4, 4, 4, 4, kOutputs };   // 8 weight layers
        s.make(deepest, 8);
        EXPECT(LoadNet(s.source(), storage, floats, net) == Status::Ok && net.header.layers == kMaxLayers);
        EXPECT(InferNet(net, x, scratch, scratch_floats).proposed);
    }

    // What loading refuses, each leaving no model behind
    const uint32_t size = sizeof testdata::kFileDeep;
    struct Change { uint32_t at; uint8_t value; Status want; };
    const Change header_faults[] = {
        { 0, 'X', Status::BadMagic },  { 3, 'm', Status::BadMagic },
        { 4, 1, Status::BadVersion },  { 4, 3, Status::BadVersion },     // format
        { 6, 65, Status::BadVersion },                                    // header bytes
        { 8, 1, Status::BadVersion },  { 8, 3, Status::BadVersion },     // features
        { 22, 1, Status::BadVersion }, { 43, 1, Status::BadVersion }, { 63, 1, Status::BadVersion },
        { 16, 2, Status::BadType },    { 17, 2, Status::BadType }, { 17, 0, Status::BadType },
        { 18, 2, Status::BadType },    { 19, 0, Status::BadType },
        { 20, 0, Status::BadShape },   { 20, 9, Status::BadShape },      // layers
        { 20, 2, Status::BadShape },   // 2 layers, but a third width
        { 24, 7, Status::BadShape },   // 7 inputs
        { 26, 0, Status::BadShape },   // a hidden layer of 0
        { 30, 4, Status::BadShape },   // 4 outputs
        { 32, 1, Status::BadShape },   // a width past the last layer
        { 44, 0x7E, Status::BadSize }, // parameters
        { 48, 0, Status::BadSize },    // payload bytes
        { 52, 0x55, Status::BadChecksum },
    };
    for (const Change& c : header_faults) {
        MemorySource good(testdata::kFileDeep, size);
        EXPECT(LoadNet(good, storage, floats, net) == Status::Ok);
        copy(testdata::kFileDeep, size);
        g_file[c.at] = (uint8_t)(c.at == 52 ? g_file[c.at] ^ c.value : c.value);
        if (c.at != 52) reseal();            // so that the checksum is not what refuses it
        const Status st = load_copy(storage, floats, net);
        EXPECT(st == c.want && !net.valid);
    }
    // A width beyond the limit with nothing else wrong
    copy(testdata::kFileDeep, size);
    put16(g_file + 26, kMaxWidth + 1);
    reseal();
    EXPECT(load_copy(storage, floats, net) == Status::BadShape);
    // Truncated anywhere, or longer than it says
    const uint32_t cuts[] = { 0, 1, 10, kHeaderBytes - 1, kHeaderBytes, kHeaderBytes + 3, size / 2, size - 1 };
    for (uint32_t cut : cuts) {
        MemorySource src(testdata::kFileDeep, cut);
        EXPECT(LoadNet(src, storage, floats, net) == Status::Truncated && !net.valid);
    }
    {
        static uint8_t extra[sizeof testdata::kFileDeep + 4];
        for (uint32_t i = 0; i < size; ++i) extra[i] = testdata::kFileDeep[i];
        MemorySource src(extra, size + 4);
        EXPECT(LoadNet(src, storage, floats, net) == Status::BadSize && !net.valid);
        MemorySource none(nullptr, 10);
        EXPECT(LoadNet(none, storage, floats, net) == Status::Truncated && !net.valid);
        Source no_reader;
        EXPECT(LoadNet(no_reader, storage, floats, net) == Status::NoModel);
    }
    // A damaged value: a NaN or an infinity anywhere, a scale of zero or
    // below, or a changed bit the checksum catches
    const uint32_t bad[] = { 0x7FC00000u, 0x7F800000u, 0xFF800000u, 0x7F800001u };
    const uint32_t where[] = { 0, 11, 12, 12 + 6 * 16, 12 + 381 - 1 };
    for (uint32_t b : bad)
        for (uint32_t v : where) {
            copy(testdata::kFileDeep, size);
            put32(g_file + kHeaderBytes + 4 * v, b);
            reseal();
            EXPECT(load_copy(storage, floats, net) == Status::NotFinite && !net.valid);
        }
    const uint32_t scales[] = { 0x00000000u, 0x80000000u, 0xBF800000u };   // 0, -0, -1
    for (uint32_t sc : scales) {
        copy(testdata::kFileDeep, size);
        put32(g_file + kHeaderBytes + 4 * (kInputs + 2), sc);
        reseal();
        EXPECT(load_copy(storage, floats, net) == Status::BadNormalization && !net.valid);
    }
    const uint32_t flips[] = { kHeaderBytes, size / 2, size - 1 };
    for (uint32_t at : flips) {
        copy(testdata::kFileDeep, size);
        g_file[at] ^= 0x01;
        EXPECT(load_copy(storage, floats, net) == Status::BadChecksum && !net.valid);
    }

    // Inputs that are not finite, and scores that overflow: nothing proposed
    {
        MemorySource src(testdata::kFileDeep, size);
        EXPECT(LoadNet(src, storage, floats, net) == Status::Ok);
        for (uint32_t i = 0; i < kInputs; ++i) {
            float x[kInputs];
            for (uint32_t k = 0; k < kInputs; ++k) x[k] = testdata::kDeepVectors[0].features[k];
            x[i] = (i & 1) ? Infinity() : QuietNaN();
            const Decision d = InferNet(net, x, scratch, scratch_floats);
            EXPECT(d.status == Status::NotFiniteInput && !d.proposed && d.delta_pp == 0);
        }
        copy(testdata::kFileDeep, size);
        for (uint32_t v = 2 * kInputs; v < 2 * kInputs + 381; ++v) put32(g_file + kHeaderBytes + 4 * v, bits_of(3.0e38f));
        reseal();
        EXPECT(load_copy(storage, floats, net) == Status::Ok);
        const float x0[kInputs] = { 50.0f, 1.0f, 140.0f, 50.0f, 30.0f, 50.0f };
        const Decision d = InferNet(net, x0, scratch, scratch_floats);
        EXPECT(d.status == Status::NotFiniteOutput && !d.proposed && d.delta_pp == 0);
    }
}

}}}  // namespace kos::process::cpumodel
