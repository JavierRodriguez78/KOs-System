#ifndef KOS_DRIVERS_GPU_VIRTIO_GPU_HPP
#define KOS_DRIVERS_GPU_VIRTIO_GPU_HPP

// virtio-gpu: PCI transport and control queue (#45). See
// kernel/docs/virtio_gpu.md.
//
// At boot it looks for a modern virtio-gpu (1AF4:1050), maps its
// structures, negotiates VERSION_1 (and VIRGL when offered, for #46), sets
// the control queue up and asks for the display information. That answer
// is the proof the device works. Nothing is drawn yet and the display stays
// with the existing VGA/SVGA backend.
//
// A missing device, a feature it lacks or a timeout leave it alone and boot
// goes on: every wait is bounded and the device is reset after a failure.

#include <drivers/driver.hpp>
#include <drivers/virtio/virtio_pci.hpp>
#include <drivers/gpu/virtio_gpu_proto.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

using kos::common::uint16_t;

enum class Stage : uint8_t {
    Absent,         // no virtio-gpu on the PCI bus
    Found,          // found, not started (yet)
    Failed,         // it did not start: see Info().why
    Ready,          // the control queue answers
};

struct Info {
    Stage    stage;
    const char* why;                // when Failed: what went wrong
    uint16_t bus, device, function;
    uint16_t pci_device_id;
    uint8_t  irq_line;
    uint64_t features_offered;
    uint64_t features_accepted;
    uint32_t num_queues;
    uint32_t control_queue_size;
    uint32_t num_scanouts;
    uint32_t num_capsets;
    // GET_DISPLAY_INFO
    uint32_t scanouts_enabled;
    uint32_t first_width, first_height;  // the first enabled scanout's preferred size
    uint32_t query_us;                   // how long that command took
    // Control queue statistics
    uint32_t commands, ok, errors, timeouts;
};

using LineSink = void (*)(void* ctx, const char* line);

class VirtioGpuDriver : public kos::drivers::Driver {
public:
    VirtioGpuDriver();
    void Activate() override;

    static const Info& GetInfo();
    static bool Ready();

    // Send one command on the control queue and wait for its response.
    // Both are copied through the driver's DMA page (at most kMaxCommand
    // and kMaxResponse bytes). Returns the response type
    // (virtio_gpu::resp::*), or 0 when the queue failed: the device is then
    // reset and Ready() turns false. Serialised: one command at a time.
    static constexpr uint32_t kMaxCommand = 2048;
    static constexpr uint32_t kMaxResponse = 2048;
    static uint32_t Command(const void* cmd, uint32_t cmd_len, void* resp, uint32_t resp_len,
                            uint32_t* written = nullptr);

    // The "gpuinfo" shell command
    static void Describe(LineSink sink, void* ctx);
};

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
