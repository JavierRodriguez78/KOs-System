// Host tests of the x86-64 base drivers (#388): PCI enumeration on a
// simulated configuration space (32/64-bit BARs, above 4 GiB, I/O, bridges,
// multifunction, display controllers never probed, decoding off while
// probing, bad BARs), DMA pages within each device's mask, PS/2 keyboard and
// mouse streams, virtio-blk configuration and the test disk's write rule,
// and the desktop drawn into a pixel buffer.
#include <drivers/x64/blk64.hpp>
#include <drivers/x64/dma64.hpp>
#include <drivers/x64/gpt64.hpp>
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
namespace gpt = kos::x64drv::gpt;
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
    // #389: the codes application windows get (kos/gfx.h), and the modifiers
    {
        ps2::Keyboard k;
        auto code = [&](std::initializer_list<int> bytes) {
            ps2::Key last;
            for (int b : bytes) last = k.Feed(U8(b));
            return ps2::GfxKey(last);
        };
        assert(code({0x1E}) == 'a' && code({0x9E}) == 'a' && "a key up keeps its code");
        assert(code({0x2A}) == 0x110 && k.Mods() == 1);
        assert(code({0x1E}) == 'a' && "shifted: still the key's unshifted character");
        assert(code({0xAA}) == 0x110 && k.Mods() == 0);
        assert(code({0x02}) == '1' && code({0x0C}) == '-' && code({0x39}) == 0x20);
        assert(code({0x01}) == 0x1B && code({0x1C}) == 0x0D && code({0x0E}) == 0x08 && code({0x0F}) == 0x09);
        assert(code({0xE0, 0x48}) == 0x100 && code({0xE0, 0x50}) == 0x101 && code({0xE0, 0x4B}) == 0x102 &&
               code({0xE0, 0x4D}) == 0x103 && code({0xE0, 0x53}) == 0x109 && code({0xE0, 0x1C}) == 0x0D);
        assert(code({0x3B}) == 0x120 && code({0x44}) == 0x129 && code({0x57}) == 0x12A && code({0x58}) == 0x12B);
        assert(code({0x1D}) == 0x111 && k.Mods() == 2 && code({0x38}) == 0x112 && k.Mods() == 6);
        assert(code({0x9D}) == 0x111 && code({0xB8}) == 0x112 && k.Mods() == 0);
        assert(code({0x3A}) == 0 && "Caps Lock: no code of its own");
    }
    printf("ps2: set-1 keys with Shift/Caps/Ctrl/E0/Pause, mouse packets with signs, resync and overflow, "
           "gfx key codes and modifiers: PASS\n");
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

// ---- GPT and the KOs data partition

struct GptDisk {
    std::vector<U8> d;
    U64 sectors;
    explicit GptDisk(U64 n) : d(n * 512, 0), sectors(n) {}
    U8* S(U64 lba) { return d.data() + lba * 512; }
    static void Put32(U8* p, U32 v) { for (int i = 0; i < 4; ++i) p[i] = U8(v >> (8 * i)); }
    static void Put64(U8* p, U64 v) { for (int i = 0; i < 8; ++i) p[i] = U8(v >> (8 * i)); }
    void Entry(U32 i, const U8* type, U64 first, U64 last, const char* name) {
        U8* e = S(2) + i * 128;
        memcpy(e, type, 16);
        e[16] = U8(i + 1);
        Put64(e + 32, first);
        Put64(e + 40, last);
        for (U32 k = 0; name[k]; ++k) e[56 + 2 * k] = U8(name[k]);
    }
    void Seal(U32 entries = 128) {
        U8* h = S(1);
        memcpy(h, "EFI PART", 8);
        Put32(h + 8, 0x00010000);
        Put32(h + 12, 92);
        Put32(h + 16, 0);
        Put64(h + 24, 1);
        Put64(h + 32, sectors - 1);
        Put64(h + 40, 34);
        Put64(h + 48, sectors - 34);
        Put64(h + 72, 2);
        Put32(h + 80, entries);
        Put32(h + 84, 128);
        Put32(h + 88, gpt::Crc32(S(2), U64(entries) * 128));
        Put32(h + 16, gpt::Crc32(h, 92));
    }
    gpt::Error Find(gpt::Partition& p, const U8* type = gpt::kDataType, const char* name = gpt::kDataName) {
        gpt::Header h;
        const gpt::Error e = gpt::ParseHeader(S(1), sectors, h);
        if (e != gpt::Error::Ok) return e;
        return gpt::FindPartition(h, S(h.array_lba), type, name, p);
    }
};

