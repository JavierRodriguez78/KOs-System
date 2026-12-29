#pragma once
#include <common/types.hpp>

// SMBIOS discovery (#328): find the entry point the firmware left, validate
// it and the structure table, and copy the table into a kernel buffer.
//
// Everything here is pure: physical memory is read through a Reader, so the
// same code runs in the kernel (temporary read-only mappings) and in the
// host tests (synthetic memory). Nothing is ever written to firmware memory.
namespace kos::hwinfo::smbios {
using namespace kos::common;

constexpr uint64_t kLimit = 0x100000000ull;   // i386: no physical address at or above 4 GiB
constexpr uint32_t kMaxTable = 65536;         // bytes copied at most
constexpr uint32_t kLegacyBase = 0xF0000;     // SMBIOS spec: BIOS scan area
constexpr uint32_t kLegacySize = 0x10000;
constexpr uint32_t kMaxEfiTables = 256;

// Reads len bytes of physical memory at phys into out. False when the range
// cannot be read (not mappable, or mapped to something else).
struct Reader {
    virtual bool Read(uint64_t phys, void* out, uint32_t len) = 0;
    virtual ~Reader() = default;
};

enum class Firmware : uint8_t { Unknown, Bios, Uefi };
enum class Source : uint8_t { None, LegacyScan, EfiTable };
enum class Status : uint8_t {
    Missing,       // no entry point found
    Valid,
    BadEntry,      // anchor found but checksum, length or version invalid
    OutOfRange,    // table (or EFI system table) at or above 4 GiB, or wraps
    TooLarge,      // table larger than kMaxTable
    Inaccessible,  // the reader refused the range
    BadTable,      // structure table malformed
};

struct Result {
    Status status = Status::Missing;
    Firmware firmware = Firmware::Unknown;
    Source source = Source::None;
    bool v3 = false;
    uint8_t major = 0, minor = 0, docrev = 0;
    uint64_t entry = 0;            // physical address of the entry point
    uint64_t table = 0;            // physical address of the structure table
    uint32_t advertised = 0;       // table length (2.x) or maximum size (3.x)
    uint32_t length = 0;           // bytes actually used, up to the end-of-table
    uint32_t structures = 0;
    bool end_marker = false;       // type 127 seen
};

inline uint16_t U16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
inline uint32_t U32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
inline uint64_t U64(const uint8_t* p) { return uint64_t(U32(p)) | uint64_t(U32(p + 4)) << 32; }
inline bool Sum0(const uint8_t* p, uint32_t len) {
    uint8_t s = 0;
    for (uint32_t i = 0; i < len; ++i) s = uint8_t(s + p[i]);
    return s == 0;
}
inline bool Same(const uint8_t* p, const char* s, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) if (p[i] != uint8_t(s[i])) return false;
    return true;
}

// ---- entry points

// 32-bit entry point "_SM_" (2.1+). 0x1E is accepted: SMBIOS 2.1 firmware
// commonly advertised 0x1E although the structure is 0x1F bytes.
inline Status ParseEntry2(const uint8_t* p, uint32_t avail, Result& r) {
    if (avail < 0x1F || !Same(p, "_SM_", 4)) return Status::Missing;
    const uint8_t len = p[5];
    if ((len != 0x1F && len != 0x1E) || !Sum0(p, len == 0x1E ? 0x1E : 0x1F) ||
        !Same(p + 0x10, "_DMI_", 5) || !Sum0(p + 0x10, 15) || p[6] < 2)
        return Status::BadEntry;
    r.v3 = false; r.major = p[6]; r.minor = p[7]; r.docrev = 0;
    r.advertised = U16(p + 0x16);
    r.table = U32(p + 0x18);
    if (!r.advertised || !r.table) return Status::BadEntry;
    return Status::Valid;
}

// 64-bit entry point "_SM3_" (3.0+).
inline Status ParseEntry3(const uint8_t* p, uint32_t avail, Result& r) {
    if (avail < 0x18 || !Same(p, "_SM3_", 5)) return Status::Missing;
    const uint8_t len = p[6];
    if (len < 0x18 || len > avail || !Sum0(p, len) || p[7] < 3 || p[0x0A] != 1)
        return Status::BadEntry;
    r.v3 = true; r.major = p[7]; r.minor = p[8]; r.docrev = p[9];
    r.advertised = U32(p + 0x0C);
    r.table = U64(p + 0x10);
    if (!r.advertised || !r.table) return Status::BadEntry;
    return Status::Valid;
}

// Reads and parses the entry point at phys: 3.x first, then 2.x.
inline Status ReadEntry(Reader& mem, uint64_t phys, Result& r) {
    uint8_t buf[0x20];
    if (phys >= kLimit || phys > kLimit - sizeof buf) return Status::OutOfRange;
    if (!mem.Read(phys, buf, sizeof buf)) return Status::Inaccessible;
    Status s = ParseEntry3(buf, sizeof buf, r);
    if (s == Status::Missing) s = ParseEntry2(buf, sizeof buf, r);
    if (s == Status::Valid) r.entry = phys;
    return s;
}

