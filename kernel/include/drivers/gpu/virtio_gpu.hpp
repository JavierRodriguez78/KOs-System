#ifndef KOS_DRIVERS_GPU_VIRTIO_GPU_HPP
#define KOS_DRIVERS_GPU_VIRTIO_GPU_HPP

// virtio-gpu: PCI transport and control queue (#45), VirGL 3D contexts
// (#46), 3D resources, transfers and fences (#47), drawing (#48). See
// kernel/docs/virtio_gpu.md.
//
// At boot it looks for a modern virtio-gpu (1AF4:1050), maps its
// structures, negotiates VERSION_1 (and VIRGL when offered), sets the
// control queue up and asks for the display information. That answer is the
// proof the device works. With VIRGL it then reads the VirGL capability set
// and creates, uses and destroys a 3D context. Then a self-test creates
// vertex, index, color and depth resources, uploads, fences and reads them
// back, three times over. Last, the device draws a triangle into a texture
// and every pixel is checked: only then is 3D Ready3d(). Nothing of it is
// shown: the display stays with the existing VGA/SVGA backend.
//
// A missing device, a feature it lacks or a timeout leave it alone and boot
// goes on: every wait is bounded and the device is reset after a failure.

#include <drivers/driver.hpp>
#include <drivers/virtio/virtio_pci.hpp>
#include <drivers/gpu/virtio_gpu_proto.hpp>
#include <drivers/gpu/virgl_probe.hpp>
#include <drivers/gpu/virgl_resources.hpp>
#include <drivers/gpu/virgl_draw.hpp>
#include <drivers/gpu/virgl_memory.hpp>
#include <drivers/gpu/virgl_scene.hpp>
#include <kos/gpu.h>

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
    // 3D (#46): how the VirGL probe ended and how long it took
    Virgl3d  three_d;
    uint32_t three_d_us;
    uint32_t contexts_open;          // contexts opened with OpenContext, not closed yet
    // Resources (#47): how the boot self-test ended and how long it took
    Gpu3dResult resources;
    const char* resources_step;      // where it failed, or nullptr
    ResourceKind resources_kind;
    uint32_t resources_us;
    bool resources_tried;
    // Drawing (#48): how the boot triangle ended and how long it took
    bool draw_tried;
    DrawReport draw;
    uint32_t draw_us;
    // Depth and textures (#50): how the boot scene ended and how long it took
    bool scene_tried;
    SceneReport scene;
    uint32_t scene_us;
};

using LineSink = void (*)(void* ctx, const char* line);

class VirtioGpuDriver : public kos::drivers::Driver {
public:
    VirtioGpuDriver();
    void Activate() override;

    static const Info& GetInfo();
    static bool Ready();
    // 3D usable: VIRGL negotiated, a VirGL capset read, a context created,
    // used and destroyed, and the resource self-test and the triangle passed
    // at boot. A 2D-only virtio-gpu is Ready() but never Ready3d(). This is VirGL in
    // QEMU, a virtual device: it says nothing about a physical GPU on the
    // host.
    static bool Ready3d();
    // The same, but stays true when the device is lost later
    static bool Passed3d();
    // And it draws what <kos/gfx3d.h> asks for (depth, culling, textures) as
    // the CPU renderer does: the boot scene was right
    static bool ReadyScene();
    static const VirglReport& GetVirgl();

    // The host card's memory (kMemoryUnknown where the host does not say),
    // asked again when the last answer is older than kMemoryMaxAgeUs
    static constexpr uint32_t kMemoryMaxAgeUs = 2000000;
    static HostMemory Memory();
    // Microseconds KOs has spent waiting for 3D commands since boot (wraps).
    // Over an interval, this is how busy KOs keeps the GPU: the host does
    // not tell its guests the card's real load.
    static uint32_t BusyUs();

