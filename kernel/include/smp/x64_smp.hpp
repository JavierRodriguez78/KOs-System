#pragma once
// x86-64 multiprocessor start (#387, tracker #378): the decisions, without
// the CPU.
//
// - Discover(): the processors from ACPI, through the RSDP copy the loader
//   gave (#381: Multiboot2 tags 14/15, BIOS and UEFI alike). The RSDP's
//   checksums, then the XSDT (2.0+) or RSDT, then the MADT ("APIC"): every
//   table's signature, length and checksum are checked before any byte of
//   it is trusted, every MADT entry's length before its fields. Local APIC
//   (type 0) and x2APIC (type 9) entries are the processors; an address
//   override (type 5) moves the local APIC; I/O APICs and the rest are
//   counted, unknown types skipped (as ACPI asks).
// - Plan(): which processors to start: enabled ones (not merely "online
//   capable", which needs hot plug), not the one running (the BSP, by its
//   local APIC id, which must be in the MADT), addressable in xAPIC mode
//   (id < 255), up to kMaxCpus in all. Each one left out is counted with
//   its reason; nothing is dropped silently.
// - Trampoline(): the page an AP starts in (real mode, below 1 MiB): a page
//   the firmware's own map calls usable RAM, with no other range of the
//   boot information (its block, modules, the kernel) on it.
// - The INIT and STARTUP IPIs as the local APIC's ICR wants them.
//
// What this does not decide: that a processor runs. A CPU found here is
// only "detected"; the kernel reports each later stage (the trampoline
// reached, long mode, its own APIC id read back, its timer ticking, Ring 3
// work) from what that CPU itself did.
//
// Pure: the kernel (kernel/arch/x86_64/smp64.cpp) and the host tests
// (kernel/tests/smp/test_x64_smp.cpp) run the same code.
#include <boot/boot_info.hpp>
#include <common/types.hpp>

