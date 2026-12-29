// virtio-gpu: PCI transport and control queue (#45), VirGL contexts (#46),
// resources, transfers and fences (#47), drawing (#48). See
// include/drivers/gpu/virtio_gpu.hpp and kernel/docs/virtio_gpu.md.

#include <hwinfo/pci_store.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <drivers/gpu/model_gpu.hpp>
#include <drivers/gpu/gfx3d_device.hpp>
#include <drivers/gpu/virtio_display.hpp>
#include <arch/x86/hardware/pci/peripheral_component_intercontroller.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <memory/paging.hpp>
#include <memory/heap.hpp>
#include <console/logger.hpp>
#include <net/netstack.hpp>
#include <lib/stdio.hpp>

using namespace kos::console;
using kos::arch::x86::hardware::pci::PeripheralComponentIntercontroller;
namespace vio = kos::drivers::virtio;

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

namespace {

// Kernel virtual windows for the BARs holding the virtio structures: after
// the HDA registers (0x15040000, 16 KiB). Two BARs at most, 64 KiB each.
constexpr uint32_t kWindowBase[2] = { 0x15080000u, 0x15090000u };
constexpr uint32_t kWindowSize = 0x10000u;

constexpr uint32_t PCI_COMMAND = 0x04;
constexpr uint32_t PCI_BAR0 = 0x10;
constexpr uint32_t PCI_CMD_MEMORY = 0x0002;
constexpr uint32_t PCI_CMD_BUS_MASTER = 0x0004;
constexpr uint32_t PCI_CMD_INTX_DISABLE = 0x0400;     // completions are polled

constexpr uint32_t kCommandTimeoutUs = 500000;
// The first command also waits for QEMU to start its 3D renderer: 0.4 s seen
// with the host's GPU behind D3D12
constexpr uint32_t kFirstCommandTimeoutUs = 5000000;
constexpr uint16_t kQueueEntries = 64;

Info g_info = {};
vio::Device g_dev;
vio::Virtqueue g_ctrl;
vio::DmaBuffer g_cmd_page = {nullptr, 0, 0};   // the command being sent
vio::DmaBuffer g_resp_page = {nullptr, 0, 0};  // and its response
kos::arch::x86::smp::SpinLock g_lock;

VirglReport g_virgl = {};
uint8_t g_capset[VirtioGpuDriver::kMaxResponse];   // the capset answer, read once at boot
constexpr uint32_t kSelfTestCycles = 3;

vio::DmaBuffer g_posted_cmd[VirtioGpuDriver::kPosted], g_posted_resp;   // posted commands, and their answers
static_assert(VirtioGpuDriver::kPosted == 4, "Start allocates their pages");

// Contexts and resources (#47): one Gpu3d, every call under g_3d_lock. Its
// commands take g_lock inside, one at a time.
Gpu3d g_gpu3d;
kos::arch::x86::smp::SpinLock g_3d_lock;

uint32_t g_longest_us = 0;      // that it was held

class Lock3d {
public:
    Lock3d() : flags_(kos::arch::x86::smp::SpinLockIrqSave(g_3d_lock)), since_((uint32_t)kos::net::stack::NowUs()) {}
    explicit Lock3d(uint32_t flags) : flags_(flags), since_((uint32_t)kos::net::stack::NowUs()) {}      // already taken
    ~Lock3d() {
        const uint32_t us = (uint32_t)kos::net::stack::NowUs() - since_;
        if (us > g_longest_us) g_longest_us = us;
        kos::arch::x86::smp::SpinUnlockIrqRestore(g_3d_lock, flags_);
    }
private:
    uint32_t flags_, since_;
};

// Resource backing from the kernel heap, page by page (not necessarily
// contiguous: Gpu3d merges the adjacent pages into ranges)
class HeapDma final : public DmaMemory {
public:
    void* Alloc(uint32_t bytes) override { return kos::memory::Heap::Alloc(bytes, 4096); }
    void Free(void* p, uint32_t) override { kos::memory::Heap::Free(p); }
    uint64_t PagePhys(const void* p) override {
        return (uint64_t)kos::memory::Paging::GetPhys((virt_addr_t)(uintptr_t)p);
    }
};
HeapDma g_dma;

// Probe and contexts send their commands through the control queue
class QueuePort final : public CommandPort {
public:
    uint32_t Command(const void* cmd, uint32_t cmd_len, void* resp, uint32_t resp_len,
                     uint32_t* written) override {
        const uint32_t type = ((const CtrlHeader*)cmd)->type;
        const uint32_t t0 = (uint32_t)kos::net::stack::NowUs();
        const uint32_t r = VirtioGpuDriver::Command(cmd, cmd_len, resp, resp_len, written);
        if (count_busy && type >= cmd::CTX_CREATE) busy_us += (uint32_t)kos::net::stack::NowUs() - t0;
        return r;
    }
    uint32_t Post(const void* cmd, uint32_t len) override { return VirtioGpuDriver::Post(cmd, len); }
    uint32_t Poll(uint32_t t, void* resp, uint32_t len) override { return VirtioGpuDriver::Poll(t, resp, len); }
    void Forget(uint32_t t) override { VirtioGpuDriver::Forget(t); }
    uint32_t busy_us = 0;       // in 3D commands (under g_3d_lock)
    bool count_busy = true;     // off for the memory monitor
};
QueuePort g_port;

// The host card's memory, under g_3d_lock
MemoryMonitor g_monitor;
HostMemory g_memory = { kMemoryUnknown, kMemoryUnknown };
uint32_t g_memory_at = 0;       // when it was read
uint32_t g_memory_us = 0;       // how long that took
bool g_memory_on = false;       // the host can say, and has not failed

Gpu3dResult ReadMemory() {
    const uint32_t t0 = (uint32_t)kos::net::stack::NowUs();
    g_port.count_busy = false;
    const Gpu3dResult r = g_monitor.Read(g_gpu3d, &g_memory);
    g_port.count_busy = true;
    g_memory_at = (uint32_t)kos::net::stack::NowUs();
    g_memory_us = g_memory_at - t0;
    if (r != Gpu3dResult::Ok) g_memory_on = false;
    return r;
}

Gpu3d::Stats OwnStats() {
    Gpu3d::Stats s = g_gpu3d.GetStats();
    if (g_monitor.Open()) {
        if (s.contexts) --s.contexts;
        if (s.resources) { --s.resources; s.bytes -= MemoryMonitor::kBytes; s.device_bytes -= MemoryMonitor::kBytes; }
    }
    return s;
}

void Hex(char* out, uint32_t v, int digits) {
    static const char k[] = "0123456789ABCDEF";
    out[0] = '0'; out[1] = 'x';
    for (int i = 0; i < digits; ++i) out[2 + i] = k[(v >> (4 * (digits - 1 - i))) & 0xF];
    out[2 + digits] = 0;
}

class PciConfig final : public vio::ConfigSpace {
public:
    PciConfig(PeripheralComponentIntercontroller& pci, uint16_t b, uint16_t d, uint16_t f)
        : pci_(pci), b_(b), d_(d), f_(f) {}
    uint32_t Read32(uint32_t off) override { return pci_.Read(b_, d_, f_, off); }
private:
    PeripheralComponentIntercontroller& pci_;
    uint16_t b_, d_, f_;
};

// The structures, mapped: one base pointer per area (nullptr when absent)
class MmioIo final : public vio::RegisterIo {
public:
    constexpr MmioIo() : base_{nullptr, nullptr, nullptr, nullptr}, limit_{0, 0, 0, 0} {}
    void Set(vio::Area a, volatile uint8_t* p, uint32_t length) {
        base_[(int)a] = p;
        limit_[(int)a] = length;
    }
    uint8_t Read8(vio::Area a, uint32_t o) override { return Ok(a, o, 1) ? *(At(a, o)) : 0xFF; }
    uint16_t Read16(vio::Area a, uint32_t o) override {
        return Ok(a, o, 2) ? *(volatile uint16_t*)At(a, o) : 0xFFFF;
    }
    uint32_t Read32(vio::Area a, uint32_t o) override {
        return Ok(a, o, 4) ? *(volatile uint32_t*)At(a, o) : 0xFFFFFFFFu;
    }
    void Write8(vio::Area a, uint32_t o, uint8_t v) override { if (Ok(a, o, 1)) *At(a, o) = v; }
    void Write16(vio::Area a, uint32_t o, uint16_t v) override {
        if (Ok(a, o, 2)) *(volatile uint16_t*)At(a, o) = v;
    }
    void Write32(vio::Area a, uint32_t o, uint32_t v) override {
        if (Ok(a, o, 4)) *(volatile uint32_t*)At(a, o) = v;
    }
    uint32_t NowUs() override { return (uint32_t)kos::net::stack::NowUs(); }
    void Relax() override { __asm__ __volatile__("pause" ::: "memory"); }
private:
    // Accesses stay inside the structure the device described
    bool Ok(vio::Area a, uint32_t o, uint32_t n) const {
        return base_[(int)a] && o + n >= o && o + n <= limit_[(int)a];
    }
    volatile uint8_t* At(vio::Area a, uint32_t o) const { return base_[(int)a] + o; }
    volatile uint8_t* base_[4];
    uint32_t limit_[4];
};

MmioIo g_mmio;

bool FindDevice(PeripheralComponentIntercontroller& pci) {
    for (int bus = 0; bus < 256; ++bus) {
        for (int dev = 0; dev < 32; ++dev) {
            const int functions = pci.DeviceHasFunctions(bus, dev) ? 8 : 1;
            for (int fn = 0; fn < functions; ++fn) {
                auto d = pci.GetDeviceDescriptor(bus, dev, fn);
                if (d.vendor_id == 0xFFFF || d.vendor_id == 0x0000) {
                    if (fn == 0) break;
                    continue;
                }
                if (d.vendor_id != vio::kPciVendorVirtio || d.device_id != kPciDeviceId) continue;
                g_info.bus = (uint16_t)bus;
                g_info.device = (uint16_t)dev;
                g_info.function = (uint16_t)fn;
                g_info.pci_device_id = d.device_id;
                g_info.irq_line = (uint8_t)d.interrupt;
                return true;
            }
        }
    }
    return false;
}

// Base and size of memory BAR `bar`; false (with why) when it cannot be used
bool ReadBar(PeripheralComponentIntercontroller& pci, uint32_t bar, uint32_t* base, uint32_t* size,
             const char** why) {
    const uint16_t b = g_info.bus, d = g_info.device, f = g_info.function;
    const uint32_t off = PCI_BAR0 + 4u * bar;
    const uint32_t lo = pci.Read(b, d, f, off);
    if (lo & 1u) { *why = "a virtio structure is in an I/O BAR"; return false; }
    const bool is64 = ((lo >> 1) & 3u) == 2u;
    if (is64 && (bar == 5 || pci.Read(b, d, f, off + 4) != 0)) { *why = "BAR above 4 GiB"; return false; }
    // Size: write all ones with memory decoding off, read the mask back
    const uint32_t cmd = pci.Read(b, d, f, PCI_COMMAND) & 0xFFFFu;
    pci.Write(b, d, f, PCI_COMMAND, cmd & ~PCI_CMD_MEMORY);
    pci.Write(b, d, f, off, 0xFFFFFFFFu);
    const uint32_t mask = pci.Read(b, d, f, off) & 0xFFFFFFF0u;
    pci.Write(b, d, f, off, lo);
    pci.Write(b, d, f, PCI_COMMAND, cmd);
    *base = lo & 0xFFFFFFF0u;
    *size = mask ? (~mask + 1u) : 0;
    if (!*base || !*size) { *why = "BAR not assigned"; return false; }
    return true;
}

// Map the BARs holding the structures, at most two, and point g_mmio at them
bool MapStructures(PeripheralComponentIntercontroller& pci, const vio::Caps& caps, const char** why) {
    const vio::Region* regions[4] = { &caps.common, &caps.notify, &caps.isr, &caps.device };
    const vio::Area areas[4] = { vio::Area::Common, vio::Area::Notify, vio::Area::Isr, vio::Area::Device };
    int win_bar[2] = { -1, -1 };
    uint32_t win_start[2] = {0, 0}, win_end[2] = {0, 0}, bar_base[2] = {0, 0};
    for (int i = 0; i < 4; ++i) {
        const vio::Region& r = *regions[i];
        if (!r.present) continue;
        int w = (win_bar[0] == r.bar) ? 0 : (win_bar[1] == r.bar) ? 1 : -1;
        if (w < 0) {
            w = win_bar[0] < 0 ? 0 : win_bar[1] < 0 ? 1 : -1;
            if (w < 0) { *why = "virtio structures spread over more than two BARs"; return false; }
            uint32_t size = 0;
            if (!ReadBar(pci, r.bar, &bar_base[w], &size, why)) return false;
            win_bar[w] = r.bar;
            win_start[w] = r.offset;
            win_end[w] = r.offset;
            if ((uint64_t)r.offset + r.length > size) { *why = "a virtio structure lies past its BAR"; return false; }
        } else {
            uint32_t base = 0, size = 0;
            if (!ReadBar(pci, r.bar, &base, &size, why)) return false;
            if ((uint64_t)r.offset + r.length > size) { *why = "a virtio structure lies past its BAR"; return false; }
        }
        if (r.offset < win_start[w]) win_start[w] = r.offset;
        if (r.offset + r.length > win_end[w]) win_end[w] = r.offset + r.length;
    }
    for (int w = 0; w < 2; ++w) {
        if (win_bar[w] < 0) continue;
        win_start[w] &= ~0xFFFu;
        if (win_end[w] - win_start[w] > kWindowSize) { *why = "virtio structures span more than 64 KiB"; return false; }
        const uint32_t len = (win_end[w] - win_start[w] + 0xFFFu) & ~0xFFFu;
        kos::memory::Paging::MapRange((virt_addr_t)kWindowBase[w], (phys_addr_t)(bar_base[w] + win_start[w]), len,
                                      kos::memory::Paging::Present | kos::memory::Paging::RW |
                                      kos::memory::Paging::CacheDisable);
    }
    for (int i = 0; i < 4; ++i) {
        const vio::Region& r = *regions[i];
        if (!r.present) continue;
        const int w = (win_bar[0] == r.bar) ? 0 : 1;
        g_mmio.Set(areas[i], (volatile uint8_t*)(uintptr_t)(kWindowBase[w] + (r.offset - win_start[w])), r.length);
    }
    return true;
}

void SetCommand(PeripheralComponentIntercontroller& pci, bool bus_master) {
    const uint16_t b = g_info.bus, d = g_info.device, f = g_info.function;
    uint32_t cmd = pci.Read(b, d, f, PCI_COMMAND) & 0xFFFFu;
    cmd |= PCI_CMD_MEMORY | PCI_CMD_INTX_DISABLE;
    cmd = bus_master ? (cmd | PCI_CMD_BUS_MASTER) : (cmd & ~PCI_CMD_BUS_MASTER);
    pci.Write(b, d, f, PCI_COMMAND, cmd);
}

// Stop: FAILED and reset (the device no longer touches our pages, which are
// never freed in case it ignored the reset), bus mastering off
void GiveUp(PeripheralComponentIntercontroller* pci, const char* why) {
    g_dev.Fail();
    if (pci) SetCommand(*pci, false);
    g_info.stage = Stage::Failed;
    g_info.why = why;
    kos::hwinfo::BindPciDriver(uint8_t(g_info.bus), uint8_t(g_info.device), uint8_t(g_info.function),
                               "virtio-gpu", kos::hwinfo::pci::DriverState::Failed);
    Logger::LogKV("virtio-gpu: not used", why);
}

bool AllocPage(vio::DmaBuffer* out) {
    void* p = kos::memory::Heap::Alloc(4096, 4096);
    if (!p) return false;
    const uint32_t phys = (uint32_t)kos::memory::Paging::GetPhys((virt_addr_t)(uintptr_t)p);
    if (!phys) return false;
    out->virt = p;
    out->phys = phys;
    out->size = 4096;
    return true;
}

void CopyBytes(void* dst, const void* src, uint32_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    for (uint32_t i = 0; i < n; ++i) d[i] = s[i];
}

} // namespace

