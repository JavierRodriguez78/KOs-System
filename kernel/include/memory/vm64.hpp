#pragma once
#include <common/types.hpp>

// x86-64 virtual memory (#383, tracker #378): 4-level page tables, the
// kernel's layout and the rules every address space follows.
//
// Layout (48-bit canonical addresses):
//   0x0000000000000000  page 0: never mapped (null)
//   0x0000000000001000  user half: programs' own pages only
//   0x00007FFFFFFFF000  last low page: never mapped (guard before the hole)
//   0x0000800000000000  non-canonical hole: any access is #GP
//   0xFFFF800000000000  direct map: physical RAM at a fixed offset, RW, NX
//   0xFFFFC00000000000  MMIO window: explicit device regions, uncached, NX
//   0xFFFFE00000000000  kernel stacks, each above an unmapped guard page
//   0xFFFFFFFF80000000  kernel image (-2 GiB, -mcmodel=kernel)
//
// Rules (the guarantees of #97/#99, without the 32-bit assumptions):
// - The user half holds only frames the address space allocated and owns
//   (software bit 9): no physical memory that is not attributed to it, no
//   alias of kernel memory or MMIO. Map() refuses the user bit.
// - Nothing in the kernel half is reachable from Ring 3: intermediate entries
//   there never carry U and leaves never do. A program's space shares the
//   kernel half's tables (supervisor only).
// - No page is both writable and executable. NX is used only when the CPU
//   has it (EFER.NXE); without it the walk reports data as executable,
//   never claims otherwise.
// - Every range is checked: page aligned, canonical, not wrapping, in one
//   half and in its region. A mapping that fails half-way is rolled back.
// - Audit() walks a space and reports any entry breaking the rules.
//
// Pure: the kernel and the host tests run the same code; physical memory is
// reached through Phys, frames come from Frames.
namespace kos::vm64 {
using kos::common::uint8_t;
using kos::common::uint32_t;
using kos::common::uint64_t;

constexpr uint64_t kPage = 4096;
constexpr uint64_t kLarge = 2ull << 20;
constexpr uint32_t kEntries = 512;

// Page table entry bits
constexpr uint64_t kP = 1ull << 0, kW = 1ull << 1, kU = 1ull << 2, kPwt = 1ull << 3, kPcd = 1ull << 4;
constexpr uint64_t kA = 1ull << 5, kD = 1ull << 6, kPs = 1ull << 7, kG = 1ull << 8;
constexpr uint64_t kOwned = 1ull << 9;              // software: the frame belongs to this space
constexpr uint64_t kNx = 1ull << 63;
constexpr uint64_t kAddr = 0x000FFFFFFFFFF000ull;

// Layout
constexpr uint64_t kUserFirst = kPage;
constexpr uint64_t kUserEnd = 0x00007FFFFFFFF000ull;
constexpr uint64_t kLowEnd = 0x0000800000000000ull;
constexpr uint64_t kKernelHalf = 0xFFFF800000000000ull;
constexpr uint64_t kDirectMap = 0xFFFF800000000000ull, kDirectMapEnd = 0xFFFFC00000000000ull;
constexpr uint64_t kMmioBase = 0xFFFFC00000000000ull, kMmioEnd = 0xFFFFC08000000000ull;
constexpr uint64_t kStackBase = 0xFFFFE00000000000ull, kStackEnd = 0xFFFFE08000000000ull;
constexpr uint64_t kKernelBase = 0xFFFFFFFF80000000ull;

inline bool IsCanonical(uint64_t va) {
    const uint64_t top = va >> 47;
    return top == 0 || top == 0x1FFFF;
}
inline bool InUserHalf(uint64_t va) { return va < kLowEnd; }
inline uint32_t Index(uint64_t va, int level) { return uint32_t(va >> (12 + 9 * level)) & 511u; }   // level 3 = PML4

// Protection asked for a mapping
enum : uint32_t {
    kRead = 1, kWrite = 2, kExec = 4,
    kUser = 8,        // Ring 3 may use it (MapFresh in the user half only)
    kUncached = 16,   // PCD|PWT: device memory
    kGlobal = 32,     // kernel half, when the CPU has PGE
};

enum class Error : uint8_t {
    Ok, NonCanonical, Misaligned, WrongHalf, OutOfRegion, Mapped, NoMemory, WriteExecute,
    UserNeedsOwnedFrame, NotMapped, Huge, NotReadable, IsRam,
};
inline const char* ErrorName(Error e) {
    switch (e) {
    case Error::Ok: return "ok";
    case Error::NonCanonical: return "non-canonical address";
    case Error::Misaligned: return "not page aligned";
    case Error::WrongHalf: return "wrong half of the address space";
    case Error::OutOfRegion: return "outside its region";
    case Error::Mapped: return "already mapped";
    case Error::NoMemory: return "out of frames";
    case Error::WriteExecute: return "writable and executable";
    case Error::UserNeedsOwnedFrame: return "user pages must be the space's own frames";
    case Error::NotMapped: return "not mapped";
    case Error::Huge: return "inside a 2 MiB page";
    case Error::NotReadable: return "no read permission";
    case Error::IsRam: return "RAM, not a device";
    }
    return "?";
}

struct Features {
    bool nx = false;       // CPUID 0x80000001 EDX[20]; EFER.NXE set by the kernel
    bool global = false;   // PGE
    bool smep = false, smap = false;
};

// 4 KiB frames, page aligned; 0 when none is left.
struct Frames {
    virtual uint64_t Alloc() = 0;
    virtual void Free(uint64_t pa) = 0;
    virtual ~Frames() = default;
};
// A frame as 512 entries (identity before the switch, direct map after).
struct Phys {
    virtual uint64_t* Table(uint64_t pa) = 0;
    virtual ~Phys() = default;
};

// [va, va + bytes): aligned, canonical, not wrapping, in one half.
inline Error CheckRange(uint64_t va, uint64_t bytes) {
    if (!bytes || (va | bytes) & (kPage - 1)) return Error::Misaligned;
    if (bytes - 1 > ~uint64_t(0) - va) return Error::NonCanonical;   // wraps
    const uint64_t last = va + bytes - 1;
    if (!IsCanonical(va) || !IsCanonical(last)) return Error::NonCanonical;
    if (InUserHalf(va) != InUserHalf(last)) return Error::NonCanonical;
    return Error::Ok;
}

// What the CPU would do with an address: the walk's effective permissions.
struct Walk {
    bool present = false;
    uint64_t pa = 0;           // physical address of va (not of the page)
    uint64_t size = 0;         // kPage or kLarge
    bool write = false, user = false, exec = false, owned = false, uncached = false, global = false;
    uint64_t leaf = 0;
};

class Space {
public:
    Space(Frames& f, Phys& p, Features feat) : frames_(f), phys_(p), feat_(feat) {}

