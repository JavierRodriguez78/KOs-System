#pragma once
// Static ELF64 user images (#386). Parse only bounded ELF program headers;
// section headers and physical addresses grant no authority. The caller
// supplies immutable file bytes and a newly created, inactive user space.
// No interpreter, dynamic relocations, W+X pages or executable stack.
#include <memory/vm64.hpp>

namespace kos::elf64 {
using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::uint64_t;
constexpr uint64_t kMaxFileBytes = 2 * 1024 * 1024;
constexpr uint64_t kMaxMappedBytes = 4 * 1024 * 1024;
constexpr uint32_t kMaxSegments = 16;
constexpr uint64_t kHeaderSize = 64, kProgramHeaderSize = 56;
constexpr uint32_t kLoad = 1, kNull = 0, kStack = 0x6474e551u;
constexpr uint32_t kX = 1, kW = 2, kR = 4;

enum class Result : uint8_t {
    Ok, Truncated, WrongClass, Header, Unsupported, Range, Overlap, Entry, Mapping
};
struct Segment {
    uint64_t address, mapped_bytes, offset, file_bytes, memory_bytes;
    uint32_t protection;
};
struct Plan {
    uint64_t entry = 0;
    uint32_t count = 0;
    Segment segments[kMaxSegments]{};
};

inline uint16_t Read16(const uint8_t* b) {
    return uint16_t(b[0]) | (uint16_t(b[1]) << 8);
}
inline uint32_t Read32(const uint8_t* b) {
    return uint32_t(Read16(b)) | (uint32_t(Read16(b+2)) << 16);
}
inline uint64_t Read64(const uint8_t* b) {
    return uint64_t(Read32(b)) | (uint64_t(Read32(b+4)) << 32);
}
inline bool Fits(uint64_t offset, uint64_t bytes, uint64_t limit) {
    return offset <= limit && bytes <= limit - offset;
}
inline bool PowerOfTwo(uint64_t n) { return n && !(n & (n-1)); }

// image_end excludes the stack and its unmapped guard. Result is atomic:
// no partial plan may be consumed on refusal.
inline Result Parse(const uint8_t* bytes, uint64_t size, uint64_t image_end, Plan& out) {
    out = {};
    if (!bytes || size < 16) return Result::Truncated;
    if (bytes[0] != 0x7f || bytes[1] != 'E' || bytes[2] != 'L' || bytes[3] != 'F')
        return Result::Header;
    if (bytes[4] != 2) return Result::WrongClass;  // including ELF32
    if (size < kHeaderSize) return Result::Truncated;
    if (size > kMaxFileBytes || image_end < vm64::kUserFirst ||
        image_end > vm64::kUserEnd || (image_end & (vm64::kPage-1)))
        return Result::Range;
    // ELF64 little-endian v1, generic SYSV ABI, ET_EXEC, EM_X86_64.
    if (bytes[5] != 1 || bytes[6] != 1 || bytes[7] != 0 || bytes[8] != 0 ||
        Read16(bytes+16) != 2 || Read16(bytes+18) != 62 ||
        Read32(bytes+20) != 1 || Read32(bytes+48) != 0 ||
        Read16(bytes+52) != kHeaderSize || Read16(bytes+54) != kProgramHeaderSize)
        return Result::Header;
    const uint64_t entry = Read64(bytes+24), phoff = Read64(bytes+32);
    const uint32_t phnum = Read16(bytes+56);
    if (!phnum || phnum > kMaxSegments || phoff < kHeaderSize || (phoff & 7))
        return Result::Header;
    if (!Fits(phoff, uint64_t(phnum)*kProgramHeaderSize, size)) return Result::Truncated;

    Plan p{};
    p.entry = entry;
    uint64_t total = 0;
    bool entry_valid = false, stack_seen = false;
    for (uint32_t i=0; i<phnum; ++i) {
        const uint8_t* h = bytes + phoff + uint64_t(i)*kProgramHeaderSize;
        const uint32_t type = Read32(h), flags = Read32(h+4);
        const uint64_t off = Read64(h+8), va = Read64(h+16);
        const uint64_t filesz = Read64(h+32), memsz = Read64(h+40), align = Read64(h+48);
        if (type == kNull) continue;
        if (type == kStack) {
            if (stack_seen || flags != (kR|kW) || filesz || memsz) return Result::Unsupported;
            stack_seen = true;
            continue;
        }
        // Reject PT_INTERP, PT_DYNAMIC, PT_TLS and all unsupported metadata.
        if (type != kLoad) return Result::Unsupported;
        if ((flags & ~7u) || !(flags & kR) || ((flags & kW) && (flags & kX)))
            return Result::Unsupported;
        if (!memsz || filesz > memsz || !Fits(off, filesz, size)) return Result::Range;
        // The SDK emits disjoint page-aligned load segments, with no
        // sub-page aliases. Larger aligned segments up to 2 MiB allowed.
        if (!PowerOfTwo(align) || align < vm64::kPage || align > 2*1024*1024 ||
            ((off|va) & (vm64::kPage-1)) || (off & (align-1)) != (va & (align-1)))
            return Result::Range;
        if (memsz > kMaxMappedBytes || va < vm64::kUserFirst) return Result::Range;
        const uint64_t mapped = (memsz + vm64::kPage-1) & ~(vm64::kPage-1);
        if (mapped > kMaxMappedBytes - total || !Fits(va, mapped, image_end))
            return Result::Range;
        for (uint32_t j=0; j<p.count; ++j) {
            const auto& prior = p.segments[j];
            if (va < prior.address+prior.mapped_bytes && prior.address < va+mapped)
                return Result::Overlap;
        }
        uint32_t prot = vm64::kUser | vm64::kRead;
        if (flags & kW) prot |= vm64::kWrite;
        if (flags & kX) prot |= vm64::kExec;
        p.segments[p.count++] = {va,mapped,off,filesz,memsz,prot};
        total += mapped;
        // The first instruction must be inside actual file-backed RX data,
        // not padding, BSS or a writable region.
        if ((flags & kX) && entry >= va && entry-va < filesz) entry_valid = true;
    }
    if (!p.count || !entry_valid) return Result::Entry;
    out = p;
    return Result::Ok;
}

// Install from immutable bytes into the inactive space. Validate all
// segments first, then map all of them before copying. Roll back only our
// own mapped ranges on failure; caller must also destroy any failed
// process space. MapFresh zeroes the entire pages, including BSS/padding.
inline Result Install(const uint8_t* bytes, uint64_t size, uint64_t image_end,
                      vm64::Space& space, vm64::Phys& phys, uint64_t& entry) {
    entry = 0;
    Plan p{};
    Result result = Parse(bytes,size,image_end,p);
    if (result != Result::Ok) return result;
    if (!space.Root()) return Result::Mapping;
    uint32_t mapped = 0;
    for (; mapped < p.count; ++mapped) {
        const auto& seg = p.segments[mapped];
        if (space.MapFresh(seg.address,seg.mapped_bytes,seg.protection) != vm64::Error::Ok) {
            while (mapped) {
                const auto& prior = p.segments[--mapped];
                space.Unmap(prior.address,prior.mapped_bytes);
            }
            return Result::Mapping;
        }
    }
    for (uint32_t i=0;i<p.count;++i) {
        const auto& seg = p.segments[i];
        for (uint64_t done=0;done<seg.file_bytes;done+=vm64::kPage) {
            const auto walk = space.Query(seg.address+done);
            // MapFresh just installed an owned user page. Copy through the
            // kernel's physical alias, never through a user virtual pointer.
            if (!walk.present || !walk.owned || !walk.user || walk.size!=vm64::kPage) {
                for (uint32_t j=0;j<p.count;++j)
                    space.Unmap(p.segments[j].address,p.segments[j].mapped_bytes);
                return Result::Mapping;
            }
            auto* dst = reinterpret_cast<uint8_t*>(phys.Table(walk.pa));
            const uint64_t left = seg.file_bytes-done;
            const uint64_t count = left < vm64::kPage ? left : vm64::kPage;
            for (uint64_t j=0;j<count;++j) dst[j]=bytes[seg.offset+done+j];
        }
    }
    entry = p.entry;
    return Result::Ok;
}
} // namespace kos::elf64
