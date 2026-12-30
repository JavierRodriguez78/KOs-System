// Host tests of the x86-64 virtual memory rules (#383, kernel/include/memory/vm64.hpp):
// canonical addresses and boundaries, effective permissions across the four
// levels, W^X, NX only with the CPU feature, user pages only on the space's
// own frames, the kernel half shared supervisor-only, rollback of partial
// mappings, no leaked frame or table, MMIO regions and stack guards, the
// audit, and random map/unmap sequences.
#include <memory/vm64.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <vector>

// Only the library's names: kos::common's integer types clash with <cstdint>.
namespace v = kos::vm64;
using v::Error;
using U64 = kos::common::uint64_t;

// ---- simulated physical memory: frames from kBase, a free list, a budget

struct Arena : v::Frames, v::Phys {
    static constexpr U64 kBase = 0x200000;
    std::vector<U64> mem;              // all frames, 512 entries each
    std::vector<U64> free_list;
    std::set<U64> live;
    U64 next = kBase, allocs = 0, frees = 0;
    size_t budget;
    explicit Arena(size_t frames) : mem(frames * 512), budget(frames) {}
    U64 Alloc() override {
        U64 pa = 0;
        if (!free_list.empty()) { pa = free_list.back(); free_list.pop_back(); }
        else if ((next - kBase) / 4096 < budget) { pa = next; next += 4096; }
        if (!pa) return 0;
        memset(Table(pa), 0xA5, 4096);   // dirty: the library must zero what it uses
        assert(live.insert(pa).second);
        ++allocs;
        return pa;
    }
    void Free(U64 pa) override {
        assert(live.erase(pa) == 1 && "double free or a frame never handed out");
        free_list.push_back(pa);
        ++frees;
    }
    U64* Table(U64 pa) override {
        assert(pa >= kBase && (pa - kBase) / 4096 < budget && !(pa & 4095));
        return &mem[(pa - kBase) / 8];
    }
    bool Mine(U64 pa) const { return live.count(pa) != 0; }
    void Limit(size_t more) { budget = (next - kBase) / 4096 + more; free_list.clear(); }
};

static v::Features nx_on() { v::Features f; f.nx = true; f.global = true; return f; }

static bool attributed(void* ctx, U64 pa) { return static_cast<Arena*>(ctx)->Mine(pa); }

static const U64 K = v::kKernelBase;

static void canonical() {
    assert(v::IsCanonical(0) && v::IsCanonical(0x00007FFFFFFFFFFFull));
    assert(!v::IsCanonical(0x0000800000000000ull) && !v::IsCanonical(0xFFFF7FFFFFFFFFFFull));
    assert(v::IsCanonical(0xFFFF800000000000ull) && v::IsCanonical(~0ull));
    assert(v::CheckRange(0x00007FFFFFFFF000ull, 4096) == Error::Ok);
    assert(v::CheckRange(0x00007FFFFFFFF000ull, 8192) == Error::NonCanonical);   // runs into the hole
    assert(v::CheckRange(0xFFFF7FFFFFFFF000ull, 4096) == Error::NonCanonical);
    assert(v::CheckRange(0xFFFFFFFFFFFFF000ull, 4096) == Error::Ok);
    assert(v::CheckRange(0xFFFFFFFFFFFFF000ull, 8192) == Error::NonCanonical);   // wraps
    assert(v::CheckRange(0x1000, 0) == Error::Misaligned && v::CheckRange(0x1001, 4096) == Error::Misaligned);
    assert(v::CheckRange(0x1000, 100) == Error::Misaligned);
    // the region constants: one PML4 slot each, inside the kernel half
    assert(v::Index(v::kDirectMap, 3) == 256 && v::Index(v::kMmioBase, 3) == 384);
    assert(v::Index(v::kStackBase, 3) == 448 && v::Index(v::kKernelBase, 3) == 511 && v::Index(v::kKernelBase, 2) == 510);
    printf("canonical addresses, the hole, wrapping and region slots: PASS\n");
}

