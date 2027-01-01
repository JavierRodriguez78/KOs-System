#pragma once
// x86-64 PCI enumeration (#388, tracker #378): the decisions, without ports.
//
// - Every bus, slot and function in configuration space (mechanism 1: what
//   QEMU's i440fx and q35 both offer), functions 1-7 only for multifunction
//   devices.
// - BARs with their real width: 32-bit memory, 64-bit memory (the upper
//   half its own slot, the base anywhere in 64 bits, above 4 GiB too), I/O.
//   The size comes from the usual probe (all ones, read back, the original
//   written back) with the function's decoding turned off meanwhile, so the
//   device never answers at a half-written address. Display controllers are
//   never probed: the firmware's framebuffer (GOP) is scanning out of them.
// - A BAR is usable only if it is assigned, its size a power of two, its
//   base aligned to it and the range not wrapping.
//
// Pure: the kernel (kernel/arch/x86_64/drivers64.cpp) and the host tests
// (kernel/tests/drivers/test_x64_drivers.cpp) run the same code.
#include <common/types.hpp>

namespace kos::x64drv::pci {
using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::uint64_t;

constexpr uint32_t kMaxFunctions = 64;
constexpr uint16_t kCommandIo = 1u << 0, kCommandMemory = 1u << 1, kCommandMaster = 1u << 2;
constexpr uint16_t kCommandIntxOff = 1u << 10;

// Configuration space: 32-bit aligned reads and writes of one function
struct Config {
    virtual uint32_t Read32(uint8_t bus, uint8_t slot, uint8_t fn, uint8_t off) = 0;
    virtual void Write32(uint8_t bus, uint8_t slot, uint8_t fn, uint8_t off, uint32_t v) = 0;
    virtual ~Config() = default;
};

enum class BarKind : uint8_t { None, Io, Mem32, Mem64, Below1M, Invalid };

struct Bar {
    BarKind kind = BarKind::None;
    uint8_t index = 0;          // its first slot (0-5)
    bool prefetchable = false;
    bool sized = false;         // probed (never for display controllers)
    bool usable = false;        // assigned, sized, aligned, not wrapping
    uint64_t base = 0, size = 0;
};

struct Function {
    uint8_t bus = 0, slot = 0, fn = 0;
    uint16_t vendor = 0, device = 0;
    uint8_t cls = 0, sub = 0, prog = 0, rev = 0, header = 0;
    uint16_t command = 0, status = 0;
    uint8_t irq_line = 0, irq_pin = 0;
    Bar bar[6];
    uint8_t bars = 0;           // entries used in bar[]
    bool Bridge() const { return (header & 0x7F) == 1; }
    bool Display() const { return cls == 3; }
};

struct Bus {
    Function f[kMaxFunctions];
    uint32_t count = 0, over = 0;   // functions kept, functions past the list
    uint32_t invalid_bars = 0;
};

// The size of a 32-bit BAR from its probe (all ones written, this read back)
inline uint32_t Size32(uint32_t probe, bool io) {
    const uint32_t mask = io ? 0xFFFFFFFCu : 0xFFFFFFF0u;
    const uint32_t bits = probe & mask;
    if (!bits) return 0;
    return ~bits + 1;
}
inline uint64_t Size64(uint32_t probe_lo, uint32_t probe_hi) {
    const uint64_t bits = (uint64_t(probe_hi) << 32) | (probe_lo & 0xFFFFFFF0u);
    if (!bits) return 0;
    return ~bits + 1;
}
inline bool Usable(const Bar& b) {
    if (b.kind != BarKind::Io && b.kind != BarKind::Mem32 && b.kind != BarKind::Mem64) return false;
    if (!b.sized || !b.base || !b.size || (b.size & (b.size - 1))) return false;
    if (b.base & (b.size - 1)) return false;
    if (b.base > ~uint64_t(0) - (b.size - 1)) return false;
    if (b.kind == BarKind::Mem32 && b.base + (b.size - 1) > 0xFFFFFFFFull) return false;
    if (b.kind == BarKind::Io && b.base + (b.size - 1) > 0xFFFFull) return false;
    return true;
}

// The BARs of one function (6 for an endpoint, 2 for a bridge). Probes with
// the decoding off unless `probe` is false (display controllers).
inline void ReadBars(Config& c, Function& f, bool probe) {
    const uint8_t n = f.Bridge() ? 2 : ((f.header & 0x7F) == 0 ? 6 : 0);
    const uint32_t cmd = c.Read32(f.bus, f.slot, f.fn, 0x04);
    if (probe && n) c.Write32(f.bus, f.slot, f.fn, 0x04, cmd & ~uint32_t(kCommandIo | kCommandMemory));
    f.bars = 0;
    for (uint8_t i = 0; i < n; ++i) {
        const uint8_t off = uint8_t(0x10 + 4 * i);
        const uint32_t lo = c.Read32(f.bus, f.slot, f.fn, off);
        Bar b;
        b.index = i;
        if (lo & 1u) {
            b.kind = BarKind::Io;
            b.base = lo & 0xFFFFFFFCu;
            if (probe) {
                c.Write32(f.bus, f.slot, f.fn, off, 0xFFFFFFFFu);
                b.size = Size32(c.Read32(f.bus, f.slot, f.fn, off) & 0xFFFFu, true) & 0xFFFFu;
                c.Write32(f.bus, f.slot, f.fn, off, lo);
                b.sized = true;
            }
        } else {
            const uint32_t type = (lo >> 1) & 3u;
            b.prefetchable = (lo & 8u) != 0;
            if (type == 2) {
                if (i + 1 >= n) {
                    b.kind = BarKind::Invalid;
                } else {
                    const uint8_t off_hi = uint8_t(off + 4);
                    const uint32_t hi = c.Read32(f.bus, f.slot, f.fn, off_hi);
                    b.kind = BarKind::Mem64;
                    b.base = (uint64_t(hi) << 32) | (lo & 0xFFFFFFF0u);
                    if (probe) {
                        c.Write32(f.bus, f.slot, f.fn, off, 0xFFFFFFFFu);
                        c.Write32(f.bus, f.slot, f.fn, off_hi, 0xFFFFFFFFu);
                        const uint32_t pl = c.Read32(f.bus, f.slot, f.fn, off), ph = c.Read32(f.bus, f.slot, f.fn, off_hi);
                        c.Write32(f.bus, f.slot, f.fn, off, lo);
                        c.Write32(f.bus, f.slot, f.fn, off_hi, hi);
                        b.size = Size64(pl, ph);
                        b.sized = true;
                    }
                    ++i;    // the upper half is not a BAR of its own
                }
            } else if (type == 0) {
                b.kind = BarKind::Mem32;
                b.base = lo & 0xFFFFFFF0u;
                if (probe) {
                    c.Write32(f.bus, f.slot, f.fn, off, 0xFFFFFFFFu);
                    b.size = Size32(c.Read32(f.bus, f.slot, f.fn, off), false);
                    c.Write32(f.bus, f.slot, f.fn, off, lo);
                    b.sized = true;
                }
            } else {
                b.kind = type == 1 ? BarKind::Below1M : BarKind::Invalid;
                b.base = lo & 0xFFFFFFF0u;
            }
        }
        if (b.kind == BarKind::Io || b.kind == BarKind::Mem32 || b.kind == BarKind::Mem64) {
            if (!b.size && b.sized) continue;              // not implemented: no BAR
            if (!b.sized && !b.base) continue;             // unprobed and unassigned
        }
        b.usable = Usable(b);
        f.bar[f.bars++] = b;
    }
    if (probe && n) c.Write32(f.bus, f.slot, f.fn, 0x04, cmd);
}

inline bool ReadFunction(Config& c, uint8_t bus, uint8_t slot, uint8_t fn, Function& f) {
    const uint32_t id = c.Read32(bus, slot, fn, 0x00);
    if ((id & 0xFFFFu) == 0xFFFFu || (id & 0xFFFFu) == 0) return false;
    f = Function{};
    f.bus = bus; f.slot = slot; f.fn = fn;
    f.vendor = uint16_t(id);
    f.device = uint16_t(id >> 16);
    const uint32_t cs = c.Read32(bus, slot, fn, 0x04);
    f.command = uint16_t(cs);
    f.status = uint16_t(cs >> 16);
    const uint32_t cls = c.Read32(bus, slot, fn, 0x08);
    f.rev = uint8_t(cls);
    f.prog = uint8_t(cls >> 8);
    f.sub = uint8_t(cls >> 16);
    f.cls = uint8_t(cls >> 24);
    f.header = uint8_t(c.Read32(bus, slot, fn, 0x0C) >> 16);
    const uint32_t irq = c.Read32(bus, slot, fn, 0x3C);
    f.irq_line = uint8_t(irq);
    f.irq_pin = uint8_t(irq >> 8);
    ReadBars(c, f, !f.Display());
    return true;
}

// Every bus (0-255), slot, function
inline void Enumerate(Config& c, Bus& out) {
    out.count = out.over = out.invalid_bars = 0;
    for (uint32_t bus = 0; bus < 256; ++bus)
        for (uint8_t slot = 0; slot < 32; ++slot) {
            Function f0;
            if (!ReadFunction(c, uint8_t(bus), slot, 0, f0)) continue;
            const uint8_t fns = (f0.header & 0x80) ? 8 : 1;
            for (uint8_t fn = 0; fn < fns; ++fn) {
                Function f;
                if (fn == 0) f = f0;
                else if (!ReadFunction(c, uint8_t(bus), slot, fn, f)) continue;
                for (uint8_t i = 0; i < f.bars; ++i)
                    if (!f.bar[i].usable && f.bar[i].sized) ++out.invalid_bars;
                if (out.count == kMaxFunctions) { ++out.over; continue; }
                out.f[out.count++] = f;
            }
        }
}

// The capability list (status bit 4): the offset of the first capability
// with this id, 0 if none; bounded, so a loop in the list ends
inline uint8_t FindCapability(Config& c, const Function& f, uint8_t id) {
    if (!(f.status & (1u << 4))) return 0;
    uint8_t at = uint8_t(c.Read32(f.bus, f.slot, f.fn, 0x34)) & 0xFC;
    for (int hops = 0; at >= 0x40 && hops < 48; ++hops) {
        const uint32_t v = c.Read32(f.bus, f.slot, f.fn, at);
        if (uint8_t(v) == id) return at;
        at = uint8_t(v >> 8) & 0xFC;
    }
    return 0;
}

inline const char* ClassName(uint8_t cls, uint8_t sub) {
    switch (cls) {
    case 0x00: return "unclassified";
    case 0x01:
        switch (sub) {
        case 0x00: return "SCSI storage";
        case 0x01: return "IDE storage";
        case 0x06: return "SATA storage";
        case 0x08: return "NVMe storage";
        default: return "storage";
        }
    case 0x02: return "network";
    case 0x03: return "display";
    case 0x04: return "multimedia";
    case 0x05: return "memory";
    case 0x06:
        switch (sub) {
        case 0x00: return "host bridge";
        case 0x01: return "ISA bridge";
        case 0x04: return "PCI bridge";
        default: return "bridge";
        }
    case 0x07: return "communication";
    case 0x08: return "system";
    case 0x09: return "input";
    case 0x0C: return sub == 0x03 ? "USB" : sub == 0x05 ? "SMBus" : "serial bus";
    default: return "other";
    }
}

inline const char* BarName(const Bar& b) {
    switch (b.kind) {
    case BarKind::Io: return "io";
    case BarKind::Mem32: return "mem32";
    case BarKind::Mem64: return b.base >> 32 ? "mem64 above 4 GiB" : "mem64";
    case BarKind::Below1M: return "mem below 1 MiB (legacy)";
    case BarKind::Invalid: return "invalid";
    default: return "none";
    }
}

}  // namespace kos::x64drv::pci
