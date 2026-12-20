#ifndef KOS_DRIVERS_GPU_VIRTIO_GPU_PROTO_HPP
#define KOS_DRIVERS_GPU_VIRTIO_GPU_PROTO_HPP

// The virtio-gpu control protocol (VirtIO 1.1+, section 5.7): what #45 to
// #48 use (the control header, GET_DISPLAY_INFO, the device configuration,
// capsets, 3D contexts, 3D resources and their transfers, and the VirGL
// commands SUBMIT_3D carries).
// Little endian, packed as the device expects.

#include <common/types.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::uint64_t;

constexpr uint16_t kPciDeviceId = 0x1050;     // 0x1040 + device type 16 (GPU)
constexpr uint32_t kControlQueue = 0;
constexpr uint32_t kCursorQueue = 1;

// Feature bits (5.7.3)
constexpr uint64_t F_VIRGL         = 1ull << 0;   // 3D: VirGL commands
constexpr uint64_t F_EDID          = 1ull << 1;
constexpr uint64_t F_RESOURCE_UUID = 1ull << 2;
constexpr uint64_t F_RESOURCE_BLOB = 1ull << 3;
constexpr uint64_t F_CONTEXT_INIT  = 1ull << 4;

// Device configuration (5.7.4)
struct Config {
    uint32_t events_read;
    uint32_t events_clear;
    uint32_t num_scanouts;
    uint32_t num_capsets;
};

// Command and response types (5.7.6.7)
namespace cmd {
constexpr uint32_t GET_DISPLAY_INFO = 0x0100;
constexpr uint32_t RESOURCE_UNREF   = 0x0102;
constexpr uint32_t SET_SCANOUT      = 0x0103;
constexpr uint32_t RESOURCE_FLUSH   = 0x0104;
constexpr uint32_t RESOURCE_ATTACH_BACKING = 0x0106;
constexpr uint32_t RESOURCE_DETACH_BACKING = 0x0107;
constexpr uint32_t GET_CAPSET_INFO  = 0x0108;
constexpr uint32_t GET_CAPSET       = 0x0109;
// 3D (VIRGL feature)
constexpr uint32_t CTX_CREATE       = 0x0200;
constexpr uint32_t CTX_DESTROY      = 0x0201;
constexpr uint32_t CTX_ATTACH_RESOURCE = 0x0202;
constexpr uint32_t CTX_DETACH_RESOURCE = 0x0203;
constexpr uint32_t RESOURCE_CREATE_3D  = 0x0204;
constexpr uint32_t TRANSFER_TO_HOST_3D = 0x0205;
constexpr uint32_t TRANSFER_FROM_HOST_3D = 0x0206;
constexpr uint32_t SUBMIT_3D        = 0x0207;
}
namespace resp {
constexpr uint32_t OK_NODATA        = 0x1100;
constexpr uint32_t OK_DISPLAY_INFO  = 0x1101;
constexpr uint32_t OK_CAPSET_INFO   = 0x1102;
constexpr uint32_t OK_CAPSET        = 0x1103;
constexpr uint32_t ERR_UNSPEC       = 0x1200;
constexpr uint32_t ERR_OUT_OF_MEMORY = 0x1201;
constexpr uint32_t ERR_INVALID_SCANOUT_ID = 0x1202;
constexpr uint32_t ERR_INVALID_RESOURCE_ID = 0x1203;
constexpr uint32_t ERR_INVALID_CONTEXT_ID = 0x1204;
constexpr uint32_t ERR_INVALID_PARAMETER = 0x1205;
}

// hdr.flags: answer only once the device has finished this command and all
// work before it; the answer echoes the flag and fence_id
constexpr uint32_t FLAG_FENCE = 1;

struct CtrlHeader {
    uint32_t type;
    uint32_t flags;
    uint64_t fence_id;
    uint32_t ctx_id;
    uint8_t  ring_idx;
    uint8_t  padding[3];
} __attribute__((packed));

constexpr uint32_t kMaxScanouts = 16;

struct Rect { uint32_t x, y, width, height; } __attribute__((packed));

struct DisplayOne {
    Rect     r;
    uint32_t enabled;
    uint32_t flags;
} __attribute__((packed));

struct RespDisplayInfo {
    CtrlHeader hdr;
    DisplayOne pmodes[kMaxScanouts];
} __attribute__((packed));

// Capability sets (5.7.6.8, GET_CAPSET_INFO / GET_CAPSET)
namespace capset {
constexpr uint32_t VIRGL        = 1;     // virgl_caps_v1
constexpr uint32_t VIRGL2       = 2;     // virgl_caps_v2
constexpr uint32_t GFXSTREAM    = 3;
constexpr uint32_t VENUS        = 4;     // Vulkan
constexpr uint32_t CROSS_DOMAIN = 5;
}

struct GetCapsetInfo {
    CtrlHeader hdr;
    uint32_t capset_index;
    uint32_t padding;
} __attribute__((packed));

struct RespCapsetInfo {
    CtrlHeader hdr;
    uint32_t capset_id;
    uint32_t capset_max_version;
    uint32_t capset_max_size;
    uint32_t padding;
} __attribute__((packed));