static void kernel_maps() {
    Arena a(4096);
    v::Space s(a, a, nx_on());
    assert(s.Create() == Error::Ok);
    // the image: text RX, rodata R, data RW
    assert(s.Map(K + 0x100000, 0x100000, 0x3000, v::kRead | v::kExec | v::kGlobal) == Error::Ok);
    assert(s.Map(K + 0x103000, 0x103000, 0x1000, v::kRead) == Error::Ok);
    assert(s.Map(K + 0x104000, 0x104000, 0x2000, v::kRead | v::kWrite) == Error::Ok);
    v::Walk t = s.Query(K + 0x100123), r = s.Query(K + 0x103000), d = s.Query(K + 0x105FFF);
    assert(t.present && t.exec && !t.write && !t.user && t.pa == 0x100123 && t.global && t.size == 4096);
    assert(r.present && !r.exec && !r.write);
    assert(d.present && !d.exec && d.write && d.pa == 0x105FFF);
    assert(!s.Query(K + 0x106000).present && !s.Query(K + 0xFF000).present);
    assert(!s.Query(0).present && !s.Query(0x0000800000000000ull).present);   // nothing low, the hole never
    // refused: W+X, no read, user bit, the low half, misaligned, already mapped
    assert(s.Map(K + 0x200000, 0x200000, 0x1000, v::kRead | v::kWrite | v::kExec) == Error::WriteExecute);
    assert(s.Map(K + 0x200000, 0x200000, 0x1000, v::kWrite) == Error::NotReadable);
    assert(s.Map(K + 0x200000, 0x200000, 0x1000, v::kRead | v::kUser) == Error::UserNeedsOwnedFrame);
    assert(s.Map(0x100000, 0x100000, 0x1000, v::kRead) == Error::WrongHalf);
    assert(s.Map(K + 0x200800, 0x200000, 0x1000, v::kRead) == Error::Misaligned);
    assert(s.Map(K + 0x200000, 0x200800, 0x1000, v::kRead) == Error::Misaligned);
    assert(s.Map(K + 0x102000, 0x500000, 0x2000, v::kRead) == Error::Mapped);
    assert(s.Map(0xFFFF7FFFFFFFF000ull, 0, 0x1000, v::kRead) == Error::NonCanonical);
    assert(s.Map(K, 0x000FFFFFFFFFF000ull, 0x2000, v::kRead) == Error::OutOfRegion);   // past 52-bit physical
    // a failed range left nothing behind: the first page of it is still free
    assert(!s.Query(K + 0x101000 + 0x5000).present);

    // direct map with 2 MiB pages where aligned, 4 KiB at the edges
    assert(s.Map(v::kDirectMap + 0x1FF000, 0x1FF000, 0x402000, v::kRead | v::kWrite, true) == Error::Ok);
    v::Walk e1 = s.Query(v::kDirectMap + 0x1FF000), big = s.Query(v::kDirectMap + 0x300000), e2 = s.Query(v::kDirectMap + 0x600000);
    assert(e1.size == 4096 && big.size == v::kLarge && big.pa == 0x300000 && e2.size == 4096 && !big.exec);
    assert(!s.Query(v::kDirectMap + 0x601000).present);
    assert(s.Map(v::kDirectMap + 0x300000, 0x900000, 0x1000, v::kRead) == Error::Huge);   // inside the 2 MiB page
    assert(s.Unmap(v::kDirectMap + 0x300000, 0x1000) == Error::Huge);                    // removed whole only
    assert(s.Unmap(v::kDirectMap + 0x200000, v::kLarge) == Error::Ok);
    assert(!s.Query(v::kDirectMap + 0x300000).present);
    // uncached: PCD|PWT in the leaf
    assert(s.Map(v::kMmioBase, 0xFEE00000, 0x1000, v::kRead | v::kWrite | v::kUncached) == Error::Ok);
    assert(s.Query(v::kMmioBase).uncached);

    v::Space::Report rep = s.Audit(attributed, &a);
    assert(!rep.bad && !rep.user_pages && rep.kernel_pages > 0);
    s.Destroy();
    assert(a.live.empty() && "Destroy left frames behind");
    printf("kernel half: image permissions, direct map 2 MiB/4 KiB, refusals, uncached: PASS\n");
}