const char* ResponseName(uint32_t type) {
    switch (type) {
        case resp::OK_NODATA: return "OK_NODATA";
        case resp::OK_DISPLAY_INFO: return "OK_DISPLAY_INFO";
        case resp::OK_CAPSET_INFO: return "OK_CAPSET_INFO";
        case resp::OK_CAPSET: return "OK_CAPSET";
        case resp::ERR_UNSPEC: return "ERR_UNSPEC";
        case resp::ERR_OUT_OF_MEMORY: return "ERR_OUT_OF_MEMORY";
        case resp::ERR_INVALID_SCANOUT_ID: return "ERR_INVALID_SCANOUT_ID";
        case resp::ERR_INVALID_RESOURCE_ID: return "ERR_INVALID_RESOURCE_ID";
        case resp::ERR_INVALID_CONTEXT_ID: return "ERR_INVALID_CONTEXT_ID";
        case resp::ERR_INVALID_PARAMETER: return "ERR_INVALID_PARAMETER";
        case 0: return "no response";
        default: return "unknown response";
    }
}

VirtioGpuDriver::VirtioGpuDriver() {}

const Info& VirtioGpuDriver::GetInfo() { return g_info; }
bool VirtioGpuDriver::Ready() { return g_info.stage == Stage::Ready; }
bool VirtioGpuDriver::Ready3d() { return Ready() && Passed3d(); }
bool VirtioGpuDriver::Passed3d() {
    return g_info.three_d == Virgl3d::Ready && g_info.resources_tried &&
           g_info.resources == Gpu3dResult::Ok && g_info.draw_tried &&
           g_info.draw.result == Gpu3dResult::Ok;
}
bool VirtioGpuDriver::ReadyScene() {
    return Ready3d() && g_info.scene_tried && g_info.scene.result == Gpu3dResult::Ok;
}
const VirglReport& VirtioGpuDriver::GetVirgl() { return g_virgl; }