    Error Create() {
        root_ = NewTable();
        return root_ ? Error::Ok : Error::NoMemory;
    }
    uint64_t Root() const { return root_; }
    const Features& Feat() const { return feat_; }
    uint64_t Tables() const { return tables_; }
    uint64_t OwnedFrames() const { return owned_; }

    // Supervisor mapping of given frames (kernel half only): the image, the
    // direct map, MMIO. large: 2 MiB leaves where va, pa and length allow.
    Error Map(uint64_t va, uint64_t pa, uint64_t bytes, uint32_t prot, bool large = false) {
        if (prot & kUser) return Error::UserNeedsOwnedFrame;
        Error e = CheckRange(va, bytes);
        if (e != Error::Ok) return e;
        if (pa & (kPage - 1)) return Error::Misaligned;
        if (pa > kAddr || bytes - 1 > kAddr - pa) return Error::OutOfRegion;
        if (InUserHalf(va)) return Error::WrongHalf;
        if ((e = CheckProt(prot)) != Error::Ok) return e;
        uint64_t done = 0;
        while (done < bytes) {
            const uint64_t v = va + done, a = pa + done;
            const bool big = large && !(v & (kLarge - 1)) && !(a & (kLarge - 1)) && bytes - done >= kLarge;
            e = SetLeaf(v, a, Bits(prot, false) | (big ? kPs : 0), big ? 1 : 0);
            if (e != Error::Ok) { Rollback(va, done); return e; }
            done += big ? kLarge : kPage;
        }
        return Error::Ok;
    }

    // Fresh zeroed frames owned by this space: user pages (kUser, user half)
    // or kernel stacks (kernel half). All or nothing.
    Error MapFresh(uint64_t va, uint64_t bytes, uint32_t prot) {
        Error e = CheckRange(va, bytes);
        if (e != Error::Ok) return e;
        const bool user = prot & kUser;
        if (user != InUserHalf(va)) return Error::WrongHalf;
        if (user && (va < kUserFirst || va + bytes > kUserEnd)) return Error::OutOfRegion;
        if ((e = CheckProt(prot)) != Error::Ok) return e;
        for (uint64_t done = 0; done < bytes; done += kPage) {
            const uint64_t f = frames_.Alloc();
            if (!f) { Rollback(va, done); return Error::NoMemory; }
            Zero(f);
            e = SetLeaf(va + done, f, Bits(prot, user) | kOwned, 0);
            if (e != Error::Ok) { frames_.Free(f); Rollback(va, done); return e; }
            ++owned_;
        }
        return Error::Ok;
    }