static void physical_aliases() {
    Arena a(4096);
    v::Space s(a, a, nx_on());
    assert(s.Create() == Error::Ok);
    const U64 first = 0x1ff000, end = 0x202000;
    assert(s.ReserveKernelImageReadOnly(first, end - first) == Error::Ok);
    assert(s.ReserveKernelImageReadOnly(0x400000, 0x1000) == Error::Mapped);
    assert(s.Map(K + first, first, 0x1000, v::kRead | v::kExec) == Error::Ok);
    assert(s.Map(K + first + 0x1000, first + 0x1000, 0x2000, v::kRead) == Error::Ok);
    // Even a large leaf crossing a protected page is rejected before mutation.
    const auto initial = a.live.size();
    assert(s.Map(v::kDirectMap, 0, v::kLarge, v::kRead | v::kWrite, true) == Error::ReadOnlyPhysical);
    assert(s.Map(v::kMmioBase, first, 0x1000, v::kRead | v::kWrite) == Error::ReadOnlyPhysical);
    assert(a.live.size() == initial && !s.Query(v::kDirectMap).present);
    assert(s.MapDirectRam(0, 0x800000) == Error::Ok);
    for (U64 pa : {first - 0x1000, first, first + 0x1000, end - 0x1000, end, U64(0x400000)}) {
        const auto w = s.Query(v::kDirectMap + pa);
        assert(w.present && w.pa == pa && !w.exec && !w.user);
        assert(w.write == (pa < first || pa >= end));
    }
    assert(s.Query(v::kDirectMap + 0x400000).size == v::kLarge);
    // A corrupted direct-map alias is found by audit, even though its NX bit is set.
    U64 table = s.Root();
    const U64 va = v::kDirectMap + first;
    for (int level = 3; level > 0; --level) table = a.Table(table)[v::Index(va, level)] & v::kAddr;
    U64& slot = a.Table(table)[v::Index(va, 0)];
    assert(!s.Audit(attributed, &a).bad);
    slot |= v::kW;
    assert(!strcmp(s.Audit(attributed, &a).why, "writable alias of read-only physical kernel image"));
    slot &= ~v::kW;
    s.Destroy();
    assert(a.live.empty());
    printf("immutable kernel image: physical aliases, large-page boundaries and audit: PASS\n");
}

static void without_nx() {
    Arena a(64);
    v::Features f;   // no NX: data is executable and the walk says so
    v::Space s(a, a, f);
    assert(s.Create() == Error::Ok);
    assert(s.ReserveKernelImageReadOnly(0x100000, 0x1000) == Error::Ok);
    assert(s.Map(K + 0x100000, 0x100000, 0x1000, v::kRead | v::kExec) == Error::Ok);
    assert(s.Map(v::kDirectMap + 0x100000, 0x100000, 0x1000, v::kRead | v::kWrite) == Error::ReadOnlyPhysical);
    assert(s.MapDirectRam(0x100000, 0x2000) == Error::Ok);
    assert(!s.Query(v::kDirectMap + 0x100000).write && s.Query(v::kDirectMap + 0x100000).exec);
    assert(s.Map(K + 0x104000, 0x104000, 0x1000, v::kRead | v::kWrite) == Error::Ok);
    const v::Walk w = s.Query(K + 0x104000);
    assert(w.exec && !(w.leaf & v::kNx) && !w.global);
    assert(!s.Audit(attributed, &a).bad);   // nothing to enforce: not counted as a violation
    s.Destroy();
    assert(a.live.empty());
    printf("CPU without NX: no NX bit written, data reported executable: PASS\n");
}

