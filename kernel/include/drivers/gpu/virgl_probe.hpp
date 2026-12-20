#ifndef KOS_DRIVERS_GPU_VIRGL_PROBE_HPP
#define KOS_DRIVERS_GPU_VIRGL_PROBE_HPP

// VirGL 3D on virtio-gpu (#46): capability sets and contexts. See
// kernel/docs/virtio_gpu.md#3d-capabilities-and-contexts.
//
// Pure protocol logic: it talks to the device only through a CommandPort,
// so the host tests drive it with a simulated device and the kernel driver
// with its control queue. It never waits by itself (the port bounds every
// command) and keeps nothing alive after a failure: a context it created is
// destroyed again before Probe returns.
//
// What it proves is a *virtual* 3D device: QEMU answering VirGL commands.
// The renderer string the host reports is only a claim; the guest cannot
// tell a physical GPU from software rendering on the host (#53 checks that
// on the host side).

#include <common/types.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

using kos::common::uint8_t;
using kos::common::uint32_t;

// One control command: returns the response type, or 0 when the queue
// failed (the device is then unusable). `written` gets the bytes the device
// wrote into resp.
class CommandPort {
public:
    virtual uint32_t Command(const void* cmd, uint32_t cmd_len, void* resp, uint32_t resp_len,
                             uint32_t* written) = 0;

    // Without waiting (#276). Post copies the command and sends it: a ticket,
    // kNoRoom when too many are with the device, or kNoDevice. Poll gives the
    // answer's type and header once, 0 if the device was lost, or kPending.
    // Forget: nobody will ask; its place is free when the device answers.
    static constexpr uint32_t kNoRoom = 0, kNoDevice = 0xFFFFFFFFu, kPending = 0xFFFFFFFFu;
    virtual uint32_t Post(const void*, uint32_t) { return kNoDevice; }
    virtual uint32_t Poll(uint32_t, void*, uint32_t) { return 0; }
    virtual void Forget(uint32_t) {}
protected:
    ~CommandPort() = default;
};

enum class Virgl3d : uint8_t {
    NotTried,           // the device never reached the 3D probe
    NoVirglFeature,     // the device does not offer VIRGL: 2D only
    NoCapsets,          // VIRGL offered, but no capability set
    NoVirglCapset,      // capsets, none of them VirGL (e.g. Venus only)
    CapsetRefused,      // GET_CAPSET_INFO / GET_CAPSET answered with an error
    CapsetTooLarge,     // the capset does not fit the response buffer
    BadCaps,            // the VirGL capset is too short or has no version
    ContextRefused,     // CTX_CREATE answered with an error
    SubmitRefused,      // an empty SUBMIT_3D in the new context was refused
    DestroyRefused,     // CTX_DESTROY answered with an error
    QueueFailed,        // a command got no answer: the device was reset
    Ready,              // a context was created, answered and destroyed
};

const char* Virgl3dName(Virgl3d r);

// What the host says renders for it: a claim the guest cannot check
enum class HostRenderer : uint8_t {
    Unknown,            // no renderer string (virgl_caps_v1, or empty)
    Software,           // llvmpipe, softpipe or swrast: the host's CPU
    Reported,           // another name: possibly a GPU, not proven
};

const char* HostRendererName(HostRenderer h);
HostRenderer ClassifyRenderer(const char* renderer);

struct CapsetInfo {
    uint32_t id;            // capset::*
    uint32_t max_version;
    uint32_t max_size;
};

// The few fields of virgl_caps_v1/v2 KOs looks at
struct VirglCaps {
    uint32_t capset_id;             // capset::VIRGL or VIRGL2
    uint32_t capset_version;        // the version asked for
    uint32_t size;                  // bytes the device returned
    uint32_t max_version;           // virgl_caps.max_version
    uint32_t glsl_level;
    uint32_t max_render_targets;
    uint32_t max_samples;
    uint32_t max_texture_2d_size;   // v2 only, else 0
    uint32_t bits_v2;               // v2 only: CAP_V2_*
    uint32_t bits;                  // v2 only: CAP_*
    bool     float_textures;        // RGBA32F can be sampled and drawn into
    char     renderer[64];          // v2 only, NUL-terminated, printable
};

constexpr uint32_t kMaxCapsets = 8;
constexpr uint32_t kVirglCapsV1Size = 308;      // sizeof(struct virgl_caps_v1)
constexpr uint32_t kVirglCapsSampler = 4;       // offsetof(virgl_caps_v1, sampler): a bit for each format
constexpr uint32_t kVirglCapsRender = 68;       // offsetof(virgl_caps_v1, render)
constexpr uint32_t kVirglCapsV2Bits = 392;      // offsetof(virgl_caps_v2, capability_bits)
constexpr uint32_t kVirglCapsV2Texture2d = 484; // offsetof(virgl_caps_v2, max_texture_2d_size)
constexpr uint32_t kVirglCapsV2Bits2 = 688;     // offsetof(virgl_caps_v2, capability_bits_v2)
constexpr uint32_t kVirglCapsV2Renderer = 696;  // offsetof(virgl_caps_v2, renderer)

constexpr uint32_t CAP_COMPUTE_SHADER = 1u << 7;
constexpr uint32_t CAP_V2_MEMINFO = 1u << 3;     // GET_MEMORY_INFO works

struct VirglReport {
    Virgl3d      result;
    uint32_t     failed_command;    // when not Ready: the command that failed (cmd::*), or 0
    uint32_t     failed_response;   // and what it answered (resp::*), 0 for no answer
    uint32_t     capset_count;      // entries in capsets[]
    CapsetInfo   capsets[kMaxCapsets];
    VirglCaps    caps;              // capset_id/version once one was chosen, the rest once it was read
    HostRenderer host;
};

// The whole check, for one device. Returns result == Ready.
// - virgl_accepted: VIRGL was negotiated; num_capsets: from the device config.
// - ctx_id: the context id to try (non-zero, not in use).
// - scratch: a buffer for the capset answer (24 bytes + the capset).
bool Probe(CommandPort& port, bool virgl_accepted, uint32_t num_capsets, uint32_t ctx_id,
           uint8_t* scratch, uint32_t scratch_len, VirglReport* out);

// A context for later work (#47 on). name: a debug name, cut to 63 bytes.
// Each returns the response type (resp::OK_NODATA on success, 0: no answer).
uint32_t CreateContext(CommandPort& port, uint32_t ctx_id, const char* name);
uint32_t DestroyContext(CommandPort& port, uint32_t ctx_id);

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
