// The learned weights on disk (#477). No kernel calls: the host tests
// (telemetry_tests) build this file as it is. kernel/docs/cpu_weights.md.
#include <process/cpu_weights.hpp>

namespace kos { namespace process { namespace weights {

using cpumodel::kInputs;
using cpumodel::kHidden;
using cpumodel::kOutputs;
using cpumodel::Status;

namespace {

constexpr uint32_t kFloats = 2 * kInputs + cpumodel::kParams;
constexpr uint32_t kReadMax = kFileBytes + 64;   // enough to tell a longer file

void put16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void put32(uint8_t* p, uint32_t v) { for (uint32_t i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
uint32_t get32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
void putf(uint8_t* p, float v) {
    union { float f; uint32_t u; } c;
    c.f = v;
    put32(p, c.u);
}

// The 404 bytes of format 1, the built-in model's own (cpu_model.hpp)
void raw(const cpumodel::Model& m, uint8_t out[cpumodel::kWeightBytes]) {
    uint32_t k = 0;
    for (uint32_t j = 0; j < kHidden; ++j)
        for (uint32_t i = 0; i < kInputs; ++i, k += 4) putf(out + k, m.w1[j][i]);
    for (uint32_t j = 0; j < kHidden; ++j, k += 4) putf(out + k, m.b1[j]);
    for (uint32_t o = 0; o < kOutputs; ++o)
        for (uint32_t j = 0; j < kHidden; ++j, k += 4) putf(out + k, m.w2[o][j]);
    for (uint32_t o = 0; o < kOutputs; ++o, k += 4) putf(out + k, m.b2[o]);
}

bool same(const uint8_t* a, const uint8_t* b, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) if (a[i] != b[i]) return false;
    return true;
}

// A whole file, at most kReadMax bytes
Status read_file(experience::Files& f, const char* path, uint8_t* buf, uint32_t& n) {
    n = 0;
    const int32_t size = f.Size(path);
    if (size < 0) return Status::NoModel;
    if ((uint32_t)size > kReadMax) return Status::BadSize;
    const int32_t got = size ? f.ReadAt(path, 0, buf, (uint32_t)size) : 0;
    if (got != size) return Status::ReadError;
    n = (uint32_t)size;
    return Status::Ok;
}

Status load_file(experience::Files& f, const char* path, cpumodel::Model& out, uint32_t& crc,
                 uint8_t* bytes = nullptr) {
    uint8_t buf[kReadMax];
    uint32_t n = 0;
    Status st = read_file(f, path, buf, n);
    if (st != Status::Ok) return st;
    st = Decode(buf, n, out);
    if (st != Status::Ok) return st;
    crc = get32(buf + 52);
    if (bytes) for (uint32_t i = 0; i < kFileBytes; ++i) bytes[i] = buf[i];
    return Status::Ok;
}

bool make_dirs(experience::Files& f) {
    return f.MakeDir("/var") && f.MakeDir("/var/lib") && f.MakeDir(experience::kDir);
}

// Steps 1 to 4 of Save, on a file already encoded
bool save_bytes(experience::Files& f, const uint8_t bytes[kFileBytes]) {
    if (!make_dirs(f)) return false;
    // 1. Whole, and read back: a write the disk did not keep stops here
    if (!f.Write(kTemporary, bytes, kFileBytes, false)) return false;
    uint8_t back[kFileBytes];
    if (f.ReadAt(kTemporary, 0, back, kFileBytes) != (int32_t)kFileBytes || !same(back, bytes, kFileBytes)) return false;
    // 2 and 3. The learned become the previous, if they are valid; else the
    // previous stay as they are
    cpumodel::Model old;
    uint32_t crc = 0;
    if (load_file(f, kLearned, old, crc) == Status::Ok) {
        if (f.Size(kPrevious) >= 0 && !f.Remove(kPrevious)) return false;
        if (!f.Rename(kLearned, kPrevious)) return false;
    } else if (f.Size(kLearned) >= 0 && !f.Remove(kLearned)) {
        return false;
    }
    // 4.
    return f.Rename(kTemporary, kLearned);
}

}  // namespace

void Raw(const cpumodel::Model& m, uint8_t out[cpumodel::kWeightBytes]) { raw(m, out); }

void Encode(const cpumodel::Model& m, uint8_t out[kFileBytes]) {
    for (uint32_t i = 0; i < kFileBytes; ++i) out[i] = 0;
    for (uint32_t i = 0; i < 4; ++i) out[i] = cpumodel::kMagic[i];
    put16(out + 4, cpumodel::kFileFormatVersion);
    put16(out + 6, cpumodel::kHeaderBytes);
    put32(out + 8, m.info.feature_version);
    put32(out + 12, m.info.model_version);
    out[16] = m.info.trained ? 1 : 0;
    out[17] = (uint8_t)cpumodel::DataType::F32;
    out[18] = (uint8_t)cpumodel::Activation::ReLU;
    out[19] = (uint8_t)cpumodel::NormKind::MeanScale;
    out[20] = 2;                                         // weight layers
    put16(out + 24, kInputs);
    put16(out + 26, kHidden);
    put16(out + 28, kOutputs);
    put32(out + 44, cpumodel::kParams);
    put32(out + 48, 4 * kFloats);
    uint8_t* p = out + cpumodel::kHeaderBytes;
    for (uint32_t i = 0; i < kInputs; ++i, p += 4) putf(p, m.info.norm.mean[i]);
    for (uint32_t i = 0; i < kInputs; ++i, p += 4) putf(p, m.info.norm.scale[i]);
    raw(m, p);                                           // per layer W (row by output), b: format 1's order
    put32(out + 52, cpumodel::Crc32(0, out, kFileBytes));   // the field still 0
}

uint32_t Checksum(const uint8_t bytes[kFileBytes]) { return get32(bytes + 52); }

Status Decode(const uint8_t* bytes, uint32_t n, cpumodel::Model& out) {
    cpumodel::MemorySource src(bytes, n);
    cpumodel::FileHeader h;
    Status st = cpumodel::ReadHeader(src, h);
    if (st != Status::Ok) return st;
    if (h.layers != 2 || h.widths[1] != kHidden) return Status::BadShape;
    float storage[kFloats];
    cpumodel::Net net;
    st = cpumodel::LoadNet(src, storage, kFloats, net);      // the checksum, finite values, scales
    if (st != Status::Ok) return st;
    cpumodel::ModelInfo info{};
    info.format_version = cpumodel::kFormatVersion;
    info.feature_version = h.feature_version;
    info.model_version = h.model_version;
    info.trained = h.trained;
    for (uint32_t i = 0; i < kInputs; ++i) { info.norm.mean[i] = net.Mean()[i]; info.norm.scale[i] = net.Scale()[i]; }
    // The same order as format 1: its loader checks the rest again
    return cpumodel::Load(bytes + cpumodel::kHeaderBytes + 4 * 2 * kInputs, cpumodel::kWeightBytes, info, out);
}

const char* Name(Source s) {
    switch (s) {
        case Source::Test: return "test";
        case Source::Learned: return "learned";
        case Source::Previous: return "previous";
    }
    return "?";
}

bool Save(experience::Files& f, const cpumodel::Model& m) {
    uint8_t bytes[kFileBytes];
    Encode(m, bytes);
    return save_bytes(f, bytes);
}

bool Recover(experience::Files& f) {
    if (f.Size(kTemporary) < 0) return false;
    cpumodel::Model m;
    uint32_t crc = 0;
    // Cut after step 3: the new weights are whole, only not in place yet
    if (f.Size(kLearned) < 0 && load_file(f, kTemporary, m, crc) == Status::Ok)
        return f.Rename(kTemporary, kLearned);
    // Cut earlier: the replacement did not happen
    f.Remove(kTemporary);
    return false;
}

bool Load(experience::Files& f, cpumodel::Model& out, Loaded& how) {
    const bool recovered = how.recovered;
    how = Loaded{};
    how.recovered = recovered;
    uint32_t crc = 0;
    how.learned = load_file(f, kLearned, out, crc);
    if (how.learned == Status::Ok) {
        how.source = Source::Learned;
    } else {
        how.previous = load_file(f, kPrevious, out, crc);
        if (how.previous != Status::Ok) return false;
        how.source = Source::Previous;
    }
    how.model_version = out.info.model_version;
    how.checksum = crc;
    return true;
}

bool Rollback(experience::Files& f, cpumodel::Model& out) {
    uint8_t bytes[kFileBytes];
    uint32_t crc = 0;
    if (load_file(f, kPrevious, out, crc, bytes) != Status::Ok) return false;
    // The previous file's own bytes: the weights come back exactly, with their CRC
    return save_bytes(f, bytes);
}

}}}  // namespace kos::process::weights