static void user_spaces() {
    Arena a(4096);
    v::Space k(a, a, nx_on());
    assert(k.Create() == Error::Ok);
    assert(k.ReserveKernelImageReadOnly(0x100000, 0x2000) == Error::Ok);
    assert(k.Map(K + 0x100000, 0x100000, 0x2000, v::kRead | v::kExec) == Error::Ok);
    assert(k.MapDirectRam(0, 0x400000) == Error::Ok);
    const U64 kernel_frames = a.live.size();

    v::Space p(a, a, nx_on());
    assert(p.Create() == Error::Ok);
    assert(p.ShareKernelHalf(k) == Error::Ok);
    const auto shared_frames = a.live.size();
    const auto shared_tables = p.Tables();
    assert(p.Unmap(K + 0x100000, 0x1000) == Error::SharedKernel);
    assert(p.Map(K + 0x102000, 0x102000, 0x1000, v::kRead) == Error::SharedKernel);
    assert(p.MapFresh(v::kStackBase, 0x1000, v::kRead | v::kWrite) == Error::SharedKernel);
    assert(p.MapDirectRam(0x800000, 0x1000) == Error::SharedKernel);
    assert(p.ShareKernelHalf(k) == Error::SharedKernel);
    assert(a.live.size() == shared_frames && p.Tables() == shared_tables);
    assert(k.Query(K + 0x100000).present && !k.Query(K + 0x102000).present);
    assert(p.MapFresh(0x400000, 0x2000, v::kRead | v::kExec | v::kUser) == Error::Ok);
    assert(p.MapFresh(0x600000, 0x3000, v::kRead | v::kWrite | v::kUser) == Error::Ok);
    v::Walk c = p.Query(0x400000), d = p.Query(0x602000), kk = p.Query(K + 0x100000), dm = p.Query(v::kDirectMap + 0x1000);
    assert(c.user && c.exec && !c.write && c.owned && a.Mine(c.pa));
    assert(d.user && !d.exec && d.write && d.owned);
    assert(kk.present && !kk.user && dm.present && !dm.user);   // kernel visible to the CPU, never to Ring 3
    assert(p.OwnedFrames() == 5);
    // fresh frames are zero
    for (int i = 0; i < 512; ++i) assert(a.Table(d.pa & ~4095ull)[i] == 0);
    // refused: page 0, the last low page, the hole, a user page in the kernel
    // half, a kernel stack in the user half, W+X, raw frames into the user half
    assert(p.MapFresh(0, 0x1000, v::kRead | v::kUser) == Error::OutOfRegion);
    assert(p.MapFresh(v::kUserEnd, 0x1000, v::kRead | v::kUser) == Error::OutOfRegion);
    assert(p.MapFresh(v::kUserEnd - 0x1000, 0x2000, v::kRead | v::kUser) == Error::OutOfRegion);
    assert(p.MapFresh(0x00007FFFFFFFF000ull, 0x2000, v::kRead | v::kUser) == Error::NonCanonical);
    assert(p.MapFresh(v::kStackBase, 0x1000, v::kRead | v::kUser) == Error::WrongHalf);
    assert(p.MapFresh(0x800000, 0x1000, v::kRead | v::kWrite) == Error::WrongHalf);
    assert(p.MapFresh(0x800000, 0x1000, v::kRead | v::kWrite | v::kExec | v::kUser) == Error::WriteExecute);
    assert(p.Map(0x800000, 0xB8000, 0x1000, v::kRead | v::kUser) == Error::UserNeedsOwnedFrame);
    assert(p.Map(0x800000, 0xB8000, 0x1000, v::kRead) == Error::WrongHalf);
    assert(p.MapFresh(0x401000, 0x1000, v::kRead | v::kUser) == Error::Mapped);
    // the last legal user page works
    assert(p.MapFresh(v::kUserEnd - 0x1000, 0x1000, v::kRead | v::kUser) == Error::Ok);

    v::Space::Report rp = p.Audit(attributed, &a);
    assert(!rp.bad && rp.user_pages == 6);
    // tampering is caught: a user leaf on a frame the space does not own...
    U64* leaf = nullptr;
    {
        U64 t = p.Root();
        for (int level = 3; level > 0; --level) t = a.Table(t)[v::Index(0x400000, level)] & v::kAddr;
        leaf = &a.Table(t)[v::Index(0x400000, 0)];
    }
    const U64 saved = *leaf;
    *leaf = (saved & ~v::kAddr) | 0xB8000;
    rp = p.Audit(attributed, &a);
    assert(rp.bad == 1 && rp.first_bad == 0x400000 && !strcmp(rp.why, "user page on unattributed memory"));
    *leaf = saved & ~v::kOwned;
    assert(!strcmp(p.Audit(attributed, &a).why, "user page not owned by the space"));
    *leaf = saved | v::kW;
    assert(p.Query(0x400000).write && p.Query(0x400000).exec);
    assert(!strcmp(p.Audit(attributed, &a).why, "writable and executable"));
    *leaf = saved;
    // ...and so is a user bit anywhere in the kernel half
    U64* top = a.Table(p.Root());
    top[511] |= v::kU;
    assert(!strcmp(p.Audit(attributed, &a).why, "user bit in the kernel half"));
    top[511] &= ~v::kU;
    assert(!p.Audit(attributed, &a).bad);

    // destroying the program frees its frames and tables, not the kernel's
    p.Destroy();
    assert(a.live.size() == kernel_frames && "a program's space leaked frames");
    assert(k.Query(K + 0x100000).present && k.Query(v::kDirectMap).present);
    k.Destroy();
    assert(a.live.empty());
    printf("user spaces: own frames only, kernel half shared supervisor-only, audit, no leaks: PASS\n");
}

