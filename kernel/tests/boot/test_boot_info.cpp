// Host tests of the boot information contract (#381, kernel/include/boot/boot_info.hpp):
// Multiboot1/2 parsing, incomplete, overlapping and unordered maps, regions
// above 4 GiB, overflowing ranges, malformed blocks, the normalized map's
// invariants and an allocator that never hands out reserved memory.
// UEFI through GRUB x86_64-efi (#382): EFI tags, the firmware signal (the
// same answer as #330's hwinfo::smbios::ReadBoot) and the EFI map cross-check.
#include <boot/boot_info.hpp>
#include <boot/boot_exclusions.hpp>
#include <hwinfo/smbios.hpp>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <random>
#include <set>
#include <vector>

// Only the contract's names: kos::common's integer types would clash with <cstdint>.
using kos::boot::BootInfo; using kos::boot::Build; using kos::boot::Compatible; using kos::boot::EarlyFrames;
using kos::boot::Image; using kos::boot::Loader; using kos::boot::MapSource; using kos::boot::Memory;
using kos::boot::Range; using kos::boot::Status; using kos::boot::Type; using kos::boot::Firmware;
using kos::boot::kMaxModules; using kos::boot::kMaxRaw; using kos::boot::kPage; using kos::boot::kMaxMap;
using Phys64 = kos::common::uint64_t;
using Len32 = kos::common::uint32_t;
using Bytes = std::vector<uint8_t>;

// ---- a physical memory for the parser

struct Phys : Memory {
    struct Piece { uint64_t at; Bytes data; };
    std::vector<Piece> pieces;
    void Put(uint64_t at, const Bytes& d) { pieces.push_back({at, d}); }
    const kos::common::uint8_t* View(Phys64 phys, Len32 len) override {
        for (auto& p : pieces)
            if (phys >= p.at && len <= p.data.size() && phys - p.at <= p.data.size() - len)
                return reinterpret_cast<const kos::common::uint8_t*>(p.data.data()) + (phys - p.at);
        return nullptr;
    }
    bool Read(Phys64 phys, void* out, Len32 len) override {
        const kos::common::uint8_t* v = View(phys, len);
        if (!v) return false;
        memcpy(out, v, len);
        return true;
    }
};

static void u8(Bytes& b, uint8_t v) { b.push_back(v); }
static void u16(Bytes& b, uint16_t v) { u8(b, uint8_t(v)); u8(b, uint8_t(v >> 8)); }
static void u32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) u8(b, uint8_t(v >> (8 * i))); }
static void u64(Bytes& b, uint64_t v) { u32(b, uint32_t(v)); u32(b, uint32_t(v >> 32)); }
static void pad8(Bytes& b) { while (b.size() % 8) u8(b, 0); }
static void put32(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b[at + i] = uint8_t(v >> (8 * i)); }

struct E { uint64_t first, length; uint32_t type; };

// A Multiboot2 information block
struct Mb2 {
    Bytes b;
    Mb2() { u32(b, 0); u32(b, 0); }
    size_t begin(uint32_t type) { pad8(b); const size_t at = b.size(); u32(b, type); u32(b, 0); return at; }
    void end_tag(size_t at) { put32(b, at + 4, uint32_t(b.size() - at)); }
    Mb2& mmap(const std::vector<E>& es, uint32_t stride = 24) {
        const size_t at = begin(6);
        u32(b, stride); u32(b, 0);
        for (const E& e : es) { u64(b, e.first); u64(b, e.length); u32(b, e.type); u32(b, 0); for (uint32_t k = 24; k < stride; ++k) u8(b, 0); }
        end_tag(at);
        return *this;
    }
    Mb2& meminfo(uint32_t lower, uint32_t upper) { const size_t at = begin(4); u32(b, lower); u32(b, upper); end_tag(at); return *this; }
    Mb2& cmdline(const char* s) { const size_t at = begin(1); for (const char* p = s; *p; ++p) u8(b, uint8_t(*p)); u8(b, 0); end_tag(at); return *this; }
    Mb2& module(uint32_t first, uint32_t end, const char* name) {
        const size_t at = begin(3); u32(b, first); u32(b, end);
        for (const char* p = name; *p; ++p) u8(b, uint8_t(*p));
        u8(b, 0); end_tag(at); return *this;
    }
    Mb2& framebuffer(uint64_t addr, uint32_t pitch, uint32_t w, uint32_t h) {
        const size_t at = begin(8); u64(b, addr); u32(b, pitch); u32(b, w); u32(b, h); u8(b, 32); u8(b, 1); u16(b, 0);
        end_tag(at); return *this;
    }
    Mb2& rsdp(bool v2) {
        const size_t at = begin(v2 ? 15 : 14);
        const char sig[] = "RSD PTR ";
        for (int i = 0; i < 8; ++i) u8(b, uint8_t(sig[i]));
        u8(b, 0); for (int i = 0; i < 6; ++i) u8(b, 'K'); u8(b, v2 ? 2 : 0);
        u32(b, 0x7FE1234);                                        // RSDT
        if (v2) { u32(b, 36); u64(b, 0x7FE2000); u8(b, 0); u8(b, 0); u8(b, 0); u8(b, 0); }
        end_tag(at); return *this;
    }
    Mb2& efi_table(uint64_t st, bool is64) {
        const size_t at = begin(is64 ? 12 : 11);
        if (is64) u64(b, st); else u32(b, uint32_t(st));
        end_tag(at); return *this;
    }
    Mb2& efi_boot_services() { const size_t at = begin(18); end_tag(at); return *this; }
    struct D { uint32_t type; uint64_t phys, pages; };
    Mb2& efi_mmap(const std::vector<D>& ds, uint32_t stride = 48) {
        const size_t at = begin(17);
        u32(b, stride); u32(b, 1);
        for (const D& d : ds) {
            const size_t start = b.size();
            u32(b, d.type); u32(b, 0); u64(b, d.phys); u64(b, 0); u64(b, d.pages); u64(b, 0xF);
            while (b.size() - start < stride) u8(b, 0);
        }
        end_tag(at); return *this;
    }
    Bytes done() { pad8(b); u32(b, 0); u32(b, 8); put32(b, 0, uint32_t(b.size())); return b; }
};