void gpt_rules() {
    assert(gpt::Crc32(reinterpret_cast<const U8*>("123456789"), 9) == 0xCBF43926u);
    GptDisk g(8192);
    g.Entry(0, gpt::kEspType, 2048, 4095, "EFI system partition");
    g.Entry(1, gpt::kDataType, 4096, 8000, "KOS64DATA");
    g.Seal();
    gpt::Partition p;
    assert(g.Find(p) == gpt::Error::Ok && p.found && p.index == 1 && p.first == 4096 && p.last == 8000);
    assert(gpt::Inside(p, 4096, 1) && gpt::Inside(p, 8000, 1) && gpt::Inside(p, 7993, 8));
    assert(!gpt::Inside(p, 4095, 1) && !gpt::Inside(p, 8001, 1) && !gpt::Inside(p, 7999, 8) && !gpt::Inside(p, 0, 1));
    assert(!gpt::Inside(p, 5000, 0) && !gpt::Inside(p, ~0ull, 2));
    gpt::Partition esp;
    assert(g.Find(esp, gpt::kEspType, nullptr) == gpt::Error::Ok && esp.found && esp.first == 2048);
    // every header byte the CRC covers, changed: never a data partition
    for (int i = 0; i < 92; ++i) {
        GptDisk m = g;
        m.S(1)[i] ^= 0x41;
        gpt::Partition q;
        const gpt::Error e = m.Find(q);
        assert(e != gpt::Error::Ok || !q.found || (q.first == 4096 && q.last == 8000));
        if (i >= 16 && i < 20) assert(e == gpt::Error::HeaderCrc);
    }
    // the array changed: its CRC
    { GptDisk m = g; m.S(2)[128 + 40] ^= 1; gpt::Partition q; assert(m.Find(q) == gpt::Error::ArrayCrc && !q.found); }
    // the name, the type, the range: each must match
    auto with = [](const U8* type, U64 first, U64 last, const char* name) {
        GptDisk m(8192);
        m.Entry(0, type, first, last, name);
        m.Seal();
        gpt::Partition q;
        assert(m.Find(q) == gpt::Error::Ok);
        return q.found;
    };
    assert(with(gpt::kDataType, 4096, 8000, "KOS64DATA"));
    assert(!with(gpt::kDataType, 4096, 8000, "KOS64DAT"));
    assert(!with(gpt::kDataType, 4096, 8000, "KOS64DATA2"));
    assert(!with(gpt::kEspType, 4096, 8000, "KOS64DATA"));
    assert(!with(gpt::kDataType, 20, 8000, "KOS64DATA"));          // before the usable area
    assert(!with(gpt::kDataType, 4096, 8190, "KOS64DATA"));        // past it
    assert(!with(gpt::kDataType, 5000, 4096, "KOS64DATA"));        // reversed
    // no GPT at all (an MBR disk, a blank one); a header claiming more disk than there is
    GptDisk blank(8192);
    assert(blank.Find(p) == gpt::Error::NoSignature);
    GptDisk small = g;
    small.sectors = 4000;
    assert(small.Find(p) == gpt::Error::BadArea);
    // random headers: never a partition outside the disk
    std::mt19937 rng(3890);
    for (int round = 0; round < 20000; ++round) {
        GptDisk m = g;
        for (int k = 0; k < 3; ++k) m.S(1)[rng() % 92] = U8(rng());
        if (rng() & 1) {
            U8* h = m.S(1);
            GptDisk::Put32(h + 16, 0);
            GptDisk::Put32(h + 16, gpt::Crc32(h, 92));           // a forged CRC: the bounds still hold
        }
        gpt::Partition q;
        if (m.Find(q) == gpt::Error::Ok && q.found) assert(q.last < m.sectors && q.first >= 2 && q.first <= q.last);
    }
    printf("gpt: header and array CRC32, KOs data partition by type, name and range, refusals: PASS\n");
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

// What was drawn step by step must be what one full redraw draws
// (both without the pointer); the screen itself is left alone
void SameAsRedraw(const Screen& s, const gx::Desktop& d, const char* when) {
    static gx::Desktop a, b;
    a = d;
    b = d;
    Screen inc(s.w, s.h, int(s.c.stride));
    inc.px = s.px;
    inc.c.px = inc.px.data();
    a.Hide(inc.c);
    Screen fresh(s.w, s.h, int(s.c.stride));
    b.Hide(fresh.c);
    b.DrawAll(fresh.c);
    b.Hide(fresh.c);
    for (int y = 0; y < s.h; ++y)
        for (int x = 0; x < s.w; ++x)
            if (inc.c.Get(x, y) != fresh.c.Get(x, y)) {
                printf("differs from a full redraw %s at (%d, %d): %06x vs %06x\n", when, x, y, inc.c.Get(x, y), fresh.c.Get(x, y));
                assert(false);
            }
}

std::string RowOf(const gx::Desktop& d, U32 r) {
    char t[gx::Desktop::kMaxCols + 1];
    d.RowText(r, t);
    std::string out(t);
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

void desktop() {
    Screen s(1280, 800, 1280 + 32);   // a pitch wider than the screen
    static gx::Desktop d;
    d.Init(s.w, s.h, "Terminal");
    d.DrawAll(s.c);
    for (int y = 0; y < s.h; ++y) {
        for (int x = s.w; x < s.w + 32; ++x) assert(s.px[size_t(y) * (s.w + 32) + x] == 0xDEADBEEF);
        for (int x = 0; x < s.w; ++x) assert(s.c.Get(x, y) != 0xDEADBEEF);
    }
    const gx::Rect win = d.Window();
    assert(win.x > 0 && win.y > gx::Desktop::kBarH && win.x + win.w < s.w && win.y + win.h < s.h);
    assert(s.c.Get(s.w - 1, 5) == gx::color::kBar && s.c.Get(2, s.h - 1) == gx::color::kBackBottom);
    assert(s.c.Get(win.x + win.w - 3, win.y + 2) == gx::color::kTitleActive);
    assert(d.X() == 640 && d.Y() == 400 && s.c.Get(641, 402) == gx::color::kPointer && s.c.Get(640, 400) == gx::color::kPointerEdge);
    assert(d.Cols() >= 40 && d.Rows() >= 12);

    // the terminal: output, wrapping, \b, scrolling
    d.Write(s.c, "hello\nworld", 11);
    assert(RowOf(d, 0) == "hello" && RowOf(d, 1) == "world" && d.CursorX() == 5 && d.CursorY() == 1);
    assert(s.Count(d.TerminalText(), gx::color::kText) > 200);
    d.Write(s.c, "\b\bLD\n", 5);
    assert(RowOf(d, 1) == "worLD");
    std::string longline(d.Cols() + 3, 'x');
    d.Write(s.c, longline.data(), U32(longline.size()));
    assert(RowOf(d, 2) == std::string(d.Cols(), 'x') && RowOf(d, 3) == "xxx");
    SameAsRedraw(s, d, "after output");
    for (U32 i = 0; i < d.Rows() + 5; ++i) d.Write(s.c, "line\n", 5);
    assert(RowOf(d, d.Rows() - 2) == "line" && d.CursorY() == d.Rows() - 1);
    d.Write(s.c, "\x01\x7f", 2);
    assert(RowOf(d, d.Rows() - 1) == "??");
    d.Write(s.c, "\n", 1);
    SameAsRedraw(s, d, "after scrolling");

    // the line: echo, Backspace, Ctrl+C, Enter, the queue
    char line[256];
    assert(d.TakeLine(line, sizeof line) == -1);
    for (char ch : std::string("lx")) assert(!d.Type(s.c, ch));
    assert(!d.Type(s.c, '\b') && !d.Type(s.c, 's'));
    assert(RowOf(d, d.CursorY()) == "ls");
    assert(d.Type(s.c, '\n') && d.TakeLine(line, sizeof line) == 2 && std::string(line) == "ls");
    assert(!d.Type(s.c, '\b') && "nothing to erase: the prompt is safe");
    d.Type(s.c, 'z');
    d.Type(s.c, 3);
    d.Type(s.c, '\n');
    assert(d.TakeLine(line, sizeof line) == 0 && "Ctrl+C dropped the line");
    for (int k = 0; k < 6; ++k) { d.Type(s.c, char('a' + k)); d.Type(s.c, '\n'); }
    int got = 0;
    while (d.TakeLine(line, sizeof line) >= 0) ++got;
    assert(got == int(gx::Desktop::kLines) && "at most kLines wait");
    for (int k = 0; k < 400; ++k) d.Type(s.c, 'q');
    d.Type(s.c, '\n');
    assert(d.TakeLine(line, sizeof line) == int(gx::Desktop::kLineMax) - 1);
    assert(d.TakeLine(line, 4) == -1);
    d.Type(s.c, 'a'); d.Type(s.c, 'b'); d.Type(s.c, 'c'); d.Type(s.c, '\n');
    assert(d.TakeLine(line, 3) == 2 && std::string(line) == "ab");
    SameAsRedraw(s, d, "after typing");

    // the pointer leaves no trace; clamped
    std::vector<U32> snap = s.px;
    d.MoveBy(s.c, 100, 50, 0);
    d.MoveBy(s.c, -100, -50, 0);
    assert(s.px == snap && "the pointer left a trace");
    d.MoveBy(s.c, -5000, -5000, 0);
    assert(d.X() == 0 && d.Y() == 0);
    d.MoveBy(s.c, 5000, 5000, 0);
    assert(d.X() == s.w - 1 && d.Y() == s.h - 1);

    // a click on the background: no focus, keys go nowhere; a click on the terminal: back
    d.MoveBy(s.c, 20 - d.X(), win.y + win.h + 40 - d.Y(), 0);
    d.Buttons(s.c, 1, 0);
    d.Buttons(s.c, 0, 0);
    assert(!d.TerminalActive() && !d.Focused() && s.c.Get(win.x + win.w - 3, win.y + 2) == gx::color::kTitleInactive);
    assert(!d.Key(s.c, 'x', 'x', true, 0, 0) && !d.Key(s.c, '\n', '\n', true, 0, 0) && d.TakeLine(line, sizeof line) == -1);
    SameAsRedraw(s, d, "after a click on the background");
    d.MoveBy(s.c, win.x + 100 - d.X(), win.y + 100 - d.Y(), 0);
    d.Buttons(s.c, 1, 0);
    d.Buttons(s.c, 0, 0);
    assert(d.TerminalActive() && s.c.Get(win.x + win.w - 3, win.y + 2) == gx::color::kTitleActive);
    assert(d.Clicks() == 2);

    // application windows
    static U32 buf1[300 * 200], buf2[200 * 100], buf3[64 * 64];
    assert(d.Open(s.c, 7, 0, 10, "x", buf1, 0) == gx::err::kInvalid);
    assert(d.Open(s.c, 7, 2000, 10, "x", buf1, 0) == gx::err::kInvalid);
    assert(d.Open(s.c, 0, 10, 10, "x", buf1, 0) == gx::err::kInvalid);
    const int h1 = d.Open(s.c, 7, 300, 200, "Paint", buf1, 1);
    assert(h1 > 0 && d.Top() == 1 && !d.TerminalActive());
    const gx::Rect cl1 = d.AppClient(7, U32(h1));
    assert(cl1.w == 300 && cl1.h == 200 && s.c.Get(cl1.x + 5, cl1.y + 5) == 0);
    gx::Event e;
    assert(d.NextEvent(7, U32(h1), e) == 1 && e.type == gx::ev::kFocusIn && e.window == U32(h1));
    assert(d.NextEvent(7, U32(h1), e) == 0);
    assert(d.NextEvent(8, U32(h1), e) == gx::err::kHandle && "another process's window");
    assert(!d.Find(8, U32(h1)) && d.Presented(s.c, 8, U32(h1)) == gx::err::kHandle);
    for (U32 i = 0; i < 300 * 200; ++i) buf1[i] = 0x00FF8800 | 0xFF000000u;
    assert(d.Presented(s.c, 7, U32(h1)) == 0);
    assert(s.c.Get(cl1.x + 150, cl1.y + 100) == 0x00FF8800 && "top byte ignored");
    SameAsRedraw(s, d, "after a present");
    // keys go to the top window as events; the terminal's line is untouched
    assert(!d.Key(s.c, 'a', 'a', true, 0, 5) && !d.Key(s.c, 'a', 0, false, 0, 6));
    assert(d.NextEvent(7, 0, e) == 1 && e.type == gx::ev::kKeyDown && e.key == 'a' && e.text == 'a' && e.time_ms == 5);
    assert(d.NextEvent(7, 0, e) == 1 && e.type == gx::ev::kKeyUp && e.text == 0);
    assert(d.TakeLine(line, sizeof line) == -1);
    // the mouse: a press in the client area, moves merged, release, capture
    d.MoveBy(s.c, cl1.x + 10 - d.X(), cl1.y + 20 - d.Y(), 7);
    d.Buttons(s.c, 1, 8);
    d.MoveBy(s.c, 3, 0, 9);
    d.MoveBy(s.c, 3, 0, 10);
    d.MoveBy(s.c, -1000, 0, 11);                   // held outside: still this window's
    d.Buttons(s.c, 0, 12);
    std::vector<gx::Event> evs;
    while (d.NextEvent(7, U32(h1), e) == 1) evs.push_back(e);
    assert(evs.size() >= 3);
    size_t k0 = 0;
    while (k0 < evs.size() && evs[k0].type == gx::ev::kMouseMove) ++k0;   // the approach
    assert(evs[k0].type == gx::ev::kMouseDown && evs[k0].key == 10 && evs[k0].text == 20 && evs[k0].flags == 1);
    assert(evs[k0 + 1].type == gx::ev::kMouseMove && evs.back().type == gx::ev::kMouseUp);
    assert(evs.size() - k0 == 3 && "the moves were merged");
    assert(int32_t(evs.back().key) < 0 && "released outside: negative x");
    // a second window, overlapping: on top; then the terminal raised by a click
    const int h2 = d.Open(s.c, 9, 200, 100, "Other", buf2, 20);
    assert(h2 > 0 && h2 != h1 && d.Top() == 2);
    assert(d.NextEvent(7, U32(h1), e) == 1 && e.type == gx::ev::kFocusOut);
    for (U32 i = 0; i < 200 * 100; ++i) buf2[i] = 0x000088FF;
    d.Presented(s.c, 9, U32(h2));
    for (U32 i = 0; i < 300 * 200; ++i) buf1[i] = 0x0000FF00;
    d.Presented(s.c, 7, U32(h1));                  // covered: redrawn under the other
    SameAsRedraw(s, d, "after a covered present");
    const gx::Rect f2 = d.AppFrame(9, U32(h2));
    assert(cl1.Overlaps(f2) && s.c.Get(d.AppClient(9, U32(h2)).x + 5, d.AppClient(9, U32(h2)).y + 5) == 0x000088FF);
    d.Write(s.c, "under\n", 6);                    // the terminal below both
    SameAsRedraw(s, d, "after output under windows");
    d.MoveBy(s.c, win.x + win.w - 20 - d.X(), win.y + win.h - 20 - d.Y(), 21);
    d.Buttons(s.c, 1, 22);
    d.Buttons(s.c, 0, 23);
    assert(d.TerminalActive() && s.c.Get(win.x + win.w - 3, win.y + 2) == gx::color::kTitleActive);
    assert(d.Key(s.c, 'k', 'k', true, 0, 24) == false && d.Type(s.c, '\n') && d.TakeLine(line, sizeof line) == 1);
    SameAsRedraw(s, d, "after raising the terminal");
    // the close box: a CLOSE event, the window stays until closed
    const gx::Rect box = d.AppCloseBox(7, U32(h1));
    d.MoveBy(s.c, box.x + 5 - d.X(), box.y + 5 - d.Y(), 30);
    d.Buttons(s.c, 1, 31);
    d.Buttons(s.c, 0, 32);
    bool closing = false;
    while (d.NextEvent(7, U32(h1), e) == 1) closing |= e.type == gx::ev::kClose;
    assert(closing && d.Top() == 1);
    assert(d.Close(s.c, 8, U32(h1)) == nullptr && "not its owner");
    assert(d.Close(s.c, 7, U32(h1)) == buf1 && !d.Find(7, U32(h1)));
    assert(d.NextEvent(7, U32(h1), e) == gx::err::kHandle && d.Presented(s.c, 7, U32(h1)) == gx::err::kHandle);
    SameAsRedraw(s, d, "after a close");
    // limits, and every window of an owner closed when it ends
    const int a1 = d.Open(s.c, 11, 64, 64, "a", buf3, 40);
    const int a2 = d.Open(s.c, 11, 64, 64, "b", buf3, 41);
    const int a3 = d.Open(s.c, 11, 64, 64, "c", buf3, 42);
    assert(a1 > 0 && a2 > 0 && a3 > 0 && d.OpenWindows() == 4);
    assert(d.Open(s.c, 12, 64, 64, "d", buf3, 43) == gx::err::kLimit);
    U32* freed[4];
    assert(d.CloseAll(s.c, 11, freed, 4) == 3 && d.OpenWindows() == 1);
    assert(d.CloseAll(s.c, 9, freed, 4) == 1 && freed[0] == buf2 && d.OpenWindows() == 0);
    assert(d.TerminalActive());
    SameAsRedraw(s, d, "after closing all");
    // a click on the background with an application window on top: it loses the focus, keys go nowhere
    {
        const int hf = d.Open(s.c, 21, 64, 64, "focus", buf3, 60);
        while (d.NextEvent(21, U32(hf), e) == 1) {}
        const gx::Rect fr = d.AppFrame(21, U32(hf));
        d.MoveBy(s.c, s.w - 5 - d.X(), s.h - 5 - d.Y(), 61);
        d.Buttons(s.c, 1, 62);
        d.Buttons(s.c, 0, 63);
        assert(d.NextEvent(21, U32(hf), e) == 1 && e.type == gx::ev::kFocusOut);
        assert(s.c.Get(fr.x + 5, fr.y + 2) == gx::color::kTitleInactive);
        d.Key(s.c, 'x', 'x', true, 0, 64);
        assert(d.NextEvent(21, U32(hf), e) == 0 && "no keys without the focus");
        d.MoveBy(s.c, fr.x + 10 - d.X(), fr.y + 40 - d.Y(), 65);
        d.Buttons(s.c, 1, 66);
        d.Buttons(s.c, 0, 67);
        bool in = false;
        while (d.NextEvent(21, U32(hf), e) == 1) in |= e.type == gx::ev::kFocusIn;
        assert(in && s.c.Get(fr.x + 5, fr.y + 2) == gx::color::kTitleActive);
        SameAsRedraw(s, d, "after the focus came back");
        d.CloseAll(s.c, 21, freed, 4);
    }
    // a full queue: key downs counted, an OVERFLOW event first
    const int q = d.Open(s.c, 13, 64, 64, "q", buf3, 50);
    for (int k = 0; k < 100; ++k) d.Key(s.c, 'x', 'x', true, 0, 51);
    U32 downs = 0;
    while (d.NextEvent(13, U32(q), e) == 1) downs += e.type == gx::ev::kKeyDown;
    d.Key(s.c, 'x', 'x', true, 0, 52);           // the next push reports what was dropped
    assert(d.NextEvent(13, U32(q), e) == 1 && e.type == gx::ev::kOverflow && downs + e.count == 100);
    assert(d.NextEvent(13, U32(q), e) == 1 && e.type == gx::ev::kKeyDown);
    d.CloseAll(s.c, 13, freed, 4);

    // a small screen: everything inside
    Screen small(640, 480, 640);
    static gx::Desktop sm;
    sm.Init(640, 480, "Terminal");
    sm.DrawAll(small.c);
    assert(sm.Rows() >= 8 && sm.Cols() >= 20 && sm.Window().x + sm.Window().w <= 640);
    static U32 big[1024 * 720];
    const int hb = sm.Open(small.c, 1, 1024, 720, "big", big, 0);
    assert(hb > 0 && sm.AppFrame(1, U32(hb)).x == 0);
    SameAsRedraw(small, sm, "a window larger than the screen");
    printf("desktop: terminal (output, scroll, line editing, queue), app windows (present, events, stacking, close box, "
           "limits), pointer save-under, every step equal to a full redraw: PASS\n");
}

int main() {
    pci_enumeration();
    dma_masks();
    ps2_streams();
    blk_rules();
    gpt_rules();
    desktop();
    printf("x86-64 base drivers: all tests passed\n");
    return 0;
}