static void cross_boundary_rollback() {
    constexpr U64 edge = 0x7ffffff000ull;
    for (size_t budget = 0; budget < 8; ++budget) {
        Arena a(64);
        v::Space s(a, a, nx_on());
        assert(s.Create() == Error::Ok);
        a.Limit(budget);
        const auto result = s.MapFresh(edge, 8192, v::kRead | v::kUser);
        if (result == Error::Ok) assert(s.Unmap(edge, 8192) == Error::Ok);
        else assert(result == Error::NoMemory);
        assert(a.live.size() == 1 && s.Tables() == 1 && s.OwnedFrames() == 0);
        assert(!s.Query(edge).present && !s.Query(edge + 4096).present);
        s.Destroy();
        assert(a.live.empty());
    }
    for (size_t budget = 0; budget < 6; ++budget) {
        Arena a(64);
        v::Space s(a, a, nx_on());
        assert(s.Create() == Error::Ok);
        a.Limit(budget);
        const U64 high_edge = v::kDirectMap + edge;
        assert(s.Map(high_edge, 0x100000, 8192, v::kRead) == Error::NoMemory);
        assert(a.live.size() == 1 && s.Tables() == 1 && !s.Query(high_edge).present);
        s.Destroy();
        assert(a.live.empty());
    }
    Arena a(64);
    v::Space s(a, a, nx_on());
    assert(s.Create() == Error::Ok);
    assert(s.MapFresh(edge, 4096, v::kRead | v::kUser) == Error::Ok);
    assert(s.Unmap(edge, 8192) == Error::NotMapped);
    assert(s.Query(edge).present && s.OwnedFrames() == 1);
    s.Destroy();
    assert(a.live.empty());
    printf("cross-PML4 allocation failure and atomic unmap: PASS\n");
}

static void rollback() {
    Arena a(4096);
    v::Space s(a, a, nx_on());
    assert(s.Create() == Error::Ok);
    const size_t base = a.live.size();
    // runs out of frames half-way: nothing of it stays, no frame lost
    a.Limit(10);
    assert(s.MapFresh(0x10000000, 64 * 4096, v::kRead | v::kWrite | v::kUser) == Error::NoMemory);
    assert(a.live.size() == base && s.OwnedFrames() == 0 && s.Tables() == 1);
    for (U64 va = 0x10000000; va < 0x10000000 + 64 * 4096; va += 4096) assert(!s.Query(va).present);
    a.Limit(4096);
    // runs into an existing page half-way: the part before it is undone
    assert(s.MapFresh(0x20005000, 0x1000, v::kRead | v::kUser) == Error::Ok);
    const size_t one = a.live.size();
    assert(s.MapFresh(0x20000000, 0x8000, v::kRead | v::kUser) == Error::Mapped);
    assert(a.live.size() == one && !s.Query(0x20000000).present && s.Query(0x20005000).present);
    // across a 512 GiB boundary (two PML4 entries), then unmapped: tables pruned
    const U64 edge = 0x8000000000ull - 0x2000;
    assert(s.MapFresh(edge, 0x4000, v::kRead | v::kUser) == Error::Ok);
    assert(s.Query(edge).present && s.Query(edge + 0x3000).present);
    assert(s.Unmap(edge, 0x4000) == Error::Ok);
    assert(s.Unmap(0x20005000, 0x1000) == Error::Ok);
    assert(a.live.size() == base && s.Tables() == 1 && "empty tables were not freed");
    assert(s.Unmap(0x20005000, 0x1000) == Error::NotMapped);
    s.Destroy();
    assert(a.live.empty());
    printf("rollback: out of frames and overlap undo everything, empty tables pruned: PASS\n");
}

static bool ram_below_4g(void*, U64 first, U64 end) { return first < 0x100000000ull && end > 0; }
static bool no_ram(void*, U64, U64) { return false; }