    // 3D contexts: ids 1..kMaxContexts. OpenContext returns false (nothing
    // kept) when 3D is not ready, all ids are taken or the device refuses;
    // CloseContext frees the context's resources, and the id even if the
    // device no longer answers.
    static constexpr uint32_t kMaxContexts = Gpu3d::kMaxContexts;
    static bool OpenContext(const char* name, uint32_t* ctx_id);
    static void CloseContext(uint32_t ctx_id);

    // Resources, transfers and fences in a context (#47): see Gpu3d in
    // virgl_resources.hpp. Serialised; each wait is bounded by the queue.
    static Gpu3dResult CreateResource(uint32_t ctx, ResourceKind kind, uint32_t width, uint32_t height,
                                      uint32_t* res);
    static Gpu3dResult DestroyResource(uint32_t ctx, uint32_t res);
    static uint8_t* ResourceData(uint32_t ctx, uint32_t res, uint32_t* bytes = nullptr,
                                 uint32_t* stride = nullptr);
    static Gpu3dResult Upload(uint32_t ctx, uint32_t res, const Region* region = nullptr);
    static Gpu3dResult Download(uint32_t ctx, uint32_t res, const Region* region = nullptr);
    static Gpu3dResult Fence(uint32_t ctx);
    // VirGL commands, built with CommandStream (#48)
    static Gpu3dResult Submit(uint32_t ctx, const uint32_t* dwords, uint32_t count);
    // Without the memory monitor's own context and buffer
    static Gpu3d::Stats ResourceStats();
    // Runs fn on the driver's Gpu3d, for code written against it (and tested
    // without a device). Interrupts are off and the 3D lock is held
    // meanwhile: a step or two at a time, never a whole frame. fn must not
    // call this class.
    static Gpu3dResult With3d(Gpu3dResult (*fn)(Gpu3d& gpu, void* arg), void* arg);
    // The same for who is in no hurry: waits for the lock with interrupts on,
    // at most wait_us. False: it was never free, and fn did not run
    static bool TryWith3d(Gpu3dResult (*fn)(Gpu3d& gpu, void* arg), void* arg, uint32_t wait_us, Gpu3dResult* out);

    // Is the framebuffer at this physical address the device's own (a
    // virtio-vga)? Then what its scanout shows is what the user sees
    static bool OwnsFramebuffer(uint32_t phys);
    // Resets the device and stops using it, as when it does not answer. A
    // virtio-vga shows its framebuffer again
    static void Abandon(const char* why);

    // Send one command on the control queue and wait for its response.
    // Both are copied through the driver's DMA pages (at most kMaxCommand
    // and kMaxResponse bytes). Returns the response type
    // (virtio_gpu::resp::*), or 0 when the queue failed: the device is then
    // reset and Ready() turns false. Serialised: one command at a time.
    static constexpr uint32_t kMaxCommand = 4096;
    static constexpr uint32_t kMaxResponse = 4096;
    static uint32_t Command(const void* cmd, uint32_t cmd_len, void* resp, uint32_t resp_len,
                            uint32_t* written = nullptr);

    // The same without waiting (#276): see CommandPort. Each posted command
    // has a page of its own, so Command can be used meanwhile. One that the
    // device keeps for kPostedLostUs means the device is lost.
    static constexpr uint32_t kPosted = 4;
    static constexpr uint32_t kPostedLostUs = 5000000;
    static uint32_t Post(const void* cmd, uint32_t cmd_len);
    static uint32_t Poll(uint32_t ticket, void* resp, uint32_t resp_len);
    static void Forget(uint32_t ticket);

    // The longest the 3D lock was held, with interrupts off, since the last
    // call that cleared it
    static uint32_t LongestLockUs(bool clear);

    // For hardware listings: <kos/gpu.h> and System Hardware
    static int32_t Query(kos_gpu_info_t* out);

    // The "gpuinfo" shell command
    static void Describe(LineSink sink, void* ctx);

private:
    static void FillInfo(kos_gpu_info_t* out);
};

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