// ---- structure table

// Byte length of the structure at off (formatted area + string set), or 0
// when it does not fit. A string set ends with two NULs; an empty set is
// just those two NULs.
inline uint32_t StructureSize(const uint8_t* t, uint32_t len, uint32_t off) {
    if (off > len || len - off < 4) return 0;
    const uint8_t flen = t[off + 1];
    if (flen < 4 || flen > len - off) return 0;
    for (uint32_t i = off + flen; i + 1 < len; ++i)
        if (t[i] == 0 && t[i + 1] == 0) return i + 2 - off;
    return 0;
}

inline Status WalkTable(const uint8_t* t, uint32_t len, Result& r) {
    r.structures = 0; r.end_marker = false; r.length = 0;
    uint32_t off = 0;
    while (off < len) {
        // 3.x tables may be padded after the end-of-table marker; a 2.x
        // table ends at its advertised length.
        const uint32_t size = StructureSize(t, len, off);
        if (!size) return Status::BadTable;
        ++r.structures;
        off += size;
        if (t[off - size] == 127) { r.end_marker = true; break; }
    }
    r.length = off;
    // 3.x has no structure count: without the end-of-table marker the walk
    // could only stop at the maximum size, which must then be exact.
    if (!r.structures || (r.v3 && !r.end_marker && off != len)) return Status::BadTable;
    return Status::Valid;
}

// Index-th string (1-based) of the structure at off, sanitized into out:
// printable ASCII kept, other bytes become '?', trailing spaces dropped.
// Returns false (out = "") for index 0 or a missing string.
inline bool String(const uint8_t* t, uint32_t len, uint32_t off, uint8_t index, char* out, uint32_t cap) {
    if (!cap) return false;
    out[0] = 0;
    const uint32_t size = StructureSize(t, len, off);
    if (!size || !index) return false;
    uint32_t at = off + t[off + 1];
    const uint32_t end = off + size;
    for (uint8_t i = 1; i < index; ++i) {
        if (t[at] == 0) return false;                 // end of the string set
        while (at < end && t[at]) ++at;
        ++at;
    }
    if (at >= end || t[at] == 0) return false;
    uint32_t n = 0;
    for (; at < end && t[at] && n + 1 < cap; ++at)
        out[n++] = (t[at] >= 0x20 && t[at] < 0x7F) ? char(t[at]) : '?';
    while (n && out[n - 1] == ' ') --n;
    out[n] = 0;
    return n != 0;
}

// ---- where the entry point comes from

struct BootInfo {
    Firmware firmware = Firmware::Unknown;
    uint64_t efi_system_table = 0;   // physical address, 0 when absent
    bool efi64 = false;
};

// Multiboot2 information: UEFI when GRUB passed an EFI system table (tags 11
// and 12) or kept boot services (18); BIOS otherwise. Multiboot1 is only ever
// produced by the BIOS GRUB here, so BIOS is assumed. Bounded tag walk.
inline BootInfo ReadBoot(const uint8_t* info, uint32_t magic) {
    BootInfo b;
    if (magic == 0x2BADB002u) { b.firmware = Firmware::Bios; return b; }
    if (magic != 0x36d76289u || !info) return b;
    const uint32_t total = U32(info);
    if (total < 16 || total > 65536) return b;
    for (uint32_t at = 8; at + 8 <= total;) {
        const uint32_t type = U32(info + at), size = U32(info + at + 4);
        if (type == 0 || size < 8 || size > total - at) break;
        if (type == 11 && size >= 12) { b.efi_system_table = U32(info + at + 8); b.efi64 = false; }
        if (type == 12 && size >= 16) { b.efi_system_table = U64(info + at + 8); b.efi64 = true; }
        if (type == 11 || type == 12 || type == 18) b.firmware = Firmware::Uefi;
        at += (size + 7u) & ~7u;
    }
    if (b.firmware == Firmware::Unknown) b.firmware = Firmware::Bios;
    return b;
}

// EFI configuration table GUIDs, in memory byte order.
constexpr uint8_t kSmbios3Guid[16] = {0x44,0x15,0xfd,0xf2,0x94,0x97,0x2c,0x4a,0x99,0x2e,0xe5,0xbb,0xcf,0x20,0xe3,0x94};
constexpr uint8_t kSmbiosGuid[16]  = {0x31,0x2d,0x9d,0xeb,0x88,0x2d,0xd3,0x11,0x9a,0x16,0x00,0x90,0x27,0x3f,0xc1,0x4d};