static const uint64_t kInfo = 0x10000;              // where the tests put the block
static const Image kKernel{0x100000, 0x180000};

static BootInfo* build(const Bytes& block, uint32_t magic = 0x36d76289u) {
    static BootInfo info;
    Phys mem;
    mem.Put(kInfo, block);
    Build(mem, magic, kInfo, kKernel, info);
    return &info;
}

static Type type_at(const BootInfo& b, uint64_t addr, bool* found = nullptr) {
    for (uint32_t i = 0; i < b.map_count; ++i)
        if (b.map[i].first <= addr && addr < b.map[i].end) { if (found) *found = true; return b.map[i].type; }
    if (found) *found = false;
    return Type::Reserved;
}

// The normalized map: sorted, disjoint, merged, usable page-aligned, and each
// byte typed as the highest-priority raw range covering it (gaps absent).
static void invariants(const BootInfo& b) {
    for (uint32_t i = 0; i < b.map_count; ++i) {
        const Range& r = b.map[i];
        assert(r.first < r.end);
        if (i) {
            assert(b.map[i - 1].end <= r.first);
            assert(!(b.map[i - 1].end == r.first && b.map[i - 1].type == r.type));
        }
        if (r.type == Type::Usable) assert(r.first % kPage == 0 && r.end % kPage == 0);
    }
    // Sample every raw boundary, the byte before it and a middle point
    std::vector<uint64_t> probes;
    for (uint32_t i = 0; i < b.raw_count; ++i) {
        const Range& r = b.raw[i];
        probes.push_back(r.first);
        probes.push_back(r.end - 1);
        probes.push_back(r.first + (r.end - r.first) / 2);
        if (r.first) probes.push_back(r.first - 1);
    }
    for (uint64_t p : probes) {
        bool covered = false;
        uint8_t best = 0;
        for (uint32_t i = 0; i < b.raw_count; ++i)
            if (b.raw[i].first <= p && p < b.raw[i].end) { covered = true; best = std::max(best, uint8_t(b.raw[i].type)); }
        bool found;
        const Type t = type_at(b, p, &found);
        assert(found == covered);
        if (!covered) continue;
        if (Type(best) == Type::Usable) {
            // a partial usable page becomes reserved, never something else
            assert(t == Type::Usable || t == Type::Reserved);
            if (t == Type::Reserved) {
                // reserved only if the page is not wholly usable RAM: some
                // byte of it is not usable or not covered at all
                const uint64_t page = p - p % kPage;
                bool whole = page <= ~uint64_t(0) - kPage;
                std::vector<std::pair<uint64_t, uint64_t>> usable;
                for (uint32_t i = 0; whole && i < b.raw_count; ++i) {
                    const Range& r = b.raw[i];
                    if (r.end <= page || r.first >= page + kPage) continue;
                    if (r.type != Type::Usable) whole = false;
                    else usable.push_back({std::max<uint64_t>(r.first, page), std::min<uint64_t>(r.end, page + kPage)});
                }
                if (whole) {
                    std::sort(usable.begin(), usable.end());
                    uint64_t at = page;
                    for (const auto& [f, e] : usable) { if (f > at) break; at = std::max(at, e); }
                    whole = at == page + kPage;
                }
                assert(!whole);
            }
        } else {
            assert(t == Type(best));
        }
    }
}

