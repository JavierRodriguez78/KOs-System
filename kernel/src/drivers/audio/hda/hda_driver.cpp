// Intel HDA controller: detection and reset (#29), codec commands and
// topology (#30). See kernel/docs/audio_hda.md.

#include <hwinfo/pci_store.hpp>
#include <drivers/audio/hda/hda_driver.hpp>
#include <arch/x86/hardware/pci/peripheral_component_intercontroller.hpp>
#include <memory/paging.hpp>
#include <memory/heap.hpp>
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
    constexpr MmioIo() : base_(nullptr) {}
    void SetBase(volatile uint8_t* base) { base_ = base; }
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

// Constant-initialised (constexpr constructors): usable without global
// constructors having run, and alive after Activate for the later stages.
MmioIo g_io;
CorbRirb g_corb;
Immediate g_immediate;
CommandTransport* g_cmd = nullptr;
Codec g_codecs[kMaxCodecs];
uint32_t g_codec_count = 0;
uint32_t g_codecs_skipped = 0;
OutputPath g_path = {};
const Codec* g_path_codec = nullptr;

void LogLine(void*, const char* line) { Logger::Log(line); }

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

void SetBusMaster(PeripheralComponentIntercontroller& pci, bool on) {
    const uint16_t b = g_info.bus, d = g_info.device, f = g_info.function;
    uint32_t cmd = pci.Read(b, d, f, PCI_COMMAND) & 0xFFFFu;
    cmd = on ? (cmd | PCI_CMD_BUS_MASTER) : (cmd & ~PCI_CMD_BUS_MASTER);
    pci.Write(b, d, f, PCI_COMMAND, cmd);
}

// Does the codec at `cad` answer on transport t?
bool Answers(CommandTransport& t, uint32_t cad) {
    uint32_t v;
    return t.Send(MakeVerb(cad, 0, verb::GET_PARAMETER, param::VENDOR_ID), &v) == CmdStatus::Ok;
}

uint32_t LowestCodec(uint16_t mask) {
    for (uint32_t i = 0; i < 15; ++i) if (mask & (1u << i)) return i;
    return 0;
}

// CORB/RIRB first; the immediate interface when the rings cannot start or
// the first codec does not answer through them.
bool StartCommands(PeripheralComponentIntercontroller& pci) {
    const uint32_t probe = LowestCodec(g_info.reset.codec_mask);
    // One page holds both rings: physically contiguous and 128-byte aligned
    void* page = kos::memory::Heap::Alloc(4096, 4096);
    const uint32_t phys = page ? (uint32_t)kos::memory::Paging::GetPhys((virt_addr_t)(uintptr_t)page) : 0;
    if (page && phys) {
        SetBusMaster(pci, true);
        DmaBuffer buf{page, phys, 0};
        const RingResult rr = g_corb.Start(g_io, buf);
        if (rr == RingResult::Ok && Answers(g_corb, probe)) {
            g_cmd = &g_corb;
            char t[48];
            kos::sys::snprintf(t, sizeof t, "CORB/RIRB, %u/%u entries", g_corb.CorbEntries(), g_corb.RirbEntries());
            Logger::LogKV("hda.commands", t);
            return true;
        }
        Logger::LogKV("hda: CORB/RIRB unusable", rr == RingResult::Ok ? "no response" : RingResultName(rr));
        g_corb.Stop();
        SetBusMaster(pci, false);
        // The page stays allocated: the controller may still hold its address
    } else {
        Logger::Log("hda: no DMA page for CORB/RIRB");
    }
    g_immediate.Start(g_io);
    if (Answers(g_immediate, probe)) {
        g_cmd = &g_immediate;
        Logger::LogKV("hda.commands", "immediate (one command at a time, no DMA)");
        return true;
    }
    Logger::Log("hda: codecs do not answer: topology not read");
    return false;
}

void EnumerateCodecs(uint16_t mask) {
    for (uint32_t cad = 0; cad < 15; ++cad) {
        if (!(mask & (1u << cad))) continue;
        if (g_codec_count >= kMaxCodecs) { ++g_codecs_skipped; continue; }
        Codec& c = g_codecs[g_codec_count];
        if (!EnumerateCodec(*g_cmd, (uint8_t)cad, &c)) {
            char t[40];
            kos::sys::snprintf(t, sizeof t, "codec %u did not identify itself", cad);
            Logger::LogKV("hda", t);
            continue;
        }
        ++g_codec_count;
        DescribeCodec(c, LogLine, nullptr);
    }
    if (g_codecs_skipped) LogDec("hda: codecs beyond the limit, skipped", g_codecs_skipped);
}