    // Removes the leaves of [va, va + bytes); owned frames go back. Tables
    // that become empty are freed. A 2 MiB leaf must be removed whole.
    Error Unmap(uint64_t va, uint64_t bytes) {
        Error e = CheckRange(va, bytes);
        if (e != Error::Ok) return e;
        for (uint64_t done = 0; done < bytes;) {
            uint64_t* slot = nullptr;
            int level = 0;
            if (!Leaf(va + done, slot, level)) return Error::NotMapped;
            const uint64_t size = level ? kLarge : kPage;
            if (((va + done) & (size - 1)) || bytes - done < size) return Error::Huge;
            Drop(slot);
            done += size;
        }
        Prune(va, bytes);
        return Error::Ok;
    }

    Walk Query(uint64_t va) const {
        Walk w;
        if (!root_ || !IsCanonical(va)) return w;
        bool write = true, user = true, nx = false;
        uint64_t table = root_;
        for (int level = 3; level >= 0; --level) {
            const uint64_t e = phys_.Table(table)[Index(va, level)];
            if (!(e & kP)) return w;
            write = write && (e & kW);
            user = user && (e & kU);
            nx = nx || (e & kNx);
            if (level == 0 || (level == 1 && (e & kPs))) {
                const uint64_t size = level ? kLarge : kPage;
                w.present = true;
                w.size = size;
                w.pa = (e & kAddr & ~(size - 1)) | (va & (size - 1));
                w.write = write;
                w.user = user;
                w.exec = !(feat_.nx && nx);
                w.owned = e & kOwned;
                w.uncached = e & kPcd;
                w.global = e & kG;
                w.leaf = e;
                return w;
            }
            if (e & kPs) return w;   // 1 GiB pages are never made here
            table = e & kAddr;
        }
        return w;
    }

    // A program's space: the kernel half's top-level entries of `kernel`,
    // so both use the same (supervisor-only) tables.
    void ShareKernelHalf(const Space& kernel) {
        uint64_t* mine = phys_.Table(root_);
        const uint64_t* theirs = phys_.Table(kernel.root_);
        for (uint32_t i = 256; i < kEntries; ++i) mine[i] = theirs[i];
        shared_kernel_ = true;
    }
    // Every table of its own and every owned frame go back; shared kernel
    // tables stay. The space is empty afterwards.
    void Destroy() {
        if (!root_) return;
        uint64_t* top = phys_.Table(root_);
        for (uint32_t i = 0; i < kEntries; ++i) {
            if (i >= 256 && shared_kernel_) { top[i] = 0; continue; }
            if (top[i] & kP) FreeTree(top[i] & kAddr, 2);
            top[i] = 0;
        }
        frames_.Free(root_);
        --tables_;
        root_ = 0;
        shared_kernel_ = false;
    }

    // ---- audit

    struct Report {
        uint64_t user_pages = 0, kernel_pages = 0, large_pages = 0;
        uint64_t bad = 0, first_bad = 0;
        const char* why = nullptr;
    };
    // attributed(ctx, pa): the frame is RAM the space may own.
    Report Audit(bool (*attributed)(void*, uint64_t), void* ctx) const {
        Report r;
        if (root_) AuditTable(root_, 3, 0, true, false, r, attributed, ctx);
        return r;
    }

private:
    Frames& frames_;
    Phys& phys_;
    Features feat_;
    uint64_t root_ = 0, tables_ = 0, owned_ = 0;
    bool shared_kernel_ = false;

