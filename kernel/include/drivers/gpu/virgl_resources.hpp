#ifndef KOS_DRIVERS_GPU_VIRGL_RESOURCES_HPP
#define KOS_DRIVERS_GPU_VIRGL_RESOURCES_HPP

// VirGL 3D contexts, resources, transfers and fences (#47). See
// kernel/docs/virtio_gpu.md#resources-transfers-and-fences.
//
// Pure protocol logic, like virgl_probe: the device is reached only through
// a CommandPort and guest memory only through DmaMemory, so the host tests
// run it against a simulated device and the kernel driver against its
// control queue. It is not thread-safe: the driver serialises every call.
//
// Everything is bounded: the number of contexts and resources, the size of
// each resource and of all of them together, and every wait (by the port).
// A failed step undoes what came before it, so nothing stays alive on the
// device. A command that gets no answer means the device was reset: every
// context and resource is then gone ("lost"), and the guest memory the
// device could still write to is abandoned, never reused.

#include <common/types.hpp>
#include <drivers/gpu/virgl_probe.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

using kos::common::uint64_t;

// Page-aligned memory the device can read and write (resource backing)
class DmaMemory {
public:
    // bytes: a multiple of 4096. nullptr when there is none
    virtual void* Alloc(uint32_t bytes) = 0;
    virtual void Free(void* p, uint32_t bytes) = 0;
    // Guest physical address of the page at p (p page-aligned), 0 if unmapped
    virtual uint64_t PagePhys(const void* p) = 0;
protected:
    ~DmaMemory() = default;
};

enum class ResourceKind : uint8_t {
    Vertex,     // buffer: width = bytes
    Index,      // buffer: width = bytes
    Color,      // 2D BGRA8 render target and texture, 4 bytes a pixel
    Depth,      // 2D depth 24 + stencil 8, 4 bytes a pixel
    Scanout,    // 2D BGRA8 render target a display shows; no guest memory: never transferred
    Float,      // RGBA, 32-bit floats: drawn into and read by shaders (#273)
    Weights,    // as Float, but only on the device: transfers need a Stage (#275)
};

const char* ResourceKindName(ResourceKind k);

enum class Gpu3dResult : uint8_t {
    Ok,
    NotReady,       // Init was not given a 3D device
    Lost,           // the device stopped answering and was reset: nothing is left on it
    BadContext,     // not an open context
    BadResource,    // not a resource of that context
    BadArgs,        // a size of zero or over the limits, a region outside the resource
    TooMany,        // no free context or resource id, a context's resource limit, or fence ids exhausted
    NoMemory,       // no backing memory, or over the byte budget
    Fragmented,     // the backing needs more ranges than one ATTACH_BACKING carries
    Refused,        // the device answered with an error: see Stats::last_response
    BadFence,       // a fenced command answered without its fence
    Mismatch,       // SelfTest: the data read back differs from the data sent
    Pending,        // posted work that is not finished yet
    Busy,           // earlier posted work is still with the device
    Late,           // its deadline passed: the result is discarded
};

const char* Gpu3dResultName(Gpu3dResult r);

// A part of a resource. Buffers: x = first byte, w = bytes, y = 0, h = 1.
// Textures: pixels.
struct Region { uint32_t x, y, w, h; };

class Gpu3d {
public:
    static constexpr uint32_t kMaxContexts = 32;            // ids 1..32
    static constexpr uint32_t kMaxResources = 128;          // ids 1..128, device-wide
    static constexpr uint32_t kMaxResourcesPerContext = 32;
    static constexpr uint32_t kMaxResourceBytes = 8u << 20;  // 1920x1080 BGRA fits
    static constexpr uint32_t kMaxTotalBytes = 32u << 20;   // all backing together
    // Weights take no guest memory: they have limits of their own. The second
    // counts everything on the device, but only Weights are refused for it
    static constexpr uint32_t kMaxWeightsBytes = 64u << 20;
    static constexpr uint32_t kMaxDeviceBytes = 256u << 20;
    // ATTACH_BACKING must fit one 4 KiB command: 32 bytes + 16 per range
    static constexpr uint32_t kMaxBackingRanges = (4096 - 32) / 16;
    static constexpr uint32_t kDefaultMaxTexture = 2048;     // when the caps do not say (v1)
    // One SUBMIT_3D must fit one 4 KiB command: 32 bytes + 4 per dword
    static constexpr uint32_t kMaxSubmitDwords = (4096 - 32) / 4;
    static constexpr uint32_t kLastFenceId = 0x7FFFFFFFu;     // virglrenderer keeps 32-bit fence ids