struct GetCapset {
    CtrlHeader hdr;
    uint32_t capset_id;
    uint32_t capset_version;
} __attribute__((packed));
// The answer: a CtrlHeader (OK_CAPSET) followed by capset_max_size bytes

// 3D contexts: hdr.ctx_id names the context
struct CtxCreate {
    CtrlHeader hdr;
    uint32_t nlen;              // bytes of debug_name used
    uint32_t context_init;      // 0: the default (VirGL) without CONTEXT_INIT
    char     debug_name[64];
} __attribute__((packed));

struct CtxDestroy {
    CtrlHeader hdr;
} __attribute__((packed));

struct CmdSubmit {
    CtrlHeader hdr;
    uint32_t size;              // bytes of VirGL commands that follow
    uint32_t padding;
} __attribute__((packed));

// 3D resources (#47). Values from virglrenderer's virgl_hw.h / Gallium.
namespace virgl_hw {
constexpr uint32_t TARGET_BUFFER     = 0;     // PIPE_BUFFER
constexpr uint32_t TARGET_TEXTURE_2D = 2;     // PIPE_TEXTURE_2D
constexpr uint32_t FORMAT_B8G8R8A8_UNORM    = 1;
constexpr uint32_t FORMAT_S8_UINT_Z24_UNORM = 20;  // depth in the low bits; hosts refuse 19, the other order
constexpr uint32_t FORMAT_R32G32_FLOAT       = 29;  // vertex attributes
constexpr uint32_t FORMAT_R32G32B32_FLOAT    = 30;
constexpr uint32_t FORMAT_R32G32B32A32_FLOAT = 31;
constexpr uint32_t FORMAT_R8G8B8A8_UNORM     = 67;
constexpr uint32_t FORMAT_R8_UNORM          = 64;   // what buffers are made of
constexpr uint32_t BIND_DEPTH_STENCIL = 1u << 0;
constexpr uint32_t BIND_RENDER_TARGET = 1u << 1;
constexpr uint32_t BIND_SAMPLER_VIEW  = 1u << 3;
constexpr uint32_t BIND_VERTEX_BUFFER = 1u << 4;
constexpr uint32_t BIND_INDEX_BUFFER  = 1u << 5;
constexpr uint32_t RESOURCE_Y_0_TOP   = 1u << 0;  // flags: shown on a display, row 0 on top
}

// The VirGL commands inside SUBMIT_3D (#48), from virglrenderer's
// virgl_protocol.h: a header dword, then `length` dwords
namespace virgl_cmd {
constexpr uint32_t CREATE_OBJECT         = 1;     // the header's object type says what
constexpr uint32_t BIND_OBJECT           = 2;
constexpr uint32_t DESTROY_OBJECT        = 3;
constexpr uint32_t SET_VIEWPORT_STATE    = 4;
constexpr uint32_t SET_FRAMEBUFFER_STATE = 5;
constexpr uint32_t SET_VERTEX_BUFFERS    = 6;
constexpr uint32_t CLEAR                 = 7;
constexpr uint32_t DRAW_VBO              = 8;
constexpr uint32_t SET_SAMPLER_VIEWS     = 10;
constexpr uint32_t SET_CONSTANT_BUFFER   = 12;
constexpr uint32_t BIND_SAMPLER_STATES   = 18;
constexpr uint32_t BIND_SHADER           = 31;
constexpr uint32_t GET_MEMORY_INFO       = 50;    // a buffer: MemoryInfo is written to its guest pages

constexpr uint32_t OBJ_BLEND = 1;
constexpr uint32_t OBJ_RASTERIZER = 2;
constexpr uint32_t OBJ_DSA = 3;                   // depth, stencil, alpha
constexpr uint32_t OBJ_SHADER = 4;
constexpr uint32_t OBJ_VERTEX_ELEMENTS = 5;
constexpr uint32_t OBJ_SAMPLER_VIEW = 6;
constexpr uint32_t OBJ_SAMPLER_STATE = 7;
constexpr uint32_t OBJ_SURFACE = 8;

constexpr uint32_t SHADER_VERTEX = 0;
constexpr uint32_t SHADER_FRAGMENT = 1;
constexpr uint32_t kShaderTokens = 300;           // room for the parsed TGSI, as Mesa asks
constexpr uint32_t BLEND_WRITE_RGBA = 0xFu << 27; // per target: the color mask
// per target: color + dest * (1 - alpha), for colors already multiplied by
// their alpha (PIPE_BLENDFACTOR_ONE 1, INV_SRC_ALPHA 0x13)
constexpr uint32_t BLEND_OVER = 1u | 1u << 4 | 0x13u << 9 | 1u << 17 | 0x13u << 22;
constexpr uint32_t RS_DEPTH_CLIP = 1u << 1;
constexpr uint32_t RS_CULL_FRONT = 1u << 8;
constexpr uint32_t RS_CULL_BACK = 2u << 8;
constexpr uint32_t RS_FRONT_CCW = 1u << 15;       // as seen on screen, row 0 on top
constexpr uint32_t RS_HALF_PIXEL_CENTER = 1u << 29;
constexpr uint32_t DSA_DEPTH_TEST = 1u << 0;
constexpr uint32_t DSA_DEPTH_WRITE = 1u << 1;
constexpr uint32_t DSA_DEPTH_LESS = 1u << 2;      // PIPE_FUNC_LESS
constexpr uint32_t SAMPLER_NO_MIPMAPS = 2u << 11; // the rest 0: repeat, nearest texel
constexpr uint32_t SWIZZLE_RGB1 = 0 | 1u << 3 | 2u << 6 | 5u << 9;
constexpr uint32_t SWIZZLE_RGBA = 0 | 1u << 3 | 2u << 6 | 3u << 9;
constexpr uint32_t CLEAR_DEPTH = 1u << 0;
constexpr uint32_t CLEAR_COLOR0 = 1u << 2;
constexpr uint32_t PRIM_TRIANGLES = 4;

constexpr uint32_t kMaxPayload = 0xFFFF;          // the length field
constexpr uint32_t Header(uint32_t command, uint32_t object, uint32_t length) {
    return command | object << 8 | length << 16;
}
constexpr uint32_t CommandOf(uint32_t header) { return header & 0xFF; }
constexpr uint32_t LengthOf(uint32_t header) { return header >> 16; }
}

