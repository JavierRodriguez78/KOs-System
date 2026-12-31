// Host tests of the x86-64 base drivers (#388): PCI enumeration on a
// simulated configuration space (32/64-bit BARs, above 4 GiB, I/O, bridges,
// multifunction, display controllers never probed, decoding off while
// probing, bad BARs), DMA pages within each device's mask, PS/2 keyboard and
// mouse streams, virtio-blk configuration and the test disk's write rule,
// and the desktop drawn into a pixel buffer.
#include <drivers/x64/blk64.hpp>
#include <drivers/x64/dma64.hpp>
#include <drivers/x64/pci64.hpp>
#include <drivers/x64/ps2_64.hpp>
#include <graphics/x64_desktop.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace pci = kos::x64drv::pci;
namespace dma = kos::x64drv::dma;
namespace ps2 = kos::x64drv::ps2;
namespace blk = kos::x64drv::blk;
namespace gx = kos::x64gfx;
using U8 = kos::common::uint8_t;
using U32 = kos::common::uint32_t;
using U64 = kos::common::uint64_t;

// ---- a configuration space

struct SimBar { U64 size = 0; bool io = false, mem64 = false, prefetch = false; U64 base = 0; };
struct SimFn {
    U32 id = 0xFFFFFFFF;
    U8 cls = 0, sub = 0, header = 0;
    U32 command = 0x7;
    SimBar bar[6];
    U32 regs[6] = {};            // live BAR registers
    bool probed_with_decode = false;
    bool probed = false;
};
struct SimConfig : pci::Config {
    std::map<U32, SimFn> fns;
    struct U16Pair { U32 v; };
    static U32 Key(U8 b, U8 s, U8 f) { return U32(b) << 16 | U32(s) << 8 | f; }
    SimFn& Add(U8 b, U8 s, U8 f, U16Pair id, U8 cls, U8 sub, U8 header = 0) {
        SimFn& fn = fns[Key(b, s, f)];
        fn.id = id.v; fn.cls = cls; fn.sub = sub; fn.header = header;
        return fn;
    }
    void Assign(SimFn& f) {
        for (int i = 0; i < 6; ++i) {
            const SimBar& b = f.bar[i];
            if (!b.size) continue;
            if (b.io) f.regs[i] = U32(b.base) | 1;
            else if (b.mem64) { f.regs[i] = U32(b.base) | 4 | (b.prefetch ? 8 : 0); f.regs[i + 1] = U32(b.base >> 32); }
            else f.regs[i] = U32(b.base) | (b.prefetch ? 8 : 0);
        }
    }
    U32 Read32(U8 b, U8 s, U8 f, U8 off) override {
        auto it = fns.find(Key(b, s, f));
        if (it == fns.end()) return 0xFFFFFFFF;
        SimFn& fn = it->second;
        switch (off) {
        case 0x00: return fn.id;
        case 0x04: return fn.command | (0x10u << 16);   // a capability list
        case 0x08: return U32(fn.cls) << 24 | U32(fn.sub) << 16 | 0x01;
        case 0x0C: return U32(fn.header) << 16;
        case 0x34: return 0x40;
        case 0x40: return 0x00005009;                    // vendor capability, next 0x50
        case 0x50: return 0x00004005;                    // MSI, next 0x40: a loop
        case 0x3C: return 0x010B;
        }
        if (off >= 0x10 && off < 0x28) return fn.regs[(off - 0x10) / 4];
        return 0;
    }
    void Write32(U8 b, U8 s, U8 f, U8 off, U32 v) override {
        SimFn& fn = fns.at(Key(b, s, f));
        if (off == 0x04) { fn.command = v & 0xFFFF; return; }
        if (off < 0x10 || off >= 0x28) return;
        const int i = (off - 0x10) / 4;
        if (v == 0xFFFFFFFF) {
            fn.probed = true;
            if (fn.command & 3) fn.probed_with_decode = true;
            // the BAR that owns this slot (a 64-bit BAR's upper half too)
            int owner = i;
            if (i > 0 && fn.bar[i - 1].mem64 && fn.bar[i - 1].size) owner = i - 1;
            const SimBar& bar = fn.bar[owner];
            if (!bar.size) { fn.regs[i] = 0; return; }
            const U64 mask = ~(bar.size - 1);
            if (bar.io) fn.regs[i] = (U32(mask) & 0xFFFC) | 1;
            else if (bar.mem64) fn.regs[i] = owner == i ? (U32(mask) & 0xFFFFFFF0) | 4 | (bar.prefetch ? 8 : 0) : U32(mask >> 32);
            else fn.regs[i] = (U32(mask) & 0xFFFFFFF0) | (bar.prefetch ? 8 : 0);
            return;
        }
        fn.regs[i] = v;
    }
};