    struct Stats {
        uint32_t contexts;          // open
        uint32_t resources;         // alive on the device
        uint32_t bytes;             // their backing, in guest memory
        uint32_t device_bytes;      // their contents, in the device's
        uint32_t created, destroyed, transfers, fences;
        uint32_t submits, draws;    // command buffers taken, and the DRAW_VBO commands in them
        uint64_t last_fence;        // the last fence the device signalled
        uint32_t stuck;             // resources the device refused to free (their id stays taken)
        uint32_t abandoned_bytes;   // backing never freed: the device might still use it
        uint32_t last_command;      // the last command refused or unanswered, and its answer
        uint32_t last_response;
    };

    Gpu3d() = default;

    // max_texture: the caps' max_texture_2d_size (0: kDefaultMaxTexture)
    void Init(CommandPort* port, DmaMemory* mem, uint32_t max_texture);
    bool Ready() const { return port_ && !lost_; }
    bool Lost() const { return lost_; }
    const Stats& GetStats() const { return stats_; }

    // A context: CTX_CREATE with the debug name (cut to 63 bytes)
    Gpu3dResult OpenContext(const char* name, uint32_t* ctx);
    // Frees its resources, then CTX_DESTROY. The id is free again whatever
    // the device answers; once lost, only the bookkeeping is dropped.
    Gpu3dResult CloseContext(uint32_t ctx);

    // A resource of the context, with zeroed guest backing attached to it.
    // Buffers: height must be 1. Textures: at most max_texture a side.
    Gpu3dResult CreateResource(uint32_t ctx, ResourceKind kind, uint32_t width, uint32_t height,
                               uint32_t* res);
    // Detached from the context, then RESOURCE_UNREF; its backing is freed
    // once the device has let it go.
    Gpu3dResult DestroyResource(uint32_t ctx, uint32_t res);

    // Lends the guest memory of `from`, another resource of the context, to a
    // Weights one: Upload and Download then move whole rows (a Region of the
    // full width) between its first row and the start of that memory, as many
    // as fit. One loan at a time for each Weights; Unstage, or destroying
    // either of them, ends it. The device keeps the contents.
    Gpu3dResult Stage(uint32_t ctx, uint32_t res, uint32_t from);
    Gpu3dResult Unstage(uint32_t ctx, uint32_t res);

    // Lets another open context use a resource of ctx: draw with it, not
    // transfer or destroy it. Ends with the resource or that context.
    Gpu3dResult Share(uint32_t ctx, uint32_t res, uint32_t with);

    // A display shows the Scanout resource from now on (SET_SCANOUT)...
    Gpu3dResult SetScanout(uint32_t ctx, uint32_t res, uint32_t scanout);
    // ...and what was drawn in that part of it, by the commands before this
    // one (RESOURCE_FLUSH)
    Gpu3dResult Flush(uint32_t ctx, uint32_t res, const Region* region = nullptr);

    // The guest copy: write it before Upload, read it after Download.
    // nullptr for a resource that is not the context's.
    uint8_t* Data(uint32_t ctx, uint32_t res, uint32_t* bytes = nullptr, uint32_t* stride = nullptr);

    // Guest copy -> device (TRANSFER_TO_HOST_3D). Done when it returns: the
    // guest copy may be changed again. region nullptr: the whole resource.
    Gpu3dResult Upload(uint32_t ctx, uint32_t res, const Region* region = nullptr);
    // A Vertex or Index part that a draw may still be reading must not be
    // uploaded again before a Fence or Download: the host does not wait.
    // Device -> guest copy (TRANSFER_FROM_HOST_3D), fenced: when it returns
    // the guest copy holds the result of all the work sent before. Not for
    // Depth (BadArgs): virglrenderer answers but returns zeros.
    Gpu3dResult Download(uint32_t ctx, uint32_t res, const Region* region = nullptr);
    // An empty fenced SUBMIT_3D: returns once the device has finished
    // everything sent before it.
    Gpu3dResult Fence(uint32_t ctx);
    // Send VirGL commands to the context (SUBMIT_3D), see virgl_draw.hpp.
    // The headers' lengths must add up to count dwords, at most
    // kMaxSubmitDwords (BadArgs). Ok means the device took them: QEMU does
    // not report a command its renderer rejects, only its effect is missing.
    Gpu3dResult Submit(uint32_t ctx, const uint32_t* dwords, uint32_t count);

