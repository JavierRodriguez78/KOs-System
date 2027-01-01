#pragma once
#include <common/types.hpp>

// The boot information contract (#381, tracker #378): what any loader told
// the kernel, in one versioned, bounded and architecture-neutral record.
//
// - Filled from Multiboot1 or Multiboot2. The UEFI boot (#382) is GRUB
//   x86_64-efi with Multiboot2: the same parser, plus the EFI tags. GRUB ends
//   Boot Services and its map (tag 6) is the final one; the firmware's own
//   map (tag 17) is kept as a cross-check, and the firmware signal follows
//   #330 (an EFI system table or kept Boot Services means UEFI).
// - Every address and length is 64-bit and kept as given. A range whose end
//   would overflow 2^64 is rejected and counted, never truncated or wrapped;
//   regions above 4 GiB are kept, and a consumer that cannot address them
//   (the i386 kernel) skips them itself.
// - Everything is copied: once Parse() returns, nothing reads the loader's
//   memory again. Fixed capacities; what does not fit is counted.
// - Normalize() builds the physical map the allocator uses: sorted, no
//   overlaps, every byte with one type. Anything not usable wins over usable,
//   gaps are never usable, usable memory is cut to whole pages.
//
// Pure: the same code runs in the kernels and in the host tests.
namespace kos::boot {
using namespace kos::common;

constexpr uint32_t kVersion = 1;
constexpr uint32_t kPage = 4096;
constexpr uint32_t kMaxRaw = 128;          // regions as the loader gave them, plus reservations
constexpr uint32_t kMaxPieces = 2 * kMaxRaw - 1;   // 2 * kMaxRaw boundaries cut at most this many ranges
constexpr uint32_t kMaxMap = 3 * kMaxPieces;       // whole pages split a usable range in up to 3: never more
constexpr uint32_t kMaxModules = 16;
constexpr uint32_t kCmdline = 256;
constexpr uint32_t kModuleName = 64;
constexpr uint32_t kMaxInfoBytes = 1u << 20;   // a larger information block is refused

// In priority order: when ranges overlap, the higher value wins.
enum class Type : uint8_t {
    Usable = 1,          // firmware: available RAM
    AcpiReclaimable,     // firmware: ACPI tables, reusable after they are read
    Reserved,            // firmware: reserved (or a type it did not name)
    AcpiNvs,             // firmware: must be preserved across sleep
    LowMemory,           // policy: the first MiB (BIOS data, EBDA, trampolines)
    BootInfo,            // the loader's information block (until it is copied)
    Framebuffer,         // the linear framebuffer
    Module,              // a boot module
    Kernel,              // the kernel image
    Bad,                 // firmware: defective RAM
};
const char* TypeName(Type t);

enum class Loader : uint8_t { None, Multiboot1, Multiboot2, Uefi };
enum class MapSource : uint8_t {
    None,           // no memory information at all
    BasicMemInfo,   // only mem_lower/mem_upper: a conservative map is derived
    Firmware,       // a firmware memory map (Multiboot mmap tag / E820 / UEFI)
};
enum class Status : uint8_t {
    Valid,      // everything read
    Partial,    // usable, but entries were rejected or did not fit (see the counters)
    Missing,    // no memory information: nothing may be allocated
    Invalid,    // the information block itself is malformed: nothing may be trusted
};
const char* StatusName(Status s);

struct Range {
    uint64_t first = 0, end = 0;   // [first, end)
    Type type = Type::Reserved;
    uint64_t Bytes() const { return end - first; }
};

struct Module {
    uint64_t first = 0, end = 0;
    char name[kModuleName] = {};
};

struct Framebuffer {
    bool present = false;
    uint64_t address = 0;
    uint32_t pitch = 0, width = 0, height = 0;
    uint8_t bpp = 0, kind = 0;     // kind: 0 indexed, 1 RGB, 2 EGA text
    uint64_t Bytes() const { return uint64_t(pitch) * height; }
};

// How the firmware started the loader: the loader's signal, never what the
// board advertises (#330). Multiboot1 carries none.
enum class Firmware : uint8_t { Unknown, Bios, Uefi };

struct Efi {
    uint64_t system_table = 0;     // tag 11 (32-bit) or 12 (64-bit); 0 when absent
    bool efi64 = false;
    bool boot_services = false;    // tag 18: the loader left Boot Services running
    bool map_given = false;        // tag 17: the firmware's map at ExitBootServices
    uint32_t map_descriptors = 0;
    uint64_t map_free_bytes = 0;   // loader, boot services and conventional memory
};

struct Acpi {
    uint8_t revision = 0;          // 0: none given; 1: RSDP 1.0 (tag 14); 2: 2.0+ (tag 15)
    uint8_t rsdp[36] = {};         // the loader's copy of the RSDP
    uint32_t rsdp_bytes = 0;
    uint64_t rsdt = 0, xsdt = 0;   // from the copy, not validated here
};

struct BootInfo {
    uint32_t version = kVersion;
    uint32_t size = sizeof(BootInfo);
    Loader loader = Loader::None;
    Status status = Status::Missing;
    MapSource source = MapSource::None;

