// virtio-gpu: PCI transport and control queue (#45). See
// include/drivers/gpu/virtio_gpu.hpp and kernel/docs/virtio_gpu.md.

#include <drivers/gpu/virtio_gpu.hpp>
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
constexpr uint16_t kQueueEntries = 64;

Info g_info = {};
vio::Device g_dev;
vio::Virtqueue g_ctrl;
vio::DmaBuffer g_io_page = {nullptr, 0, 0};    // command at 0, response at 2048
kos::arch::x86::smp::SpinLock g_lock;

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

uint32_t VirtioGpuDriver::Command(const void* cmd, uint32_t cmd_len, void* resp, uint32_t resp_len,
                                  uint32_t* written) {
    if (written) *written = 0;
    if (!cmd || !resp || cmd_len < sizeof(CtrlHeader) || resp_len < sizeof(CtrlHeader) ||
        cmd_len > kMaxCommand || resp_len > kMaxResponse) return 0;
    const uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(g_lock);
    uint32_t type = 0;
    if (g_info.stage == Stage::Ready) {
        uint8_t* page = (uint8_t*)g_io_page.virt;
        CopyBytes(page, cmd, cmd_len);
        for (uint32_t i = 0; i < resp_len; ++i) page[kMaxCommand + i] = 0;
        const vio::Segment segs[2] = {
            { g_io_page.phys, cmd_len, false },
            { g_io_page.phys + kMaxCommand, resp_len, true },
        };
        uint32_t got = 0;
        ++g_info.commands;
        const vio::QueueResult r = g_ctrl.Call(segs, 2, kCommandTimeoutUs, &got);
        if (r == vio::QueueResult::Ok && got >= sizeof(CtrlHeader)) {
            CopyBytes(resp, page + kMaxCommand, resp_len);
            type = ((const CtrlHeader*)(page + kMaxCommand))->type;
            if (type >= resp::ERR_UNSPEC) ++g_info.errors; else ++g_info.ok;
            if (written) *written = got;
        } else {
            if (r == vio::QueueResult::Timeout) ++g_info.timeouts; else ++g_info.errors;
            GiveUp(nullptr, r == vio::QueueResult::Ok ? "response shorter than its header" : vio::QueueResultName(r));
        }
    }
    kos::arch::x86::smp::SpinUnlockIrqRestore(g_lock, flags);
    return type;
}

void VirtioGpuDriver::Activate() {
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
    if (!AllocPage(&qmem) || !AllocPage(&g_io_page)) { GiveUp(&pci, "no memory for the queue"); return; }
    SetCommand(pci, true);
    const vio::QueueResult qr = g_dev.SetupQueue(kControlQueue, qmem, kQueueEntries, &g_ctrl);
    if (qr != vio::QueueResult::Ok) { GiveUp(&pci, vio::QueueResultName(qr)); return; }
    g_info.control_queue_size = g_ctrl.Size();
    g_dev.DriverOk();
    if (g_dev.Status() & vio::status::DEVICE_NEEDS_RESET) { GiveUp(&pci, "the device needs a reset"); return; }
    g_info.stage = Stage::Ready;

    // The simple query: the display information
    CtrlHeader q = {};
    q.type = cmd::GET_DISPLAY_INFO;
    static RespDisplayInfo di;
    const uint32_t t0 = (uint32_t)kos::net::stack::NowUs();
    const uint32_t type = Command(&q, sizeof q, &di, sizeof di);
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
    char line[96];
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
}

void VirtioGpuDriver::Describe(LineSink sink, void* ctx) {
    char line[128];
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
}

}}}} // namespace kos::drivers::gpu::virtio_gpu