// Looks up the SMBIOS entry point in the EFI system table's configuration
// table, preferring the 3.x GUID. Sets entry (0 when absent).
inline Status FindEfiEntry(Reader& mem, const BootInfo& b, uint64_t& entry) {
    entry = 0;
    const uint64_t st = b.efi_system_table;
    if (!st) return Status::Missing;
    uint8_t h[120];
    const uint32_t need = b.efi64 ? 120 : 72;
    if (st >= kLimit || st > kLimit - need) return Status::OutOfRange;
    if (!mem.Read(st, h, need)) return Status::Inaccessible;
    if (!Same(h, "IBI SYST", 8) || U32(h + 12) < need) return Status::BadEntry;
    const uint64_t count = b.efi64 ? U64(h + 104) : U32(h + 64);
    const uint64_t table = b.efi64 ? U64(h + 112) : U32(h + 68);
    const uint32_t stride = b.efi64 ? 24 : 20;
    if (!table || count > kMaxEfiTables) return Status::BadEntry;
    if (table >= kLimit || count * stride > kLimit - table) return Status::OutOfRange;
    uint64_t smbios2 = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t e[24];
        if (!mem.Read(table + uint64_t(i) * stride, e, stride)) return Status::Inaccessible;
        const uint64_t ptr = b.efi64 ? U64(e + 16) : U32(e + 16);
        if (Same(e, reinterpret_cast<const char*>(kSmbios3Guid), 16)) { entry = ptr; return Status::Valid; }
        if (Same(e, reinterpret_cast<const char*>(kSmbiosGuid), 16) && !smbios2) smbios2 = ptr;
    }
    entry = smbios2;
    return entry ? Status::Valid : Status::Missing;
}

// Scans the BIOS area on 16-byte boundaries; a valid 3.x entry point wins
// over a 2.x one (SMBIOS 3 spec, 5.2). The first invalid anchor is reported
// when no valid one exists.
inline Status ScanLegacy(Reader& mem, Result& r) {
    Status seen = Status::Missing;
    Result two;
    bool have_two = false;
    for (uint32_t a = kLegacyBase; a + 0x20 <= kLegacyBase + kLegacySize; a += 16) {
        uint8_t buf[0x20];
        if (!mem.Read(a, buf, sizeof buf)) return Status::Inaccessible;
        if (!Same(buf, "_SM", 3)) continue;
        Result c;
        Status s = ParseEntry3(buf, sizeof buf, c);
        if (s == Status::Valid) { c.entry = a; c.firmware = r.firmware; r = c; return s; }
        if (s == Status::Missing) {
            s = ParseEntry2(buf, sizeof buf, c);
            if (s == Status::Valid && !have_two) { c.entry = a; two = c; have_two = true; }
        }
        if (s == Status::BadEntry && seen == Status::Missing) seen = s;
    }
    if (have_two) { two.firmware = r.firmware; r = two; return Status::Valid; }
    return seen;
}

// Full discovery: locate the entry point (EFI configuration table under
// UEFI, BIOS scan otherwise), validate the table's range and copy it into
// buf (cap bytes), then walk it. r.status holds the outcome.
inline Result Discover(Reader& mem, const BootInfo& boot, uint8_t* buf, uint32_t cap) {
    Result r;
    r.firmware = boot.firmware;
    Status s;
    if (boot.firmware == Firmware::Uefi) {
        uint64_t entry = 0;
        s = FindEfiEntry(mem, boot, entry);
        if (s == Status::Valid) {
            r.source = Source::EfiTable;
            s = ReadEntry(mem, entry, r);
            if (s == Status::Missing) s = Status::BadEntry;   // the GUID pointed at no anchor
        }
    } else {
        s = ScanLegacy(mem, r);   // replaces r with the chosen entry
        r.source = Source::LegacyScan;
    }
    if (s == Status::Valid) {
        const uint64_t want = r.advertised;
        if (r.table >= kLimit || want > kLimit - r.table) s = Status::OutOfRange;
        else if (want > cap || want > kMaxTable) s = Status::TooLarge;
        else if (!mem.Read(r.table, buf, uint32_t(want))) s = Status::Inaccessible;
        else s = WalkTable(buf, uint32_t(want), r);
    }
    r.status = s;
    return r;
}

inline const char* StatusName(Status s) {
    switch (s) {
    case Status::Missing: return "missing";
    case Status::Valid: return "valid";
    case Status::BadEntry: return "invalid entry point";
    case Status::OutOfRange: return "above 4 GiB, not mappable on i386";
    case Status::TooLarge: return "table too large";
    case Status::Inaccessible: return "not readable";
    case Status::BadTable: return "malformed structure table";
    }
    return "?";
}
inline const char* FirmwareName(Firmware f) {
    return f == Firmware::Bios ? "BIOS" : f == Firmware::Uefi ? "UEFI" : "unknown";
}
inline const char* SourceName(Source s) {
    return s == Source::LegacyScan ? "F0000-FFFFF scan" : s == Source::EfiTable ? "EFI configuration table" : "none";
}
}  // namespace kos::hwinfo::smbios
