#ifndef KOS_DRIVERS_GPU_VIRGL_COMPUTE_HPP
#define KOS_DRIVERS_GPU_VIRGL_COMPUTE_HPP

// Matrix products on the device (#273): y = max(0, W x), layer after layer,
// in 32-bit floats. A fragment shader draws one row of pixels; each pixel
// holds four results. Layers may differ in size and skip the max (#277):
// with a constant 1 carried in the vectors, that is enough for biases and
// for a normalization (virgl_model.hpp). See kernel/docs/gpu_compute.md.
//
// Written against Gpu3d, like the drawing code: the host tests run it
// without a device.

#include <drivers/gpu/virgl_draw.hpp>
#include <drivers/gpu/virgl_resources.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

class LayerProduct {
public:
    // Vectors of up to kMaxSide values, a multiple of 4. kMaxLayers: the
    // most a model needs (virgl_model.hpp), its normalization included
    static constexpr uint32_t kMaxSide = 2048, kMaxLayers = 10;
    static constexpr uint32_t kStageBytes = 256u << 10;

    // Runs one step with the device: VirtioGpuDriver::With3d
    using Run = Gpu3dResult (*)(Gpu3dResult (*step)(Gpu3d& gpu, void* arg), void* arg);
    // Writes `rows` rows of a layer's weights, Width(layer) floats each
    using Source = void (*)(void* ctx, uint32_t layer, uint32_t row, uint32_t rows, float* out);

    // A context with its textures, shaders and state. Closes on failure.
    // Layer k takes widths[k] values and gives widths[k + 1]; its weights are
    // widths[k + 1] rows of widths[k]. Bit k of `linear`: layer k gives W x,
    // without the max
    Gpu3dResult Open(Gpu3d& gpu, const uint32_t* widths, uint32_t layers, uint32_t linear = 0);
    // Square layers of `side` inputs and outputs
    Gpu3dResult Open(Gpu3d& gpu, uint32_t side, uint32_t layers);
    void Close(Gpu3d& gpu);
    uint32_t Width(uint32_t k) const { return k <= layers_ ? width_[k] : 0; }
    uint32_t Layers() const { return layers_; }
    // Bytes of a layer's weights on the device
    uint32_t LayerBytes(uint32_t k) const { return k < layers_ ? width_[k] * width_[k + 1] * 4 : 0; }

    // What the inferences moved since Open, as asked of the device: the
    // input sent and the output read. Loading and checking weights do not
    // count. Values between the layers never leave the device: one upload and
    // one download per inference
    struct Traffic { uint32_t inferences, uploads, downloads, download_bytes; };
    const Traffic& GetTraffic() const { return traffic_; }

    // Puts a layer's weights (side x side, a row for each output) on the
    // device, kStageBytes at a time and a step for each, and reads them back
    // to compare: a host short of memory does not report it. They keep no
    // copy in guest memory. NoMemory when the layer needs more than
    // `allowance` bytes. On failure nothing of the layer is left
    Gpu3dResult LoadWeights(Run run, uint32_t layer, Source source, void* ctx, uint32_t allowance);
    // Reads a loaded layer back: Mismatch if it is not what was loaded
    Gpu3dResult CheckWeights(Run run, uint32_t layer);
    // The stage both use (up to kStageBytes of guest memory) is made when
    // they need it. Free it once the weights are loaded (#280): otherwise it
    // stays until Close. CheckWeights then makes it again, and frees it after
    void FreeStage(Run run);

    // Guest copies, valid until Close or until the device is lost
    float* Input() const { return in_; }
    const float* Output() const { return out_; }

    // Uploads the input and sends the work, without waiting for it. BadArgs
    // until every layer is loaded
    Gpu3dResult Start(Gpu3d& gpu);
    // Waits for the work sent, and no more
    Gpu3dResult Wait(Gpu3d& gpu) { return gpu.Fence(ctx_); }
    // Waits for it and reads Output()
    Gpu3dResult Read(Gpu3d& gpu);

