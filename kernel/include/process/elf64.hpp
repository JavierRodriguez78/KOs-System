#pragma once
// ELF64 executables for x86-64 Ring 3 (#386, tracker #378): the checks,
// without the machine.
//
// Accepted: a static, non-PIE ELF64 executable for x86-64 (ET_EXEC,
// EM_X86_64, little endian, version 1), with 1 to kMaxSegments PT_LOAD
// segments. Everything else is refused with its own reason before anything
// is mapped:
//
// - ELF32 (the i386 programs) is refused by name, not as "bad file";
// - a dynamic program (PT_INTERP, PT_DYNAMIC) or a PIE (ET_DYN), TLS
//   (PT_TLS) and an executable stack (PT_GNU_STACK with PF_X);
// - a header or program header table that does not fit the file (a
//   truncated file), a wrong header or entry size, too many entries;
// - a segment whose bytes are not all in the file, filesz above memsz, an
//   offset and address that disagree within the page, an address out of the
//   program window (below kWindowFirst, at or above the stack guard, or an
//   overflow), writable and executable at once;
// - two segments in the same page (overlap, or merely sharing a page:
//   each page gets exactly one set of permissions);
// - more than the image limit in pages, an entry point outside the file
//   bytes of an executable segment.
//
// Every field is read byte by byte, little endian: a file at any alignment
// and of any content is safe to check. Pure: the kernel
// (kernel/arch/x86_64/process64.cpp) and the host tests
// (kernel/tests/process/test_elf64.cpp) run the same code.
#include <common/types.hpp>
#include <kos/user_image64.h>