HostMemory VirtioGpuDriver::Memory() {
    Lock3d l;
    if (g_memory_on && (uint32_t)kos::net::stack::NowUs() - g_memory_at >= kMemoryMaxAgeUs) ReadMemory();
    return g_memory;
}

uint32_t VirtioGpuDriver::BusyUs() {
    Lock3d l;
    return g_port.busy_us;
}

bool VirtioGpuDriver::OpenContext(const char* name, uint32_t* ctx_id) {
    if (ctx_id) *ctx_id = 0;
    if (!ctx_id || !Ready3d()) return false;
    Lock3d l;
    const bool ok = g_gpu3d.OpenContext(name, ctx_id) == Gpu3dResult::Ok;
    g_info.contexts_open = OwnStats().contexts;
    return ok;
}

void VirtioGpuDriver::CloseContext(uint32_t ctx_id) {
    Lock3d l;
    g_gpu3d.CloseContext(ctx_id);
    g_info.contexts_open = OwnStats().contexts;
}

Gpu3dResult VirtioGpuDriver::CreateResource(uint32_t ctx, ResourceKind kind, uint32_t width, uint32_t height,
                                            uint32_t* res) {
    Lock3d l;
    return g_gpu3d.CreateResource(ctx, kind, width, height, res);
}

Gpu3dResult VirtioGpuDriver::DestroyResource(uint32_t ctx, uint32_t res) {
    Lock3d l;
    return g_gpu3d.DestroyResource(ctx, res);
}

uint8_t* VirtioGpuDriver::ResourceData(uint32_t ctx, uint32_t res, uint32_t* bytes, uint32_t* stride) {
    Lock3d l;
    return g_gpu3d.Data(ctx, res, bytes, stride);
}

Gpu3dResult VirtioGpuDriver::Upload(uint32_t ctx, uint32_t res, const Region* region) {
    Lock3d l;
    return g_gpu3d.Upload(ctx, res, region);
}

Gpu3dResult VirtioGpuDriver::Download(uint32_t ctx, uint32_t res, const Region* region) {
    Lock3d l;
    return g_gpu3d.Download(ctx, res, region);
}

Gpu3dResult VirtioGpuDriver::Fence(uint32_t ctx) {
    Lock3d l;
    return g_gpu3d.Fence(ctx);
}

Gpu3dResult VirtioGpuDriver::Submit(uint32_t ctx, const uint32_t* dwords, uint32_t count) {
    Lock3d l;
    return g_gpu3d.Submit(ctx, dwords, count);
}

Gpu3dResult VirtioGpuDriver::With3d(Gpu3dResult (*fn)(Gpu3d& gpu, void* arg), void* arg) {
    Lock3d l;
    const Gpu3dResult r = fn(g_gpu3d, arg);
    g_info.contexts_open = OwnStats().contexts;
    return r;
}