// virgl_memory_info, in KiB. A host writes only the fields it knows
struct MemoryInfo {
    uint32_t total_device_memory;
    uint32_t avail_device_memory;
    uint32_t total_staging_memory;
    uint32_t avail_staging_memory;
    uint32_t device_memory_evicted;
    uint32_t nr_device_memory_evictions;
};

struct ResourceCreate3d {
    CtrlHeader hdr;
    uint32_t resource_id;
    uint32_t target;            // virgl_hw::TARGET_*
    uint32_t format;            // virgl_hw::FORMAT_*
    uint32_t bind;              // virgl_hw::BIND_*
    uint32_t width, height, depth;
    uint32_t array_size;
    uint32_t last_level;
    uint32_t nr_samples;
    uint32_t flags;
    uint32_t padding;
} __attribute__((packed));

struct ResourceUnref {
    CtrlHeader hdr;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

// Guest memory behind a resource: nr_entries MemEntry follow the command
struct ResourceAttachBacking {
    CtrlHeader hdr;
    uint32_t resource_id;
    uint32_t nr_entries;
} __attribute__((packed));

struct MemEntry {
    uint64_t addr;              // guest physical
    uint32_t length;
    uint32_t padding;
} __attribute__((packed));

// What a scanout (a display) shows: a part of a resource. resource_id 0: nothing
struct SetScanout {
    CtrlHeader hdr;
    Rect     r;
    uint32_t scanout_id;
    uint32_t resource_id;
} __attribute__((packed));

// A part of a resource changed: the displays showing it are updated
struct ResourceFlush {
    CtrlHeader hdr;
    Rect     r;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

// CTX_ATTACH_RESOURCE / CTX_DETACH_RESOURCE: hdr.ctx_id names the context
struct CtxResource {
    CtrlHeader hdr;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct Box { uint32_t x, y, z, w, h, d; } __attribute__((packed));

// TRANSFER_TO_HOST_3D / TRANSFER_FROM_HOST_3D, in hdr.ctx_id. offset: where
// the box starts in the guest backing; stride: bytes per row (0: a buffer)
struct TransferHost3d {
    CtrlHeader hdr;
    Box      box;
    uint64_t offset;
    uint32_t resource_id;
    uint32_t level;
    uint32_t stride;
    uint32_t layer_stride;
} __attribute__((packed));

static_assert(sizeof(CtrlHeader) == 24, "virtio_gpu_ctrl_hdr is 24 bytes");
static_assert(sizeof(RespDisplayInfo) == 24 + 16 * 24, "virtio_gpu_resp_display_info is 408 bytes");
static_assert(sizeof(GetCapsetInfo) == 32 && sizeof(RespCapsetInfo) == 40, "capset info sizes");
static_assert(sizeof(GetCapset) == 32, "virtio_gpu_get_capset is 32 bytes");
static_assert(sizeof(CtxCreate) == 96, "virtio_gpu_ctx_create is 96 bytes");
static_assert(sizeof(CmdSubmit) == 32, "virtio_gpu_cmd_submit is 32 bytes");
static_assert(sizeof(ResourceCreate3d) == 72, "virtio_gpu_resource_create_3d is 72 bytes");
static_assert(sizeof(ResourceUnref) == 32 && sizeof(CtxResource) == 32, "unref / ctx_resource sizes");
static_assert(sizeof(ResourceAttachBacking) == 32 && sizeof(MemEntry) == 16, "attach_backing sizes");
static_assert(sizeof(SetScanout) == 48 && sizeof(ResourceFlush) == 48, "scanout / flush sizes");
static_assert(sizeof(TransferHost3d) == 72, "virtio_gpu_transfer_host_3d is 72 bytes");

const char* ResponseName(uint32_t type);

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