// Every frame the allocator gives is a whole page inside raw usable memory and
// outside every raw range that is not usable; no frame twice; all of them.
static uint64_t drain(const BootInfo& b, uint64_t limit) {
    EarlyFrames f;
    f.Init(b, limit);
    std::set<uint64_t> seen;
    for (uint64_t pa; (pa = f.Alloc());) {
        assert(pa % kPage == 0 && pa && pa < limit && limit - pa >= kPage);
        assert(seen.insert(pa).second);
        bool in_usable = false;
        for (uint32_t i = 0; i < b.raw_count; ++i) {
            const Range& r = b.raw[i];
            const bool overlap = r.first < pa + kPage && pa < r.end;
            if (r.type != Type::Usable) assert(!overlap);
            else in_usable |= r.first <= pa && pa + kPage <= r.end;
        }
        assert(in_usable);
        assert(seen.size() < 3000000);
    }
    uint64_t expect = 0;
    for (uint32_t i = 0; i < b.map_count; ++i) {
        const Range& r = b.map[i];
        if (r.type != Type::Usable || r.first >= limit) continue;
        const uint64_t lo = r.first ? r.first : kPage, hi = std::min<uint64_t>(r.end, limit - limit % kPage);
        if (hi > lo) expect += (hi - lo) / kPage;
    }
    assert(seen.size() == expect);
    return seen.size();
}

// ---- cases

static void qemu_like() {
    const Bytes blk = Mb2().cmdline("kos64.test=1").meminfo(639, 5 * 1024 * 1024)
        .mmap({{0, 0x9FC00, 1}, {0x9FC00, 0x400, 2}, {0xF0000, 0x10000, 2},
               {0x100000, 0xBFEE0000 - 0x100000, 1}, {0xBFEE0000, 0x20000, 2}, {0xFEFFC000, 0x4000, 2},
               {0xFFFC0000, 0x40000, 2}, {0x100000000ull, 0x40000000ull, 1}})
        .module(0x200000, 0x203000, "test.mod").framebuffer(0xFD000000, 4096, 1024, 768).rsdp(true).done();
    BootInfo& b = *build(blk);
    assert(b.status == Status::Valid && b.loader == Loader::Multiboot2 && b.source == MapSource::Firmware);
    assert(Compatible(b));
    assert(!strcmp(b.cmdline, "kos64.test=1") && b.module_count == 1 && !strcmp(b.module[0].name, "test.mod"));
    assert(b.framebuffer.present && b.framebuffer.address == 0xFD000000 && b.framebuffer.Bytes() == 4096ull * 768);
    assert(b.acpi.revision == 2 && b.acpi.rsdt == 0x7FE1234 && b.acpi.xsdt == 0x7FE2000);
    invariants(b);
    // Above 4 GiB: kept exactly, not truncated
    assert(type_at(b, 0x100000000ull) == Type::Usable && type_at(b, 0x13FFFFFFFull) == Type::Usable);
    assert(b.HighestUsableEnd() == 0x140000000ull);
    assert(type_at(b, 0x0) == Type::LowMemory && type_at(b, 0x9FFFF) == Type::LowMemory);
    assert(type_at(b, 0x100000) == Type::Kernel && type_at(b, 0x17FFFF) == Type::Kernel);
    assert(type_at(b, 0x180000) == Type::Usable);
    assert(type_at(b, 0x200000) == Type::Module && type_at(b, 0x202FFF) == Type::Module);
    assert(type_at(b, kInfo) == Type::BootInfo);                     // in the first MiB, typed as what it is
    assert(type_at(b, 0xFD000000) == Type::Framebuffer);
    bool found;
    type_at(b, 0xC0000000, &found);
    assert(!found);                                                  // the PCI hole is not memory
    const uint64_t below4g = drain(b, 0x100000000ull);
    const uint64_t all = drain(b, ~uint64_t(0));
    assert(all == below4g + 0x40000);                                // plus the 1 GiB above 4 GiB
    printf("QEMU-like map, kernel, module, framebuffer, ACPI, above 4 GiB: PASS (%llu frames)\n", (unsigned long long)all);
}

