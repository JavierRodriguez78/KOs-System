// Model files of variable size (#274): the header, loading in parts and the
// reference inference. No kernel calls: kernel/tests/telemetry builds this
// file on the host as it is.
//
// The 64-byte header, little-endian:
//    0  "KOSM"            4  u16 format (2)    6  u16 header bytes (64)
//    8  u32 features     12  u32 model version
//   16  u8 trained (0|1) 17  u8 type (1 FP32)  18  u8 activation (1 ReLU)
//   19  u8 normalization (1 mean/scale)        20  u8 weight layers
//   21  3 bytes zero     24  u16 widths[9], unused ones 0     42  u16 zero
//   44  u32 parameters   48  u32 payload bytes 52  u32 CRC-32  56  8 bytes zero
#include <process/cpu_model_file.hpp>

namespace kos { namespace process { namespace cpumodel {

namespace {

uint32_t u16_at(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
uint32_t u32_at(const uint8_t* p) { return u16_at(p) | u16_at(p + 2) << 16; }

float f32_at(const uint8_t* p) {
    union { uint32_t u; float f; } b;
    b.u = u32_at(p);
    return b.f;
}

bool zero(const uint8_t* p, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i)
        if (p[i]) return false;
    return true;
}

int32_t read_memory(void* ctx, uint32_t offset, uint8_t* out, uint32_t len) {
    const MemorySource* m = static_cast<const MemorySource*>(ctx);
    if (offset >= m->size) return 0;
    if (len > m->size - offset) len = m->size - offset;
    for (uint32_t i = 0; i < len; ++i) out[i] = m->bytes[offset + i];
    return (int32_t)len;
}

// Reads exactly `len` bytes, in as many calls as the source needs
Status read_exact(const Source& src, uint32_t offset, uint8_t* out, uint32_t len) {
    while (len) {
        const int32_t got = src.read(src.ctx, offset, out, len);
        if (got < 0) return Status::ReadError;
        if (got == 0 || (uint32_t)got > len) return Status::Truncated;
        offset += (uint32_t)got; out += got; len -= (uint32_t)got;
    }
    return Status::Ok;
}

}  // namespace

uint32_t Crc32(uint32_t crc, const uint8_t* bytes, uint32_t n) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (uint32_t k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    crc = ~crc;
    for (uint32_t i = 0; i < n; ++i) crc = table[(crc ^ bytes[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

uint32_t FileHeader::ScratchFloats() const {
    uint32_t widest = 0;
    for (uint32_t l = 0; l <= layers && l <= kMaxLayers; ++l)
        if (widths[l] > widest) widest = widths[l];
    return 2 * widest;
}

Status ParseHeader(const uint8_t b[kHeaderBytes], FileHeader& h) {
    h = FileHeader{};
    for (uint32_t i = 0; i < 4; ++i)
        if (b[i] != kMagic[i]) return Status::BadMagic;
    h.format_version = u16_at(b + 4);
    h.feature_version = u32_at(b + 8);
    if (h.format_version != kFileFormatVersion || u16_at(b + 6) != kHeaderBytes || h.feature_version != kFeatureVersion)
        return Status::BadVersion;
    // Fields a later version may use: a file that sets them is not this version
    if (!zero(b + 21, 3) || !zero(b + 42, 2) || !zero(b + 56, 8)) return Status::BadVersion;
    h.model_version = u32_at(b + 12);
    if (b[16] > 1 || b[17] != (uint8_t)DataType::F32 || b[18] != (uint8_t)Activation::ReLU ||
        b[19] != (uint8_t)NormKind::MeanScale)
        return Status::BadType;
    h.trained = b[16];
    h.layers = b[20];
    if (h.layers < 1 || h.layers > kMaxLayers) return Status::BadShape;
    for (uint32_t l = 0; l <= kMaxLayers; ++l) {
        const uint32_t w = u16_at(b + 24 + 2 * l);
        if (l > h.layers ? w != 0 : w < 1 || w > kMaxWidth) return Status::BadShape;
        h.widths[l] = w;
    }
    if (h.widths[0] != kInputs || h.widths[h.layers] != kOutputs) return Status::BadShape;
    // Each layer is at most 1024 x 1024 + 1024 values, so the sum cannot wrap
    // before it is compared with the limit
    uint32_t params = 0;
    for (uint32_t l = 0; l < h.layers; ++l) {
        params += h.widths[l] * h.widths[l + 1] + h.widths[l + 1];
        if (params > kMaxParams) return Status::TooLarge;
    }
    h.params = u32_at(b + 44);
    h.payload_bytes = u32_at(b + 48);
    h.checksum = u32_at(b + 52);
    if (h.params != params || h.payload_bytes != 4 * h.StorageFloats()) return Status::BadSize;
    return Status::Ok;
}

Status ReadHeader(const Source& src, FileHeader& h) {
    h = FileHeader{};
    if (!src.read) return Status::NoModel;
    if (src.size < kHeaderBytes) return Status::Truncated;
    uint8_t b[kHeaderBytes];
    Status st = read_exact(src, 0, b, kHeaderBytes);
    if (st != Status::Ok) return st;
    st = ParseHeader(b, h);
    if (st != Status::Ok) return st;
    if (src.size < h.FileBytes()) return Status::Truncated;
    if (src.size > h.FileBytes()) return Status::BadSize;
    return Status::Ok;
}

Status LoadNet(const Source& src, float* storage, uint32_t storage_floats, Net& out) {
    out = Net{};
    FileHeader h;
    Status st = ReadHeader(src, h);
    if (st != Status::Ok) return st;
    if (!storage || storage_floats < h.StorageFloats()) return Status::NoMemory;

    uint8_t chunk[512];
    st = read_exact(src, 0, chunk, kHeaderBytes);
    if (st != Status::Ok) return st;
    for (uint32_t i = 52; i < 56; ++i) chunk[i] = 0;      // the checksum covers itself as 0
    uint32_t crc = Crc32(0, chunk, kHeaderBytes);

    const uint32_t total = h.StorageFloats();
    for (uint32_t done = 0; done < total;) {
        uint32_t n = total - done;
        if (n > sizeof chunk / 4) n = sizeof chunk / 4;
        st = read_exact(src, kHeaderBytes + 4 * done, chunk, 4 * n);
        if (st != Status::Ok) return st;
        crc = Crc32(crc, chunk, 4 * n);
        for (uint32_t i = 0; i < n; ++i, ++done) {
            const float v = f32_at(chunk + 4 * i);
            if (!Finite(v)) return Status::NotFinite;
            if (done >= kInputs && done < 2 * kInputs && !(v > 0.0f)) return Status::BadNormalization;
            storage[done] = v;
        }
    }
    if (crc != h.checksum) return Status::BadChecksum;
    out.header = h;
    out.data = storage;
    out.valid = true;
    return Status::Ok;
}

Decision InferNet(const Net& net, const float features[kInputs], float* scratch, uint32_t scratch_floats) {
    Decision d;
    const FileHeader& h = net.header;
    if (!net.valid || !net.data) return d;                       // NoModel
    if (!scratch || scratch_floats < h.ScratchFloats()) { d.status = Status::NoMemory; return d; }
    const uint32_t half = scratch_floats / 2;
    float* x = scratch;            // the layer's input
    float* y = scratch + half;     // its output
    for (uint32_t i = 0; i < kInputs; ++i) {
        if (!Finite(features[i])) { d.status = Status::NotFiniteInput; return d; }
        x[i] = (features[i] - net.Mean()[i]) / net.Scale()[i];
    }
    const float* p = net.data + 2 * kInputs;
    for (uint32_t l = 0; l < h.layers; ++l) {
        const uint32_t in = h.widths[l], outs = h.widths[l + 1];
        const float* w = p;
        const float* b = p + in * outs;
        const bool last = l + 1 == h.layers;
        for (uint32_t j = 0; j < outs; ++j) {
            float acc = b[j];
            for (uint32_t i = 0; i < in; ++i) acc += w[j * in + i] * x[i];
            y[j] = last || acc > 0.0f ? acc : 0.0f;               // ReLU on the hidden layers
        }
        p = b + outs;
        float* t = x; x = y; y = t;
    }
    for (uint32_t o = 0; o < kOutputs; ++o) {
        if (!Finite(x[o])) { d.status = Status::NotFiniteOutput; return d; }
        d.scores[o] = x[o];
    }
    Choose(d);
    return d;
}

MemorySource::MemorySource(const uint8_t* data, uint32_t n) : bytes(data) {
    ctx = this;
    read = read_memory;
    size = data ? n : 0;
}

}}}  // namespace kos::process::cpumodel