    // The same without waiting (#276). Begin sends the first parts; call Step
    // now and then until it is not Pending. Ok: Output() holds the result,
    // until the next Begin. Late: `limit_us` passed since Begin, whatever the
    // device does later. After Late, Cancel or a failure, Begin says Busy
    // until the device has returned what it had. Between Begin and the end,
    // and while Busy, Input() and Output() belong to the device.
    //
    // At most kInFlight parts of kPartWeights are with the device: other
    // programs' work waits for no more than those.
    static constexpr uint32_t kPartWeights = 2u << 20, kInFlight = 2;
    Gpu3dResult Begin(Gpu3d& gpu, uint32_t now_us, uint32_t limit_us);
    Gpu3dResult Step(Gpu3d& gpu, uint32_t now_us);
    void Cancel() { running_ = false; }
    // Not running: Pending while the device still has some of it. Then
    // Input() can be written again
    Gpu3dResult Settled(Gpu3d& gpu) { return running_ ? Gpu3dResult::Busy : Collect(gpu); }
    bool Running() const { return running_; }

private:
    struct Piece { LayerProduct* self; uint32_t layer, row, rows; };
    static Gpu3dResult CreateStep(Gpu3d& gpu, void* piece);
    static Gpu3dResult StageStep(Gpu3d& gpu, void* piece);
    static Gpu3dResult SendStep(Gpu3d& gpu, void* piece);
    static Gpu3dResult FetchStep(Gpu3d& gpu, void* piece);
    static Gpu3dResult UnstageStep(Gpu3d& gpu, void* piece);
    static Gpu3dResult ViewStep(Gpu3d& gpu, void* piece);
    static Gpu3dResult DropStep(Gpu3d& gpu, void* piece);
    static Gpu3dResult MakeStageStep(Gpu3d& gpu, void* self);
    static Gpu3dResult FreeStageStep(Gpu3d& gpu, void* self);
    Gpu3dResult HoldStage(Run run);
    Gpu3dResult Compare(Run run, Piece& p);
    Gpu3dResult Collect(Gpu3d& gpu);
    Gpu3dResult PostNext(Gpu3d& gpu, Gpu3d::Ticket* t);
    // Rows of layer k that one piece of the stage holds
    uint32_t PieceRows(uint32_t k) const { const uint32_t n = kStageBytes / (width_[k] * 4); return n < width_[k + 1] ? n : width_[k + 1]; }
    // Sets layer k's shader and state, and draws pixels [x, x + n) of its output
    void Draw(CommandStream& s, uint32_t k, uint32_t x, uint32_t n) const;

    uint32_t ctx_ = 0, layers_ = 0, linear_ = 0, corners_ = 0, stage_ = 0, stage_bytes_ = 0, loaded_ = 0;
    uint32_t width_[kMaxLayers + 1] = {};
    Traffic traffic_ = {};
    uint32_t w_[kMaxLayers] = {}, v_[kMaxLayers + 1] = {};      // v_[k]: the input of layer k
    uint32_t sum_[kMaxLayers] = {};         // of the weights sent
    // Posted work: the oldest ticket first, and what to send next: layer and
    // pixel of its output; layer layers_ is the read, past it nothing
    Gpu3d::Ticket flight_[kInFlight] = {};
    uint32_t flying_ = 0, next_layer_ = 0, next_x_ = 0, began_us_ = 0, limit_us_ = 0;
    bool running_ = false, sent_input_ = false;
    float* stage_data_ = nullptr;
    float* in_ = nullptr;
    const float* out_ = nullptr;
    uint32_t buf_[Gpu3d::kMaxSubmitDwords] = {};
};

// The same on the CPU, square layers with the max, to compare: `work` holds
// 2 * side floats, and the result is returned in one half of it
const float* LayerProductCpu(const float* const* weights, uint32_t side, uint32_t layers, const float* in, float* work);
// With the weights from a source, a row at a time: `work` holds 3 * side
const float* LayerProductCpu(LayerProduct::Source source, void* ctx, uint32_t side, uint32_t layers, const float* in, float* work);

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