bool VirtioGpuDriver::TryWith3d(Gpu3dResult (*fn)(Gpu3d& gpu, void* arg), void* arg, uint32_t wait_us, Gpu3dResult* out) {
    const uint32_t t0 = (uint32_t)kos::net::stack::NowUs();
    for (;;) {
        uint32_t flags;
        if (kos::arch::x86::smp::TrySpinLockIrqSave(g_3d_lock, flags)) {
            Lock3d l(flags);
            *out = fn(g_gpu3d, arg);
            g_info.contexts_open = OwnStats().contexts;
            return true;
        }
        if ((uint32_t)kos::net::stack::NowUs() - t0 >= wait_us) return false;
        __asm__ __volatile__("pause" ::: "memory");
    }
}

Gpu3d::Stats VirtioGpuDriver::ResourceStats() {
    Lock3d l;
    return OwnStats();
}

bool VirtioGpuDriver::OwnsFramebuffer(uint32_t phys) {
    if (g_info.stage == Stage::Absent || !phys) return false;
    PeripheralComponentIntercontroller pci;
    for (uint32_t bar = 0; bar < 6; ++bar) {
        const uint32_t v = pci.Read(g_info.bus, g_info.device, g_info.function, PCI_BAR0 + 4u * bar);
        if (!(v & 1u) && (v & 0xFFFFFFF0u) == phys) return true;        // it starts the video memory
    }
    return false;
}

void VirtioGpuDriver::Abandon(const char* why) {
    const uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(g_lock);
    if (g_info.stage == Stage::Ready) GiveUp(nullptr, why);
    kos::arch::x86::smp::SpinUnlockIrqRestore(g_lock, flags);
}

uint32_t VirtioGpuDriver::Command(const void* cmd, uint32_t cmd_len, void* resp, uint32_t resp_len,
                                  uint32_t* written) {
    if (written) *written = 0;
    if (!cmd || !resp || cmd_len < sizeof(CtrlHeader) || resp_len < sizeof(CtrlHeader) ||
        cmd_len > kMaxCommand || resp_len > kMaxResponse) return 0;
    const uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(g_lock);
    uint32_t type = 0;
    if (g_info.stage == Stage::Ready) {
        uint8_t* out = (uint8_t*)g_cmd_page.virt;
        uint8_t* in = (uint8_t*)g_resp_page.virt;
        CopyBytes(out, cmd, cmd_len);
        for (uint32_t i = 0; i < resp_len; ++i) in[i] = 0;
        const vio::Segment segs[2] = {
            { g_cmd_page.phys, cmd_len, false },
            { g_resp_page.phys, resp_len, true },
        };
        uint32_t got = 0;
        const uint32_t limit = g_info.commands++ ? kCommandTimeoutUs : kFirstCommandTimeoutUs;
        const vio::QueueResult r = g_ctrl.Call(segs, 2, limit, &got);
        if (r == vio::QueueResult::Ok && got >= sizeof(CtrlHeader)) {
            CopyBytes(resp, in, resp_len);
            type = ((const CtrlHeader*)in)->type;
            if (type >= resp::ERR_UNSPEC) ++g_info.errors; else ++g_info.ok;
            if (written) *written = got < resp_len ? got : resp_len;
        } else {
            if (r == vio::QueueResult::Timeout) ++g_info.timeouts; else ++g_info.errors;
            GiveUp(nullptr, r == vio::QueueResult::Ok ? "response shorter than its header" : vio::QueueResultName(r));
        }
    }
    kos::arch::x86::smp::SpinUnlockIrqRestore(g_lock, flags);
    return type;
}

namespace {

// Posted commands (#276), under g_lock. A ticket is the slot's number and how
// many times it was used, so that an old one finds nothing
struct Posted { uint8_t state; uint16_t head; uint32_t uses, since; };
constexpr uint32_t kPostedSlowUs = 500000;       // then it is asked whether it needs a reset
enum : uint8_t { kSlotFree = 0, kSlotSent, kSlotForgotten };
Posted g_posted[VirtioGpuDriver::kPosted];

volatile uint8_t* PostedAnswer(uint32_t i) { return (uint8_t*)g_posted_resp.virt + 64 * i; }

// Asks the queue for one. Pending, or: free again, with *type its answer, 0
// when the device is lost
bool PostedDone(uint32_t i, uint32_t* type) {
    Posted& p = g_posted[i];
    *type = 0;
    if (g_info.stage != Stage::Ready) { p.state = kSlotFree; return true; }
    uint32_t got = 0;
    const uint32_t age = (uint32_t)kos::net::stack::NowUs() - p.since;
    vio::QueueResult r = g_ctrl.Poll(p.head, &got, age > kPostedSlowUs);
    if (r == vio::QueueResult::Pending) {
        if (age < VirtioGpuDriver::kPostedLostUs) return false;
        r = vio::QueueResult::Timeout;
    }
    p.state = kSlotFree;
    if (r == vio::QueueResult::Ok && got >= sizeof(CtrlHeader)) {
        *type = ((volatile CtrlHeader*)PostedAnswer(i))->type;
        if (*type >= resp::ERR_UNSPEC) ++g_info.errors; else ++g_info.ok;
        return true;
    }
    if (r == vio::QueueResult::Timeout) ++g_info.timeouts; else ++g_info.errors;
    GiveUp(nullptr, r == vio::QueueResult::Ok ? "response shorter than its header" : vio::QueueResultName(r));
    return true;
}

// The slot of a ticket still in use, or kPosted
uint32_t PostedSlot(uint32_t ticket) {
    const uint32_t i = ticket % 16 - 1;
    return i < VirtioGpuDriver::kPosted && g_posted[i].state == kSlotSent && g_posted[i].uses == ticket / 16 ? i : VirtioGpuDriver::kPosted;
}

} // namespace

uint32_t VirtioGpuDriver::Post(const void* cmd, uint32_t cmd_len) {
    if (!cmd || cmd_len < sizeof(CtrlHeader) || cmd_len > kMaxCommand) return CommandPort::kNoDevice;
    const uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(g_lock);
    uint32_t slot = kPosted, type;
    for (uint32_t i = 0; i < kPosted; ++i) {
        if (g_posted[i].state == kSlotForgotten) PostedDone(i, &type);
        if (g_posted[i].state == kSlotFree && slot == kPosted) slot = i;
    }
    uint32_t ticket = CommandPort::kNoRoom;
    if (g_info.stage != Stage::Ready) ticket = CommandPort::kNoDevice;
    else if (slot < kPosted) {
        Posted& p = g_posted[slot];
        CopyBytes(g_posted_cmd[slot].virt, cmd, cmd_len);
        for (uint32_t i = 0; i < sizeof(CtrlHeader); ++i) PostedAnswer(slot)[i] = 0;
        const vio::Segment segs[2] = {
            { g_posted_cmd[slot].phys, cmd_len, false },
            { g_posted_resp.phys + 64 * slot, sizeof(CtrlHeader), true },
        };
        if (g_ctrl.Submit(segs, 2, &p.head) == vio::QueueResult::Ok) {
            ++g_info.commands;
            p.state = kSlotSent;
            p.uses = (p.uses + 1) & 0x0FFFFFFu;
            p.since = (uint32_t)kos::net::stack::NowUs();
            ticket = p.uses * 16 + slot + 1;
        }
    }
    kos::arch::x86::smp::SpinUnlockIrqRestore(g_lock, flags);
    return ticket;
}