void pci_enumeration() {
    SimConfig c;
    SimFn& host = c.Add(0, 0, 0, {0x29C08086}, 6, 0);
    (void)host;
    SimFn& vga = c.Add(0, 1, 0, {0x11111234}, 3, 0);
    vga.bar[0] = {16 << 20, false, false, true, 0x80000000};
    vga.bar[2] = {4096, false, false, false, 0x81000000};
    c.Assign(vga);
    SimFn& blk = c.Add(0, 3, 0, {0x10421AF4}, 1, 0);
    blk.bar[1] = {4096, false, false, false, 0x81001000};
    blk.bar[4] = {16384, false, true, true, 0x380000000000ull};    // 64-bit, above 4 GiB
    blk.bar[0] = {64, true, false, false, 0xC040};
    c.Assign(blk);
    SimFn& mf0 = c.Add(0, 0x1F, 0, {0x29188086}, 6, 1, 0x80);      // multifunction
    (void)mf0;
    SimFn& sata = c.Add(0, 0x1F, 2, {0x29228086}, 1, 6);
    sata.bar[5] = {4096, false, false, false, 0x81002000};
    c.Assign(sata);
    c.Add(0, 0x1E, 3, {0x12345678}, 2, 0);                          // fn 3 of a single-function slot: hidden
    SimFn& bridge = c.Add(0, 4, 0, {0x00011B36}, 6, 4, 1);
    bridge.bar[0] = {4096, false, false, false, 0x81003000};
    c.Assign(bridge);
    SimFn& far = c.Add(1, 0, 0, {0x10001AF4}, 2, 0);
    far.bar[0] = {4096, false, false, false, 0x81004001};           // misaligned base
    far.regs[0] = 0x81004800;
    SimFn& wide = c.Add(2, 0, 0, {0x10011AF4}, 1, 0);
    wide.bar[5] = {4096, false, true, false, 0};                     // 64-bit in the last slot: invalid
    wide.regs[5] = 0x4;

    pci::Bus bus;
    pci::Enumerate(c, bus);
    assert(bus.count == 8 && !bus.over);
    auto find = [&](U8 b, U8 s, U8 f) -> const pci::Function& {
        for (U32 i = 0; i < bus.count; ++i)
            if (bus.f[i].bus == b && bus.f[i].slot == s && bus.f[i].fn == f) return bus.f[i];
        assert(false && "function missing");
        return bus.f[0];
    };
    const pci::Function& v = find(0, 1, 0);
    assert(v.Display() && v.bars == 2 && !v.bar[0].sized && !v.bar[0].usable && v.bar[0].base == 0x80000000);
    assert(!c.fns[SimConfig::Key(0, 1, 0)].probed && "a display controller was probed");
    const pci::Function& b = find(0, 3, 0);
    assert(b.vendor == 0x1AF4 && b.device == 0x1042 && b.bars == 3);
    assert(b.bar[0].kind == pci::BarKind::Io && b.bar[0].size == 64 && b.bar[0].base == 0xC040 && b.bar[0].usable);
    assert(b.bar[1].kind == pci::BarKind::Mem32 && b.bar[1].size == 4096 && b.bar[1].usable);
    assert(b.bar[2].kind == pci::BarKind::Mem64 && b.bar[2].index == 4 && b.bar[2].base == 0x380000000000ull &&
           b.bar[2].size == 16384 && b.bar[2].prefetchable && b.bar[2].usable);
    assert(std::string(pci::BarName(b.bar[2])) == "mem64 above 4 GiB");
    const SimFn& sb = c.fns[SimConfig::Key(0, 3, 0)];
    assert(sb.probed && !sb.probed_with_decode && sb.command == 0x7 && "decoding off while probing, restored after");
    assert(sb.regs[4] == (0x00000000u | 0xC) && sb.regs[5] == 0x3800 && "BARs written back");
    assert(find(0, 0x1F, 2).bar[0].index == 5 && find(0, 0x1F, 2).bar[0].usable);
    assert(find(0, 4, 0).Bridge() && find(0, 4, 0).bars == 1);
    assert(find(1, 0, 0).bars == 1 && !find(1, 0, 0).bar[0].usable);            // misaligned
    assert(find(2, 0, 0).bars == 1 && find(2, 0, 0).bar[0].kind == pci::BarKind::Invalid);
    assert(bus.invalid_bars == 1);
    for (U32 i = 0; i < bus.count; ++i) assert(!(bus.f[i].bus == 0 && bus.f[i].slot == 0x1E));
    // the capability list loops: bounded, and found when present
    assert(pci::FindCapability(c, b, 0x09) == 0x40 && pci::FindCapability(c, b, 0x05) == 0x50);
    assert(pci::FindCapability(c, b, 0x11) == 0);
    assert(std::string(pci::ClassName(1, 6)) == "SATA storage" && std::string(pci::ClassName(6, 4)) == "PCI bridge");

    // sizes and the usable rule
    assert(pci::Size32(0xFFFFF000, false) == 4096 && pci::Size32(0, false) == 0 && pci::Size32(0xFFFFFFE1, true) == 32);
    assert(pci::Size64(0xFFFFC00C, 0xFFFFFFFF) == 16384 && pci::Size64(0x0000000C, 0xFFFFFFF0) == 0x1000000000ull);
    pci::Bar w;
    w.kind = pci::BarKind::Mem64; w.sized = true; w.base = ~0ull - 4095; w.size = 8192;
    assert(!pci::Usable(w));
    w.kind = pci::BarKind::Mem32; w.base = 0xFFFFF000; w.size = 8192;
    assert(!pci::Usable(w));
    w.size = 4096; assert(pci::Usable(w));
    w.size = 3000; assert(!pci::Usable(w));

    // many functions: the list's capacity
    SimConfig big;
    for (int s = 0; s < 32; ++s)
        for (int bn = 0; bn < 3; ++bn) big.Add(U8(bn), U8(s), 0, {0x00011234}, 2, 0);
    pci::Bus many;
    pci::Enumerate(big, many);
    assert(many.count == pci::kMaxFunctions && many.over == 96 - pci::kMaxFunctions);
    printf("pci: 64-bit BAR above 4 GiB, I/O, bridges, multifunction, display never probed, bad BARs: PASS\n");
}