    Range raw[kMaxRaw];            // loader map + reservations, unordered, may overlap
    uint32_t raw_count = 0;
    Range map[kMaxMap];            // Normalize(): sorted, disjoint, merged
    uint32_t map_count = 0;

    Module module[kMaxModules];
    uint32_t module_count = 0;
    Framebuffer framebuffer;
    Acpi acpi;
    Firmware firmware = Firmware::Unknown;
    Efi efi;
    char cmdline[kCmdline] = {};
    char loader_name[kModuleName] = {};
    uint64_t info_first = 0, info_end = 0;   // the loader's block, reserved
    uint32_t mem_lower_kib = 0, mem_upper_kib = 0;

    // What was not taken, so nothing is lost silently
    uint32_t rejected_ranges = 0;  // overflowing, or end before start
    uint32_t dropped_ranges = 0;   // did not fit in raw[]
    uint32_t dropped_modules = 0;
    bool cmdline_truncated = false;

    uint64_t UsableBytes() const;
    uint64_t HighestUsableEnd() const;
};

// A consumer must check this before reading a record it did not build.
inline bool Compatible(const BootInfo& b) { return b.version == kVersion && b.size == sizeof(BootInfo); }

// ---- building

inline uint32_t Rd32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
inline uint64_t Rd64(const uint8_t* p) { return uint64_t(Rd32(p)) | uint64_t(Rd32(p + 4)) << 32; }

// [first, first + length) as a range, unless it overflows.
inline bool MakeRange(uint64_t first, uint64_t length, uint64_t& end) {
    if (length > ~uint64_t(0) - first) return false;
    end = first + length;
    return true;
}

inline void AddRange(BootInfo& b, uint64_t first, uint64_t end, Type type) {
    if (end < first) { ++b.rejected_ranges; return; }
    if (end == first) return;
    if (b.raw_count == kMaxRaw) { ++b.dropped_ranges; return; }
    b.raw[b.raw_count++] = Range{first, end, type};
}
inline void AddLength(BootInfo& b, uint64_t first, uint64_t length, Type type) {
    uint64_t end;
    if (!MakeRange(first, length, end)) { ++b.rejected_ranges; return; }
    AddRange(b, first, end, type);
}

// Firmware memory types (E820 numbering, also Multiboot's)
inline Type FirmwareType(uint32_t t) {
    switch (t) {
    case 1: return Type::Usable;
    case 3: return Type::AcpiReclaimable;
    case 4: return Type::AcpiNvs;
    case 5: return Type::Bad;
    default: return Type::Reserved;   // 2 and anything unknown
    }
}

inline void CopyString(char* out, uint32_t cap, const uint8_t* s, uint32_t avail, bool* truncated) {
    uint32_t i = 0;
    for (; i < avail && s[i] && i + 1 < cap; ++i) out[i] = (s[i] >= 0x20 && s[i] < 0x7F) ? char(s[i]) : '?';
    out[i] = 0;
    if (truncated && i < avail && s[i]) *truncated = true;
}

inline void AddModule(BootInfo& b, uint64_t first, uint64_t end, const uint8_t* name, uint32_t avail) {
    if (end < first) { ++b.rejected_ranges; return; }
    if (b.module_count == kMaxModules) ++b.dropped_modules;
    else {
        Module& m = b.module[b.module_count++];
        m.first = first; m.end = end;
        CopyString(m.name, sizeof m.name, name, avail, nullptr);
    }
    // Reserved even when it does not fit the module list
    AddRange(b, first, end, Type::Module);
}

// Reads `memory` at a physical address. The kernel passes a reader over its
// identity map; the host tests one over a buffer. False: not readable.
struct Memory {
    virtual bool Read(uint64_t phys, void* out, uint32_t len) = 0;
    virtual const uint8_t* View(uint64_t phys, uint32_t len) = 0;   // nullptr when not readable
    virtual ~Memory() = default;
};

// Multiboot2: the whole block is checked before any tag is trusted.
inline Status ParseMultiboot2(const uint8_t* d, uint32_t bytes, BootInfo& b) {
    if (bytes < 16 || bytes > kMaxInfoBytes || (bytes & 7u) || Rd32(d) != bytes) return Status::Invalid;
    bool end_seen = false, map_seen = false, meminfo = false, uefi = false;
    for (uint32_t at = 8; at < bytes;) {
        if (bytes - at < 8) return Status::Invalid;
        const uint32_t type = Rd32(d + at), size = Rd32(d + at + 4);
        if (size < 8 || size > bytes - at) return Status::Invalid;
        const uint32_t next = (size + 7u) & ~7u;
        if (next > bytes - at) return Status::Invalid;
        const uint8_t* t = d + at;
        switch (type) {
        case 0:
            if (size != 8 || at + 8 != bytes) return Status::Invalid;
            end_seen = true;
            break;
        case 1: CopyString(b.cmdline, sizeof b.cmdline, t + 8, size - 8, &b.cmdline_truncated); break;
        case 2: CopyString(b.loader_name, sizeof b.loader_name, t + 8, size - 8, nullptr); break;
        case 3:
            if (size < 16) return Status::Invalid;
            AddModule(b, Rd32(t + 8), Rd32(t + 12), t + 16, size - 16);
            break;
        case 4:
            if (size < 16) return Status::Invalid;
            b.mem_lower_kib = Rd32(t + 8); b.mem_upper_kib = Rd32(t + 12);
            meminfo = true;
            break;
        case 6: {
            if (map_seen || size < 16) return Status::Invalid;
            map_seen = true;
            const uint32_t stride = Rd32(t + 8), version = Rd32(t + 12);
            if (version != 0 || stride < 24 || (size - 16) % stride) return Status::Invalid;
            for (uint32_t n = 16; n < size; n += stride)
                AddLength(b, Rd64(t + n), Rd64(t + n + 8), FirmwareType(Rd32(t + n + 16)));
            break;
        }
        case 8:
            if (size < 32 || b.framebuffer.present) return Status::Invalid;
            b.framebuffer.present = true;
            b.framebuffer.address = Rd64(t + 8);
            b.framebuffer.pitch = Rd32(t + 16); b.framebuffer.width = Rd32(t + 20); b.framebuffer.height = Rd32(t + 24);
            b.framebuffer.bpp = t[28]; b.framebuffer.kind = t[29];
            break;
        case 14: case 15: {
            const uint32_t n = size - 8 < sizeof b.acpi.rsdp ? size - 8 : uint32_t(sizeof b.acpi.rsdp);
            if (type == 15 || b.acpi.revision < 2) {     // a 2.0 copy wins over a 1.0 one, in either order
                for (uint32_t i = 0; i < n; ++i) b.acpi.rsdp[i] = t[8 + i];
                b.acpi.rsdp_bytes = n;
                b.acpi.revision = type == 14 ? 1 : 2;
                b.acpi.rsdt = n >= 20 ? Rd32(b.acpi.rsdp + 16) : 0;
                b.acpi.xsdt = n >= 32 && type == 15 ? Rd64(b.acpi.rsdp + 24) : 0;
            }
            break;
        }
        case 11:
            if (size < 12) return Status::Invalid;
            if (!b.efi.efi64) b.efi.system_table = Rd32(t + 8);   // a 64-bit table wins
            uefi = true;
            break;
        case 12:
            if (size < 16) return Status::Invalid;
            b.efi.system_table = Rd64(t + 8);
            b.efi.efi64 = true;
            uefi = true;
            break;
        case 17: {
            // Evidence only, so a descriptor layout this code does not know
            // leaves the map unread instead of failing the boot.
            if (size < 16 || b.efi.map_given) return Status::Invalid;
            const uint32_t stride = Rd32(t + 8);
            if (stride < 40) break;
            // Validate complete descriptors before reading; addition can wrap.
            if (stride > kMaxInfoBytes || (size - 16) % stride) return Status::Invalid;
            b.efi.map_given = true;
            for (uint32_t n = 16; stride <= size - n; n += stride) {
                ++b.efi.map_descriptors;
                const uint32_t type = Rd32(t + n);
                const uint64_t pages = Rd64(t + n + 24);
                // EfiLoaderCode/Data, EfiBootServicesCode/Data, EfiConventionalMemory
                if (((type >= 1 && type <= 4) || type == 7) && pages <= (~uint64_t(0) >> 12)) {
                    const uint64_t add = pages << 12;   // saturates: evidence, never wraps
                    b.efi.map_free_bytes = add > ~uint64_t(0) - b.efi.map_free_bytes ? ~uint64_t(0) : b.efi.map_free_bytes + add;
                }
            }
            break;
        }
        case 18:
            b.efi.boot_services = true;
            uefi = true;
            break;
        default: break;   // tags this contract does not carry
        }
        if (end_seen) break;
        at += next;
    }
    if (!end_seen) return Status::Invalid;
    b.firmware = uefi ? Firmware::Uefi : Firmware::Bios;
    b.source = map_seen ? MapSource::Firmware : meminfo ? MapSource::BasicMemInfo : MapSource::None;
    return Status::Valid;
}

// Multiboot1: the fixed header and, by its flags, the map and modules.
inline Status ParseMultiboot1(Memory& mem, const uint8_t* d, BootInfo& b) {
    const uint32_t flags = Rd32(d);
    if (flags & (1u << 0)) { b.mem_lower_kib = Rd32(d + 4); b.mem_upper_kib = Rd32(d + 8); }
    if (flags & (1u << 2)) {
        uint8_t s[kCmdline];
        uint32_t n = 0;
        for (; n < kCmdline && mem.Read(Rd32(d + 16) + uint64_t(n), &s[n], 1) && s[n]; ++n) {}
        CopyString(b.cmdline, sizeof b.cmdline, s, n, nullptr);
        if (n == kCmdline) b.cmdline_truncated = true;
    }
    if (flags & (1u << 3)) {
        const uint32_t count = Rd32(d + 20);
        const uint64_t at = Rd32(d + 24);
        for (uint32_t i = 0; i < count; ++i) {
            uint8_t e[16];
            if (!mem.Read(at + uint64_t(i) * 16, e, 16)) return Status::Invalid;
            uint8_t name[kModuleName];
            uint32_t n = 0;
            for (; n < kModuleName && mem.Read(Rd32(e + 8) + uint64_t(n), &name[n], 1) && name[n]; ++n) {}
            AddModule(b, Rd32(e), Rd32(e + 4), name, n);
        }
    }
    bool map = false;
    if (flags & (1u << 6)) {
        const uint32_t length = Rd32(d + 44);
        const uint8_t* m = length <= kMaxInfoBytes ? mem.View(Rd32(d + 48), length) : nullptr;
        if (!m) return Status::Invalid;
        // Length-prefixed entries; the size field excludes itself.
        for (uint32_t at = 0; at < length;) {
            if (length - at < 4) return Status::Invalid;
            const uint32_t size = Rd32(m + at);
            if (size < 20 || size > length - at - 4) return Status::Invalid;
            AddLength(b, Rd64(m + at + 4), Rd64(m + at + 12), FirmwareType(Rd32(m + at + 20)));
            at += size + 4;
        }
        AddLength(b, Rd32(d + 48), length, Type::BootInfo);
        map = true;
    }
    if (flags & (1u << 12)) {
        b.framebuffer.present = true;
        b.framebuffer.address = Rd64(d + 88);
        b.framebuffer.pitch = Rd32(d + 96); b.framebuffer.width = Rd32(d + 100); b.framebuffer.height = Rd32(d + 104);
        b.framebuffer.bpp = d[108]; b.framebuffer.kind = d[109];
    }
    b.source = map ? MapSource::Firmware : (flags & 1u) ? MapSource::BasicMemInfo : MapSource::None;
    return Status::Valid;
}

// ---- normalization

inline void SortRanges(Range* r, uint32_t n) {
    for (uint32_t i = 1; i < n; ++i) {
        const Range x = r[i];
        uint32_t j = i;
        while (j && (r[j - 1].first > x.first || (r[j - 1].first == x.first && r[j - 1].end > x.end))) { r[j] = r[j - 1]; --j; }
        r[j] = x;
    }
}

// Sorted, disjoint, merged; usable cut to whole pages (the cut-off bytes
// become Reserved). O(n^2) on at most kMaxRaw ranges.
inline void Normalize(BootInfo& b) {
    uint64_t cut[2 * kMaxRaw];
    uint32_t n = 0;
    for (uint32_t i = 0; i < b.raw_count; ++i) { cut[n++] = b.raw[i].first; cut[n++] = b.raw[i].end; }
    for (uint32_t i = 1; i < n; ++i) {          // sort the boundaries
        const uint64_t x = cut[i];
        uint32_t j = i;
        while (j && cut[j - 1] > x) { cut[j] = cut[j - 1]; --j; }
        cut[j] = x;
    }
    b.map_count = 0;
    for (uint32_t k = 0; k + 1 < n; ++k) {
        const uint64_t lo = cut[k], hi = cut[k + 1];
        if (lo == hi) continue;
        bool covered = false;
        Type t = Type::Usable;
        for (uint32_t i = 0; i < b.raw_count; ++i) {
            const Range& r = b.raw[i];
            if (r.first <= lo && hi <= r.end) {
                if (!covered || uint8_t(r.type) > uint8_t(t)) t = r.type;
                covered = true;
            }
        }
        if (!covered) continue;                 // a gap: not memory anyone described
        if (b.map_count && b.map[b.map_count - 1].type == t && b.map[b.map_count - 1].end == lo)
            b.map[b.map_count - 1].end = hi;
        else
            b.map[b.map_count++] = Range{lo, hi, t};
    }
    // Whole pages only: shave partial pages of usable ranges into Reserved.
    // In place (no scratch copy on the boot stack): expand from the back,
    // each range into its 1-3 pieces, then merge neighbours going forward.
    auto split = [](const Range& r, Range* piece) -> uint32_t {
        if (r.type != Type::Usable) { piece[0] = r; return 1; }
        // Round the start up without overflowing: the last partial page of
        // the address space can never start a whole page.
        const uint64_t rem = r.first % kPage;
        const bool fits = !rem || r.first <= ~uint64_t(0) - (kPage - rem);
        const uint64_t lo = rem ? r.first + (kPage - rem) : r.first;
        const uint64_t hi = r.end - r.end % kPage;
        if (!fits || lo >= hi) { piece[0] = Range{r.first, r.end, Type::Reserved}; return 1; }
        uint32_t n = 0;
        if (r.first < lo) piece[n++] = Range{r.first, lo, Type::Reserved};
        piece[n++] = Range{lo, hi, Type::Usable};
        if (hi < r.end) piece[n++] = Range{hi, r.end, Type::Reserved};
        return n;
    };
    uint32_t total = 0;
    for (uint32_t i = 0; i < b.map_count; ++i) {
        Range piece[3];
        total += split(b.map[i], piece);
    }
    // total <= 3 * map_count <= kMaxMap. Writing range i's pieces from the
    // back never reaches below index i: ranges 0..i-1 still need a slot each.
    uint32_t w = total;
    for (uint32_t i = b.map_count; i-- > 0;) {
        Range piece[3];
        const uint32_t n = split(b.map[i], piece);
        for (uint32_t k = n; k-- > 0;) b.map[--w] = piece[k];
    }
    uint32_t m = 0;
    for (uint32_t k = 0; k < total; ++k) {
        if (m && b.map[m - 1].type == b.map[k].type && b.map[m - 1].end == b.map[k].first) b.map[m - 1].end = b.map[k].end;
        else b.map[m++] = b.map[k];
    }
    b.map_count = m;
}

// Back to an empty record in place: `b = BootInfo{}` built a temporary of
// the record's size on the stack, more than the x86-64 boot stack had.
inline void Reset(BootInfo& b) {
    volatile uint8_t* p = reinterpret_cast<volatile uint8_t*>(&b);
    for (uint32_t i = 0; i < sizeof(BootInfo); ++i) p[i] = 0;
    b.version = kVersion;
    b.size = sizeof(BootInfo);
    b.loader = Loader::None;
    b.status = Status::Missing;
    b.source = MapSource::None;
    b.firmware = Firmware::Unknown;
}

struct Image { uint64_t first, end; };   // the kernel image, from the linker

// The whole step: parse, reserve what the kernel knows, normalize.
// `info` is the loader's block (physical == the address the kernel reads).
inline void Build(Memory& mem, uint32_t magic, uint64_t info, Image kernel, BootInfo& b) {
    Reset(b);
    Status st = Status::Missing;
    if (magic == 0x36d76289u) {
        b.loader = Loader::Multiboot2;
        uint8_t head[8];
        if ((info & 7u) || !mem.Read(info, head, 8)) st = Status::Invalid;
        else {
            const uint32_t bytes = Rd32(head);
            const uint8_t* d = bytes <= kMaxInfoBytes ? mem.View(info, bytes) : nullptr;
            st = d ? ParseMultiboot2(d, bytes, b) : Status::Invalid;
            if (st != Status::Invalid) { b.info_first = info; b.info_end = info + bytes; }
        }
    } else if (magic == 0x2BADB002u) {
        b.loader = Loader::Multiboot1;
        const uint8_t* d = mem.View(info, 116);
        st = d ? ParseMultiboot1(mem, d, b) : Status::Invalid;
        if (st != Status::Invalid) { b.info_first = info; b.info_end = info + 116; }
    }
    if (st == Status::Invalid) { b.status = st; b.raw_count = b.map_count = 0; return; }

    // Only RAM information makes usable memory. Without a firmware map, the
    // basic fields give at most [0, 640 KiB) and [1 MiB, 1 MiB + upper).
    if (b.source == MapSource::BasicMemInfo) {
        AddLength(b, 0, uint64_t(b.mem_lower_kib) * 1024, Type::Usable);
        AddLength(b, 0x100000, uint64_t(b.mem_upper_kib) * 1024, Type::Usable);
    }
    AddRange(b, 0, 0x100000, Type::LowMemory);
    AddRange(b, kernel.first, kernel.end, Type::Kernel);
    AddRange(b, b.info_first, b.info_end, Type::BootInfo);
    if (b.framebuffer.present) AddLength(b, b.framebuffer.address, b.framebuffer.Bytes(), Type::Framebuffer);
    Normalize(b);
    bool usable = false;
    for (uint32_t i = 0; i < b.map_count; ++i) usable |= b.map[i].type == Type::Usable;
    b.status = !usable || b.source == MapSource::None ? Status::Missing
             : (b.rejected_ranges || b.dropped_ranges || b.dropped_modules) ? Status::Partial : Status::Valid;
}

inline uint64_t BootInfo::UsableBytes() const {
    uint64_t n = 0;
    for (uint32_t i = 0; i < map_count; ++i) if (map[i].type == Type::Usable) n += map[i].Bytes();
    return n;
}
inline uint64_t BootInfo::HighestUsableEnd() const {
    uint64_t e = 0;
    for (uint32_t i = 0; i < map_count; ++i) if (map[i].type == Type::Usable && map[i].end > e) e = map[i].end;
    return e;
}

// ---- early frame allocator

// Hands out whole free pages of the normalized map, lowest first, below
// `limit` (what the caller can address). No free: early boot only; the
// real allocator takes over from the same map. Never a page that is not
// Usable, never page 0.
struct EarlyFrames {
    const BootInfo* b = nullptr;
    uint64_t limit = 0;
    uint32_t range = 0;
    uint64_t next = 0;
    uint64_t handed = 0;