static void overlapping_unordered() {
    const Bytes blk = Mb2().mmap({
        {0x2000000, 0x100000, 2},             // reserved inside usable, listed first
        {0x1000000, 0x4000000, 1},            // usable 16-80 MiB
        {0x3000000, 0x1000, 5},               // bad RAM inside
        {0x3800000, 0x200000, 3},             // ACPI reclaimable inside
        {0x3900000, 0x10000, 4},              // ACPI NVS inside that
        {0x1000000, 0x4000000, 1},            // the same usable range again
        {0x4FFF000, 0x2000, 1},               // usable straddling the end
        {0x100000, 0xF00000, 1}}).done();
    BootInfo& b = *build(blk);
    assert(b.status == Status::Valid);
    invariants(b);
    assert(type_at(b, 0x2000000) == Type::Reserved && type_at(b, 0x20FFFFF) == Type::Reserved);
    assert(type_at(b, 0x2100000) == Type::Usable);
    assert(type_at(b, 0x3000000) == Type::Bad && type_at(b, 0x3001000) == Type::Usable);
    assert(type_at(b, 0x3800000) == Type::AcpiReclaimable && type_at(b, 0x3900000) == Type::AcpiNvs);
    assert(type_at(b, 0x5000FFF) == Type::Usable);
    drain(b, ~uint64_t(0));
    printf("overlapping and unordered entries: reserved, bad and ACPI win over usable: PASS\n");
}

static void unaligned_and_overflow() {
    const Bytes blk = Mb2().mmap({
        {0x200001, 0x5000, 1},                          // partial pages at both ends
        {0x300000, 0xFFF, 1},                           // less than a page
        {0xFFFFFFFFFFFFF000ull, 0x2000, 1},             // wraps past 2^64: rejected
        {0xFFFFFFFFFFFFE000ull, 0x1000, 1},             // ends below 2^64: kept
        {0x400000, 0, 1},                               // empty
        {0x1000000, 0x1000000, 1}}).done();
    BootInfo& b = *build(blk);
    assert(b.status == Status::Partial && b.rejected_ranges == 1);
    invariants(b);
    assert(type_at(b, 0x200001) == Type::Reserved && type_at(b, 0x201000) == Type::Usable);
    assert(type_at(b, 0x204FFF) == Type::Usable && type_at(b, 0x205000) == Type::Reserved);
    assert(type_at(b, 0x300000) == Type::Reserved);
    assert(type_at(b, 0xFFFFFFFFFFFFE000ull) == Type::Usable);
    bool found;
    type_at(b, 0xFFFFFFFFFFFFF000ull, &found);
    assert(!found);
    drain(b, ~uint64_t(0));
    printf("partial pages, a range wrapping 2^64 rejected (not truncated): PASS\n");
}

static void incomplete() {
    // No firmware map: only the basic fields, so a conservative map
    BootInfo& b = *build(Mb2().meminfo(639, 63 * 1024).done());
    assert(b.status == Status::Valid && b.source == MapSource::BasicMemInfo);
    invariants(b);
    assert(type_at(b, 0x180000) == Type::Usable && type_at(b, 0x3FFFFFF) == Type::Usable);
    bool found;
    type_at(b, 0x4000000, &found);
    assert(!found);
    assert(drain(b, ~uint64_t(0)) == (0x4000000 - 0x180000) / kPage);
    // Nothing about memory: no frame at all
    BootInfo& c = *build(Mb2().cmdline("x").done());
    assert(c.status == Status::Missing && c.source == MapSource::None);
    EarlyFrames f; f.Init(c, ~uint64_t(0));
    assert(!f.Alloc());
    // A map with no usable entry
    BootInfo& d = *build(Mb2().mmap({{0, 0x10000000, 2}}).done());
    assert(d.status == Status::Missing);
    f.Init(d, ~uint64_t(0));
    assert(!f.Alloc());
    // An unknown loader
    BootInfo& e = *build(Mb2().done(), 0x12345678);
    assert(e.status == Status::Missing && e.loader == Loader::None);
    printf("incomplete information: basic fields only, no map, no usable RAM: PASS\n");
}

static void malformed() {
    const Bytes good = Mb2().mmap({{0x100000, 0x1000000, 1}}).done();
    assert(build(good)->status == Status::Valid);
    auto bad = [](Bytes b, const char* what) {
        BootInfo& i = *build(b);
        if (i.status != Status::Invalid) { fprintf(stderr, "accepted: %s\n", what); assert(false); }
        assert(!i.map_count && !i.raw_count);
        EarlyFrames f; f.Init(i, ~uint64_t(0));
        assert(!f.Alloc());
    };
    Bytes b = good; put32(b, 0, uint32_t(b.size() + 8)); bad(b, "total size past the block");
    b = good; put32(b, 0, uint32_t(b.size() - 4)); bad(b, "total size not a multiple of 8");
    b = good; put32(b, 12, 0xFFFF); bad(b, "tag larger than the block");
    b = good; put32(b, 12, 4); bad(b, "tag smaller than its header");
    b = good; b.resize(b.size() - 8); put32(b, 0, uint32_t(b.size())); bad(b, "no end tag");
    b = Mb2().mmap({{0, 0x1000, 1}}).mmap({{0, 0x1000, 1}}).done(); bad(b, "two memory maps");
    b = Mb2().mmap({{0, 0x1000, 1}}, 20).done(); bad(b, "map stride below 24");
    { Mb2 m; m.mmap({{0x100000, 0x1000000, 1}}); m.b.insert(m.b.end(), {0, 0, 0, 0, 8, 0, 0, 0}); m.cmdline("late"); b = m.done(); }
    bad(b, "end tag before the last tag");
    { Phys mem; BootInfo i; Build(mem, 0x36d76289u, kInfo, kKernel, i); assert(i.status == Status::Invalid); }
    { Phys mem; mem.Put(kInfo + 4, good); BootInfo i; Build(mem, 0x36d76289u, kInfo + 4, kKernel, i); assert(i.status == Status::Invalid); }
    printf("malformed blocks refused, nothing allocated: PASS\n");
}