// ---- DMA

struct Frames : dma::Source {
    std::vector<U64> free;
    std::set<U64> out;
    U64 Alloc() override {
        if (free.empty()) return 0;
        const U64 pa = free.back();
        free.pop_back();
        out.insert(pa);
        return pa;
    }
    void Free(U64 pa) override {
        assert(out.erase(pa) == 1);
        free.push_back(pa);
    }
};

void dma_masks() {
    assert(dma::Mask(32) == 0xFFFFFFFFull && dma::Mask(64) == ~0ull && dma::Bits(dma::Mask(44)) == 44);
    assert(dma::MaskOf(dma::Kind::VirtioModern) == ~0ull && dma::MaskOf(dma::Kind::VirtioLegacy) == dma::Mask(44));
    assert(dma::MaskOf(dma::Kind::Pci32) == 0xFFFFFFFFull && dma::MaskOf(dma::Kind::Isa) == 0xFFFFFF);
    assert(dma::Fits(0xFFFFF000, 4096, dma::Mask(32)) && !dma::Fits(0xFFFFF000, 4097, dma::Mask(32)));
    assert(!dma::Fits(~0ull - 10, 4096, ~0ull) && !dma::Fits(0, 0, ~0ull));

    Frames f;
    // high frames first: what a pool above 4 GiB would hand out
    for (U64 i = 0; i < 8; ++i) f.free.push_back(0x10000000ull + i * 4096);         // low
    for (U64 i = 0; i < 8; ++i) f.free.push_back(0x200000000ull + i * 4096);        // above 4 GiB
    dma::Pool narrow(f, dma::Mask(32)), wide(f, dma::Mask(64));
    const U64 w = wide.Page();
    assert(w >= 0x200000000ull && wide.Refused() == 0);
    std::vector<U64> got;
    for (int i = 0; i < 8; ++i) {
        const U64 pa = narrow.Page();
        assert(pa && dma::Fits(pa, 4096, dma::Mask(32)));
        got.push_back(pa);
    }
    assert(narrow.Page() == 0 && "no frame within the mask left: refused, not truncated");
    assert(narrow.Refused() >= 7 && narrow.Pages() == 8);
    assert(f.out.size() == 9 && "frames beyond the mask went back");
    for (U64 pa : got) narrow.Free(pa);
    wide.Free(w);
    assert(f.out.empty() && f.free.size() == 16 && narrow.Pages() == 0);
    printf("dma: every page within its device's mask, the rest given back, refusal when none fits: PASS\n");
}