    static Error CheckProt(uint32_t prot) {
        if (!(prot & kRead)) return Error::NotReadable;
        if ((prot & kWrite) && (prot & kExec)) return Error::WriteExecute;
        return Error::Ok;
    }
    uint64_t Bits(uint32_t prot, bool user) const {
        uint64_t b = kP;
        if (prot & kWrite) b |= kW;
        if (user) b |= kU;
        if (!(prot & kExec) && feat_.nx) b |= kNx;
        if (prot & kUncached) b |= kPcd | kPwt;
        if ((prot & kGlobal) && feat_.global && !user) b |= kG;
        return b;
    }
    void Zero(uint64_t pa) {
        uint64_t* t = phys_.Table(pa);
        for (uint32_t i = 0; i < kEntries; ++i) t[i] = 0;
    }
    uint64_t NewTable() {
        const uint64_t t = frames_.Alloc();
        if (!t) return 0;
        Zero(t);
        ++tables_;
        return t;
    }
    // leaf_level: 0 = 4 KiB (in a page table), 1 = 2 MiB (in a directory)
    Error SetLeaf(uint64_t va, uint64_t pa, uint64_t bits, int leaf_level) {
        const bool user = InUserHalf(va);
        uint64_t table = root_;
        for (int level = 3; level > leaf_level; --level) {
            uint64_t* slot = &phys_.Table(table)[Index(va, level)];
            if (!(*slot & kP)) {
                const uint64_t t = NewTable();
                if (!t) return Error::NoMemory;
                *slot = t | kP | kW | (user ? kU : 0);   // permissions live in the leaves
            } else if (*slot & kPs) {
                return Error::Huge;
            }
            table = *slot & kAddr;
        }
        uint64_t* slot = &phys_.Table(table)[Index(va, leaf_level)];
        if (*slot & kP) return Error::Mapped;   // a page, a 2 MiB page or a table under a 2 MiB request
        *slot = (pa & kAddr) | bits;
        return Error::Ok;
    }
    bool Leaf(uint64_t va, uint64_t*& slot, int& level_out) const {
        uint64_t table = root_;
        for (int level = 3; level >= 0; --level) {
            uint64_t* s = &phys_.Table(table)[Index(va, level)];
            if (!(*s & kP)) return false;
            if (level == 0 || (level == 1 && (*s & kPs))) { slot = s; level_out = level; return true; }
            if (*s & kPs) return false;
            table = *s & kAddr;
        }
        return false;
    }
    void Drop(uint64_t* slot) {
        if ((*slot & kOwned) && !(*slot & kPs)) { frames_.Free(*slot & kAddr); --owned_; }
        *slot = 0;
    }
    void Rollback(uint64_t va, uint64_t bytes) {
        for (uint64_t done = 0; done < bytes;) {
            uint64_t* slot = nullptr;
            int level = 0;
            if (!Leaf(va + done, slot, level)) { done += kPage; continue; }
            Drop(slot);
            done += level ? kLarge : kPage;
        }
        Prune(va, bytes ? bytes : kPage);
    }
    static bool Empty(const uint64_t* t) {
        for (uint32_t i = 0; i < kEntries; ++i) if (t[i]) return false;
        return true;
    }
    // Frees page tables under [va, va + bytes) that hold no entry any more.
    // The PML4 entries of a shared kernel half are never touched.
    void Prune(uint64_t va, uint64_t bytes) {
        constexpr uint64_t m = 0x0000FFFFFFFFFFFFull;   // Index() reads bits 12..47 only
        PruneRange(root_, 3, va & m, (va + bytes - 1) & m);
    }
    // lo..hi (inclusive, 48-bit) lie inside this table's span
    void PruneRange(uint64_t table, int level, uint64_t lo, uint64_t hi) {
        uint64_t* t = phys_.Table(table);
        const uint64_t span = 1ull << (12 + 9 * level);
        const uint64_t parent = lo & ~(span * kEntries - 1);
        for (uint32_t i = Index(lo, level); i <= Index(hi, level); ++i) {
            if (level == 3 && i >= 256 && shared_kernel_) continue;
            if (level == 0 || !(t[i] & kP) || (t[i] & kPs)) continue;
            const uint64_t first = parent + i * span, last = first + span - 1;
            const uint64_t child = t[i] & kAddr;
            PruneRange(child, level - 1, lo > first ? lo : first, hi < last ? hi : last);
            if (Empty(phys_.Table(child))) {
                frames_.Free(child);
                --tables_;
                t[i] = 0;
            }
        }
    }
    void FreeTree(uint64_t table, int level) {
        uint64_t* t = phys_.Table(table);
        for (uint32_t i = 0; i < kEntries; ++i) {
            if (!(t[i] & kP)) continue;
            if (level == 0 || (t[i] & kPs)) Drop(&t[i]);
            else FreeTree(t[i] & kAddr, level - 1);
            t[i] = 0;
        }
        frames_.Free(table);
        --tables_;
    }
    void Bad(Report& r, uint64_t va, const char* why) const {
        if (!r.bad++) { r.first_bad = va; r.why = why; }
    }
    static uint64_t Sign(uint64_t va) { return (va & (1ull << 47)) ? va | 0xFFFF000000000000ull : va; }
    void AuditTable(uint64_t table, int level, uint64_t base, bool write, bool nx, Report& r,
                    bool (*attributed)(void*, uint64_t), void* ctx, bool user_path = true) const {
        const uint64_t* t = phys_.Table(table);
        for (uint32_t i = 0; i < kEntries; ++i) {
            const uint64_t e = t[i];
            if (!(e & kP)) continue;
            const uint64_t va = Sign(base | (uint64_t(i) << (12 + 9 * level)));
            const bool upper = !InUserHalf(va);
            const bool u = user_path && (e & kU), w = write && (e & kW), x = nx || (e & kNx);
            const bool leaf = level == 0 || (e & kPs);
            if (upper && (e & kU)) Bad(r, va, "user bit in the kernel half");
            if (!leaf) {
                if (level == 2 && (e & kPs)) { Bad(r, va, "1 GiB page"); continue; }
                AuditTable(e & kAddr, level - 1, va & 0x0000FFFFFFFFFFFFull, w, x, r, attributed, ctx, u);
                continue;
            }
            const bool exec = !(feat_.nx && x);
            if (w && exec && feat_.nx) Bad(r, va, "writable and executable");   // without NX nothing can be
            if (e & kPs) ++r.large_pages;
            if (upper) { ++r.kernel_pages; continue; }
            ++r.user_pages;
            if (va < kUserFirst) Bad(r, va, "page 0 mapped");
            else if (va >= kUserEnd) Bad(r, va, "last low page mapped");
            if (e & kPs) Bad(r, va, "2 MiB page in the user half");
            else if (!u) Bad(r, va, "supervisor page in the user half");
            else if (!(e & kOwned)) Bad(r, va, "user page not owned by the space");
            else if (!attributed || !attributed(ctx, e & kAddr)) Bad(r, va, "user page on unattributed memory");
        }
    }
};

// Explicit device regions in the MMIO window: each one named, uncached,
// supervisor-only, NX, refused when it overlaps RAM, followed by a guard page.
struct MmioRegion {
    const char* name = nullptr;
    uint64_t pa = 0, va = 0, bytes = 0;   // va/pa of the device's first byte
};
class MmioWindow {
public:
    static constexpr uint32_t kMax = 16;
    explicit MmioWindow(Space& s) : s_(s) {}
    // is_ram(ctx, first, end): true when [first, end) touches RAM
    Error Map(const char* name, uint64_t pa, uint64_t bytes, bool (*is_ram)(void*, uint64_t, uint64_t), void* ctx,
              uint64_t& va) {
        va = 0;
        if (!bytes || n_ == kMax) return Error::OutOfRegion;
        const uint64_t first = pa & ~(kPage - 1);
        if (bytes > kAddr || pa > kAddr - bytes) return Error::OutOfRegion;
        const uint64_t end = (pa + bytes + kPage - 1) & ~(kPage - 1);
        if (is_ram && is_ram(ctx, first, end)) return Error::IsRam;
        const uint64_t len = end - first;
        if (len > kMmioEnd - next_ || kMmioEnd - next_ - len < kPage) return Error::OutOfRegion;
        const Error e = s_.Map(next_, first, len, kRead | kWrite | kUncached | kGlobal);
        if (e != Error::Ok) return e;
        va = next_ + (pa - first);
        r_[n_++] = MmioRegion{name, pa, va, bytes};
        next_ += len + kPage;   // guard: the next region never touches this one
        return Error::Ok;
    }
    uint32_t Count() const { return n_; }
    const MmioRegion& operator[](uint32_t i) const { return r_[i]; }
private:
    Space& s_;
    uint64_t next_ = kMmioBase;
    MmioRegion r_[kMax];
    uint32_t n_ = 0;
};

// Kernel stacks: fresh frames, RW, NX, each with an unmapped guard page
// below it (and so above the previous one).
class StackArea {
public:
    explicit StackArea(Space& s) : s_(s) {}
    // Returns the stack's top (16-byte aligned), 0 on failure.
    uint64_t Alloc(uint64_t pages, uint64_t* guard = nullptr) {
        if (!pages || pages > 256) return 0;
        const uint64_t len = pages * kPage;
        if (len + kPage > kStackEnd - next_) return 0;
        const uint64_t bottom = next_ + kPage;   // next_ is the guard
        if (s_.MapFresh(bottom, len, kRead | kWrite) != Error::Ok) return 0;
        if (guard) *guard = next_;
        next_ = bottom + len;
        return next_;
    }
private:
    Space& s_;
    uint64_t next_ = kStackBase;
};

}  // namespace kos::vm64
