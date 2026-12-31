// Host tests of the x86-64 multiprocessor decisions (#387,
// kernel/include/smp/x64_smp.hpp): ACPI discovery from the RSDP copy
// (1.0 + RSDT and 2.0 + XSDT), every checksum, signature and length
// refusal, MADT entries of every kind and every truncation, duplicates,
// the start plan (BSP, disabled, hot plug, x2APIC, capacity), the
// trampoline page against the firmware's map, the ICR values, and random
// corruption of real-shaped tables.
#include <smp/x64_smp.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace s = kos::x64smp;
using kos::boot::Acpi;
using kos::boot::BootInfo;
using kos::boot::Memory;
using kos::boot::Range;
using kos::boot::Type;
using s::Error;
using s::Skip;
using Phys64 = kos::common::uint64_t;
using Len32 = kos::common::uint32_t;
using Bytes = std::vector<uint8_t>;

struct Phys : Memory {
    struct Piece { uint64_t at; Bytes data; };
    std::vector<Piece> pieces;
    unsigned views = 0;
    void Put(uint64_t at, const Bytes& d) { pieces.push_back({at, d}); }
    Bytes* At(uint64_t at) {
        for (auto& p : pieces) if (p.at == at) return &p.data;
        return nullptr;
    }
    const kos::common::uint8_t* View(Phys64 phys, Len32 len) override {
        ++views;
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

void Le(Bytes& b, size_t at, uint64_t v, int n) {
    for (int i = 0; i < n; ++i) b[at + i] = uint8_t(v >> (8 * i));
}
void Fix(Bytes& t, size_t sum_at) {
    t[sum_at] = 0;
    uint8_t x = 0;
    for (uint8_t c : t) x = uint8_t(x + c);
    t[sum_at] = uint8_t(-x);
}
// A table: header + body, its length and checksum set
Bytes Sdt(const char* sig, const Bytes& body) {
    Bytes t(36, 0);
    memcpy(t.data(), sig, 4);
    t[8] = 1;
    memcpy(t.data() + 10, "KOSOEM", 6);
    t.insert(t.end(), body.begin(), body.end());
    Le(t, 4, t.size(), 4);
    Fix(t, 9);
    return t;
}
void Fix(Bytes& t) { Le(t, 4, t.size(), 4); Fix(t, 9); }

Bytes LapicEntry(uint8_t uid, uint8_t apic, uint32_t flags) {
    Bytes e{0, 8, uid, apic, 0, 0, 0, 0};
    Le(e, 4, flags, 4);
    return e;
}
Bytes X2apicEntry(uint32_t apic, uint32_t uid, uint32_t flags) {
    Bytes e(16, 0);
    e[0] = 9; e[1] = 16;
    Le(e, 4, apic, 4); Le(e, 8, flags, 4); Le(e, 12, uid, 4);
    return e;
}
Bytes MadtBody(uint32_t lapic, const std::vector<Bytes>& entries) {
    Bytes b(8, 0);
    Le(b, 0, lapic, 4);
    Le(b, 4, 1, 4);   // PC-AT compatible
    for (const Bytes& e : entries) b.insert(b.end(), e.begin(), e.end());
    return b;
}

Acpi Rsdp1(uint32_t rsdt) {
    Acpi a;
    memcpy(a.rsdp, "RSD PTR ", 8);
    memcpy(a.rsdp + 9, "KOSOEM", 6);
    a.rsdp[15] = 0;
    for (int i = 0; i < 4; ++i) a.rsdp[16 + i] = uint8_t(rsdt >> (8 * i));
    uint8_t x = 0;
    for (int i = 0; i < 20; ++i) x = uint8_t(x + a.rsdp[i]);
    a.rsdp[8] = uint8_t(-x);
    a.rsdp_bytes = 20;
    a.revision = 1;
    a.rsdt = rsdt;
    return a;
}
Acpi Rsdp2(uint32_t rsdt, uint64_t xsdt) {
    Acpi a = Rsdp1(rsdt);
    a.rsdp[15] = 2;
    a.rsdp[8] = 0;
    uint8_t x = 0;
    for (int i = 0; i < 20; ++i) x = uint8_t(x + a.rsdp[i]);
    a.rsdp[8] = uint8_t(-x);
    for (int i = 0; i < 4; ++i) a.rsdp[20 + i] = uint8_t(36 >> (8 * i));
    for (int i = 0; i < 8; ++i) a.rsdp[24 + i] = uint8_t(xsdt >> (8 * i));
    x = 0;
    for (int i = 0; i < 36; ++i) if (i != 32) x = uint8_t(x + a.rsdp[i]);
    a.rsdp[32] = uint8_t(-x);
    a.rsdp_bytes = 36;
    a.revision = 2;
    a.xsdt = xsdt;
    return a;
}

constexpr uint64_t kRsdt = 0x7FFE1000, kXsdt = 0x17FFE0000ull, kMadt = 0x7FFE2000, kFacp = 0x7FFE3000;

// QEMU-shaped: an RSDT with a FACP and the MADT; 4 processors, an I/O APIC,
// two overrides, an NMI entry
Phys QemuLike(Acpi& a, std::vector<Bytes> cpus = {}) {
    if (cpus.empty())
        for (uint8_t i = 0; i < 4; ++i) cpus.push_back(LapicEntry(i, i, 1));
    Bytes io(12, 0); io[0] = 1; io[1] = 12;
    Bytes ov(10, 0); ov[0] = 2; ov[1] = 10;
    Bytes nmi(6, 0); nmi[0] = 4; nmi[1] = 6;
    std::vector<Bytes> entries = cpus;
    entries.push_back(io); entries.push_back(ov); entries.push_back(ov); entries.push_back(nmi);
    Phys m;
    Bytes root(8, 0);
    Le(root, 0, kFacp, 4);
    Le(root, 4, kMadt, 4);
    m.Put(kRsdt, Sdt("RSDT", root));
    m.Put(kFacp, Sdt("FACP", Bytes(80, 0)));
    m.Put(kMadt, Sdt("APIC", MadtBody(0xFEE00000, entries)));
    a = Rsdp1(uint32_t(kRsdt));
    return m;
}

void qemu_bios() {
    Acpi a;
    Phys m = QemuLike(a);
    s::Topology t;
    assert(s::Discover(m, a, t) == Error::Ok);
    assert(!t.xsdt && t.root_pa == kRsdt && t.madt_pa == kMadt && t.tables == 2);
    assert(t.lapic == 0xFEE00000 && !t.lapic_override && t.madt_flags == 1);
    assert(t.count == 4 && t.listed == 4 && t.ioapics == 1 && t.overrides == 2 && t.nmis == 1 && !t.unknown);
    for (uint32_t i = 0; i < 4; ++i) assert(t.cpu[i].apic_id == i && t.cpu[i].enabled && !t.cpu[i].x2apic);
    const s::Plan p = s::MakePlan(t, 0);
    assert(p.bsp_listed && p.starts == 3 && p.start[0] == 1 && p.start[2] == 3 && p.why[0] == Skip::Bsp);
    // the BSP need not be APIC 0
    const s::Plan q = s::MakePlan(t, 2);
    assert(q.bsp_listed && q.starts == 3 && q.start[0] == 0 && q.start[1] == 1 && q.start[2] == 3);
    // a BSP the MADT does not list
    assert(!s::MakePlan(t, 9).bsp_listed);
}

void uefi_xsdt() {
    Phys m;
    Bytes root(8, 0);
    Le(root, 0, kMadt, 8);
    m.Put(kXsdt, Sdt("XSDT", root));
    Bytes over(12, 0); over[0] = 5; over[1] = 12;
    Le(over, 4, 0xFEE10000ull, 8);
    m.Put(kMadt, Sdt("APIC", MadtBody(0xFEE00000, {LapicEntry(0, 0, 1), X2apicEntry(1, 1, 1), over})));
    const Acpi a = Rsdp2(0, kXsdt);
    s::Topology t;
    assert(s::Discover(m, a, t) == Error::Ok);
    assert(t.xsdt && t.root_pa == kXsdt && t.count == 2 && t.cpu[1].x2apic && t.lapic == 0xFEE10000ull && t.lapic_override);
    // a 2.0 RSDP whose XSDT field is 0 falls back to the RSDT
    Phys m2;
    Bytes r2(4, 0);
    Le(r2, 0, kMadt, 4);
    m2.Put(kRsdt, Sdt("RSDT", r2));
    m2.Put(kMadt, Sdt("APIC", MadtBody(0xFEE00000, {LapicEntry(0, 0, 1)})));
    assert(s::Discover(m2, Rsdp2(uint32_t(kRsdt), 0), t) == Error::Ok && !t.xsdt && t.count == 1);
}

void rsdp_refusals() {
    Acpi a;
    Phys m = QemuLike(a);
    s::Topology t;
    Acpi none;
    assert(s::Discover(m, none, t) == Error::NoRsdp);
    Acpi b = a; b.rsdp[0] = 'X';
    assert(s::Discover(m, b, t) == Error::RsdpSignature);
    b = a; b.rsdp[19] ^= 1;
    assert(s::Discover(m, b, t) == Error::RsdpChecksum);
    b = a; b.rsdp_bytes = 19;
    assert(s::Discover(m, b, t) == Error::NoRsdp);
    Acpi x = Rsdp2(0, kXsdt);
    x.rsdp[33] ^= 1;                                  // extended checksum
    assert(s::Discover(m, x, t) == Error::RsdpExtended);
    x = Rsdp2(0, kXsdt); x.rsdp_bytes = 24;           // 2.0 copy cut short
    assert(s::Discover(m, x, t) == Error::RsdpExtended);
    x = Rsdp2(0, kXsdt); x.rsdp[20] = 200;            // length past the copy
    assert(s::Discover(m, x, t) == Error::RsdpExtended);
    assert(s::Discover(m, Rsdp1(0), t) == Error::NoRoot);
    assert(s::Discover(m, Rsdp1(0x1000), t) == Error::RootUnreadable);
}

void root_refusals() {
    Acpi a;
    s::Topology t;
    {
        Phys m = QemuLike(a);
        (*m.At(kRsdt))[0] = 'X';
        assert(s::Discover(m, a, t) == Error::RootSignature);
    }
    {
        Phys m = QemuLike(a);
        (*m.At(kRsdt))[40] ^= 1;
        assert(s::Discover(m, a, t) == Error::RootChecksum);
    }
    {
        Phys m = QemuLike(a);
        Bytes& r = *m.At(kRsdt);
        r.resize(39);                                 // not a multiple of 4 past the header
        Fix(r);
        assert(s::Discover(m, a, t) == Error::RootLength);
        Le(r, 4, 30, 4);                              // shorter than a header
        Fix(r, 9);
        assert(s::Discover(m, a, t) == Error::RootLength);
        r.resize(44);
        Le(r, 4, 400, 4);                             // past the memory: unreadable
        Fix(r, 9);
        assert(s::Discover(m, a, t) == Error::RootUnreadable);
        Le(r, 4, 0x80000000u, 4);                     // absurd
        Fix(r, 9);
        assert(s::Discover(m, a, t) == Error::RootLength);
    }
    {   // no MADT among the tables, and a null entry
        Phys m;
        Bytes root(8, 0);
        Le(root, 0, 0, 4);
        Le(root, 4, kFacp, 4);
        m.Put(kRsdt, Sdt("RSDT", root));
        m.Put(kFacp, Sdt("FACP", Bytes(80, 0)));
        assert(s::Discover(m, Rsdp1(uint32_t(kRsdt)), t) == Error::NoMadt);
    }
    {   // too many tables
        Phys m;
        m.Put(kRsdt, Sdt("RSDT", Bytes(4 * (s::kMaxRootTables + 1), 0)));
        assert(s::Discover(m, Rsdp1(uint32_t(kRsdt)), t) == Error::RootLength);
    }
}

void madt_refusals() {
    Acpi a;
    s::Topology t;
    {
        Phys m = QemuLike(a);
        (*m.At(kMadt))[50] ^= 0x40;
        assert(s::Discover(m, a, t) == Error::MadtChecksum);
    }
    {
        Phys m = QemuLike(a);
        Bytes& d = *m.At(kMadt);
        Le(d, 4, d.size() + 4, 4);                   // longer than the memory
        Fix(d, 9);
        assert(s::Discover(m, a, t) == Error::MadtUnreadable);
        Le(d, 4, 40, 4);                             // too short for its fields
        Fix(d, 9);
        assert(s::Discover(m, a, t) == Error::MadtLength);
    }
    // every entry type shorter than it must be, and length 0/1
    const uint8_t min[][2] = {{0, 8}, {1, 12}, {2, 10}, {4, 6}, {5, 12}, {9, 16}, {0xA, 12}};
    for (const auto& k : min) {
        for (uint8_t n = 0; n < k[1]; ++n) {
            Bytes e(k[1], 0);
            e[0] = k[0];
            e[1] = n;
            Phys m;
            Bytes root(4, 0);
            Le(root, 0, kMadt, 4);
            m.Put(kRsdt, Sdt("RSDT", root));
            m.Put(kMadt, Sdt("APIC", MadtBody(0xFEE00000, {LapicEntry(0, 0, 1), e})));
            assert(s::Discover(m, Rsdp1(uint32_t(kRsdt)), t) == Error::MadtEntry);
        }
    }
    {   // an entry running past the table's end, and one cut in half
        Phys m;
        Bytes root(4, 0);
        Le(root, 0, kMadt, 4);
        m.Put(kRsdt, Sdt("RSDT", root));
        Bytes e = LapicEntry(1, 1, 1);
        e.resize(5);
        m.Put(kMadt, Sdt("APIC", MadtBody(0xFEE00000, {LapicEntry(0, 0, 1), e})));
        assert(s::Discover(m, Rsdp1(uint32_t(kRsdt)), t) == Error::MadtEntry);
        Bytes& d = *m.At(kMadt);
        d.resize(36 + 8 + 8);
        d.push_back(0);                               // a lone type byte
        Fix(d);
        assert(s::Discover(m, Rsdp1(uint32_t(kRsdt)), t) == Error::MadtEntry);
    }
    {   // no processors, only an I/O APIC; unknown types are skipped
        Phys m;
        Bytes root(4, 0);
        Le(root, 0, kMadt, 4);
        m.Put(kRsdt, Sdt("RSDT", root));
        Bytes io(12, 0); io[0] = 1; io[1] = 12;
        Bytes unk{0x7F, 3, 0};
        m.Put(kMadt, Sdt("APIC", MadtBody(0xFEE00000, {io, unk})));
        assert(s::Discover(m, Rsdp1(uint32_t(kRsdt)), t) == Error::NoProcessors && t.unknown == 1 && t.ioapics == 1);
    }
}

void entries_and_plan() {
    Acpi a;
    s::Topology t;
    // disabled, online capable only, the same id as type 0 and type 9, an x2APIC id beyond xAPIC
    Phys m = QemuLike(a, {LapicEntry(0, 0, 1), LapicEntry(1, 1, 0), LapicEntry(2, 2, 2), LapicEntry(3, 3, 1),
                          X2apicEntry(3, 3, 1), X2apicEntry(300, 4, 1), X2apicEntry(0xFF, 5, 1)});
    assert(s::Discover(m, a, t) == Error::Ok);
    assert(t.listed == 7 && t.count == 6 && t.duplicates == 1);
    const s::Plan p = s::MakePlan(t, 0);
    assert(p.starts == 1 && t.cpu[p.start[0]].apic_id == 3);
    assert(p.disabled == 1 && p.hotplug == 1 && p.not_xapic == 2 && !p.over);
    assert(p.why[1] == Skip::Disabled && p.why[2] == Skip::HotPlugOnly && p.why[4] == Skip::NotXapic);
    for (int k = 0; k <= int(Skip::OverCapacity); ++k) assert(strlen(s::SkipText(Skip(k))) > 3);

    // more processors than the kernel takes: the first 15 APs, the rest counted
    std::vector<Bytes> many;
    for (uint8_t i = 0; i < 40; ++i) many.push_back(LapicEntry(i, i, 1));
    Phys big = QemuLike(a, many);
    assert(s::Discover(big, a, t) == Error::Ok && t.count == 40);
    const s::Plan q = s::MakePlan(t, 0);
    assert(q.starts == s::kMaxCpus - 1 && q.over == 40 - s::kMaxCpus);
    for (uint32_t i = 0; i < q.starts; ++i) assert(t.cpu[q.start[i]].apic_id == i + 1);

    // past the list's capacity: counted, not stored
    std::vector<Bytes> huge;
    for (uint32_t i = 0; i < s::kMaxListed + 5; ++i) huge.push_back(X2apicEntry(i, i, 1));
    Phys h = QemuLike(a, huge);
    assert(s::Discover(h, a, t) == Error::Ok && t.count == s::kMaxListed && t.over == 5 && t.listed == s::kMaxListed + 5);
}

BootInfo MapWith(std::vector<Range> raw) {
    BootInfo b;
    b.raw_count = 0;
    for (const Range& r : raw) b.raw[b.raw_count++] = r;
    return b;
}

void trampoline() {
    const Range low{0, 0x100000, Type::LowMemory};
    BootInfo b = MapWith({{0, 0x9FC00, Type::Usable}, {0x9FC00, 0xA0000, Type::Reserved}, {0xF0000, 0x100000, Type::Reserved}, low});
    assert(s::Trampoline(b) == 0x8000);
    // the loader's block on 0x8000: the next page
    b = MapWith({{0, 0x9FC00, Type::Usable}, {0x8100, 0x8200, Type::BootInfo}, low});
    assert(s::Trampoline(b) == 0x9000);
    // only below 0x8000
    b = MapWith({{0, 0x7000, Type::Usable}, {0x7000, 0xA0000, Type::Reserved}, low});
    assert(s::Trampoline(b) == 0x1000);
    // only page 0 usable, or none at all, or usable only above 640 KiB
    b = MapWith({{0, 0x1000, Type::Usable}, low});
    assert(s::Trampoline(b) == 0);
    b = MapWith({low});
    assert(s::Trampoline(b) == 0);
    b = MapWith({{0xA0000, 0x100000, Type::Usable}, low});
    assert(s::Trampoline(b) == 0);
    // a partial page is not enough
    b = MapWith({{0x8000, 0x8800, Type::Usable}, {0x9000, 0x9fff, Type::Usable}, low});
    assert(s::Trampoline(b) == 0);
    // a module or the kernel anywhere on the page
    b = MapWith({{0, 0xA0000, Type::Usable}, {0x8FFF, 0x9001, Type::Module}, {0x8000, 0x8001, Type::Kernel}, low});
    assert(s::Trampoline(b) == 0xA000);
}

void icr_and_gdt() {
    assert(s::IcrDest(3) == 0x03000000u);
    assert(s::IcrInit() == 0x4500 && s::IcrStartup(0x8000) == 0x4608 && s::IcrStartup(0x9F000) == 0x469F);
    assert((s::IcrNmiOthers() & 0xC0000) == 0xC0000 && (s::IcrNmiOthers() & 0x700) == 0x400);
    for (uint32_t c = 0; c < s::kMaxCpus; ++c) {
        assert(s::CpuOfTr(s::TssSelector(c)) == c);
        assert(s::TssSelector(c) + 16 <= s::kGdtEntries * 8);
    }
    assert(s::CpuOfTr(0) == 0 && s::CpuOfTr(0x30) == 0 && s::CpuOfTr(s::TssSelector(s::kMaxCpus)) == 0);
}

// Random damage to a valid set of tables, checksums fixed after so the
// parser gets past them: never a crash or a read out of bounds (ASan), and
// never more than the limits
void fuzz() {
    std::mt19937_64 rng(387);
    unsigned ok = 0, refused = 0;
    for (int round = 0; round < 200000; ++round) {
        Acpi a;
        Phys m = QemuLike(a);
        Bytes& d = *m.At(round % 3 ? kMadt : kRsdt);
        const int hits = 1 + int(rng() % 4);
        for (int h = 0; h < hits; ++h) d[rng() % d.size()] = uint8_t(rng());
        if (rng() % 4) {
            if (rng() % 8 == 0) d.resize(36 + rng() % (d.size() - 35));
            Fix(d, 9);
            if (rng() % 16 == 0) Le(d, 4, d.size(), 4), Fix(d, 9);
        }
        s::Topology t;
        const Error e = s::Discover(m, a, t);
        if (e == Error::Ok) {
            ++ok;
            assert(t.count <= s::kMaxListed && t.count + t.duplicates + t.over == t.listed);
            const s::Plan p = s::MakePlan(t, 0);
            assert(p.starts < s::kMaxCpus);
            for (uint32_t i = 0; i < p.starts; ++i) {
                const s::Cpu& c = t.cpu[p.start[i]];
                assert(c.enabled && c.apic_id != 0 && c.apic_id < 0xFF);
            }
        } else {
            ++refused;
            assert(strlen(s::ErrorText(e)) > 5);
        }
    }
    assert(ok > 1000 && refused > 1000);
    printf("fuzz: %u accepted, %u refused\n", ok, refused);
}

int main() {
    qemu_bios();
    uefi_xsdt();
    rsdp_refusals();
    root_refusals();
    madt_refusals();
    entries_and_plan();
    trampoline();
    icr_and_gdt();
    fuzz();
    printf("x86-64 SMP decisions: all tests passed\n");
    return 0;
}
