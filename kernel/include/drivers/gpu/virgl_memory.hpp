#ifndef KOS_DRIVERS_GPU_VIRGL_MEMORY_HPP
#define KOS_DRIVERS_GPU_VIRGL_MEMORY_HPP

// How much memory the host's graphics card has, and how much is available
// (VirGL's GET_MEMORY_INFO). See kernel/docs/virtio_gpu.md#memory-and-use.
//
// Only for hosts whose caps have CAP_V2_MEMINFO: to another, the command
// is an error. Like the rest of Gpu3d, not thread-safe.

#include <drivers/gpu/virgl_resources.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

constexpr uint32_t kMemoryUnknown = 0xFFFFFFFFu;

struct HostMemory {
    uint32_t total_kib;         // the card's own memory; kMemoryUnknown when the host does not say
    uint32_t free_kib;          // available to KOs now, as the host's GL driver counts it; the same
};

// How much more a model may take of the device now: what the host has free
// beyond kMemoryReserveKib, which is left to the desktop and to other programs.
// All of Gpu3d's own limit when the host does not say
constexpr uint32_t kMemoryReserveKib = 256u << 10;
inline uint32_t WeightsAllowance(const HostMemory& m) {
    if (m.free_kib == kMemoryUnknown) return Gpu3d::kMaxDeviceBytes;
    const uint32_t kib = m.free_kib > kMemoryReserveKib ? m.free_kib - kMemoryReserveKib : 0;
    return kib < Gpu3d::kMaxDeviceBytes / 1024 ? kib * 1024 : Gpu3d::kMaxDeviceBytes;
}

// Keeps one context and one 4 KiB buffer, which the host writes the answer to
class MemoryMonitor {
public:
    // Not Ok: what Gpu3d failed at, or Mismatch when the host wrote nothing.
    // The context is then closed, and the next Read starts again.
    Gpu3dResult Read(Gpu3d& gpu, HostMemory* out);
    void Close(Gpu3d& gpu);
    bool Open() const { return ctx_ != 0; }
    static constexpr uint32_t kBytes = 4096;
private:
    uint32_t ctx_ = 0, res_ = 0;
};

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