// ---- PS/2

std::string Type(ps2::Keyboard& k, std::vector<U8> bytes) {
    std::string s;
    for (U8 b : bytes) {
        const ps2::Key key = k.Feed(b);
        if (key.valid && key.pressed && key.ch) s += key.ch;
    }
    return s;
}

void ps2_streams() {
    ps2::Keyboard k;
    // h e l l o, presses and releases
    assert(Type(k, {0x23, 0xA3, 0x12, 0x92, 0x26, 0xA6, 0x26, 0xA6, 0x18, 0x98}) == "hello");
    // Shift: H I !, then Shift released (0xAA), i
    assert(Type(k, {0x2A, 0x23, 0xA3, 0x17, 0x97, 0x02, 0x82, 0xAA, 0x17}) == "HI!i");
    // Caps Lock: letters capital, digits not; Shift with Caps: small
    assert(Type(k, {0x3A, 0xBA, 0x1E, 0x02, 0x2A, 0x1E, 0xAA, 0x3A, 0xBA, 0x1E}) == "A1aa");
    // E0: keypad Enter and /, arrows give nothing; fake shifts ignored
    assert(Type(k, {0xE0, 0x1C, 0xE0, 0x9C, 0xE0, 0x35, 0xE0, 0x48, 0xE0, 0x2A, 0x1E}) == "\n/a");
    // controller answers are not keys; Pause is swallowed whole
    assert(Type(k, {0xFA, 0xFE, 0xEE, 0x1E, 0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5, 0x30}) == "ab");
    // Ctrl+C, Enter, Backspace, space
    assert(Type(k, {0x1D, 0x2E, 0x9D, 0x1C, 0x0E, 0x39}) == std::string("\x03\n\b ", 4));
    for (U8 c = 0; c < 0x80; ++c) (void)ps2::UsChar(c, true);

    ps2::Mouse m;
    ps2::Move mv = m.Feed(0x08);
    assert(!mv.valid);
    m.Feed(5);
    mv = m.Feed(3);
    assert(mv.valid && mv.dx == 5 && mv.dy == -3 && mv.buttons == 0);
    m.Feed(0x08 | 0x10 | 0x20 | 0x01);   // negative x and y, left button
    m.Feed(0xFB);
    mv = m.Feed(0xFE);
    assert(mv.valid && mv.dx == -5 && mv.dy == 2 && mv.buttons == 1);
    // a stray byte without bit 3 starts no packet
    assert(!m.Feed(0x00).valid && m.Resyncs() == 1);
    m.Feed(0x08); m.Feed(1);
    assert(m.Feed(1).valid);
    // overflow: dropped
    m.Feed(0x48); m.Feed(0xFF);
    assert(!m.Feed(0xFF).valid && m.Dropped() == 1);
    // any stream: never more than one move per three bytes
    std::mt19937 rng(388);
    ps2::Mouse r;
    U32 moves = 0;
    for (int i = 0; i < 300000; ++i) {
        const ps2::Move x = r.Feed(U8(rng()));
        if (x.valid) {
            ++moves;
            assert(x.dx >= -256 && x.dx <= 255 && x.dy >= -255 && x.dy <= 256 && x.buttons < 8);
        }
    }
    assert(moves <= 100000);
    ps2::Keyboard rk;
    for (int i = 0; i < 300000; ++i) (void)rk.Feed(U8(rng()));
    assert(ps2::Clamp(-5, 0, 9) == 0 && ps2::Clamp(12, 0, 9) == 9 && ps2::Clamp(4, 0, 9) == 4);
    printf("ps2: set-1 keys with Shift/Caps/Ctrl/E0/Pause, mouse packets with signs, resync and overflow: PASS\n");
}

// ---- virtio-blk and the test disk

std::vector<U8> TestSector0(U32 pattern, U32 writable, U32 scratch, U32 version = 1) {
    std::vector<U8> s(512, 0);
    memcpy(s.data(), blk::kMagic, 16);
    auto put = [&](int at, U32 v) { for (int i = 0; i < 4; ++i) s[at + i] = U8(v >> (8 * i)); };
    put(16, version); put(20, pattern); put(24, writable); put(28, scratch);
    U32 sum = 0;
    for (int i = 0; i < 32; ++i) sum += s[i];
    put(32, sum);
    return s;
}