static void capacity() {
    std::vector<E> es;
    for (uint32_t i = 0; i < 200; ++i) es.push_back({0x1000000ull + i * 0x200000ull, 0x100000, 1});
    Mb2 m; m.mmap(es);
    for (int i = 0; i < 20; ++i) m.module(0x2000000 + i * 0x1000, 0x2000800 + i * 0x1000, "m");
    BootInfo& b = *build(m.done());
    assert(b.status == Status::Partial && b.dropped_ranges > 0 && b.dropped_modules == 20 - kMaxModules);
    assert(b.raw_count == kMaxRaw);
    invariants(b);
    drain(b, ~uint64_t(0));
    printf("more ranges and modules than kept: counted, status partial: PASS\n");
}

// Review of #612: (1) a 2.0 RSDP wins whatever the tag order; (2) the
// normalized map holds every piece whole pages make, past the old 257;
// (3) Build() starts from a clean record without a stack temporary.
static void review_612() {
    BootInfo& a = *build(Mb2().mmap({{0x100000, 0x1000000, 1}}).rsdp(true).rsdp(false).done());
    assert(a.acpi.revision == 2 && a.acpi.xsdt == 0x7FE2000 && a.acpi.rsdp_bytes == 36);
    BootInfo& a2 = *build(Mb2().mmap({{0x100000, 0x1000000, 1}}).rsdp(false).rsdp(true).done());
    assert(a2.acpi.revision == 2 && a2.acpi.xsdt == 0x7FE2000);
    BootInfo& a1 = *build(Mb2().mmap({{0x100000, 0x1000000, 1}}).rsdp(false).done());
    assert(a1.acpi.revision == 1 && a1.acpi.xsdt == 0 && a1.acpi.rsdt == 0x7FE1234);

    // One usable range with 120 small unaligned ACPI NVS holes: each usable
    // piece between them loses a partial page at both ends
    std::vector<E> es{{0x300000, 0x8000000, 1}};
    for (uint32_t k = 0; k < 120; ++k) es.push_back({0x300800ull + k * 0x100000ull, 0x800, 4});
    BootInfo& b = *build(Mb2().mmap(es).done());
    assert(b.status == Status::Valid && !b.dropped_ranges && !b.rejected_ranges);
    assert(b.map_count > 257 && b.map_count <= kMaxMap);
    const uint32_t many = b.map_count;
    for (uint32_t k = 0; k < 120; ++k) {
        bool found = false;
        assert(type_at(b, 0x300800ull + k * 0x100000ull, &found) == Type::AcpiNvs && found);
    }
    assert(type_at(b, 0x8000000 + 0x300000 - 0x1000) == Type::Usable);   // the end of RAM is still there
    invariants(b);
    drain(b, ~uint64_t(0));
    // The worst case: 127 one-byte holes in unaligned usable RAM, every
    // piece split in three; still within kMaxMap and nothing dropped
    std::vector<E> worst{{0x100001, 0x10000000, 1}};
    for (uint32_t k = 0; k < kMaxRaw - 1; ++k) worst.push_back({0x200800ull + k * 0x100000ull, 1, 4});
    BootInfo& c = *build(Mb2().mmap(worst).done());
    assert(c.raw_count <= kMaxRaw && c.map_count <= kMaxMap && c.map_count > 257);
    for (uint32_t k = 0; k < kMaxRaw - 4; ++k) {        // the kernel's own reservations take a few raw slots
        bool found = false;
        const Type t = type_at(c, 0x200800ull + k * 0x100000ull, &found);
        assert(found && t != Type::Usable);
    }
    invariants(c);

    // A record full of old data comes back clean
    BootInfo& d = *build(Mb2().done(), 0x12345678);
    assert(d.status == Status::Missing && d.loader == Loader::None && d.source == MapSource::None);
    for (uint32_t i = 0; i < d.map_count; ++i)   // only the kernel's own reservations, nothing of the last map
        assert(d.map[i].type != Type::AcpiNvs && d.map[i].type != Type::Usable);
    assert(d.version == kos::boot::kVersion && d.size == sizeof(BootInfo) && d.acpi.revision == 0 && !d.cmdline[0]);
    printf("review #612: RSDP 2.0 wins in either order, %u-range map kept whole, clean reset: PASS\n", many);
}