uint32_t VirtioGpuDriver::Poll(uint32_t ticket, void* resp, uint32_t resp_len) {
    const uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(g_lock);
    uint32_t type = 0;
    const uint32_t i = PostedSlot(ticket);
    if (i < kPosted) {
        if (!PostedDone(i, &type)) type = CommandPort::kPending;
        else if (type) CopyBytes(resp, (const void*)PostedAnswer(i), resp_len < sizeof(CtrlHeader) ? resp_len : sizeof(CtrlHeader));
    }
    kos::arch::x86::smp::SpinUnlockIrqRestore(g_lock, flags);
    return type;
}

void VirtioGpuDriver::Forget(uint32_t ticket) {
    const uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(g_lock);
    const uint32_t i = PostedSlot(ticket);
    if (i < kPosted) g_posted[i].state = kSlotForgotten;
    kos::arch::x86::smp::SpinUnlockIrqRestore(g_lock, flags);
}

uint32_t VirtioGpuDriver::LongestLockUs(bool clear) {
    uint32_t us;
    {
        Lock3d l;
        us = g_longest_us;
    }
    if (clear) {
        const uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(g_3d_lock);
        g_longest_us = 0;
        kos::arch::x86::smp::SpinUnlockIrqRestore(g_3d_lock, flags);
    }
    return us;
}

