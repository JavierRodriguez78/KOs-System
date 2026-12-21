// Model files of variable size (#274): a versioned header, the
// normalization and any number of layers up to the limits below. The same
// 6 inputs and 5 actions as the built-in 6 -> 8 -> 5 model (cpu_model.hpp);
// only the hidden layers change. kernel/docs/cpu_model_file.md describes
// the format, the limits and the checks.
//
// Plain C++ with no allocation and no kernel calls: the caller gives the
// memory, and the host tests build it as it is. Loading reads the file in
// parts through a Source, so a large model never needs a second copy. Like
// the built-in model it uses the FPU: call it from a thread.
#ifndef KOS_PROCESS_CPU_MODEL_FILE_HPP
#define KOS_PROCESS_CPU_MODEL_FILE_HPP

#include <process/cpu_model.hpp>

namespace kos { namespace process { namespace cpumodel {

constexpr uint32_t kFileFormatVersion = 2;  // format 1: the 404 bytes without a header
constexpr uint32_t kHeaderBytes = 64;
constexpr uint8_t kMagic[4] = { 'K', 'O', 'S', 'M' };

// Limits. kMaxParams FP32 values are 4 MiB, the most the storage must hold.
constexpr uint32_t kMaxLayers = 8;          // weight layers: up to 7 hidden layers
constexpr uint32_t kMaxWidth = 1024;        // units in one hidden layer
constexpr uint32_t kMaxParams = 1u << 20;   // weights and biases together

enum class DataType : uint8_t { F32 = 1 };
enum class Activation : uint8_t { ReLU = 1 };       // on every hidden layer; none on the scores
enum class NormKind : uint8_t { MeanScale = 1 };  // (x - mean) / scale, scale > 0

struct FileHeader {
    uint32_t format_version = 0;
    uint32_t feature_version = 0;
    uint32_t model_version = 0;
    uint8_t trained = 0;
    DataType type = DataType::F32;
    Activation activation = Activation::ReLU;
    NormKind normalization = NormKind::MeanScale;
    uint32_t layers = 0;                    // weight layers: hidden layers + 1
    uint32_t widths[kMaxLayers + 1] = {};   // widths[0] = kInputs ... widths[layers] = kOutputs
    uint32_t params = 0;                    // weights and biases
    uint32_t payload_bytes = 0;             // what follows the header
    uint32_t checksum = 0;                  // CRC-32 of the header (this field as 0) and the payload

    uint32_t FileBytes() const { return kHeaderBytes + payload_bytes; }
    // FP32 values the storage must hold: the 2 x 6 normalization values and the parameters
    uint32_t StorageFloats() const { return 2 * kInputs + params; }
    // FP32 values of scratch an inference needs: two of the widest layer
    uint32_t ScratchFloats() const;
};

// Reads a file in parts: up to `len` bytes from `offset`, returning how many
// it read (fewer only at the end of the file) or -1 on an error.
struct Source {
    void* ctx = nullptr;
    int32_t (*read)(void* ctx, uint32_t offset, uint8_t* out, uint32_t len) = nullptr;
    uint32_t size = 0;     // the file's size in bytes
};

// A source over bytes already in memory. It points to itself: do not copy it.
struct MemorySource : Source {
    const uint8_t* bytes;
    MemorySource(const uint8_t* data, uint32_t n);
    MemorySource(const MemorySource&) = delete;
    MemorySource& operator=(const MemorySource&) = delete;
};

struct Net {
    bool valid = false;
    FileHeader header{};
    const float* data = nullptr;   // in the caller's storage: mean, scale, then per layer W (row by output), b

    const float* Mean() const { return data; }
    const float* Scale() const { return data + kInputs; }
};

// Checks a header without its payload: magic, versions, types, shape,
// limits, and that the source is exactly as long as the header says
// (shorter: Truncated; longer: BadSize). Neither checksum nor weights.
Status ParseHeader(const uint8_t bytes[kHeaderBytes], FileHeader& out);
Status ReadHeader(const Source& src, FileHeader& out);

// Loads a whole file into `storage` (at least StorageFloats() values),
// reading it in parts and checking each value and, at the end, the
// checksum. `out` is valid only when Ok is returned: a failed load leaves
// no model, even one loaded before into the same storage.
Status LoadNet(const Source& src, float* storage, uint32_t storage_floats, Net& out);

// The reference inference on the CPU for any shape within the limits,
// with the same decision rules as Infer. `scratch` needs ScratchFloats()
// values. With no valid model, too little scratch, or non-finite inputs or
// scores, nothing is proposed.
Decision InferNet(const Net& net, const float features[kInputs], float* scratch, uint32_t scratch_floats);

// CRC-32 (IEEE 802.3, as zlib.crc32): start with 0, feed the parts in order
uint32_t Crc32(uint32_t crc, const uint8_t* bytes, uint32_t n);

}}}  // namespace kos::process::cpumodel

#endif