    void Init(const BootInfo& info, uint64_t below) { b = &info; limit = below; range = 0; next = 0; handed = 0; }
    uint64_t Alloc() {
        if (!b || (b->status != Status::Valid && b->status != Status::Partial)) return 0;
        for (; range < b->map_count; ++range, next = 0) {
            const Range& r = b->map[range];
            if (r.type != Type::Usable) continue;
            uint64_t at = next > r.first ? next : r.first;
            if (!at) at = kPage;
            if (at >= r.end || at >= limit || r.end - at < kPage || limit - at < kPage) continue;
            next = at + kPage;
            ++handed;
            return at;
        }
        return 0;
    }
};

inline const char* TypeName(Type t) {
    switch (t) {
    case Type::Usable: return "usable";
    case Type::AcpiReclaimable: return "ACPI reclaimable";
    case Type::Reserved: return "reserved";
    case Type::AcpiNvs: return "ACPI NVS";
    case Type::LowMemory: return "low memory";
    case Type::BootInfo: return "boot information";
    case Type::Framebuffer: return "framebuffer";
    case Type::Module: return "module";
    case Type::Kernel: return "kernel";
    case Type::Bad: return "bad RAM";
    }
    return "?";
}
inline const char* StatusName(Status s) {
    switch (s) {
    case Status::Valid: return "valid";
    case Status::Partial: return "partial";
    case Status::Missing: return "missing";
    case Status::Invalid: return "invalid";
    }
    return "?";
}
inline const char* FirmwareName(Firmware f) {
    switch (f) {
    case Firmware::Bios: return "BIOS";
    case Firmware::Uefi: return "UEFI";
    case Firmware::Unknown: return "not signalled";
    }
    return "?";
}

}  // namespace kos::boot