namespace {

void DescribeMemory(char* out, uint32_t size) {
    const HostMemory m = g_memory;
    char total[24], free_[24];
    if (m.total_kib == kMemoryUnknown) kos::sys::snprintf(total, sizeof total, "unknown");
    else kos::sys::snprintf(total, sizeof total, "%u MiB", m.total_kib / 1024);
    if (m.free_kib == kMemoryUnknown) kos::sys::snprintf(free_, sizeof free_, "unknown");
    else kos::sys::snprintf(free_, sizeof free_, "%u MiB", m.free_kib / 1024);
    kos::sys::snprintf(out, size, "total %s, available to KOs %s (asked in %u us)", total, free_, g_memory_us);
}

// The scene (#50), drawn by the device and by the CPU renderer, compared
void SceneAtBoot() {
    SceneReport& s = g_info.scene;
    char line[160];
    uint32_t* work = (uint32_t*)kos::memory::Heap::Alloc(SceneCheck::kWorkBytes, 16);
    if (!work) { Logger::Log("virtio-gpu: depth and textures not checked: no memory"); return; }
    const uint32_t t0 = (uint32_t)kos::net::stack::NowUs();
    {
        Lock3d l;
        SceneTest(g_gpu3d, work, &s);
    }
    g_info.scene_us = (uint32_t)kos::net::stack::NowUs() - t0;
    g_info.scene_tried = true;
    kos::memory::Heap::Free(work);
    if (s.result == Gpu3dResult::Ok) {
        kos::sys::snprintf(line, sizeof line, "%ux%u, against the CPU renderer: %u pixels the same, %u moved, %u wrong; %u us",
                           SceneCheck::kWidth, SceneCheck::kHeight, s.same, s.moved, s.wrong, g_info.scene_us);
        Logger::LogKV("virtio-gpu.scene", line);
        Logger::LogStatus("virtio-gpu: depth and textures ready", true);
        return;
    }
    kos::sys::snprintf(line, sizeof line, "%s at %s; %u moved, %u wrong, first %u,%u is 0x%x, expected 0x%x",
                       Gpu3dResultName(s.result), s.step ? s.step : "?", s.moved, s.wrong, s.bad_x, s.bad_y, s.got, s.want);
    Logger::LogKV("virtio-gpu: depth and textures not used", line);
}

// The triangle (#48): the device draws it, the CPU only checks the pixels
void DrawAtBoot() {
    DrawReport& d = g_info.draw;
    const uint32_t t0 = (uint32_t)kos::net::stack::NowUs();
    Gpu3d::Stats gs;
    {
        Lock3d l;
        DrawTest(g_gpu3d, &d);
        gs = g_gpu3d.GetStats();
    }
    g_info.draw_us = (uint32_t)kos::net::stack::NowUs() - t0;
    g_info.draw_tried = true;
    char line[160];
    if (d.result == Gpu3dResult::Ok) {
        kos::sys::snprintf(line, sizeof line, "triangle %ux%u: %u DRAW_VBO in %u submits, %u us",
                           d.width, d.height, d.draws, d.submits, g_info.draw_us);
        Logger::LogKV("virtio-gpu.draw", line);
        char c[12], b[12];
        Hex(c, d.center, 8); Hex(b, d.background, 8);
        kos::sys::snprintf(line, sizeof line, "correct pixels: %u inside, %u outside (%u at edges not judged); center %s, background %s",
                           d.inside, d.outside, d.edge, c, b);
        Logger::LogKV("virtio-gpu.draw", line);
        kos::sys::snprintf(line, sizeof line, "VirGL, drawn by the host with \"%s\" (%s)",
                           g_virgl.caps.renderer[0] ? g_virgl.caps.renderer : "-", HostRendererName(g_virgl.host));
        Logger::LogKV("virtio-gpu.draw-backend", line);
        // A software renderer would report the host's RAM: not a card's memory
        if ((g_virgl.caps.bits_v2 & CAP_V2_MEMINFO) && g_virgl.host != HostRenderer::Software) {
            Gpu3dResult r;
            {
                Lock3d l;
                g_memory_on = true;
                r = ReadMemory();
            }
            if (r == Gpu3dResult::Ok) DescribeMemory(line, sizeof line);
            else kos::sys::snprintf(line, sizeof line, "not read: %s", Gpu3dResultName(r));
            Logger::LogKV("virtio-gpu.host-memory", line);
        }
        Logger::LogStatus("virtio-gpu: VirGL 3D ready (virtual GPU)", true);
        SceneAtBoot();
        return;
    }
    if (d.result == Gpu3dResult::Mismatch) {
        char got[12], want[12];
        Hex(got, d.got, 8); Hex(want, d.want, 8);
        kos::sys::snprintf(line, sizeof line, "%s at %s, pixel %u,%u is %s, expected %s",
                           Gpu3dResultName(d.result), d.step ? d.step : "?", d.bad_x, d.bad_y, got, want);
    } else {
        kos::sys::snprintf(line, sizeof line, "%s at %s; command 0x%x answered %s",
                           Gpu3dResultName(d.result), d.step ? d.step : "?",
                           gs.last_command, ResponseName(gs.last_response));
    }
    Logger::LogKV("virtio-gpu: 3D not used: drawing failed", line);
}

void Start() {
    PeripheralComponentIntercontroller pci;
    g_info.stage = Stage::Absent;
    if (!FindDevice(pci)) {
        Logger::Log("virtio-gpu: none");
        return;
    }
    g_info.stage = Stage::Found;
    char loc[32], bb[12], db[12];
    Hex(bb, g_info.bus, 2); Hex(db, g_info.device, 2);
    kos::sys::snprintf(loc, sizeof loc, "%s:%s.%u", bb + 2, db + 2, g_info.function);
    Logger::LogKV("virtio-gpu: found at", loc);

    PciConfig cfg(pci, g_info.bus, g_info.device, g_info.function);
    vio::Caps caps;
    const vio::CapResult cr = vio::ParseCaps(cfg, &caps);
    if (cr != vio::CapResult::Ok) { GiveUp(&pci, vio::CapResultName(cr)); return; }
    const char* why = nullptr;
    SetCommand(pci, false);
    if (!MapStructures(pci, caps, &why)) { GiveUp(&pci, why); return; }

    kos::net::stack::EnsureClock();         // bounded waits need the clock
    const vio::InitResult ir = g_dev.Init(g_mmio, caps.notify_multiplier, F_VIRGL, 0);
    g_info.features_offered = g_dev.Offered();
    if (ir != vio::InitResult::Ok) { GiveUp(&pci, vio::InitResultName(ir)); return; }
    g_info.features_accepted = g_dev.Features();
    g_info.num_queues = g_dev.NumQueues();

    if (caps.device.present && caps.device.length >= sizeof(Config)) {
        Config c = {};
        if (g_dev.ReadDeviceConfig(0, &c, sizeof c)) {
            g_info.num_scanouts = c.num_scanouts;
            g_info.num_capsets = c.num_capsets;
        }
    }

    vio::DmaBuffer qmem;
    if (!AllocPage(&qmem) || !AllocPage(&g_cmd_page) || !AllocPage(&g_resp_page) || !AllocPage(&g_posted_resp) ||
        !AllocPage(&g_posted_cmd[0]) || !AllocPage(&g_posted_cmd[1]) || !AllocPage(&g_posted_cmd[2]) || !AllocPage(&g_posted_cmd[3])) { GiveUp(&pci, "no memory for the queue"); return; }
    SetCommand(pci, true);
    const vio::QueueResult qr = g_dev.SetupQueue(kControlQueue, qmem, kQueueEntries, &g_ctrl);
    if (qr != vio::QueueResult::Ok) { GiveUp(&pci, vio::QueueResultName(qr)); return; }
    g_info.control_queue_size = g_ctrl.Size();
    g_dev.DriverOk();
    if (g_dev.Status() & vio::status::DEVICE_NEEDS_RESET) { GiveUp(&pci, "the device needs a reset"); return; }
    g_info.stage = Stage::Ready;
    kos::hwinfo::BindPciDriver(uint8_t(g_info.bus), uint8_t(g_info.device), uint8_t(g_info.function),
                               "virtio-gpu", kos::hwinfo::pci::DriverState::Active);

    // The simple query: the display information
    CtrlHeader q = {};
    q.type = cmd::GET_DISPLAY_INFO;
    static RespDisplayInfo di;
    const uint32_t t0 = (uint32_t)kos::net::stack::NowUs();
    const uint32_t type = VirtioGpuDriver::Command(&q, sizeof q, &di, sizeof di);
    g_info.query_us = (uint32_t)kos::net::stack::NowUs() - t0;
    if (type != resp::OK_DISPLAY_INFO) {
        if (g_info.stage == Stage::Ready) GiveUp(&pci, "GET_DISPLAY_INFO was refused");
        Logger::LogKV("virtio-gpu: GET_DISPLAY_INFO answered", ResponseName(type));
        return;
    }
    for (uint32_t i = 0; i < kMaxScanouts; ++i) {
        if (!di.pmodes[i].enabled) continue;
        if (!g_info.scanouts_enabled) {
            g_info.first_width = di.pmodes[i].r.width;
            g_info.first_height = di.pmodes[i].r.height;
        }
        ++g_info.scanouts_enabled;
    }
    char line[160];
    kos::sys::snprintf(line, sizeof line, "%u queues, control queue %u entries, %u scanout(s), %u capset(s)",
                       g_info.num_queues, g_info.control_queue_size, g_info.num_scanouts, g_info.num_capsets);
    Logger::LogKV("virtio-gpu", line);
    kos::sys::snprintf(line, sizeof line, "%s, virgl %s",
                       (g_info.features_accepted & vio::kFeatureVersion1) ? "VirtIO 1.0" : "?",
                       (g_info.features_offered & F_VIRGL) ? "offered" : "not offered");
    Logger::LogKV("virtio-gpu.features", line);
    kos::sys::snprintf(line, sizeof line, "%u enabled, first %ux%u, answered in %u us",
                       g_info.scanouts_enabled, g_info.first_width, g_info.first_height, g_info.query_us);
    Logger::LogKV("virtio-gpu.display", line);
    Logger::LogStatus("virtio-gpu: control queue ready", true);

    // 3D (#46): only with VIRGL, a VirGL capset and a context that answers
    const uint32_t t1 = (uint32_t)kos::net::stack::NowUs();
    Probe(g_port, (g_info.features_accepted & F_VIRGL) != 0, g_info.num_capsets, VirtioGpuDriver::kMaxContexts,
          g_capset, sizeof g_capset, &g_virgl);
    g_info.three_d_us = (uint32_t)kos::net::stack::NowUs() - t1;
    g_info.three_d = g_virgl.result;
    const VirglReport& v = g_virgl;
    if (v.result == Virgl3d::Ready) {
        kos::sys::snprintf(line, sizeof line, "capset %s v%u (%u bytes), GLSL %u, %u render targets, tex %u",
                           v.caps.capset_id == capset::VIRGL2 ? "VIRGL2" : "VIRGL", v.caps.capset_version,
                           v.caps.size, v.caps.glsl_level, v.caps.max_render_targets, v.caps.max_texture_2d_size);
        Logger::LogKV("virtio-gpu.virgl", line);
        kos::sys::snprintf(line, sizeof line, "\"%s\" (%s)", v.caps.renderer[0] ? v.caps.renderer : "-",
                           HostRendererName(v.host));
        Logger::LogKV("virtio-gpu.host-renderer", line);
        kos::sys::snprintf(line, sizeof line, "context created, used and destroyed in %u us", g_info.three_d_us);
        Logger::LogKV("virtio-gpu.3d", line);

        // Resources (#47): create, transfer, fence, read back and free, a few times
        const uint32_t max_texture = v.caps.max_texture_2d_size;
        SelfTestReport st;
        const uint32_t t2 = (uint32_t)kos::net::stack::NowUs();
        {
            Lock3d l;
            g_gpu3d.Init(&g_port, &g_dma, max_texture);
            SelfTest(g_gpu3d, kSelfTestCycles, &st);
        }
        g_info.resources_us = (uint32_t)kos::net::stack::NowUs() - t2;
        g_info.resources_tried = true;
        g_info.resources = st.result;
        g_info.resources_step = st.step;
        g_info.resources_kind = st.kind;
        if (st.result == Gpu3dResult::Ok) {
            kos::sys::snprintf(line, sizeof line, "%u cycles: %u resources, %u transfers, %u fences in %u us",
                               st.cycles_done, st.resources, st.transfers, st.fences, g_info.resources_us);
            Logger::LogKV("virtio-gpu.resources", line);
            DrawAtBoot();
        } else {
            const Gpu3d::Stats& gs = g_gpu3d.GetStats();
            kos::sys::snprintf(line, sizeof line, "%s at %s (%s), cycle %u; command 0x%x answered %s",
                               Gpu3dResultName(st.result), st.step ? st.step : "?", ResourceKindName(st.kind),
                               st.cycles_done + 1, gs.last_command, ResponseName(gs.last_response));
            Logger::LogKV("virtio-gpu: 3D not used: resources failed", line);
            if (st.step && st.step[0] == 'c' && st.step[1] == 'o') {
                kos::sys::snprintf(line, sizeof line, "byte %u read back as 0x%x, sent 0x%x",
                                   st.mismatch_offset, st.mismatch_got, st.mismatch_want);
                Logger::LogKV("virtio-gpu.resources", line);
            }
        }
    } else {
        Logger::LogKV("virtio-gpu: 3D not used", Virgl3dName(v.result));
        if (v.failed_command) Logger::LogKV("virtio-gpu.3d answered", ResponseName(v.failed_response));
    }
}

} // namespace