static void multiboot1() {
    // The information block at 0x9000, map at 0x9400, modules at 0x9800
    Bytes info(116, 0);
    put32(info, 0, (1u << 0) | (1u << 2) | (1u << 3) | (1u << 6));
    put32(info, 4, 639); put32(info, 8, 130048);
    put32(info, 16, 0x9A00);                                  // cmdline
    put32(info, 20, 2); put32(info, 24, 0x9800);              // modules
    Bytes map;
    for (E e : std::vector<E>{{0, 0x9FC00, 1}, {0x100000, 0x7EE0000, 1}, {0x100000000ull, 0x10000000, 1}, {0xF0000, 0x10000, 2}}) {
        u32(map, 20); u64(map, e.first); u64(map, e.length); u32(map, e.type);
    }
    put32(info, 44, uint32_t(map.size())); put32(info, 48, 0x9400);
    Bytes mods;
    u32(mods, 0x300000); u32(mods, 0x301000); u32(mods, 0x9B00); u32(mods, 0);
    u32(mods, 0x400000); u32(mods, 0x400100); u32(mods, 0x9B10); u32(mods, 0);
    Bytes cmd = {'t', 'e', 'x', 't', 0}, n1 = {'a', 0}, n2 = {'b', 0};
    Phys mem;
    mem.Put(0x9000, info); mem.Put(0x9400, map); mem.Put(0x9800, mods);
    mem.Put(0x9A00, cmd); mem.Put(0x9B00, n1); mem.Put(0x9B10, n2);
    BootInfo b;
    Build(mem, 0x2BADB002u, 0x9000, kKernel, b);
    assert(b.status == Status::Valid && b.loader == Loader::Multiboot1 && b.source == MapSource::Firmware);
    assert(!strcmp(b.cmdline, "text") && b.module_count == 2 && !strcmp(b.module[1].name, "b"));
    invariants(b);
    assert(type_at(b, 0x300000) == Type::Module && type_at(b, 0x400000) == Type::Module);
    assert(type_at(b, 0x4000FF) == Type::Module && type_at(b, 0x400FFF) == Type::Reserved);   // its page is not usable
    assert(type_at(b, 0x100000000ull) == Type::Usable);
    drain(b, 0x100000000ull);
    // A map that runs past what the reader can see
    put32(info, 44, 4096);
    Phys bad; bad.Put(0x9000, info); bad.Put(0x9400, map);
    Build(bad, 0x2BADB002u, 0x9000, kKernel, b);
    assert(b.status == Status::Invalid);
    printf("Multiboot1: map, modules, command line, above 4 GiB: PASS\n");
}

static void fuzz() {
    std::mt19937_64 rng(381);
    unsigned maps = 0;
    for (int round = 0; round < 400; ++round) {
        std::vector<E> es;
        const int n = int(rng() % 40);
        for (int i = 0; i < n; ++i) {
            const uint64_t first = (rng() % 3 == 0) ? rng() : (rng() % 0x200000000ull);
            const uint64_t len = (rng() % 4 == 0) ? rng() : (rng() % 0x10000000ull);
            es.push_back({first, len, uint32_t(rng() % 7)});
        }
        Mb2 m; m.mmap(es);
        if (rng() % 2) m.module(uint32_t(rng() % 0x8000000), uint32_t(rng() % 0x8000000), "f");
        BootInfo& b = *build(m.done());
        assert(b.status != Status::Invalid);
        invariants(b);
        if (b.UsableBytes() <= 0x40000000ull) drain(b, 0x100000000ull);
        ++maps;
    }
    printf("random maps: invariants and allocator on %u maps: PASS\n", maps);
}