// The first codec, in address order, with a usable analog output gets the
// route; it is left muted until a stream starts (#32).
void SetupOutput() {
    for (uint32_t i = 0; i < g_codec_count; ++i) {
        const Codec& c = g_codecs[i];
        char t[48];
        kos::sys::snprintf(t, sizeof t, "hda.output: codec %u, pins by preference:", c.address);
        Logger::Log(t);
        OutputPath p;
        if (FindOutputPath(c, &p, LogLine, nullptr) != PathResult::Ok) continue;
        const PathReport r = ConfigurePath(*g_cmd, c, &p, LogLine, nullptr);
        if (r.result != PathResult::Ok) {
            Logger::LogKV("hda: output route not set up", PathResultName(r.result));
            continue;
        }
        g_path = p;
        g_path_codec = &c;
        DescribePath(c, g_path, LogLine, nullptr);
        kos::sys::snprintf(t, sizeof t, "%u commands, %u read-back warnings", r.commands, r.mismatches);
        Logger::LogKV("hda.output", t);
        return;
    }
    Logger::Log("hda: no codec has a usable analog output: audio unavailable");
}

void LogCommandStats() {
    const CommandStats& st = g_cmd->Stats();
    char t[96];
    kos::sys::snprintf(t, sizeof t, "%u sent, %u answered, %u timeouts, %u stale, %u unsolicited",
                       st.sent, st.answered, st.timeouts, st.dropped_stale, st.dropped_unsol);
    Logger::LogKV("hda.commands", t);
}

} // namespace

uint32_t HdaDriver::CodecCount() { return g_codec_count; }
const Codec* HdaDriver::GetCodec(uint32_t i) { return i < g_codec_count ? &g_codecs[i] : nullptr; }
CommandTransport* HdaDriver::Commands() { return g_cmd; }

void HdaDriver::Describe(LineSink sink, void* ctx) {
    if (!g_info.present) { sink(ctx, "no HD Audio controller"); return; }
    char t[96];
    kos::sys::snprintf(t, sizeof t, "controller %x:%x, HDA %u.%u, %u out / %u in streams, %s",
                       g_info.vendor_id, g_info.device_id, g_info.caps.version_major, g_info.caps.version_minor,
                       g_info.caps.output_streams, g_info.caps.input_streams,
                       g_info.ready ? "reset ok" : "not ready");
    sink(ctx, t);
    if (!g_cmd) { sink(ctx, "no command transport: codecs not read"); return; }
    const CommandStats& st = g_cmd->Stats();
    kos::sys::snprintf(t, sizeof t, "commands (%s): %u sent, %u ok, %u timeouts, %u stale, %u unsol",
                       g_cmd->Name(), st.sent, st.answered, st.timeouts, st.dropped_stale, st.dropped_unsol);
    sink(ctx, t);
    for (uint32_t i = 0; i < g_codec_count; ++i) DescribeCodec(g_codecs[i], sink, ctx);
    if (g_path_codec) DescribePath(*g_path_codec, g_path, sink, ctx);
    else sink(ctx, "output: none (see the boot log for why)");
}

namespace {
kos::arch::x86::hardware::interrupts::InterruptManager* g_interrupts = nullptr;
}

HdaDriver::HdaDriver(kos::arch::x86::hardware::interrupts::InterruptManager* interrupts) {
    g_interrupts = interrupts;
}

kos::arch::x86::hardware::interrupts::InterruptManager* HdaDriver::Interrupts() { return g_interrupts; }
RegisterIo* HdaDriver::Io() { return g_info.ready ? &g_io : nullptr; }

const OutputPath* HdaDriver::Output() { return g_path.valid ? &g_path : nullptr; }

CmdStatus HdaDriver::SetOutputMuted(bool muted) {
    if (!g_cmd || !g_path_codec) return CmdStatus::NotReady;
    return SetPathMuted(*g_cmd, *g_path_codec, &g_path, muted);
}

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
    // Failed until the controller is ready below (#331).
    kos::hwinfo::BindPciDriver(uint8_t(b), uint8_t(d), uint8_t(f), "hda", kos::hwinfo::pci::DriverState::Failed);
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
    g_io.SetBase(g_regs);
    MmioIo& io = g_io;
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
    kos::hwinfo::BindPciDriver(uint8_t(b), uint8_t(d), uint8_t(f), "hda", kos::hwinfo::pci::DriverState::Active);
    char t[48];
    kos::sys::snprintf(t, sizeof t, "enter %u us, leave %u us, total %u us", r.enter_us, r.leave_us, r.total_us);
    Logger::LogKV("hda.reset", t);
    LogHex("hda.codecs (STATESTS)", r.codec_mask, 4);
    Logger::LogStatus("hda: controller reset", true);

    if (r.codec_mask == 0) { Logger::Log("hda: no codec on the link"); return; }
    if (!StartCommands(pci)) return;
    EnumerateCodecs(r.codec_mask);
    SetupOutput();
    if (g_path.valid) SetupInterrupt();
    LogCommandStats();
}

}}}} // namespace