void VirtioGpuDriver::Activate() {
    Start();
    gfx3d_device::Install();        // whatever happened: programs are told why there is no 3D
}

int32_t VirtioGpuDriver::Query(kos_gpu_info_t* out) {
    // The first version ended before memory_total_kib
    if (!out || out->struct_size < __builtin_offsetof(kos_gpu_info_t, memory_total_kib)) return -1;
    kos_gpu_info_t full = {};
    full.struct_size = out->struct_size;
    const uint32_t n = out->struct_size < sizeof full ? out->struct_size : sizeof full;
    if (g_info.stage != Stage::Absent) FillInfo(&full);
    CopyBytes(out, &full, n);
    return 0;
}

void VirtioGpuDriver::FillInfo(kos_gpu_info_t* out) {
    const Info& i = g_info;
    out->bus = i.bus;
    out->device = i.device;
    out->function = i.function;
    out->vendor_id = vio::kPciVendorVirtio;
    out->device_id = i.pci_device_id;
    const char* why = "";
    if (i.stage != Stage::Ready) {
        out->state = KOS_GPU_NOT_STARTED;
        why = i.why ? i.why : "not started";
    } else if (Ready3d()) {
        out->state = KOS_GPU_READY_3D;
    } else {
        out->state = KOS_GPU_NO_3D;
        why = i.three_d != Virgl3d::Ready ? Virgl3dName(i.three_d)
            : !i.resources_tried ? "3D not tested"
            : i.resources != Gpu3dResult::Ok ? Gpu3dResultName(i.resources)
            : Gpu3dResultName(i.draw.result);
    }
    kos::sys::snprintf(out->reason, sizeof out->reason, "%s", why);
    if (i.three_d == Virgl3d::Ready) {
        const VirglCaps& c = g_virgl.caps;
        out->glsl = c.glsl_level;
        out->max_texture = c.max_texture_2d_size;
        out->host = g_virgl.host == HostRenderer::Software ? KOS_GPU_HOST_SOFTWARE
                  : g_virgl.host == HostRenderer::Reported ? KOS_GPU_HOST_REPORTED : KOS_GPU_HOST_UNKNOWN;
        kos::sys::snprintf(out->renderer, sizeof out->renderer, "%s", c.renderer);
    }
    const Gpu3d::Stats s = ResourceStats();
    out->contexts = s.contexts;
    out->resources = s.resources;
    out->resource_kib = s.bytes / 1024;
    out->draws = s.draws;
    const HostMemory m = Memory();
    out->memory_total_kib = m.total_kib;
    out->memory_free_kib = m.free_kib;
    out->busy_us = BusyUs();
}

