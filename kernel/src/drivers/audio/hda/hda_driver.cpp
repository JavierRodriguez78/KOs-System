// Intel HDA controller detection and reset (#29). See
// kernel/docs/audio_hda.md.

#include <drivers/audio/hda/hda_driver.hpp>
#include <arch/x86/hardware/pci/peripheral_component_intercontroller.hpp>
#include <memory/paging.hpp>
#include <console/logger.hpp>
#include <net/netstack.hpp>
#include <lib/stdio.hpp>

using namespace kos::console;
using kos::arch::x86::hardware::pci::PeripheralComponentIntercontroller;

namespace kos { namespace drivers { namespace audio { namespace hda {

namespace {

// Kernel virtual address of the register block: after the e1000's 128 KiB
// at 0x15000000 (kernel page tables are shared by every program).
constexpr uint32_t kVirtBase = 0x15040000u;

constexpr uint32_t PCI_COMMAND = 0x04;
constexpr uint32_t PCI_BAR0 = 0x10;
constexpr uint32_t PCI_BAR1 = 0x14;
constexpr uint32_t PCI_CMD_MEMORY = 0x0002;
constexpr uint32_t PCI_CMD_BUS_MASTER = 0x0004;

ControllerInfo g_info = {};
volatile uint8_t* g_regs = nullptr;

class MmioIo final : public RegisterIo {
public:
    explicit MmioIo(volatile uint8_t* base) : base_(base) {}
    uint8_t  Read8(uint32_t o) override { return *(volatile uint8_t*)(base_ + o); }
    uint16_t Read16(uint32_t o) override { return *(volatile uint16_t*)(base_ + o); }
    uint32_t Read32(uint32_t o) override { return *(volatile uint32_t*)(base_ + o); }
    void Write8(uint32_t o, uint8_t v) override { *(volatile uint8_t*)(base_ + o) = v; }
    void Write16(uint32_t o, uint16_t v) override { *(volatile uint16_t*)(base_ + o) = v; }
    void Write32(uint32_t o, uint32_t v) override { *(volatile uint32_t*)(base_ + o) = v; }
    uint32_t NowUs() override { return (uint32_t)kos::net::stack::NowUs(); }
private:
    volatile uint8_t* base_;
};

// kos::sys::snprintf has no field widths: hex digits are written here.
void Hex(char* out, uint32_t v, int digits) {
    static const char k[] = "0123456789ABCDEF";
    out[0] = '0'; out[1] = 'x';
    for (int i = 0; i < digits; ++i) out[2 + i] = k[(v >> (4 * (digits - 1 - i))) & 0xF];
    out[2 + digits] = 0;
}

void LogHex(const char* key, uint32_t v, int digits) {
    char buf[12];
    Hex(buf, v, digits);
    Logger::LogKV(key, buf);
}

void LogDec(const char* key, uint32_t v) {
    char buf[16];
    kos::sys::snprintf(buf, sizeof buf, "%u", v);
    Logger::LogKV(key, buf);
}

// First function with class 04 / subclass 03 (any vendor), and how many.
bool FindController(PeripheralComponentIntercontroller& pci) {
    for (int bus = 0; bus < 256; ++bus) {
        for (int dev = 0; dev < 32; ++dev) {
            const int functions = pci.DeviceHasFunctions(bus, dev) ? 8 : 1;
            for (int fn = 0; fn < functions; ++fn) {
                auto d = pci.GetDeviceDescriptor(bus, dev, fn);
                if (d.vendor_id == 0xFFFF || d.vendor_id == 0x0000) {
                    if (fn == 0) break;
                    continue;
                }
                if (d.class_id != kPciClassMultimedia || d.subclass_id != kPciSubclassHda) continue;
                if (++g_info.controllers_found > 1) continue;
                g_info.present = true;
                g_info.vendor_id = d.vendor_id;
                g_info.device_id = d.device_id;
                g_info.bus = (uint16_t)bus;
                g_info.device = (uint16_t)dev;
                g_info.function = (uint16_t)fn;
                g_info.irq_line = (uint8_t)d.interrupt;
            }
        }
    }
    return g_info.present;
}

} // namespace

const ControllerInfo& HdaDriver::Info() { return g_info; }
volatile uint8_t* HdaDriver::Registers() { return g_info.ready ? g_regs : nullptr; }

void HdaDriver::Activate() {
    PeripheralComponentIntercontroller pci;
    if (!FindController(pci)) {
        Logger::Log("hda: no HD Audio controller");
        return;
    }
    const uint16_t b = g_info.bus, d = g_info.device, f = g_info.function;
    Logger::Log("hda: HD Audio controller found");
    LogHex("hda.vendor", g_info.vendor_id, 4);
    LogHex("hda.device", g_info.device_id, 4);
    char loc[16], bb[12], db[12];
    Hex(bb, b, 2); Hex(db, d, 2);
    kos::sys::snprintf(loc, sizeof loc, "%s:%s.%u", bb + 2, db + 2, f);
    Logger::LogKV("hda.pci", loc);
    LogDec("hda.irq", g_info.irq_line);
    if (g_info.controllers_found > 1) LogDec("hda.controllers (using the first)", g_info.controllers_found);

    // BAR0: 32-bit or 64-bit memory BAR; a 64-bit one must lie below 4 GiB
    const uint32_t bar0 = pci.Read(b, d, f, PCI_BAR0);
    if (bar0 & 0x1u) { Logger::Log("hda: BAR0 is not a memory BAR: controller left alone"); return; }
    if (((bar0 >> 1) & 0x3u) == 0x2u && pci.Read(b, d, f, PCI_BAR1) != 0) {
        Logger::Log("hda: BAR0 lies above 4 GiB: controller left alone");
        return;
    }
    g_info.bar0_phys = bar0 & 0xFFFFFFF0u;
    if (g_info.bar0_phys == 0) { Logger::Log("hda: BAR0 not assigned: controller left alone"); return; }
    LogHex("hda.bar0", g_info.bar0_phys, 8);

    // Memory decoding on; no bus mastering until the driver runs DMA (#30)
    uint32_t cmd = pci.Read(b, d, f, PCI_COMMAND);
    cmd = (cmd | PCI_CMD_MEMORY) & ~PCI_CMD_BUS_MASTER;
    pci.Write(b, d, f, PCI_COMMAND, cmd & 0xFFFFu);

    kos::memory::Paging::MapRange((virt_addr_t)kVirtBase, (phys_addr_t)g_info.bar0_phys, kMmioSize,
                                  kos::memory::Paging::Present | kos::memory::Paging::RW |
                                  kos::memory::Paging::CacheDisable);
    g_regs = reinterpret_cast<volatile uint8_t*>(kVirtBase);

    kos::net::stack::EnsureClock();       // bounded waits need the clock
    MmioIo io(g_regs);
    g_info.caps = ReadCapabilities(io);
    const Capabilities& c = g_info.caps;
    char ver[40];
    kos::sys::snprintf(ver, sizeof ver, "%u.%u, %u out / %u in / %u bidir streams",
                       c.version_major, c.version_minor, c.output_streams, c.input_streams, c.bidir_streams);
    Logger::LogKV("hda.version", ver);
    LogHex("hda.gcap", c.gcap, 4);

    g_info.reset = hda::Reset(io, c);   // not Driver::Reset
    const ResetReport& r = g_info.reset;
    if (r.result != ResetResult::Ok) {
        Logger::LogKV("hda: reset failed, controller held in reset", ResultName(r.result));
        pci.Write(b, d, f, PCI_COMMAND, (pci.Read(b, d, f, PCI_COMMAND) & ~PCI_CMD_BUS_MASTER) & 0xFFFFu);
        return;
    }
    g_info.ready = true;
    char t[48];
    kos::sys::snprintf(t, sizeof t, "enter %u us, leave %u us, total %u us", r.enter_us, r.leave_us, r.total_us);
    Logger::LogKV("hda.reset", t);
    LogHex("hda.codecs (STATESTS)", r.codec_mask, 4);
    Logger::LogStatus("hda: controller reset, codecs not touched yet", true);
}

}}}} // namespace