void blk_rules() {
    U8 cfg[24] = {};
    cfg[0] = 0x00; cfg[1] = 0x08;            // 2048 sectors
    cfg[20] = 0x00; cfg[21] = 0x10;          // 4096
    blk::Geometry g = blk::ParseConfig(cfg, blk::kFeatureBlkSize);
    assert(g.sectors == 2048 && g.block == 4096 && !g.read_only);
    g = blk::ParseConfig(cfg, blk::kFeatureRo);
    assert(g.block == 512 && g.read_only);
    cfg[20] = 0x01;                          // 4097: not a power of two
    assert(blk::ParseConfig(cfg, blk::kFeatureBlkSize).block == 512);
    g.read_only = false;
    assert(blk::InRange(g, 0, 1) && blk::InRange(g, 2047, 1) && !blk::InRange(g, 2047, 2) && !blk::InRange(g, 2048, 1));
    assert(!blk::InRange(g, 0, 0) && !blk::InRange(g, 0, 9) && !blk::InRange(g, ~0ull, 1));

    std::vector<U8> s = TestSector0(63, 1, 100);
    blk::TestDisk t = blk::ParseTestDisk(s.data(), 2048);
    assert(t.valid && t.pattern == 63 && t.writable && t.scratch == 100);
    assert(blk::MayWrite(t, g, 100, 1));
    for (U64 sec : {U64(0), U64(1), U64(63), U64(99), U64(101), U64(2047)}) assert(!blk::MayWrite(t, g, sec, 1));
    assert(!blk::MayWrite(t, g, 100, 2));
    blk::Geometry ro = g;
    ro.read_only = true;
    assert(!blk::MayWrite(t, ro, 100, 1));
    // not writable, or not a test disk at all: nothing
    t = blk::ParseTestDisk(TestSector0(63, 0, 0).data(), 2048);
    assert(t.valid && !t.writable && !blk::MayWrite(t, g, 100, 1) && !blk::MayWrite(t, g, 0, 1));
    std::vector<U8> zero(512, 0);
    t = blk::ParseTestDisk(zero.data(), 2048);
    assert(!t.valid && !blk::MayWrite(t, g, 0, 1));
    // every header byte changed: refused (or still the same header)
    std::vector<U8> good = TestSector0(63, 1, 100);
    for (int i = 0; i < 36; ++i)
        for (int v = 0; v < 256; ++v) {
            std::vector<U8> m = good;
            if (m[i] == v) continue;
            m[i] = U8(v);
            const blk::TestDisk x = blk::ParseTestDisk(m.data(), 2048);
            assert(!x.valid);
        }
    // a scratch over the pattern, sector 0, or past the disk; a pattern past it
    assert(!blk::ParseTestDisk(TestSector0(63, 1, 10).data(), 2048).valid);
    assert(!blk::ParseTestDisk(TestSector0(63, 1, 0).data(), 2048).valid);
    assert(!blk::ParseTestDisk(TestSector0(63, 1, 2048).data(), 2048).valid);
    assert(!blk::ParseTestDisk(TestSector0(3000, 0, 0).data(), 4000).valid);
    assert(!blk::ParseTestDisk(TestSector0(63, 0, 0).data(), 63).valid);
    assert(!blk::ParseTestDisk(TestSector0(63, 2, 100).data(), 2048).valid);
    assert(!blk::ParseTestDisk(TestSector0(63, 1, 100, 2).data(), 2048).valid);
    assert(blk::PatternByte(1, 0) == U8(31 + 0x5A) && blk::PatternByte(2, 3) == U8(62 + 21 + 0x5A));
    printf("blk: configuration, ranges, the test disk header and its one writable sector: PASS\n");
}

// ---- the desktop

struct Screen {
    int w, h;
    std::vector<U32> px;
    gx::Canvas c;
    Screen(int w_, int h_, int stride) : w(w_), h(h_), px(size_t(stride) * h_, 0xDEADBEEF) {
        c.px = px.data(); c.stride = U32(stride); c.w = w_; c.h = h_;
    }
    U32 Count(gx::Rect r, U32 color) const {
        U32 n = 0;
        for (int y = r.y; y < r.y + r.h; ++y)
            for (int x = r.x; x < r.x + r.w; ++x)
                if (c.Get(x, y) == color) ++n;
        return n;
    }
};

