#ifndef KOS_DRIVERS_GPU_VIRTIO_GPU_PROTO_HPP
#define KOS_DRIVERS_GPU_VIRTIO_GPU_PROTO_HPP

// The virtio-gpu control protocol (VirtIO 1.1+, section 5.7): what #45 uses
// (the control header, GET_DISPLAY_INFO, the device configuration). Little
// endian, packed as the device expects.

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
constexpr uint32_t GET_CAPSET_INFO  = 0x0108;
}
namespace resp {
constexpr uint32_t OK_NODATA        = 0x1100;
constexpr uint32_t OK_DISPLAY_INFO  = 0x1101;
constexpr uint32_t OK_CAPSET_INFO   = 0x1102;
constexpr uint32_t ERR_UNSPEC       = 0x1200;
constexpr uint32_t ERR_OUT_OF_MEMORY = 0x1201;
constexpr uint32_t ERR_INVALID_SCANOUT_ID = 0x1202;
constexpr uint32_t ERR_INVALID_RESOURCE_ID = 0x1203;
constexpr uint32_t ERR_INVALID_CONTEXT_ID = 0x1204;
constexpr uint32_t ERR_INVALID_PARAMETER = 0x1205;
}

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

static_assert(sizeof(CtrlHeader) == 24, "virtio_gpu_ctrl_hdr is 24 bytes");
static_assert(sizeof(RespDisplayInfo) == 24 + 16 * 24, "virtio_gpu_resp_display_info is 408 bytes");

const char* ResponseName(uint32_t type);

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
