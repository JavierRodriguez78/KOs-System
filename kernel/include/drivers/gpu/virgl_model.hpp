#ifndef KOS_DRIVERS_GPU_VIRGL_MODEL_HPP
#define KOS_DRIVERS_GPU_VIRGL_MODEL_HPP

// A model file of format 2 (#274) run on the device (#277): normalization,
// every layer's product, its biases and its activation, with the values
// between layers left in the device's memory. Only the six inputs go up and
// the scores come down; the choice of action stays on the CPU, with the
// same rules as InferNet (cpu_model_file.hpp). See
// kernel/docs/gpu_compute.md#models-on-the-gpu.
//
// The layers are LayerProduct's: every vector carries a constant 1 after
// its values, so a bias is one more column of weights, and a row that
// keeps the 1 passes it on (the max leaves it alone). The normalization is
// two layers without the max, (x - mean) and then x / scale, so that the
// subtraction is the CPU's own.
//
// Written against Gpu3d and LayerProduct: the host tests run it without a
// device. Like the CPU model, it uses the FPU outside the device's steps:
// call it from a thread.

#include <drivers/gpu/virgl_compute.hpp>
#include <process/cpu_model_file.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

namespace cm = kos::process::cpumodel;

// The products of a model: the normalization's two, then one per layer
struct ModelShape {
    uint32_t layers = 0;
    uint32_t widths[LayerProduct::kMaxLayers + 1] = {};
    uint32_t linear = 0;            // LayerProduct::Open's mask
};
static_assert(cm::kMaxLayers + 2 <= LayerProduct::kMaxLayers, "the normalization and every layer");
// n values, the constant 1 and room up to a multiple of 4
constexpr uint32_t ModelWidth(uint32_t n) { return (n + 1 + 3) / 4 * 4; }
// False for a header no product can hold
bool ShapeOf(const cm::FileHeader& h, ModelShape& out);

class ModelProduct {
public:
    // A context for this model; `net` must stay valid and unchanged while
    // its weights are loaded (Load). BadArgs for a model not valid
    Gpu3dResult Open(Gpu3d& gpu, const cm::Net& net);
    // Every layer's weights, within `allowance` bytes in all: NoMemory past
    // it. The weights then live only on the device; the Net may go
    Gpu3dResult Load(LayerProduct::Run run, uint32_t allowance);
    void Close(Gpu3d& gpu);
    bool IsOpen() const { return product_.Layers() != 0; }
    // Bytes of weights on the device once loaded
    uint32_t DeviceBytes() const;

    // The features for the next inference. False when one is not finite:
    // then nothing is sent, and Decide() proposes nothing (NotFiniteInput)
    bool SetInput(const float features[cm::kInputs]);
    // Waiting: Start, then Read. Or without waiting, as LayerProduct's
    // Begin and Step. BadArgs after SetInput refused the features
    Gpu3dResult Start(Gpu3d& gpu);
    Gpu3dResult Read(Gpu3d& gpu) { return product_.Read(gpu); }
    Gpu3dResult Begin(Gpu3d& gpu, uint32_t now_us, uint32_t limit_us);
    Gpu3dResult Step(Gpu3d& gpu, uint32_t now_us) { return product_.Step(gpu, now_us); }
    // The decision from the scores read last (after Read or Step said Ok):
    // the CPU's rules. Non-finite scores propose nothing (NotFiniteOutput)
    cm::Decision Decide() const;

    LayerProduct& Product() { return product_; }
    const LayerProduct& Product() const { return product_; }

private:
    static void Rows(void* ctx, uint32_t layer, uint32_t row, uint32_t rows, float* out);
    LayerProduct product_;
    const cm::Net* net_ = nullptr;
    ModelShape shape_{};
    cm::Status input_ = cm::Status::NoModel;
};

// --- The check of the device against the CPU (#277) ---

// Scores agree when they differ by no more than this part of the largest
// score's size (at least kScoreFloor), and the actions must be the same
// when the best score leads the next by more than that. Set before measuring
constexpr float kScoreTolerance = 1e-4f;
constexpr float kScoreFloor = 1e-3f;

// A model with these widths (inputs, hidden..., outputs) and made-up
// weights, the same for the same seed, in `storage` (StorageFloats()).
// False when the widths are not a valid shape or the storage is too small
bool MakeTestNet(const uint32_t* widths, uint32_t count, uint32_t seed, float* storage, uint32_t storage_floats, cm::Net& out);
// Made-up features of the size the telemetry gives
void MakeTestFeatures(uint32_t seed, float out[cm::kInputs]);

struct ScoreCompare {
    uint32_t error_e9 = 0;          // the largest difference, in 1e-9 of the scale
    bool agree = false;             // within kScoreTolerance, and the same action where it must be
};
ScoreCompare CompareScores(const cm::Decision& gpu, const cm::Decision& cpu);

struct ModelCheckReport {
    Gpu3dResult result = Gpu3dResult::BadArgs;
    const char* step = nullptr;     // where it failed
    uint32_t models = 0, inferences = 0;
    uint32_t error_e9 = 0;          // the largest of every comparison
    uint32_t traffic_wrong = 0;     // inferences that moved more than the input and the scores
};
// The models the boot check runs: today's shape (6-8-5), and 6-48-48-48-5
constexpr uint32_t kCheckModels = 2, kCheckInferences = 4;
// FP32 values of storage and of scratch the check needs: the larger model's
constexpr uint32_t kCheckStorageFloats = 2 * cm::kInputs + (6 * 48 + 48) + 2 * (48 * 48 + 48) + (48 * 5 + 5);
constexpr uint32_t kCheckScratchFloats = 2 * 48;
// Runs the check models on the device through `product` (closed after) and
// on the CPU. Ok only if all agree and no inference moved more than its
// input and its scores
Gpu3dResult CheckModels(LayerProduct::Run run, ModelProduct& product, uint32_t allowance,
                        float* storage, float* scratch, ModelCheckReport* out);

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