// GRUB x86_64-efi: tag 6 (from the EFI map), tag 12, tag 17, RSDP 2.0, GOP
static void uefi_grub() {
    const Bytes blk = Mb2().cmdline("").mmap({
            {0, 0xA0000, 1}, {0x100000, 0x700000, 1}, {0x800000, 0x8000, 4},
            {0x808000, 0xF000000, 1}, {0xF808000, 0x400000, 3}})
        .efi_table(0xF6E0018, true)
        .efi_mmap({{7, 0, 0xA0}, {2, 0x100000, 0x700}, {10, 0x800000, 8}, {4, 0x808000, 0x8000},
                   {7, 0x8808000, 0x7000}, {9, 0xF808000, 0x400}})
        .rsdp(true).framebuffer(0x80000000, 1280 * 4, 1280, 800).done();
    BootInfo& b = *build(blk);
    assert(b.status == Status::Valid && b.loader == Loader::Multiboot2 && b.source == MapSource::Firmware);
    assert(b.firmware == Firmware::Uefi);
    assert(b.efi.system_table == 0xF6E0018 && b.efi.efi64 && !b.efi.boot_services);
    assert(b.efi.map_given && b.efi.map_descriptors == 6);
    // free per UEFI: conventional + loader data + boot services data
    assert(b.efi.map_free_bytes == (0xA0ull + 0x700 + 0x8000 + 0x7000) * 4096);
    assert(b.efi.map_free_bytes == 0xA0000ull + 0x700000 + 0xF000000);   // == tag 6's usable RAM
    assert(b.framebuffer.present && b.framebuffer.width == 1280);
    assert(type_at(b, 0x80000000) == Type::Framebuffer);
    assert(b.acpi.revision == 2 && b.acpi.xsdt == 0x7FE2000);
    invariants(b);
    printf("UEFI via GRUB: firmware signal, EFI system table, EFI map cross-check, GOP: PASS\n");

    // 32-bit table: kept unless a 64-bit one is also given (in either order)
    BootInfo& c = *build(Mb2().mmap({{0x100000, 0x1000000, 1}}).efi_table(0x7F000, false).done());
    assert(c.firmware == Firmware::Uefi && c.efi.system_table == 0x7F000 && !c.efi.efi64);
    BootInfo& d = *build(Mb2().mmap({{0x100000, 0x1000000, 1}}).efi_table(0x9F000000ull, true).efi_table(0x7F000, false).done());
    assert(d.efi.system_table == 0x9F000000ull && d.efi.efi64);
    // Boot Services left running (tag 18): flagged, so the kernel can refuse
    BootInfo& e = *build(Mb2().mmap({{0x100000, 0x1000000, 1}}).efi_boot_services().done());
    assert(e.firmware == Firmware::Uefi && e.efi.boot_services && !e.efi.system_table);
    // BIOS GRUB: no EFI tags; Multiboot1: no signal at all
    BootInfo& f = *build(Mb2().mmap({{0x100000, 0x1000000, 1}}).done());
    assert(f.firmware == Firmware::Bios && !f.efi.map_given && !f.efi.system_table);
    // An unknown descriptor layout leaves the EFI map unread, the boot valid;
    // a truncated tag 12 or two tag 17s make the block invalid
    BootInfo& g = *build(Mb2().mmap({{0x100000, 0x1000000, 1}}).efi_mmap({{7, 0, 1}}, 24).done());
    assert(g.status == Status::Valid && !g.efi.map_given && g.firmware == Firmware::Bios);
    { Mb2 m; m.mmap({{0x100000, 0x1000000, 1}}); const size_t at = m.begin(12); u32(m.b, 1); m.end_tag(at);
      assert(build(m.done())->status == Status::Invalid); }
    assert(build(Mb2().efi_mmap({{7, 0, 1}}).efi_mmap({{7, 0, 1}}).done())->status == Status::Invalid);
    // A malicious stride must not wrap, and partial descriptors are invalid.
    { Mb2 m; m.mmap({{0x100000, 0x1000000, 1}}); const size_t at = m.begin(17); u32(m.b, 0xfffffff0u); u32(m.b, 1); m.end_tag(at);
      assert(build(m.done())->status == Status::Invalid); }
    { Mb2 m; m.mmap({{0x100000, 0x1000000, 1}}); const size_t at = m.begin(17); u32(m.b, 48); u32(m.b, 1); u64(m.b, 7); m.end_tag(at);
      assert(build(m.done())->status == Status::Invalid); }
    // A descriptor count that would overflow bytes is not summed
    BootInfo& h = *build(Mb2().mmap({{0x100000, 0x1000000, 1}}).efi_mmap({{7, 0, ~0ull}, {7, 0, 2}}).done());
    assert(h.efi.map_descriptors == 2 && h.efi.map_free_bytes == 2 * 4096);
    printf("EFI tags: 32/64-bit table, kept Boot Services, BIOS, odd layouts, malformed: PASS\n");
}

