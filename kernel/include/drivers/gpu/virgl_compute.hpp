#ifndef KOS_DRIVERS_GPU_VIRGL_COMPUTE_HPP
#define KOS_DRIVERS_GPU_VIRGL_COMPUTE_HPP

// Matrix products on the device (#273): y = max(0, W x), layer after layer,
// in 32-bit floats. A fragment shader draws one row of pixels; each pixel
// holds four results. See kernel/docs/gpu_compute.md.
//
// Written against Gpu3d, like the drawing code: the host tests run it
// without a device.

#include <drivers/gpu/virgl_draw.hpp>
#include <drivers/gpu/virgl_resources.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

class LayerProduct {
public:
    // Square layers of `side` inputs and outputs, a multiple of 4
    static constexpr uint32_t kMaxSide = 1024, kMaxLayers = 6;

    // A context with its textures, shaders and state. Closes on failure
    Gpu3dResult Open(Gpu3d& gpu, uint32_t side, uint32_t layers);
    void Close(Gpu3d& gpu);

    // Guest copies. Weights: side x side, one row for each output. They
    // are valid until Close or until the device is lost
    float* Weights(uint32_t layer) const { return layer < layers_ ? w_data_[layer] : nullptr; }
    float* Input() const { return in_; }
    const float* Output() const { return out_; }

    Gpu3dResult UploadWeights(Gpu3d& gpu, uint32_t layer);
    // Uploads the input and sends the work, without waiting for it
    Gpu3dResult Start(Gpu3d& gpu);
    // Waits for the work sent, and no more
    Gpu3dResult Wait(Gpu3d& gpu) { return gpu.Fence(ctx_); }
    // Waits for it and reads Output()
    Gpu3dResult Read(Gpu3d& gpu) { return gpu.Download(ctx_, v_[layers_]); }

private:
    uint32_t ctx_ = 0, side_ = 0, layers_ = 0, corners_ = 0;
    uint32_t w_[kMaxLayers] = {}, v_[kMaxLayers + 1] = {};      // v_[k]: the input of layer k
    float* w_data_[kMaxLayers] = {};
    float* in_ = nullptr;
    const float* out_ = nullptr;
    uint32_t buf_[Gpu3d::kMaxSubmitDwords] = {};
};

// The same on the CPU, to compare: `work` holds 2 * side floats, and the
// result is returned in one half of it
const float* LayerProductCpu(const float* const* weights, uint32_t side, uint32_t layers, const float* in, float* work);

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