namespace kos::elf64 {
using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::uint64_t;

constexpr uint64_t kPage = 4096;
constexpr uint32_t kMaxSegments = 16;           // PT_LOAD entries
constexpr uint32_t kMaxHeaders = 32;           // program header entries
// The program window: from 64 KiB (no low page ever mapped, so null and
// small offsets from it fault) to the stack's guard page
constexpr uint64_t kWindowFirst = KOS64_IMAGE_FIRST;
constexpr uint64_t kWindowEnd = KOS64_STACK_TOP - (KOS64_STACK_PAGES + 1ull) * kPage;
constexpr uint64_t kMaxPages = KOS64_IMAGE_MAX / kPage;
constexpr uint64_t kMaxFileBytes = 2 * 1024 * 1024;

constexpr uint32_t kHeaderSize = 64, kPhdrSize = 56;
constexpr uint32_t PT_NULL = 0, PT_LOAD = 1, PT_DYNAMIC = 2, PT_INTERP = 3, PT_SHLIB = 5, PT_TLS = 7;
constexpr uint32_t PT_GNU_STACK = 0x6474E551;
constexpr uint32_t PF_X = 1, PF_W = 2, PF_R = 4;
constexpr uint16_t ET_EXEC = 2, ET_DYN = 3, EM_386 = 3, EM_X86_64 = 62;

enum class Error : uint8_t {
    Ok,
    TooSmall,           // not even an ELF header
    BadMagic,
    Elf32,              // ELFCLASS32: an i386 program
    BadClass,
    NotLittleEndian,
    BadVersion,
    BadAbi,
    BadFlags,
    NotExecutable,      // ET_REL, ET_CORE...
    Pie,                // ET_DYN
    NotX86_64,
    BadHeaderSize,      // e_ehsize, e_phentsize
    HeadersOutOfFile,   // the program header table does not fit the file
    TooManyHeaders,
    Interpreter,        // PT_INTERP
    Dynamic,            // PT_DYNAMIC
    Unsupported,        // PT_SHLIB, PT_TLS
    ExecutableStack,    // PT_GNU_STACK with PF_X
    NoSegments,
    TooManySegments,
    FileOverMemory,     // p_filesz > p_memsz
    SegmentOutOfFile,   // offset + filesz past the end of the file
    Misaligned,         // p_offset and p_vaddr differ within a page
    OutOfWindow,        // below kWindowFirst, into the stack guard, an overflow
    WriteExecute,
    Overlap,            // two segments in one page
    TooLarge,           // more than kMaxPages
    BadEntry,           // not in the file bytes of an executable segment
    Mapping,            // validated image could not be installed
};

inline const char* ErrorText(Error e) {
    switch (e) {
    case Error::Ok: return "ok";
    case Error::TooSmall: return "too small for an ELF header";
    case Error::BadMagic: return "not an ELF file";
    case Error::Elf32: return "an ELF32 (i386) program: x86-64 runs ELF64 only";
    case Error::BadClass: return "unknown ELF class";
    case Error::NotLittleEndian: return "not little endian";
    case Error::BadVersion: return "unknown ELF version";
    case Error::BadAbi: return "unsupported ELF ABI or machine flags";
    case Error::BadFlags: return "unsupported load or stack permissions";
    case Error::NotExecutable: return "not an executable";
    case Error::Pie: return "a position-independent executable (ET_DYN): static ET_EXEC only";
    case Error::NotX86_64: return "not for x86-64";
    case Error::BadHeaderSize: return "unexpected header or program header size";
    case Error::HeadersOutOfFile: return "program headers past the end of the file";
    case Error::TooManyHeaders: return "too many program headers";
    case Error::Interpreter: return "needs a dynamic interpreter (PT_INTERP): static programs only";
    case Error::Dynamic: return "dynamic linking (PT_DYNAMIC): static programs only";
    case Error::Unsupported: return "unsupported program header";
    case Error::ExecutableStack: return "asks for an executable stack";
    case Error::NoSegments: return "no loadable segment";
    case Error::TooManySegments: return "too many loadable segments";
    case Error::FileOverMemory: return "a segment with more file bytes than memory";
    case Error::SegmentOutOfFile: return "a segment past the end of the file (truncated?)";
    case Error::Misaligned: return "invalid or incongruent load alignment";
    case Error::OutOfWindow: return "a segment outside the program window";
    case Error::WriteExecute: return "a segment both writable and executable";
    case Error::Overlap: return "two segments in the same page";
    case Error::TooLarge: return "larger than the image limit";
    case Error::BadEntry: return "the entry point is not in executable file bytes";
    case Error::Mapping: return "unable to install private mappings";
    }
    return "?";
}

struct Segment {
    uint64_t first = 0;       // page-aligned start of the mapping
    uint64_t end = 0;         // page-aligned end
    uint64_t vaddr = 0;       // where the file bytes go
    uint64_t offset = 0;      // ... from this offset of the file
    uint64_t filesz = 0;      // the rest up to `end` is zero
    bool write = false, exec = false;
};

struct Plan {
    uint64_t entry = 0;
    uint32_t count = 0;       // segments, sorted by address
    uint64_t pages = 0;
    Segment segment[kMaxSegments];
};

namespace detail {
inline uint64_t Le(const uint8_t* p, uint32_t bytes) {
    uint64_t v = 0;
    for (uint32_t i = bytes; i-- > 0;) v = (v << 8) | p[i];
    return v;
}
inline uint64_t PageDown(uint64_t v) { return v & ~(kPage - 1); }
}  // namespace detail

// Checks `file` (`size` bytes) and, if it is accepted, fills `out`. On an
// error `out` is empty: no partial plan may be consumed.
inline Error Check(const uint8_t* file, uint64_t size, Plan& out) {
    using detail::Le;
    out = Plan{};
    if (!file || size < 4) return Error::TooSmall;
    if (file[0] != 0x7F || file[1] != 'E' || file[2] != 'L' || file[3] != 'F') return Error::BadMagic;
    if (size > 4 && file[4] == 1) return Error::Elf32;     // by name, even when short
    if (size < kHeaderSize) return Error::TooSmall;
    if (size > kMaxFileBytes) return Error::TooLarge;
    if (file[4] != 2) return Error::BadClass;
    if (file[5] != 1) return Error::NotLittleEndian;
    if (file[6] != 1 || Le(file + 20, 4) != 1) return Error::BadVersion;
    const uint16_t type = uint16_t(Le(file + 16, 2));
    if (type == ET_DYN) return Error::Pie;
    if (type != ET_EXEC) return Error::NotExecutable;
    if (Le(file + 18, 2) != EM_X86_64) return Error::NotX86_64;
    if (file[7] != 0 || file[8] != 0 || Le(file + 48, 4) != 0) return Error::BadAbi;
    const uint64_t entry = Le(file + 24, 8), phoff = Le(file + 32, 8);
    const uint32_t ehsize = uint32_t(Le(file + 52, 2)), phentsize = uint32_t(Le(file + 54, 2));
    const uint32_t phnum = uint32_t(Le(file + 56, 2));
    if (ehsize != kHeaderSize || phentsize != kPhdrSize) return Error::BadHeaderSize;
    if (phnum > kMaxHeaders) return Error::TooManyHeaders;
    if (phoff > size || uint64_t(phnum) * kPhdrSize > size - phoff) return Error::HeadersOutOfFile;
    if (phoff < kHeaderSize || (phoff & 7)) return Error::BadHeaderSize;
    Plan plan{};
    bool stack_seen = false;

    for (uint32_t i = 0; i < phnum; ++i) {
        const uint8_t* ph = file + phoff + uint64_t(i) * kPhdrSize;
        const uint32_t ptype = uint32_t(Le(ph, 4)), flags = uint32_t(Le(ph + 4, 4));
        if (ptype == PT_INTERP) return Error::Interpreter;
        if (ptype == PT_DYNAMIC) return Error::Dynamic;
        if (ptype == PT_TLS || ptype == PT_SHLIB) return Error::Unsupported;
        if (ptype == PT_NULL) continue;
        const uint64_t offset = Le(ph + 8, 8), vaddr = Le(ph + 16, 8);
        const uint64_t filesz = Le(ph + 32, 8), memsz = Le(ph + 40, 8), align = Le(ph + 48, 8);
        if (ptype == PT_GNU_STACK) {
            if (flags & PF_X) return Error::ExecutableStack;
            if (stack_seen || flags != (PF_R | PF_W) || filesz || memsz) return Error::BadFlags;
            stack_seen = true;
            continue;
        }
        if (ptype != PT_LOAD) return Error::Unsupported;
        if (filesz > memsz) return Error::FileOverMemory;
        if (offset > size || filesz > size - offset) return Error::SegmentOutOfFile;
        if ((flags & PF_W) && (flags & PF_X)) return Error::WriteExecute;
        if ((flags & ~(PF_R | PF_W | PF_X)) || !(flags & PF_R)) return Error::BadFlags;
        if (align < kPage || align > 2 * 1024 * 1024 || (align & (align - 1))) return Error::Misaligned;
        // The linker emits a truly empty PT_LOAD for absent sections. It
        // maps nothing; never skip a nonempty file range with memsz == 0.
        if (!memsz) continue;
        if (plan.count == kMaxSegments) return Error::TooManySegments;
        if ((offset & (align - 1)) != (vaddr & (align - 1))) return Error::Misaligned;
        if (vaddr < kWindowFirst || vaddr >= kWindowEnd || memsz > kWindowEnd - vaddr) return Error::OutOfWindow;
        Segment s;
        s.first = detail::PageDown(vaddr);
        s.end = detail::PageDown(vaddr + memsz + kPage - 1);   // no overflow: below kWindowEnd
        s.vaddr = vaddr;
        s.offset = offset;
        s.filesz = filesz;
        s.write = flags & PF_W;
        s.exec = flags & PF_X;
        // sorted insert; any shared page is an overlap
        uint32_t at = plan.count;
        while (at > 0 && plan.segment[at - 1].first > s.first) {
            plan.segment[at] = plan.segment[at - 1];
            --at;
        }
        plan.segment[at] = s;
        ++plan.count;
        if (at > 0 && plan.segment[at - 1].end > s.first) return Error::Overlap;
        if (at + 1 < plan.count && s.end > plan.segment[at + 1].first) return Error::Overlap;
        plan.pages += (s.end - s.first) / kPage;
        if (plan.pages > kMaxPages) return Error::TooLarge;
    }
    if (!plan.count) return Error::NoSegments;
    bool entry_ok = false;
    for (uint32_t i = 0; i < plan.count; ++i) {
        const Segment& s = plan.segment[i];
        if (s.exec && entry >= s.vaddr && entry - s.vaddr < s.filesz) entry_ok = true;
    }
    if (!entry_ok) return Error::BadEntry;
    plan.entry = entry;
    out = plan;
    return Error::Ok;
}

}  // namespace kos::elf64