// #330 reads the same signal straight from the block: both must agree.
static void firmware_signal_matches_hwinfo() {
    namespace sm = kos::hwinfo::smbios;
    const std::vector<Bytes> blocks = {
        Mb2().mmap({{0x100000, 0x1000000, 1}}).done(),
        Mb2().mmap({{0x100000, 0x1000000, 1}}).efi_table(0x7F000, false).done(),
        Mb2().mmap({{0x100000, 0x1000000, 1}}).efi_table(0xF6E0018, true).efi_mmap({{7, 0, 1}}).done(),
        Mb2().mmap({{0x100000, 0x1000000, 1}}).efi_boot_services().done(),
        Mb2().mmap({{0x100000, 0x1000000, 1}}).efi_mmap({{7, 0, 1}}).rsdp(true).done(),
    };
    for (const Bytes& blk : blocks) {
        const BootInfo& b = *build(blk);
        const sm::BootInfo h = sm::ReadBoot(blk.data(), 0x36d76289u);
        assert((b.firmware == Firmware::Uefi) == (h.firmware == sm::Firmware::Uefi));
        assert((b.firmware == Firmware::Bios) == (h.firmware == sm::Firmware::Bios));
        assert(b.efi.system_table == h.efi_system_table && b.efi.efi64 == h.efi64);
    }
    assert(build(Mb2().done(), 0x2BADB002u)->firmware == Firmware::Unknown);   // no Multiboot1 signal
    printf("firmware signal: the contract and hwinfo (#330) agree on %zu blocks: PASS\n", blocks.size());
}

static void boot_resource_exclusions() {
    namespace boot=kos::boot;
    using X=boot::Exclusion;
    auto bytes=Mb2().mmap({{0x100000,0x1000000,1},{0x80000000,0x1000000,2},
                          {0x90000001,0x400,3},{0x91000000,0x1000,4},{0x92000000,0x1000,5}})
        .module(0x600000,0x602000,"module").framebuffer(0x80001003,4096,1024,2).done();
    auto& b=*build(bytes);
    assert(boot::BootExclusionsComplete(b));
    auto check=[&](Phys64 first,Phys64 size){return boot::BootResourceCheck(b,{},first,size);};
    assert(check(0x80000000,4096)==X::Clear); // generic Reserved is not ownership
    assert(check(0x80001000,1)==X::Overlap); // adjacent bytes on framebuffer page
    assert(check(0x80003003,1)==X::Overlap); // trailing partial page
    assert(check(0x80004000,4096)==X::Clear);
    assert(check(0,1)==X::Overlap && check(kKernel.first,1)==X::Overlap);
    assert(check(kInfo,1)==X::Overlap && check(0x600000,1)==X::Overlap);
    assert(check(0x90000000,1)==X::Overlap && check(0x91000000,1)==X::Overlap &&
           check(0x92000000,1)==X::Overlap);
    assert(check(0x80004000,0)==X::Unknown && check(~Phys64(0),1)==X::Unknown);
    assert(boot::BootResourceCheck(b,b.framebuffer,0x80000000,4096)==X::Clear);
    auto active=b.framebuffer;active.address+=4096;
    assert(boot::BootResourceCheck(b,active,0x80000000,4096)==X::Unknown);
    b.framebuffer.pitch=1;assert(check(0x80000000,4096)==X::Unknown);
    build(bytes);b.status=Status::Partial;assert(check(0x80000000,4096)==X::Unknown);
    build(bytes);b.raw_count=kMaxRaw+1;assert(check(0x80000000,4096)==X::Unknown);
    build(bytes);b.efi.boot_services=true;assert(check(0x80000000,4096)==X::Unknown);
    build(bytes);++b.dropped_ranges;assert(check(0x80000000,4096)==X::Unknown);
    build(bytes);b.module[0].first++;assert(check(0x80000000,4096)==X::Unknown);
    build(bytes);b.framebuffer.present=false;assert(check(0x80000000,4096)==X::Unknown);
    build(Mb2().mmap({{0x100000,0x1000000,1}}).framebuffer(0x100000001ull,4096,1024,2).done());
    assert(check(0x100000000ull,1)==X::Overlap && check(0x100003000ull,1)==X::Clear);
    build(Mb2().mmap({{0x100000,0x1000000,1}}).framebuffer(~Phys64(0)-1024,4096,1024,2).done());
    assert(check(0x80000000,4096)==X::Unknown);
    build(Mb2().mmap({{0x100000,0x1000000,1}}).framebuffer(0x80001000,4096,1024,2)
         .framebuffer(0x90001000,4096,1024,2).done());
    assert(b.status==Status::Invalid && check(0x80000000,4096)==X::Unknown);
    printf("boot resource exclusions: protected ranges, framebuffer page edges, malformed/incomplete denial, >4GiB PASS (not authority)\n");
}

int main() {
    boot_resource_exclusions();
    qemu_like();
    overlapping_unordered();
    unaligned_and_overflow();
    incomplete();
    malformed();
    capacity();
    multiboot1();
    uefi_grub();
    firmware_signal_matches_hwinfo();
    review_612();
    fuzz();
    printf("boot information: all tests passed\n");
    return 0;
}
