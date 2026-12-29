// VMware SVGA II driver.
// Reference: VMware "SVGA Device Developer Kit" (svga_reg.h) and QEMU's
// hw/display/vmware_vga.c, which implements the subset used here:
// UPDATE, RECT_FILL, RECT_COPY, DEFINE_CURSOR and the cursor-bypass registers.

#include <hwinfo/pci_store.hpp>
#include <drivers/gpu/vmsvga.hpp>

#include <arch/x86/hardware/pci/peripheral_component_intercontroller.hpp>
#include <arch/x86/hardware/port/port32bit.hpp>
#include <console/logger.hpp>
#include <memory/paging.hpp>

namespace kos {
namespace drivers {
namespace gpu {
namespace vmsvga {

namespace {

using kos::common::int32_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::uint8_t;

constexpr uint16_t kVendorVmware = 0x15ADu;
constexpr uint16_t kDeviceSvga2  = 0x0405u;

constexpr uint32_t kSvgaId0 = 0x90000000u;
constexpr uint32_t kSvgaId1 = 0x90000001u;
constexpr uint32_t kSvgaId2 = 0x90000002u;

enum SvgaReg : uint32_t {
    SVGA_REG_ID             = 0,
    SVGA_REG_ENABLE         = 1,
    SVGA_REG_WIDTH          = 2,
    SVGA_REG_HEIGHT         = 3,
    SVGA_REG_MAX_WIDTH      = 4,
    SVGA_REG_MAX_HEIGHT     = 5,
    SVGA_REG_BITS_PER_PIXEL = 7,
    SVGA_REG_BYTES_PER_LINE = 12,
    SVGA_REG_FB_START       = 13,
    SVGA_REG_FB_OFFSET      = 14,
    SVGA_REG_VRAM_SIZE      = 15,
    SVGA_REG_CAPABILITIES   = 17,
    SVGA_REG_MEM_START      = 18,
    SVGA_REG_MEM_SIZE       = 19,
    SVGA_REG_CONFIG_DONE    = 20,
    SVGA_REG_SYNC           = 21,
    SVGA_REG_BUSY           = 22,
    SVGA_REG_GUEST_ID       = 23,
    SVGA_REG_CURSOR_ID      = 24,
    SVGA_REG_CURSOR_X       = 25,
    SVGA_REG_CURSOR_Y       = 26,
    SVGA_REG_CURSOR_ON      = 27,
};

enum SvgaFifoReg : uint32_t {
    FIFO_MIN      = 0,
    FIFO_MAX      = 1,
    FIFO_NEXT_CMD = 2,
    FIFO_STOP     = 3,
};

constexpr uint32_t SVGA_CMD_UPDATE        = 1;
constexpr uint32_t SVGA_CMD_RECT_FILL     = 2;
constexpr uint32_t SVGA_CMD_RECT_COPY     = 3;
constexpr uint32_t SVGA_CMD_DEFINE_CURSOR = 19;

constexpr uint32_t SVGA_CURSOR_ON_HIDE = 0;
constexpr uint32_t SVGA_CURSOR_ON_SHOW = 1;

// Command area starts after the FIFO header registers. 256 bytes also skips
// the extended-FIFO registers on devices that implement them.
constexpr uint32_t kFifoCmdStart  = 256u;
constexpr uint32_t kVirtFifoBase  = 0x12000000u;
constexpr uint32_t kIdentityLimit = 64u * 1024u * 1024u;
constexpr uint32_t kMaxCursorDim  = 64u;

struct State {
    bool ready;
    uint16_t io_base;
    volatile uint32_t* fifo;
    uint32_t fifo_bytes;
    uint32_t caps;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t fb_phys;
    bool cursor_defined;
};

State g_state = {false, 0, nullptr, 0, 0, 0, 0, 0, 0, false};

// The index/value port pair must not be interleaved with an interrupt handler
// that also touches registers (the mouse IRQ moves the hardware cursor).
struct IrqGuard {
    uint32_t flags;
    IrqGuard() { asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory"); }
    ~IrqGuard() { if (flags & 0x200u) asm volatile("sti" ::: "memory"); }
};

uint32_t RegRead(uint32_t reg) {
    IrqGuard guard;
    kos::arch::x86::hardware::port::Port32Bit idx(g_state.io_base + 0u);
    kos::arch::x86::hardware::port::Port32Bit val(g_state.io_base + 1u);
    idx.Write(reg);
    return val.Read();
}

void RegWrite(uint32_t reg, uint32_t value) {
    IrqGuard guard;
    kos::arch::x86::hardware::port::Port32Bit idx(g_state.io_base + 0u);
    kos::arch::x86::hardware::port::Port32Bit val(g_state.io_base + 1u);
    idx.Write(reg);
    val.Write(value);
}

// Ask the device to drain the FIFO and wait (bounded) until it is idle, so
// a misbehaving device cannot hang the kernel.
void SyncAndWait() {
    RegWrite(SVGA_REG_SYNC, 1u);
    for (uint32_t i = 0; i < 20000u; ++i) {
        if (RegRead(SVGA_REG_BUSY) == 0) return;
    }
}

uint32_t FifoFreeBytes() {
    const uint32_t min  = g_state.fifo[FIFO_MIN];
    const uint32_t max  = g_state.fifo[FIFO_MAX];
    const uint32_t next = g_state.fifo[FIFO_NEXT_CMD];
    const uint32_t stop = g_state.fifo[FIFO_STOP];
    const uint32_t ring = max - min;
    const uint32_t used = (next >= stop) ? (next - stop) : (ring - (stop - next));
    // Keep one slot free so that next == stop always means "empty".
    return (used + 4u >= ring) ? 0u : (ring - used - 4u);
}

// Writes a whole command and publishes it with a single NEXT_CMD update, so
// the device never sees a partially written command.
bool FifoWrite(const uint32_t* words, uint32_t count) {
    if (!g_state.ready || !g_state.fifo) return false;
    const uint32_t bytes = count * 4u;
    IrqGuard guard;
    if (FifoFreeBytes() < bytes) {
        for (int retry = 0; retry < 4 && FifoFreeBytes() < bytes; ++retry) SyncAndWait();
        if (FifoFreeBytes() < bytes) return false;
    }
    const uint32_t min = g_state.fifo[FIFO_MIN];
    const uint32_t max = g_state.fifo[FIFO_MAX];
    uint32_t next = g_state.fifo[FIFO_NEXT_CMD];
    for (uint32_t i = 0; i < count; ++i) {
        g_state.fifo[next / 4u] = words[i];
        next += 4u;
        if (next >= max) next = min;
    }
    asm volatile("" ::: "memory");
    g_state.fifo[FIFO_NEXT_CMD] = next;
    return true;
}

bool ClipToScreen(uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h) {
    if (x >= g_state.width || y >= g_state.height || w == 0 || h == 0) return false;
    if (w > g_state.width - x) w = g_state.width - x;
    if (h > g_state.height - y) h = g_state.height - y;
    return true;
}

} // namespace

bool Initialize(const kos::gfx::gpu::GpuDeviceInfo& dev, uint32_t width, uint32_t height) {
    if (g_state.ready) return true;
    if (!dev.present || dev.vendor_id != kVendorVmware || dev.device_id != kDeviceSvga2) return false;

    using namespace kos::arch::x86::hardware::pci;
    PeripheralComponentIntercontroller pci;
    const uint32_t bar0 = pci.Read(dev.bus, dev.device, dev.function, 0x10u);
    if ((bar0 & 0x1u) == 0u) {
        kos::console::Logger::Log("VMSVGA: BAR0 is not an I/O BAR");
        return false;
    }
    g_state.io_base = (uint16_t)(bar0 & 0xFFFCu);
    if (g_state.io_base == 0) return false;

    // Negotiate the newest protocol version the device accepts.
    const uint32_t ids[3] = {kSvgaId2, kSvgaId1, kSvgaId0};
    bool idOk = false;
    for (uint32_t i = 0; i < 3 && !idOk; ++i) {
        RegWrite(SVGA_REG_ID, ids[i]);
        idOk = (RegRead(SVGA_REG_ID) == ids[i]);
    }
    if (!idOk) {
        kos::console::Logger::Log("VMSVGA: failed to negotiate SVGA ID");
        return false;
    }

    g_state.caps = RegRead(SVGA_REG_CAPABILITIES);
    const uint32_t maxW = RegRead(SVGA_REG_MAX_WIDTH);
    const uint32_t maxH = RegRead(SVGA_REG_MAX_HEIGHT);
    if (width == 0 || height == 0 || width > maxW || height > maxH) {
        kos::console::Logger::Log("VMSVGA: mode exceeds device limits");
        return false;
    }

    const uint32_t fifoPhys = RegRead(SVGA_REG_MEM_START);
    const uint32_t fifoSize = RegRead(SVGA_REG_MEM_SIZE);
    if (fifoPhys == 0 || (fifoPhys & 0xFFFu) != 0 || fifoSize < 16u * 1024u || fifoSize > 16u * 1024u * 1024u) {
        kos::console::Logger::Log("VMSVGA: invalid FIFO memory");
        return false;
    }
    if (fifoPhys < kIdentityLimit) {
        g_state.fifo = (volatile uint32_t*)fifoPhys;
    } else {
        kos::memory::Paging::MapRange((virt_addr_t)kVirtFifoBase, (phys_addr_t)fifoPhys,
                                      (fifoSize + 4095u) & ~4095u,
                                      kos::memory::Paging::Present |
                                      kos::memory::Paging::RW |
                                      kos::memory::Paging::CacheDisable);
        g_state.fifo = (volatile uint32_t*)kVirtFifoBase;
    }
    g_state.fifo_bytes = fifoSize;

    // FIFO ring must be set up before CONFIG_DONE.
    g_state.fifo[FIFO_MIN] = kFifoCmdStart;
    g_state.fifo[FIFO_MAX] = fifoSize;
    g_state.fifo[FIFO_NEXT_CMD] = kFifoCmdStart;
    g_state.fifo[FIFO_STOP] = kFifoCmdStart;

    RegWrite(SVGA_REG_WIDTH, width);
    RegWrite(SVGA_REG_HEIGHT, height);
    RegWrite(SVGA_REG_BITS_PER_PIXEL, 32u);
    g_state.pitch = RegRead(SVGA_REG_BYTES_PER_LINE);
    g_state.fb_phys = RegRead(SVGA_REG_FB_START) + RegRead(SVGA_REG_FB_OFFSET);
    const uint32_t vram = RegRead(SVGA_REG_VRAM_SIZE);
    if (g_state.pitch < width * 4u || g_state.fb_phys == 0 ||
        (vram != 0 && g_state.pitch * height > vram)) {
        kos::console::Logger::Log("VMSVGA: unexpected framebuffer layout");
        return false;
    }

    RegWrite(SVGA_REG_GUEST_ID, 0x4B4F5301u); // "KOS\x01"
    RegWrite(SVGA_REG_CONFIG_DONE, 1u);
    RegWrite(SVGA_REG_ENABLE, 1u);

    g_state.width = width;
    g_state.height = height;
    g_state.cursor_defined = false;
    g_state.ready = true;
    kos::hwinfo::BindPciDriver(uint8_t(dev.bus), uint8_t(dev.device), uint8_t(dev.function), "vmsvga",
                               kos::hwinfo::pci::DriverState::Active);

    kos::console::Logger::Log("VMSVGA: SVGA mode enabled");
    kos::console::Logger::LogKV("VMSVGA rect-fill", (g_state.caps & kCapRectFill) ? "yes" : "no");
    kos::console::Logger::LogKV("VMSVGA rect-copy", (g_state.caps & kCapRectCopy) ? "yes" : "no");
    kos::console::Logger::LogKV("VMSVGA hw-cursor", HasHardwareCursor() ? "yes" : "no");
    return true;
}

bool IsReady() { return g_state.ready; }
uint32_t Capabilities() { return g_state.caps; }
uint32_t FramebufferPhys() { return g_state.fb_phys; }
uint32_t Pitch() { return g_state.pitch; }

void UpdateRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!g_state.ready || !ClipToScreen(x, y, w, h)) return;
    const uint32_t cmd[5] = {SVGA_CMD_UPDATE, x, y, w, h};
    if (!FifoWrite(cmd, 5)) {
        // FIFO stuck: make sure the screen still gets refreshed eventually.
        SyncAndWait();
        (void)FifoWrite(cmd, 5);
    }
}

bool FillRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    if (!g_state.ready || (g_state.caps & kCapRectFill) == 0) return false;
    if (!ClipToScreen(x, y, w, h)) return true;
    const uint32_t cmd[6] = {SVGA_CMD_RECT_FILL, color, x, y, w, h};
    return FifoWrite(cmd, 6);
}

bool CopyRect(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t w, uint32_t h) {
    if (!g_state.ready || (g_state.caps & kCapRectCopy) == 0) return false;
    uint32_t sx = src_x, sy = src_y;
    if (!ClipToScreen(sx, sy, w, h)) return true;
    if (!ClipToScreen(dst_x, dst_y, w, h)) return true;
    const uint32_t cmd[7] = {SVGA_CMD_RECT_COPY, src_x, src_y, dst_x, dst_y, w, h};
    return FifoWrite(cmd, 7);
}

void Flush() {
    if (!g_state.ready) return;
    RegWrite(SVGA_REG_SYNC, 1u);
}

bool HasHardwareCursor() {
    const uint32_t need = kCapCursor | kCapCursorBypass;
    return g_state.ready && (g_state.caps & need) == need;
}

bool DefineCursor(const uint32_t* argb, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y) {
    if (!HasHardwareCursor() || !argb || width == 0 || height == 0) return false;
    if (width > kMaxCursorDim || height > kMaxCursorDim) return false;

    // Rows of the 1bpp AND mask are padded to 32 bits; using a 32-aligned
    // width keeps that padding identical to a byte-aligned layout.
    const uint32_t cw = (width + 31u) & ~31u;
    const uint32_t maskWords = (cw / 32u) * height;
    const uint32_t imageWords = cw * height;
    static uint32_t cmd[8 + (kMaxCursorDim / 32u) * kMaxCursorDim + kMaxCursorDim * kMaxCursorDim];

    cmd[0] = SVGA_CMD_DEFINE_CURSOR;
    cmd[1] = 0;          // cursor id
    cmd[2] = hot_x;
    cmd[3] = hot_y;
    cmd[4] = cw;
    cmd[5] = height;
    cmd[6] = 1;          // AND mask depth
    uint32_t* mask = &cmd[8];
    cmd[7] = 32;         // XOR image depth
    uint32_t* image = mask + maskWords;
    for (uint32_t i = 0; i < maskWords; ++i) mask[i] = 0;

    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < cw; ++x) {
            const uint32_t px = (x < width) ? argb[y * width + x] : 0u;
            const bool transparent = (px >> 24) == 0;
            // Mask bits are MSB-first within each byte, bytes in memory order.
            if (transparent) {
                uint32_t bit = ((x % 32u) / 8u) * 8u + (7u - (x % 8u));
                mask[y * (cw / 32u) + x / 32u] |= (1u << bit);
            }
            image[y * cw + x] = transparent ? 0u : (px & 0x00FFFFFFu);
        }
    }
    // Header is 8 words (command + 7 arguments).
    if (!FifoWrite(cmd, 8 + maskWords + imageWords)) return false;
    SyncAndWait();
    g_state.cursor_defined = true;
    return true;
}

void MoveCursor(int32_t x, int32_t y, bool visible) {
    if (!g_state.cursor_defined) return;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    RegWrite(SVGA_REG_CURSOR_ID, 0);
    RegWrite(SVGA_REG_CURSOR_X, (uint32_t)x);
    RegWrite(SVGA_REG_CURSOR_Y, (uint32_t)y);
    RegWrite(SVGA_REG_CURSOR_ON, visible ? SVGA_CURSOR_ON_SHOW : SVGA_CURSOR_ON_HIDE);
}

} // namespace vmsvga
} // namespace gpu
} // namespace drivers
} // namespace kos