    // The same without waiting (#276): they send the command and return. Ask
    // with Check until it is not Pending, once more than that is BadArgs; or
    // Forget it. Until then the guest copy is the device's. TooMany: no room,
    // try later. Posted work runs in order, with everything else sent.
    struct Ticket { uint32_t id, type; uint64_t fence; };
    Gpu3dResult PostUpload(uint32_t ctx, uint32_t res, Ticket* t) { return Transfer(ctx, res, nullptr, true, t); }
    Gpu3dResult PostDownload(uint32_t ctx, uint32_t res, Ticket* t) { return Transfer(ctx, res, nullptr, false, t); }
    // Finished when the device has drawn it, not only taken it
    Gpu3dResult PostSubmit(uint32_t ctx, const uint32_t* dwords, uint32_t count, Ticket* t) { return SubmitWork(ctx, dwords, count, t); }
    Gpu3dResult Check(Ticket* t);
    void Forget(Ticket* t);

private:
    struct Context {
        bool     open;
        uint32_t resources;
    };
    struct Resource {
        uint8_t  state;             // Free, Alive, Stuck
        ResourceKind kind;
        uint32_t ctx;
        uint32_t width, height;
        uint32_t stride;            // bytes a row; 0 for buffers
        uint32_t size;              // bytes used
        uint32_t alloc;             // bytes allocated (whole pages)
        uint8_t* mem;
        uint32_t device;            // bytes on the device
        uint32_t stage;             // Weights: the resource that lends its memory, 0 for none
        bool     keep;              // the device may still hold mem after a refusal: never free it
    };

    Context* Ctx(uint32_t id);
    Resource* Res(uint32_t ctx, uint32_t id);
    // Send; on no answer mark everything lost. Returns the answer type
    uint32_t Send(const void* cmd, uint32_t len, void* resp, uint32_t resp_len);
    uint32_t SendFenced(void* cmd, uint32_t len, Gpu3dResult* bad);
    Gpu3dResult Refused(uint32_t command, uint32_t response);
    void LoseAll();
    void Release(Resource& r, bool free_memory);
    // ATTACH_BACKING in cmd_ for `size` bytes at mem; its length in *len
    Gpu3dResult BuildBacking(uint32_t ctx, uint32_t id, uint8_t* mem, uint32_t size, uint32_t* len);
    Gpu3dResult Transfer(uint32_t ctx, uint32_t res, const Region* region, bool to_host, Ticket* ticket = nullptr);
    Gpu3dResult SubmitWork(uint32_t ctx, const uint32_t* dwords, uint32_t count, Ticket* ticket);
    Gpu3dResult Post(void* cmd, uint32_t len, bool fenced, Ticket* ticket);

    CommandPort* port_ = nullptr;
    DmaMemory* mem_ = nullptr;
    uint32_t max_texture_ = kDefaultMaxTexture;
    bool lost_ = false;
    uint64_t next_fence_ = 0;
    Stats stats_ = {};
    Context ctx_[kMaxContexts] = {};
    Resource res_[kMaxResources] = {};
    uint8_t cmd_[4096] = {};        // ATTACH_BACKING and SUBMIT_3D are built here
};

// The check the driver runs at boot (#47): `cycles` times, open a context,
// create one resource of each kind, fill them, upload, fence, clear the
// guest copies, download, compare (all but depth, which cannot be read
// back), then close the context. Stops at the first failure.
struct SelfTestReport {
    Gpu3dResult result;
    const char* step;           // what failed ("open", "create", "upload", ...), or nullptr
    ResourceKind kind;          // the resource it failed on, for create/upload/download/compare
    uint32_t cycles_done;
    uint32_t resources, transfers, fences;
    uint32_t mismatch_offset;   // "compare": the first byte that differs, what came back and what was sent
    uint8_t  mismatch_got, mismatch_want;
};

bool SelfTest(Gpu3d& gpu, uint32_t cycles, SelfTestReport* out);

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