static void mmio_and_stacks() {
    Arena a(1024);
    v::Space s(a, a, nx_on());
    assert(s.Create() == Error::Ok);
    v::MmioWindow w(s);
    U64 va = 0;
    assert(w.Map("ram", 0x1000000, 0x1000, ram_below_4g, nullptr, va) == Error::IsRam && !va);
    assert(w.Map("lapic", 0xFEE00000, 0x400, no_ram, nullptr, va) == Error::Ok && va == v::kMmioBase);
    U64 fb = 0;
    assert(w.Map("fb", 0x80000010, 0x3000, no_ram, nullptr, fb) == Error::Ok);
    assert(fb == v::kMmioBase + 0x2000 + 0x10);              // guard page after the LAPIC, offset kept
    const v::Walk l = s.Query(va), f = s.Query(fb);
    assert(l.uncached && !l.user && !l.exec && l.write && l.pa == 0xFEE00000);
    assert(f.pa == 0x80000010 && s.Query(fb + 0x2FF0).present);  // 0x10 + 0x3000 spans 4 pages
    assert(s.Query(fb - 0x10 + 0x4000 - 1).present && !s.Query(fb - 0x10 + 0x4000).present);
    assert(!s.Query(v::kMmioBase + 0x1000).present);         // the guard
    assert(w.Count() == 2 && w[1].bytes == 0x3000);
    assert(w.Map("wrap", ~0ull - 0x10, 0x100, no_ram, nullptr, va) == Error::OutOfRegion);

    v::StackArea st(s);
    U64 g1 = 0, g2 = 0;
    const U64 t1 = st.Alloc(4, &g1), t2 = st.Alloc(2, &g2);
    assert(t1 == v::kStackBase + 0x5000 && g1 == v::kStackBase);
    assert(g2 == t1 && t2 == g2 + 0x3000);
    assert(!s.Query(g1).present && !s.Query(g2).present);       // guards below each stack
    assert(s.Query(t1 - 8).write && !s.Query(t1 - 8).exec && !s.Query(t1 - 8).user && s.Query(g1 + 0x1000).present);
    assert(!st.Alloc(0) && !st.Alloc(1000));
    assert(!s.Audit(attributed, &a).bad);
    s.Destroy();
    assert(a.live.empty());
    printf("MMIO window (no RAM, uncached, guards) and kernel stacks with guard pages: PASS\n");
}

// Random map/unmap against a model; the walk and the model must agree, and
// at the end every frame is back.
static void fuzz() {
    std::mt19937_64 rng(383);
    Arena a(1 << 15);
    v::Space s(a, a, nx_on());
    assert(s.Create() == Error::Ok);
    std::map<U64, uint32_t> model;   // user page -> prot
    const U64 regions[] = {0x1000, 0x7FFFC0000000ull, 0x40000000ull, 0x7FFFFFE00000ull};
    unsigned ops = 0, refused = 0;
    for (int round = 0; round < 3000; ++round) {
        const U64 base = regions[rng() % 4] + (rng() % 512) * 4096;
        const U64 pages = 1 + rng() % 8;
        if (rng() % 3) {
            const uint32_t prot = v::kRead | v::kUser | ((rng() & 1) ? v::kWrite : v::kExec);
            bool clash = base + pages * 4096 > v::kUserEnd;
            for (U64 i = 0; i < pages && !clash; ++i) clash = model.count(base + i * 4096);
            const Error e = s.MapFresh(base, pages * 4096, prot);
            assert((e == Error::Ok) == !clash);
            if (e == Error::Ok) for (U64 i = 0; i < pages; ++i) model[base + i * 4096] = prot;
            else ++refused;
        } else {
            bool all = true;
            for (U64 i = 0; i < pages && all; ++i) all = model.count(base + i * 4096);
            if (!all) continue;
            assert(s.Unmap(base, pages * 4096) == Error::Ok);
            for (U64 i = 0; i < pages; ++i) model.erase(base + i * 4096);
        }
        ++ops;
        if (round % 500 == 0) {
            for (const auto& [va, prot] : model) {
                const v::Walk w = s.Query(va);
                assert(w.present && w.user && w.write == bool(prot & v::kWrite) && w.exec == bool(prot & v::kExec));
            }
            assert(!s.Audit(attributed, &a).bad);
            assert(s.OwnedFrames() == model.size());
        }
    }
    s.Destroy();
    assert(a.live.empty() && "frames leaked after random use");
    printf("random map/unmap: %u operations (%u refused overlaps), walk == model, no leaks: PASS\n", ops, refused);
}

int main() {
    canonical();
    kernel_maps();
    physical_aliases();
    without_nx();
    user_spaces();
    rollback();
    cross_boundary_rollback();
    mmio_and_stacks();
    fuzz();
    printf("x86-64 virtual memory: all tests passed\n");
    return 0;
}
