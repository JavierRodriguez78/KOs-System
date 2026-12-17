// The host card's memory. See include/drivers/gpu/virgl_memory.hpp and
// kernel/docs/virtio_gpu.md.

#include <drivers/gpu/virgl_memory.hpp>
#include <drivers/gpu/virtio_gpu_proto.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

void MemoryMonitor::Close(Gpu3d& gpu) {
    if (ctx_) gpu.CloseContext(ctx_);       // and its buffer
    ctx_ = res_ = 0;
}

Gpu3dResult MemoryMonitor::Read(Gpu3d& gpu, HostMemory* out) {
    out->total_kib = out->free_kib = kMemoryUnknown;
    Gpu3dResult r = Gpu3dResult::Ok;
    if (!ctx_) {
        r = gpu.OpenContext("kos-memory", &ctx_);
        if (r != Gpu3dResult::Ok) { ctx_ = 0; return r; }
        r = gpu.CreateResource(ctx_, ResourceKind::Vertex, kBytes, 1, &res_);
        if (r != Gpu3dResult::Ok) { Close(gpu); return r; }
    }
    uint32_t* words = (uint32_t*)gpu.Data(ctx_, res_);
    if (!words) { Close(gpu); return gpu.Lost() ? Gpu3dResult::Lost : Gpu3dResult::BadResource; }
    // The host fills in only the fields its GL driver knows
    for (uint32_t i = 0; i < sizeof(MemoryInfo) / 4; ++i) words[i] = kMemoryUnknown;
    const uint32_t cmd[2] = { virgl_cmd::Header(virgl_cmd::GET_MEMORY_INFO, 0, 1), res_ };
    r = gpu.Submit(ctx_, cmd, 2);
    if (r != Gpu3dResult::Ok) { Close(gpu); return r; }
    // No fence or download: the renderer's CPU side writes straight to the
    // guest's pages, before QEMU answers the SUBMIT_3D
    const volatile MemoryInfo* m = (const volatile MemoryInfo*)words;
    const uint32_t total = m->total_device_memory, avail = m->avail_device_memory;
    if (total == kMemoryUnknown && avail == kMemoryUnknown) { Close(gpu); return Gpu3dResult::Mismatch; }
    if (total != 0) out->total_kib = total;
    out->free_kib = (avail != kMemoryUnknown && total && avail > total) ? total : avail;
    return Gpu3dResult::Ok;
}

}}}} // namespace kos::drivers::gpu::virtio_gpu
