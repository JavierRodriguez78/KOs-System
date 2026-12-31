// Host tests of the x86-64 ELF64 checks (#386): a valid file and its plan,
// every reason a file is refused (ELF32 by name, PIE, interpreter, dynamic,
// TLS, executable stack, header sizes and counts, truncation, ranges,
// overlaps, W+X, the image limit, the entry point), truncation at every
// length, and random corruption that must never be accepted in a form that
// breaks the plan's rules.
//
// usage: elf64_test [FILE.elf...]   the built programs (kernel/cmake/x86_64):
//        *i386* must be refused as ELF32, every other one accepted, and each
//        survives truncation at every length and every byte of its headers
//        changed.
#include <process/elf64.hpp>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace e = kos::elf64;
using E = e::Error;
using U64 = kos::common::uint64_t;
using Bytes = std::vector<unsigned char>;

namespace {

void Put(Bytes& b, size_t at, U64 v, int n) {
    for (int i = 0; i < n; ++i, v >>= 8) b[at + i] = static_cast<unsigned char>(v);
}

struct Seg {
    U64 type = e::PT_LOAD, flags = e::PF_R, offset = 0, vaddr = 0, filesz = 0, memsz = 0;
};

// An ELF64 executable: the header, the program headers right after it, and
// the file padded to `size` (0: to the last segment's file bytes)
Bytes Make(const std::vector<Seg>& segs, U64 entry, U64 size = 0) {
    U64 need = e::kHeaderSize + segs.size() * e::kPhdrSize;
    for (const Seg& s : segs)
        if (s.type == e::PT_LOAD && s.offset + s.filesz > need) need = s.offset + s.filesz;
    Bytes b(size ? size : need, 0);
    b[0] = 0x7F; b[1] = 'E'; b[2] = 'L'; b[3] = 'F';
    b[4] = 2; b[5] = 1; b[6] = 1;
    Put(b, 16, e::ET_EXEC, 2);
    Put(b, 18, e::EM_X86_64, 2);
    Put(b, 20, 1, 4);
    Put(b, 24, entry, 8);
    Put(b, 32, e::kHeaderSize, 8);
    Put(b, 52, e::kHeaderSize, 2);
    Put(b, 54, e::kPhdrSize, 2);
    Put(b, 56, segs.size(), 2);
    for (size_t i = 0; i < segs.size(); ++i) {
        const size_t p = e::kHeaderSize + i * e::kPhdrSize;
        const Seg& s = segs[i];
        Put(b, p, s.type, 4);
        Put(b, p + 4, s.flags, 4);
        Put(b, p + 8, s.offset, 8);
        Put(b, p + 16, s.vaddr, 8);
        Put(b, p + 24, s.vaddr, 8);
        Put(b, p + 32, s.filesz, 8);
        Put(b, p + 40, s.memsz, 8);
        Put(b, p + 48, e::kPage, 8);
    }
    for (size_t i = e::kHeaderSize + segs.size() * e::kPhdrSize; i < b.size(); ++i)
        b[i] = static_cast<unsigned char>(i * 7);
    return b;
}

constexpr U64 kBase = 0x400000;

// What the SDK's linker script makes: text RX (headers included), rodata R,
// data RW with bss, and PT_GNU_STACK RW
std::vector<Seg> Typical() {
    return {
        {e::PT_LOAD, e::PF_R | e::PF_X, 0, kBase, 0x1234, 0x1234},
        {e::PT_LOAD, e::PF_R, 0x2000, kBase + 0x2000, 0x100, 0x100},
        {e::PT_LOAD, e::PF_R | e::PF_W, 0x3010, kBase + 0x3010, 0x20, 0x5000},
        {e::PT_GNU_STACK, e::PF_R | e::PF_W, 0, 0, 0, 0},
    };
}
constexpr U64 kEntry = kBase + 0x120;

E Check(const Bytes& b, e::Plan* out = nullptr) {
    e::Plan plan;
    const E r = e::Check(b.data(), b.size(), plan);
    if (out) *out = plan;
    return r;
}

// What an accepted plan must satisfy, whatever the file was
void Invariants(const e::Plan& p) {
    assert(p.count >= 1 && p.count <= e::kMaxSegments);
    U64 pages = 0;
    bool entry = false;
    for (unsigned i = 0; i < p.count; ++i) {
        const e::Segment& s = p.segment[i];
        assert(!(s.first & (e::kPage - 1)) && !(s.end & (e::kPage - 1)) && s.first < s.end);
        assert(s.first >= e::kWindowFirst && s.end <= e::kWindowEnd);
        assert(s.vaddr >= s.first && s.vaddr + s.filesz <= s.end);
        assert(!(s.write && s.exec));
        if (i) assert(p.segment[i - 1].end <= s.first);
        pages += (s.end - s.first) / e::kPage;
        if (s.exec && p.entry >= s.vaddr && p.entry < s.vaddr + s.filesz) entry = true;
    }
    assert(pages == p.pages && pages <= e::kMaxPages && entry);
}

void Valid() {
    e::Plan p;
    assert(Check(Make(Typical(), kEntry), &p) == E::Ok);
    Invariants(p);
    assert(p.entry == kEntry && p.count == 3 && p.pages == 2 + 1 + 6);
    assert(p.segment[0].first == kBase && p.segment[0].end == kBase + 0x2000 && p.segment[0].exec);
    assert(p.segment[1].first == kBase + 0x2000 && !p.segment[1].write && !p.segment[1].exec);
    assert(p.segment[2].first == kBase + 0x3000 && p.segment[2].end == kBase + 0x9000 && p.segment[2].write);
    assert(p.segment[2].vaddr == kBase + 0x3010 && p.segment[2].offset == 0x3010 && p.segment[2].filesz == 0x20);

    // out of order in the file: sorted in the plan
    auto segs = Typical();
    std::swap(segs[0], segs[2]);
    assert(Check(Make(segs, kEntry), &p) == E::Ok && p.segment[0].first == kBase && p.segment[2].write);
    // a longer file is fine; empty segments (memsz 0) and PT_NULL map nothing
    segs = Typical();
    segs.push_back({e::PT_LOAD, e::PF_R, 0, 0, 0, 0});
    segs.push_back({e::PT_NULL, e::PF_R, 0, 0, 0, 0});
    assert(Check(Make(segs, kEntry, 0x8000), &p) == E::Ok && p.count == 3);
    // a non-executable stack note is fine; no note at all too
    segs = Typical();
    segs.pop_back();
    assert(Check(Make(segs, kEntry)) == E::Ok);
    // the lowest and highest places in the window
    assert(Check(Make({{e::PT_LOAD, e::PF_R | e::PF_X, 0, e::kWindowFirst, 0x100, 0x100}}, e::kWindowFirst)) == E::Ok);
    assert(Check(Make({{e::PT_LOAD, e::PF_R | e::PF_X, 0, e::kWindowEnd - e::kPage, 0x100, e::kPage}},
                      e::kWindowEnd - e::kPage)) == E::Ok);
    // exactly the image limit
    assert(Check(Make({{e::PT_LOAD, e::PF_R | e::PF_X, 0, kBase, 0x100, e::kMaxPages * e::kPage}}, kBase)) == E::Ok);
    std::puts("elf64: a valid file and its plan (sorted, page-aligned, bss past the file bytes): PASS");
}

void Header() {
    const Bytes good = Make(Typical(), kEntry);
    Bytes b;
    e::Plan unused;
    assert(e::Check(nullptr, 100, unused) == E::TooSmall);
    assert(Check(Bytes{}) == E::TooSmall && Check(Bytes{0x7F, 'E', 'L'}) == E::TooSmall);
    assert(Check(Bytes{0x7F, 'E', 'L', 'F'}) == E::TooSmall);
    assert(Check(Bytes{0x7F, 'E', 'L', 'F', 2}) == E::TooSmall);
    assert(Check(Bytes{0x7F, 'E', 'L', 'F', 1}) == E::Elf32);              // ELF32 by name, even short
    assert(Check(Bytes(good.begin(), good.begin() + 63)) == E::TooSmall);
    b = good; b[0] = 0x7E; assert(Check(b) == E::BadMagic);
    b = good; b[3] = 'G'; assert(Check(b) == E::BadMagic);
    b = good; b[4] = 1; assert(Check(b) == E::Elf32);
    b = good; b[4] = 0; assert(Check(b) == E::BadClass);
    b = good; b[4] = 3; assert(Check(b) == E::BadClass);
    b = good; b[5] = 2; assert(Check(b) == E::NotLittleEndian);
    b = good; b[6] = 0; assert(Check(b) == E::BadVersion);
    b = good; Put(b, 20, 2, 4); assert(Check(b) == E::BadVersion);
    b = good; Put(b, 16, e::ET_DYN, 2); assert(Check(b) == E::Pie);
    b = good; Put(b, 16, 1, 2); assert(Check(b) == E::NotExecutable);     // ET_REL
    b = good; Put(b, 16, 4, 2); assert(Check(b) == E::NotExecutable);     // ET_CORE
    b = good; Put(b, 18, e::EM_386, 2); assert(Check(b) == E::NotX86_64);
    b = good; Put(b, 18, 183, 2); assert(Check(b) == E::NotX86_64);        // AArch64
    b = good; Put(b, 52, 52, 2); assert(Check(b) == E::BadHeaderSize);
    b = good; Put(b, 54, 32, 2); assert(Check(b) == E::BadHeaderSize);     // ELF32 entries
    b = good; Put(b, 56, e::kMaxHeaders + 1, 2); assert(Check(b) == E::TooManyHeaders);
    b = good; Put(b, 32, good.size(), 8); assert(Check(b) == E::HeadersOutOfFile);
    b = good; Put(b, 32, ~0ull - 8, 8); assert(Check(b) == E::HeadersOutOfFile);   // overflow
    b = good; Put(b, 32, ~0ull, 8); assert(Check(b) == E::HeadersOutOfFile);
    b = good; Put(b, 56, 0, 2); assert(Check(b) == E::NoSegments);
    std::puts("elf64: header refusals (ELF32 by name, PIE, class, endianness, machine, sizes, counts): PASS");
}

void Types() {
    auto with = [](Seg s) {
        auto segs = Typical();
        segs.insert(segs.begin() + 1, s);
        return Check(Make(segs, kEntry));
    };
    assert(with({e::PT_INTERP, e::PF_R, 0x2000, 0, 0x10, 0x10}) == E::Interpreter);
    assert(with({e::PT_DYNAMIC, e::PF_R | e::PF_W, 0x3010, 0, 0x10, 0x10}) == E::Dynamic);
    assert(with({e::PT_TLS, e::PF_R, 0x3010, 0, 0x10, 0x10}) == E::Unsupported);
    assert(with({e::PT_SHLIB, e::PF_R, 0, 0, 0, 0}) == E::Unsupported);
    assert(with({e::PT_GNU_STACK, e::PF_R | e::PF_W | e::PF_X, 0, 0, 0, 0}) == E::ExecutableStack);
    std::vector<Seg> nine;
    for (U64 i = 0; i < e::kMaxSegments + 1; ++i) nine.push_back({e::PT_LOAD, e::PF_R | e::PF_X, i * e::kPage, kBase + i * e::kPage, 16, 16});
    assert(Check(Make(nine, kBase)) == E::TooManySegments);
    nine.pop_back();
    assert(Check(Make(nine, kBase)) == E::Ok);
    assert(Check(Make({{e::PT_GNU_STACK, e::PF_R | e::PF_W, 0, 0, 0, 0}}, kBase)) == E::NoSegments);
    std::puts("elf64: interpreter, dynamic, TLS, executable stack, segment counts refused: PASS");
}

void Segments() {
    auto one = [](Seg s, U64 entry = kBase, U64 size = 0) { return Check(Make({s}, entry, size)); };
    const U64 rx = e::PF_R | e::PF_X;
    assert(one({e::PT_LOAD, rx, 0, kBase, 0x200, 0x100}) == E::FileOverMemory);
    assert(one({e::PT_LOAD, rx, 0, kBase, 0x2000, 0x2000}, kBase, 0x1000) == E::SegmentOutOfFile);
    assert(one({e::PT_LOAD, rx, 0x5000, kBase, 0x10, 0x10}, kBase, 0x1000) == E::SegmentOutOfFile);
    // offset + filesz overflows
    assert(Check([&] {
        Bytes b = Make({{e::PT_LOAD, rx, 0, kBase, 0x100, 0x100}}, kBase);
        Put(b, e::kHeaderSize + 8, ~0ull - 0x10, 8);
        return b;
    }()) == E::SegmentOutOfFile);
    assert(one({e::PT_LOAD, rx, 0x10, kBase, 0x100, 0x100}, kBase + 0x10, 0x1000) == E::Misaligned);
    // the window: page 0 and the low pages, the stack and its guard, the kernel half, overflows
    assert(one({e::PT_LOAD, rx, 0, 0, 0x100, 0x100}, 0) == E::OutOfWindow);
    assert(one({e::PT_LOAD, rx, 0, e::kWindowFirst - e::kPage, 0x100, 0x100}, e::kWindowFirst - e::kPage) == E::OutOfWindow);
    assert(one({e::PT_LOAD, rx, 0, e::kWindowEnd - e::kPage, 0x100, e::kPage + 1}, e::kWindowEnd - e::kPage) == E::OutOfWindow);
    assert(one({e::PT_LOAD, rx, 0, e::kWindowEnd, 0x100, 0x100}, e::kWindowEnd) == E::OutOfWindow);
    assert(one({e::PT_LOAD, rx, 0, KOS64_STACK_TOP - e::kPage, 0x100, 0x100}, KOS64_STACK_TOP - e::kPage) == E::OutOfWindow);
    assert(one({e::PT_LOAD, rx, 0, 0xFFFFFFFF80000000ull, 0x100, 0x100}, 0xFFFFFFFF80000000ull) == E::OutOfWindow);
    assert(one({e::PT_LOAD, rx, 0, 0x0000800000000000ull, 0x100, 0x100}, 0x0000800000000000ull) == E::OutOfWindow);
    assert(one({e::PT_LOAD, rx, 0, kBase, 0x100, ~0ull - kBase}) == E::OutOfWindow);
    assert(one({e::PT_LOAD, e::PF_R | e::PF_W | e::PF_X, 0, kBase, 0x100, 0x100}) == E::WriteExecute);
    assert(one({e::PT_LOAD, e::PF_W | e::PF_X, 0, kBase, 0x100, 0x100}) == E::WriteExecute);
    assert(one({e::PT_LOAD, rx, 0, kBase, 0x100, e::kMaxPages * e::kPage + 1}) == E::TooLarge);
    assert(one({e::PT_LOAD, rx, 0, kBase, 0x100, 0}) == E::FileOverMemory);
    assert(one({e::PT_LOAD, e::PF_W, 0, kBase, 0x100, 0x100}) == E::BadFlags);
    for (U64 align : {3ull, 0x800000ull}) {
        auto b = Make(Typical(), kEntry);
        Put(b, e::kHeaderSize + 48, align, 8);
        e::Plan p{};
        p.count = 1;
        assert(Check(b, &p) == E::Misaligned && !p.count && !p.entry);
    }
    std::puts("elf64: file over memory, out of the file, misaligned, out of the window, W+X, too large: PASS");
}

void Overlaps() {
    const U64 rx = e::PF_R | e::PF_X, rw = e::PF_R | e::PF_W;
    auto two = [&](U64 a, U64 an, U64 b, U64 bn) {
        return Check(Make({{e::PT_LOAD, rx, 0, a, 0x100, an}, {e::PT_LOAD, rw, 0x1000 + (b & 0xFFF), b, 0x10, bn}}, a));
    };
    assert(two(kBase, 0x100, kBase + 0x1000, 0x10) == E::Ok);              // next page: fine
    assert(two(kBase, 0x100, kBase, 0x10) == E::Overlap);                  // the same address
    assert(two(kBase, 0x100, kBase + 0x800, 0x10) == E::Overlap);          // the same page, disjoint bytes
    assert(two(kBase, 0x1001, kBase + 0x1800, 0x10) == E::Overlap);        // its last byte in the other's page
    assert(two(kBase, 0x3000, kBase + 0x1000, 0x10) == E::Overlap);        // inside
    assert(two(kBase + 0x2000, 0x100, kBase, 0x3000) == E::Overlap);       // around (the second first)
    assert(two(kBase + 0x2000, 0x100, kBase + 0x1000, 0x1001) == E::Overlap);   // before, into its page
    assert(two(kBase + 0x2000, 0x100, kBase + 0x1000, 0x1000) == E::Ok);   // before, touching
    // three, the overlap with a neighbour that is not the last inserted
    assert(Check(Make({{e::PT_LOAD, rx, 0, kBase, 0x100, 0x100},
                       {e::PT_LOAD, rw, 0x1000, kBase + 0x5000, 0x10, 0x10},
                       {e::PT_LOAD, e::PF_R, 0x2000, kBase + 0x4000, 0x10, 0x1001}}, kBase)) == E::Overlap);
    std::puts("elf64: two segments in one page refused (same address, same page, inside, around, either order): PASS");
}

void Entry() {
    auto segs = Typical();
    assert(Check(Make(segs, kBase)) == E::Ok);                          // the first byte (headers: still RX file bytes)
    assert(Check(Make(segs, kBase + 0x1233)) == E::Ok);                 // the last file byte
    assert(Check(Make(segs, kBase + 0x1234)) == E::BadEntry);           // past the file bytes
    assert(Check(Make(segs, kBase + 0x2000)) == E::BadEntry);           // rodata
    assert(Check(Make(segs, kBase + 0x3010)) == E::BadEntry);           // data
    assert(Check(Make(segs, 0)) == E::BadEntry);
    segs[0].memsz = 0x2000;                                             // in memory but zero-filled: not code
    assert(Check(Make(segs, kBase + 0x1800)) == E::BadEntry);
    std::puts("elf64: the entry point only in executable file bytes: PASS");
}

// Truncated at every length: refused below what the file needs, never a
// broken plan
void Truncation(const Bytes& full, const char* what) {
    e::Plan plan;
    const E whole = Check(full, &plan);
    U64 need = 0;
    if (whole == E::Ok)
        for (unsigned i = 0; i < plan.count; ++i)
            need = std::max<U64>(need, plan.segment[i].offset + plan.segment[i].filesz);
    unsigned accepted = 0;
    for (size_t n = 0; n < full.size(); ++n) {
        e::Plan p;
        const E r = e::Check(full.data(), n, p);
        if (r == E::Ok) {
            Invariants(p);
            assert(whole == E::Ok && n >= need);
            ++accepted;
        }
    }
    std::printf("elf64: %s truncated at each of %zu lengths: refused below %llu bytes, %u longer prefixes accepted: PASS\n",
                what, full.size(), static_cast<unsigned long long>(need), accepted);
}

// Random corruption of the headers (and some bytes anywhere): never a crash,
// an accepted result always within the rules
void Corruption(const Bytes& good, const char* what, unsigned rounds) {
    std::mt19937_64 rng(0x386);
    const U64 phnum = good.size() >= 58 ? good[56] | good[57] << 8 : 0;
    const size_t headers = std::min<size_t>(good.size(), e::kHeaderSize + phnum * e::kPhdrSize);
    unsigned accepted = 0, refused = 0;
    for (unsigned r = 0; r < rounds; ++r) {
        Bytes b = good;
        const unsigned changes = 1 + rng() % 4;
        for (unsigned c = 0; c < changes; ++c) {
            const size_t at = (rng() % 8) ? rng() % headers : rng() % b.size();
            b[at] = (rng() % 3) ? static_cast<unsigned char>(rng()) : static_cast<unsigned char>(b[at] ^ (1u << (rng() % 8)));
        }
        if (rng() % 5 == 0) b.resize(rng() % (b.size() + 1));
        e::Plan p;
        if (e::Check(b.data(), b.size(), p) == E::Ok) {
            Invariants(p);
            ++accepted;
        } else {
            ++refused;
        }
    }
    std::printf("elf64: %s corrupted %u times: %u refused, %u accepted, each within the rules: PASS\n", what, rounds,
                refused, accepted);
}

// Every byte of the headers set to every value, one at a time
void EveryHeaderByte(const Bytes& good, const char* what) {
    const U64 phnum = good[56] | good[57] << 8;
    const size_t headers = std::min<size_t>(good.size(), e::kHeaderSize + phnum * e::kPhdrSize);
    unsigned accepted = 0;
    for (size_t at = 0; at < headers; ++at)
        for (unsigned v = 0; v < 256; ++v) {
            Bytes b = good;
            b[at] = static_cast<unsigned char>(v);
            e::Plan p;
            if (e::Check(b.data(), b.size(), p) == E::Ok) {
                Invariants(p);
                ++accepted;
            }
        }
    std::printf("elf64: %s with each of its %zu header bytes set to each value: %u accepted, each within the rules: PASS\n",
                what, headers, accepted);
}

Bytes Read(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    assert(f && "cannot read a built program");
    return Bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
    Valid();
    Header();
    Types();
    Segments();
    Overlaps();
    Entry();
    const Bytes typical = Make(Typical(), kEntry);
    Truncation(typical, "a typical file");
    Corruption(typical, "a typical file", 200000);
    EveryHeaderByte(typical, "a typical file");
    for (int i = 1; i < argc; ++i) {
        const std::string path = argv[i];
        const std::string name = path.substr(path.find_last_of('/') + 1);
        const Bytes b = Read(path);
        e::Plan p;
        const E r = Check(b, &p);
        if (name.find("i386") != std::string::npos) {
            assert(r == E::Elf32);
            std::printf("elf64: %s refused: %s: PASS\n", name.c_str(), e::ErrorText(r));
        } else {
            if (r != E::Ok) std::printf("elf64: %s: %s\n", name.c_str(), e::ErrorText(r));
            assert(r == E::Ok);
            Invariants(p);
            bool text = false, data = false;
            for (unsigned k = 0; k < p.count; ++k) {
                text = text || p.segment[k].exec;
                data = data || p.segment[k].write;
            }
            assert(text && (data || name.find("crash") != std::string::npos) && p.segment[0].first == KOS64_IMAGE_BASE);
            std::printf("elf64: %s accepted: %u segments, %llu pages, entry %#llx: PASS\n", name.c_str(), p.count,
                        static_cast<unsigned long long>(p.pages), static_cast<unsigned long long>(p.entry));
        }
        Truncation(b, name.c_str());
        Corruption(b, name.c_str(), 20000);
        if (r == E::Ok) EveryHeaderByte(b, name.c_str());
    }
    std::puts("elf64 tests: PASS");
    return 0;
}