void VirtioGpuDriver::Describe(LineSink sink, void* ctx) {
    char line[160];
    const Info& i = g_info;
    switch (i.stage) {
        case Stage::Absent:
            sink(ctx, "virtio-gpu: none (QEMU: -device virtio-gpu-pci)");
            return;
        case Stage::Found:  sink(ctx, "virtio-gpu: found, not started"); break;
        case Stage::Failed:
            kos::sys::snprintf(line, sizeof line, "virtio-gpu: failed: %s", i.why ? i.why : "?");
            sink(ctx, line);
            break;
        case Stage::Ready:  sink(ctx, "virtio-gpu: ready (control queue answers)"); break;
    }
    char bb[12], db[12], oh[12], ol[12], ah[12], al[12];
    Hex(bb, i.bus, 2); Hex(db, i.device, 2);
    kos::sys::snprintf(line, sizeof line, "  pci %s:%s.%u, 1af4:%x", bb + 2, db + 2, i.function, i.pci_device_id);
    sink(ctx, line);
    Hex(oh, (uint32_t)(i.features_offered >> 32), 8);
    Hex(ol, (uint32_t)i.features_offered, 8);
    Hex(ah, (uint32_t)(i.features_accepted >> 32), 8);
    Hex(al, (uint32_t)i.features_accepted, 8);
    kos::sys::snprintf(line, sizeof line, "  features offered %s%s, accepted %s%s", oh, ol + 2, ah, al + 2);
    sink(ctx, line);
    kos::sys::snprintf(line, sizeof line, "  VirtIO 1.0 %s, virgl %s",
                       (i.features_accepted & vio::kFeatureVersion1) ? "yes" : "no",
                       (i.features_accepted & F_VIRGL) ? "accepted" :
                       (i.features_offered & F_VIRGL) ? "offered" : "not offered");
    sink(ctx, line);
    if (i.stage == Stage::Absent || i.stage == Stage::Found) return;
    kos::sys::snprintf(line, sizeof line, "  %u queues, control queue %u entries, %u scanout(s), %u capset(s)",
                       i.num_queues, i.control_queue_size, i.num_scanouts, i.num_capsets);
    sink(ctx, line);
    kos::sys::snprintf(line, sizeof line, "  display: %u scanout(s) enabled, first %ux%u",
                       i.scanouts_enabled, i.first_width, i.first_height);
    sink(ctx, line);
    kos::sys::snprintf(line, sizeof line, "  commands %u: %u ok, %u errors, %u timeouts; GET_DISPLAY_INFO in %u us",
                       i.commands, i.ok, i.errors, i.timeouts, i.query_us);
    sink(ctx, line);

    const VirglReport& v = g_virgl;
    for (uint32_t k = 0; k < v.capset_count; ++k) {
        const CapsetInfo& c = v.capsets[k];
        const char* name = c.id == capset::VIRGL ? "VIRGL" : c.id == capset::VIRGL2 ? "VIRGL2" :
                           c.id == capset::GFXSTREAM ? "GFXSTREAM" : c.id == capset::VENUS ? "VENUS" :
                           c.id == capset::CROSS_DOMAIN ? "CROSS_DOMAIN" : "?";
        kos::sys::snprintf(line, sizeof line, "  capset %u: %s (id %u), version %u, %u bytes",
                           k, name, c.id, c.max_version, c.max_size);
        sink(ctx, line);
    }
    const Gpu3d::Stats gs = ResourceStats();
    if (VirtioGpuDriver::Ready3d()) {
        kos::sys::snprintf(line, sizeof line, "  3D: VirGL ready (virtual GPU in QEMU), probe %u us, %u context(s) open",
                           i.three_d_us, gs.contexts);
        sink(ctx, line);
        kos::sys::snprintf(line, sizeof line, "  resources: self-test %u us; %u alive (%u KiB of RAM, %u KiB on the device), %u created, %u destroyed",
                           i.resources_us, gs.resources, gs.bytes / 1024, gs.device_bytes / 1024, gs.created, gs.destroyed);
        sink(ctx, line);
        kos::sys::snprintf(line, sizeof line, "  transfers %u, fences %u (last %u)%s",
                           gs.transfers, gs.fences, (uint32_t)gs.last_fence,
                           (gs.stuck || gs.abandoned_bytes) ? "" : ", nothing stuck");
        sink(ctx, line);
        kos::sys::snprintf(line, sizeof line, "  drawing: boot triangle correct, %u us; %u submits, %u DRAW_VBO since boot",
                           i.draw_us, gs.submits, gs.draws);
        sink(ctx, line);
        if (VirtioGpuDriver::ReadyScene()) {
            kos::sys::snprintf(line, sizeof line, "  depth and textures: boot scene as the CPU's (%u moved, %u wrong of %u), %u us",
                               i.scene.moved, i.scene.wrong, SceneCheck::kWidth * SceneCheck::kHeight, i.scene_us);
        } else {
            kos::sys::snprintf(line, sizeof line, "  depth and textures: no, %s at %s",
                               i.scene_tried ? Gpu3dResultName(i.scene.result) : "not checked",
                               i.scene.step ? i.scene.step : "boot");
        }
        sink(ctx, line);
        modelgpu::Describe(line, sizeof line);
        sink(ctx, line);
        if (gs.stuck || gs.abandoned_bytes) {
            kos::sys::snprintf(line, sizeof line, "  %u resource(s) the device kept, %u KiB abandoned",
                               gs.stuck, gs.abandoned_bytes / 1024);
            sink(ctx, line);
        }
        kos::sys::snprintf(line, sizeof line, "  virgl caps v%u from %s: GLSL %u, %u render targets, %u samples, tex %u",
                           v.caps.max_version, v.caps.capset_id == capset::VIRGL2 ? "VIRGL2" : "VIRGL",
                           v.caps.glsl_level, v.caps.max_render_targets, v.caps.max_samples,
                           v.caps.max_texture_2d_size);
        sink(ctx, line);
        kos::sys::snprintf(line, sizeof line, "  host renderer: \"%s\" (%s)",
                           v.caps.renderer[0] ? v.caps.renderer : "-", HostRendererName(v.host));
        sink(ctx, line);
        const gfx3d_device::Frames shown = gfx3d_device::GetFrames();
        const virtio_display::Stats ds = virtio_display::GetStats();
        if (virtio_display::Active()) {
            kos::sys::snprintf(line, sizeof line, "  desktop: drawn by this device; %u frames, %u without sending pixels, %u uploads (%u KiB)",
                               ds.frames, ds.refreshes, ds.uploads, ds.upload_kib);
        } else {
            kos::sys::snprintf(line, sizeof line, "  desktop: not drawn by this device: %s", ds.why ? ds.why : "?");
        }
        sink(ctx, line);
        kos::sys::snprintf(line, sizeof line, "  program frames: %u shown without a copy, %u by a diagnostic copy; %u read-backs after a draw",
                           shown.on_device, shown.copied, shown.read_back);
        sink(ctx, line);
        const HostMemory m = Memory();
        if (m.total_kib == kMemoryUnknown && m.free_kib == kMemoryUnknown) {
            sink(ctx, "  host card memory: not reported");
        } else {
            char mem[100];
            DescribeMemory(mem, sizeof mem);
            kos::sys::snprintf(line, sizeof line, "  host card memory: %s", mem);
            sink(ctx, line);
        }
        kos::sys::snprintf(line, sizeof line, "  time in 3D commands since boot: %u ms", BusyUs() / 1000);
        sink(ctx, line);
    } else if (i.draw_tried && i.draw.result != Gpu3dResult::Ok) {
        kos::sys::snprintf(line, sizeof line, "  3D: no, the boot triangle failed: %s at %s",
                           Gpu3dResultName(i.draw.result), i.draw.step ? i.draw.step : "?");
        sink(ctx, line);
        if (i.draw.result == Gpu3dResult::Mismatch) {
            Hex(oh, i.draw.got, 8); Hex(ol, i.draw.want, 8);
            kos::sys::snprintf(line, sizeof line, "  pixel %u,%u is %s, expected %s",
                               i.draw.bad_x, i.draw.bad_y, oh, ol);
            sink(ctx, line);
        } else if (gs.last_command) {
            kos::sys::snprintf(line, sizeof line, "  failed command 0x%x answered %s",
                               gs.last_command, ResponseName(gs.last_response));
            sink(ctx, line);
        }
    } else if (i.three_d == Virgl3d::Ready && i.resources_tried && i.resources != Gpu3dResult::Ok) {
        kos::sys::snprintf(line, sizeof line, "  3D: no, the resource self-test failed: %s at %s (%s)",
                           Gpu3dResultName(i.resources), i.resources_step ? i.resources_step : "?",
                           ResourceKindName(i.resources_kind));
        sink(ctx, line);
        if (gs.last_command) {
            kos::sys::snprintf(line, sizeof line, "  failed command 0x%x answered %s",
                               gs.last_command, ResponseName(gs.last_response));
            sink(ctx, line);
        }
    } else {
        kos::sys::snprintf(line, sizeof line, "  3D: no, %s",
                           i.three_d == Virgl3d::Ready ? "it worked until the device failed" : Virgl3dName(i.three_d));
        sink(ctx, line);
        if (v.failed_command) {
            kos::sys::snprintf(line, sizeof line, "  failed command 0x%x answered %s",
                               v.failed_command, ResponseName(v.failed_response));
            sink(ctx, line);
        }
    }
}

}}}} // namespace kos::drivers::gpu::virtio_gpu