namespace kos::x64smp {
using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::uint64_t;

constexpr uint32_t kMaxCpus = 16;            // the BSP included
constexpr uint32_t kMaxListed = 64;          // MADT processor entries kept for the plan
constexpr uint32_t kSdtHeader = 36;
constexpr uint32_t kMaxRootBytes = 64 * 1024;
constexpr uint32_t kMaxMadtBytes = 64 * 1024;
constexpr uint32_t kMaxRootTables = 256;      // more entries than that: the root is refused
constexpr uint64_t kLapicDefault = 0xFEE00000ull;
constexpr uint64_t kPage = 4096;

enum class Error : uint8_t {
    Ok,
    NoRsdp,           // the loader gave no RSDP
    RsdpSignature,
    RsdpChecksum,     // the first 20 bytes
    RsdpExtended,     // 2.0+: the length or the extended checksum
    NoRoot,           // no XSDT/RSDT address
    RootUnreadable,
    RootSignature,
    RootLength,
    RootChecksum,
    NoMadt,
    MadtUnreadable,
    MadtLength,
    MadtChecksum,
    MadtEntry,        // an entry shorter than its type, or past the table
    NoProcessors,
};

inline const char* ErrorText(Error e) {
    switch (e) {
    case Error::Ok: return "ok";
    case Error::NoRsdp: return "the loader gave no ACPI RSDP";
    case Error::RsdpSignature: return "the RSDP has no \"RSD PTR \" signature";
    case Error::RsdpChecksum: return "the RSDP checksum is wrong";
    case Error::RsdpExtended: return "the RSDP 2.0 length or extended checksum is wrong";
    case Error::NoRoot: return "the RSDP names no RSDT/XSDT";
    case Error::RootUnreadable: return "the RSDT/XSDT is not readable memory";
    case Error::RootSignature: return "the RSDT/XSDT signature is wrong";
    case Error::RootLength: return "the RSDT/XSDT length is wrong";
    case Error::RootChecksum: return "the RSDT/XSDT checksum is wrong";
    case Error::NoMadt: return "no MADT (\"APIC\") table";
    case Error::MadtUnreadable: return "the MADT is not readable memory";
    case Error::MadtLength: return "the MADT length is wrong";
    case Error::MadtChecksum: return "the MADT checksum is wrong";
    case Error::MadtEntry: return "a MADT entry is truncated or runs past the table";
    case Error::NoProcessors: return "the MADT lists no processor";
    }
    return "?";
}

struct Cpu {
    uint32_t apic_id = 0;
    uint32_t uid = 0;               // ACPI processor id / UID
    bool enabled = false;           // flags bit 0
    bool online_capable = false;    // flags bit 1 (ACPI 6.3): hot plug only
    bool x2apic = false;            // from a type 9 entry
};

struct Topology {
    uint64_t lapic = kLapicDefault;     // the MADT's field, or its override
    bool lapic_override = false;
    uint32_t madt_flags = 0;            // bit 0: PC-AT 8259s present
    bool xsdt = false;                  // the root used: XSDT (else RSDT)
    uint64_t root_pa = 0, madt_pa = 0;
    uint32_t madt_bytes = 0, tables = 0;
    Cpu cpu[kMaxListed];
    uint32_t count = 0;                 // processor entries kept
    uint32_t listed = 0;                // processor entries in the MADT
    uint32_t duplicates = 0;            // the same APIC id twice (type 0 and 9): kept once
    uint32_t over = 0;                  // past kMaxListed
    uint32_t ioapics = 0, overrides = 0, nmis = 0, unknown = 0;
};

inline uint32_t Rd16(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8; }
inline uint32_t Rd32(const uint8_t* p) { return Rd16(p) | Rd16(p + 2) << 16; }
inline uint64_t Rd64(const uint8_t* p) { return uint64_t(Rd32(p)) | uint64_t(Rd32(p + 4)) << 32; }
inline bool Sum0(const uint8_t* p, uint32_t n) {
    uint8_t s = 0;
    for (uint32_t i = 0; i < n; ++i) s = uint8_t(s + p[i]);
    return s == 0;
}
inline bool Sig(const uint8_t* p, const char* s) {
    for (int i = 0; s[i]; ++i)
        if (p[i] != uint8_t(s[i])) return false;
    return true;
}

// The loader's RSDP copy: signature, checksum, and for 2.0+ its length and
// extended checksum. Picks the root table: the XSDT when 2.0+ names one.
inline Error CheckRsdp(const kos::boot::Acpi& a, uint64_t& root, bool& xsdt) {
    root = 0;
    xsdt = false;
    if (!a.revision || a.rsdp_bytes < 20) return Error::NoRsdp;
    if (!Sig(a.rsdp, "RSD PTR ")) return Error::RsdpSignature;
    if (!Sum0(a.rsdp, 20)) return Error::RsdpChecksum;
    if (a.rsdp[15] >= 2) {
        if (a.rsdp_bytes < 36) return Error::RsdpExtended;
        const uint32_t len = Rd32(a.rsdp + 20);
        if (len < 36 || len > a.rsdp_bytes || !Sum0(a.rsdp, len)) return Error::RsdpExtended;
        const uint64_t x = Rd64(a.rsdp + 24);
        if (x) { root = x; xsdt = true; return Error::Ok; }
    }
    root = Rd32(a.rsdp + 16);
    return root ? Error::Ok : Error::NoRoot;
}

// A table at `pa`: its header, then all of it; signature, length (at least
// `min`, at most `max`) and checksum. Null with `why` set otherwise.
inline const uint8_t* Table(kos::boot::Memory& m, uint64_t pa, const char* sig, uint32_t min, uint32_t max,
                            uint32_t& bytes, Error unreadable, Error bad_sig, Error bad_len, Error bad_sum,
                            Error& why) {
    bytes = 0;
    const uint8_t* h = m.View(pa, kSdtHeader);
    if (!h) { why = unreadable; return nullptr; }
    if (sig && !Sig(h, sig)) { why = bad_sig; return nullptr; }
    const uint32_t len = Rd32(h + 4);
    if (len < min || len > max) { why = bad_len; return nullptr; }
    const uint8_t* t = m.View(pa, len);
    if (!t) { why = unreadable; return nullptr; }
    if (!Sig(t, sig ? sig : "") || Rd32(t + 4) != len) { why = bad_len; return nullptr; }   // changed under us
    if (!Sum0(t, len)) { why = bad_sum; return nullptr; }
    bytes = len;
    why = Error::Ok;
    return t;
}

inline void AddCpu(Topology& t, uint32_t apic, uint32_t uid, uint32_t flags, bool x2) {
    ++t.listed;
    for (uint32_t i = 0; i < t.count; ++i)
        if (t.cpu[i].apic_id == apic) { ++t.duplicates; return; }
    if (t.count == kMaxListed) { ++t.over; return; }
    Cpu& c = t.cpu[t.count++];
    c.apic_id = apic;
    c.uid = uid;
    c.enabled = flags & 1u;
    c.online_capable = (flags & 2u) != 0;
    c.x2apic = x2;
}

// The MADT's body (after the 36-byte header): local APIC address, flags,
// then entries of (type, length) each checked against the table's end.
inline Error ParseMadt(const uint8_t* t, uint32_t len, Topology& out) {
    if (len < kSdtHeader + 8) return Error::MadtLength;
    out.lapic = Rd32(t + 36);
    out.madt_flags = Rd32(t + 40);
    uint32_t off = kSdtHeader + 8;
    while (off < len) {
        if (len - off < 2) return Error::MadtEntry;
        const uint8_t type = t[off], n = t[off + 1];
        if (n < 2 || n > len - off) return Error::MadtEntry;
        const uint8_t* e = t + off;
        switch (type) {
        case 0:   // processor local APIC
            if (n < 8) return Error::MadtEntry;
            AddCpu(out, e[3], e[2], Rd32(e + 4), false);
            break;
        case 1:   // I/O APIC
            if (n < 12) return Error::MadtEntry;
            ++out.ioapics;
            break;
        case 2:   // interrupt source override
            if (n < 10) return Error::MadtEntry;
            ++out.overrides;
            break;
        case 4:   // local APIC NMI
            if (n < 6) return Error::MadtEntry;
            ++out.nmis;
            break;
        case 5:   // local APIC address override
            if (n < 12) return Error::MadtEntry;
            out.lapic = Rd64(e + 4);
            out.lapic_override = true;
            break;
        case 9:   // processor local x2APIC
            if (n < 16) return Error::MadtEntry;
            AddCpu(out, Rd32(e + 4), Rd32(e + 12), Rd32(e + 8), true);
            break;
        case 0xA:   // local x2APIC NMI
            if (n < 12) return Error::MadtEntry;
            ++out.nmis;
            break;
        default:
            ++out.unknown;
            break;
        }
        off += n;
    }
    return out.listed ? Error::Ok : Error::NoProcessors;
}

// RSDP -> root -> MADT -> processors. `out` is reset first.
inline Error Discover(kos::boot::Memory& m, const kos::boot::Acpi& acpi, Topology& out) {
    out = Topology{};
    uint64_t root = 0;
    bool x = false;
    Error e = CheckRsdp(acpi, root, x);
    if (e != Error::Ok) return e;
    out.xsdt = x;
    out.root_pa = root;
    uint32_t rlen = 0;
    const uint8_t* r = Table(m, root, x ? "XSDT" : "RSDT", kSdtHeader, kMaxRootBytes, rlen, Error::RootUnreadable,
                             Error::RootSignature, Error::RootLength, Error::RootChecksum, e);
    if (!r) return e;
    const uint32_t width = x ? 8 : 4;
    if ((rlen - kSdtHeader) % width) return Error::RootLength;
    out.tables = (rlen - kSdtHeader) / width;
    if (out.tables > kMaxRootTables) return Error::RootLength;
    // The entries are copied first: a later View may reuse the memory
    uint64_t entry[kMaxRootTables];
    for (uint32_t i = 0; i < out.tables; ++i)
        entry[i] = x ? Rd64(r + kSdtHeader + i * 8) : Rd32(r + kSdtHeader + i * 4);
    for (uint32_t i = 0; i < out.tables; ++i) {
        if (!entry[i]) continue;
        const uint8_t* h = m.View(entry[i], kSdtHeader);
        if (!h || !Sig(h, "APIC")) continue;
        uint32_t mlen = 0;
        const uint8_t* t = Table(m, entry[i], "APIC", kSdtHeader + 8, kMaxMadtBytes, mlen, Error::MadtUnreadable,
                                 Error::NoMadt, Error::MadtLength, Error::MadtChecksum, e);
        if (!t) return e;
        out.madt_pa = entry[i];
        out.madt_bytes = mlen;
        return ParseMadt(t, mlen, out);
    }
    return Error::NoMadt;
}

// ---- the plan

enum class Skip : uint8_t { Start, Bsp, Disabled, HotPlugOnly, NotXapic, OverCapacity };

inline const char* SkipText(Skip s) {
    switch (s) {
    case Skip::Start: return "to start";
    case Skip::Bsp: return "the boot processor (running)";
    case Skip::Disabled: return "disabled by the firmware";
    case Skip::HotPlugOnly: return "online capable only (hot plug): not started";
    case Skip::NotXapic: return "x2APIC id above 254: not reachable in xAPIC mode";
    case Skip::OverCapacity: return "past the kernel's CPU limit";
    }
    return "?";
}

struct Plan {
    bool bsp_listed = false;
    uint32_t start[kMaxCpus];       // indexes into Topology::cpu, in MADT order
    uint32_t starts = 0;            // APs to start; with the BSP, at most kMaxCpus
    Skip why[kMaxListed];           // for every entry of the topology
    uint32_t disabled = 0, hotplug = 0, not_xapic = 0, over = 0;
};

inline Plan MakePlan(const Topology& t, uint32_t bsp_apic) {
    Plan p;
    for (uint32_t i = 0; i < t.count; ++i) {
        const Cpu& c = t.cpu[i];
        Skip s = Skip::Start;
        if (c.apic_id == bsp_apic) { s = Skip::Bsp; p.bsp_listed = true; }
        else if (!c.enabled && c.online_capable) { s = Skip::HotPlugOnly; ++p.hotplug; }
        else if (!c.enabled) { s = Skip::Disabled; ++p.disabled; }
        else if (c.apic_id >= 0xFF) { s = Skip::NotXapic; ++p.not_xapic; }
        else if (p.starts + 1 >= kMaxCpus) { s = Skip::OverCapacity; ++p.over; }
        else p.start[p.starts++] = i;
        p.why[i] = s;
    }
    return p;
}

// ---- the trampoline page

// A raw range of the loader's map over [first, end), of any type but these
inline bool RawOther(const kos::boot::BootInfo& b, uint64_t first, uint64_t end) {
    for (uint32_t i = 0; i < b.raw_count; ++i) {
        const kos::boot::Range& r = b.raw[i];
        if (r.type == kos::boot::Type::Usable || r.type == kos::boot::Type::LowMemory) continue;
        if (r.first < end && first < r.end) return true;
    }
    return false;
}
inline bool RawUsable(const kos::boot::BootInfo& b, uint64_t first, uint64_t end) {
    for (uint32_t i = 0; i < b.raw_count; ++i) {
        const kos::boot::Range& r = b.raw[i];
        if (r.type == kos::boot::Type::Usable && r.first <= first && end <= r.end) return true;
    }
    return false;
}

// The page an AP starts in: below 1 MiB (the STARTUP vector is its page
// number), never page 0 (the real-mode IVT and the BIOS data). From 0x8000
// up, then below it. 0 when there is none.
inline uint64_t Trampoline(const kos::boot::BootInfo& b) {
    const uint64_t from[2][2] = {{0x8000, 0xA0000}, {0x1000, 0x8000}};
    for (const auto& span : from)
        for (uint64_t pa = span[0]; pa + kPage <= span[1]; pa += kPage)
            if (RawUsable(b, pa, pa + kPage) && !RawOther(b, pa, pa + kPage)) return pa;
    return 0;
}

// ---- the IPIs (xAPIC ICR: high 0x310 bits 24-31 the destination, low 0x300)

constexpr uint32_t kIcrLow = 0x300, kIcrHigh = 0x310;
constexpr uint32_t kIcrPending = 1u << 12;
inline uint32_t IcrDest(uint32_t apic_id) { return apic_id << 24; }
inline uint32_t IcrInit() { return 0x00004500u; }                 // INIT, level assert, edge
inline uint32_t IcrStartup(uint64_t page) { return 0x00004600u | uint32_t(page >> 12); }
inline uint32_t IcrNmiOthers() { return 0x000C4400u; }          // NMI, all excluding self
inline uint32_t IcrFixed(uint32_t vector) { return 0x00004000u | (vector & 0xFFu); }

// The GDT: null, kernel code 0x08, kernel data 0x10, user data 0x18, user
// code 0x20, then one 16-byte TSS descriptor per CPU from 0x28.
constexpr uint32_t kTssFirst = 0x28;
constexpr uint32_t kGdtEntries = 5 + 2 * kMaxCpus;
inline uint32_t TssSelector(uint32_t cpu) { return kTssFirst + 16 * cpu; }
// The CPU of a task register value (STR); 0 before any TSS is loaded
inline uint32_t CpuOfTr(uint32_t tr) {
    if (tr < kTssFirst || (tr - kTssFirst) % 16) return 0;
    const uint32_t i = (tr - kTssFirst) / 16;
    return i < kMaxCpus ? i : 0;
}

}  // namespace kos::x64smp