void desktop() {
    Screen s(1280, 800, 1280 + 32);   // a pitch wider than the screen
    static gx::Desktop d;
    d.Init(s.w, s.h, "Terminal");
    d.AddLine("KOs x86-64 desktop");
    d.DrawAll(s.c);
    // nothing outside the visible width written; everything inside written
    for (int y = 0; y < s.h; ++y) {
        for (int x = s.w; x < s.w + 32; ++x) assert(s.px[size_t(y) * (s.w + 32) + x] == 0xDEADBEEF);
        for (int x = 0; x < s.w; ++x) assert(s.c.Get(x, y) != 0xDEADBEEF);
    }
    const gx::Rect win = d.Window();
    assert(win.x > 0 && win.y > gx::Desktop::kBarH && win.x + win.w < s.w && win.y + win.h < s.h);
    assert(s.c.Get(s.w - 1, 5) == gx::color::kBar && s.c.Get(2, gx::Desktop::kBarH + 2) != gx::color::kBar);
    assert(s.c.Get(2, s.h - 1) == gx::color::kBackBottom);
    assert(s.c.Get(win.x + win.w - 3, win.y + 2) == gx::color::kTitleActive);
    assert(s.Count(gx::Rect{win.x, win.y, win.w, gx::Desktop::kTitleH}, gx::color::kTitleText) > 100);
    assert(s.Count(d.Body(), gx::color::kText) > 200);
    // the pointer, centred, white with a black edge
    assert(d.X() == 640 && d.Y() == 400);
    assert(s.c.Get(641, 402) == gx::color::kPointer && s.c.Get(640, 400) == gx::color::kPointerEdge);

    // typing: the input row changes, Enter hands the line over and empties it
    const gx::Rect in = d.InputRow();
    const U32 before = s.Count(in, gx::color::kInput);
    char line[gx::Desktop::kCols];
    for (char c : std::string("hello")) assert(!d.Key(c, line));
    d.Refresh(s.c);
    const U32 typed = s.Count(in, gx::color::kInput);
    assert(typed > before + 50 && std::string(d.Input()) == "hello");
    assert(!d.Key('\b', line) && std::string(d.Input()) == "hell");
    assert(d.Key('\n', line) && std::string(line) == "hell" && std::string(d.Input()).empty());
    d.Refresh(s.c);
    assert(s.Count(in, gx::color::kInput) < typed);
    // an input line never longer than the row
    for (int i = 0; i < 300; ++i) d.Key('x', line);
    assert(strlen(d.Input()) + 3 == d.Cols());
    d.Key('\n', line);
    // more lines than rows: the newest shown
    for (int i = 0; i < 100; ++i) d.AddLine("line");
    d.Refresh(s.c);

    // the pointer: save-under restores exactly what was there
    std::vector<U32> snap = s.px;
    d.MoveBy(s.c, 100, 50);
    assert(d.X() == 740 && d.Y() == 450);
    d.MoveBy(s.c, -100, -50);
    assert(s.px == snap && "the pointer left a trace");
    d.MoveBy(s.c, -5000, -5000);
    assert(d.X() == 0 && d.Y() == 0);
    d.MoveBy(s.c, 5000, 5000);
    assert(d.X() == s.w - 1 && d.Y() == s.h - 1);
    // a click outside the window: inactive title; inside: active again
    d.MoveBy(s.c, -(s.w - 1) + 5, -(s.h - 1) + 40);
    assert(d.Click(s.c) && !d.Active());
    assert(s.c.Get(win.x + win.w - 3, win.y + 2) == gx::color::kTitleInactive);
    assert(!d.Click(s.c));
    d.MoveBy(s.c, win.x + 20 - d.X(), win.y + 60 - d.Y());
    assert(d.Click(s.c) && d.Active() && s.c.Get(win.x + win.w - 3, win.y + 2) == gx::color::kTitleActive);
    // a small screen: still inside
    Screen small(640, 480, 640);
    static gx::Desktop e;
    e.Init(640, 480, "Terminal");
    e.DrawAll(small.c);
    assert(e.Rows() >= 4 && e.Cols() >= 20 && e.Window().x + e.Window().w <= 640);
    printf("desktop: drawn within the pitch, window, text, typing, Enter, pointer save-under, clamping, focus: PASS\n");
}

int main() {
    pci_enumeration();
    dma_masks();
    ps2_streams();
    blk_rules();
    desktop();
    printf("x86-64 base drivers: all tests passed\n");
    return 0;
}
