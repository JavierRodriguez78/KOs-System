// Host tests of the x86-64 interrupt decisions (#384,
// kernel/include/interrupts/x64_interrupts.hpp): the frame layout, error-code
// vectors, the routes (user fault apart from kernel faults, NMI/#DF/#MC
// always fatal), repeatable fault text, and the clock arithmetic.
#include <interrupts/x64_interrupts.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

namespace x = kos::x64irq;
using x::Route;

static std::string describe(const x::Frame& f, unsigned long long cr2) {
    char buf[160];
    x::Text t(buf, sizeof buf);
    x::DescribeFault(t, f, cr2);
    return buf;
}

static void frame_and_vectors() {
    static_assert(offsetof(x::Frame, vector) == 15 * 8, "15 registers before the vector");
    static_assert(offsetof(x::Frame, rip) == 17 * 8, "CPU frame after vector and error");
    const unsigned with[] = {8, 10, 11, 12, 13, 14, 17, 21, 29, 30};
    unsigned n = 0;
    for (unsigned v = 0; v < 256; ++v) n += x::HasErrorCode(v);
    assert(n == sizeof with / sizeof *with);
    for (unsigned v : with) assert(x::HasErrorCode(v));
    printf("frame layout and error-code vectors: PASS\n");
}

static void routes() {
    const unsigned long long k = 0x08, u = 0x23;
    // the i386 task set: from Ring 3 a user fault, from Ring 0 a kernel fault
    const unsigned task[] = {0, 1, 3, 4, 5, 6, 7, 10, 11, 12, 13, 14, 16, 17, 19};
    for (unsigned v : task) {
        assert(x::Classify(v, u) == Route::UserFault);
        assert(x::Classify(v, k) == Route::KernelFault);
    }
    // never a program's fault: NMI, #DF, #MC (fatal anywhere), reserved/other
    for (unsigned v : {2u, 8u, 18u}) assert(x::Classify(v, u) == Route::Fatal && x::Classify(v, k) == Route::Fatal);
    for (unsigned v : {9u, 15u, 20u, 21u, 22u, 28u, 29u, 30u, 31u}) assert(x::Classify(v, u) == Route::KernelFault);
    unsigned users = 0;
    for (unsigned v = 0; v < 32; ++v) users += x::Classify(v, u) == Route::UserFault;
    assert(users == sizeof task / sizeof *task);
    for (unsigned v = 0x20; v < 0x30; ++v) assert(x::Classify(v, k) == Route::Irq && x::Classify(v, u) == Route::Irq);
    assert(x::Classify(0x40, u) == Route::LapicTimer && x::Classify(0xFF, k) == Route::Spurious);
    assert(x::Classify(0x30, k) == Route::Unexpected && x::Classify(0x80, u) == Route::Unexpected);
    assert(x::Classify(0x83, u) == Route::Syscall && x::Classify(0x83, k) == Route::Unexpected);   // #385
    // The dispatcher may recover armed probes only for nonfatal exceptions.
    for (unsigned v = 0; v < 256; ++v) {
        for (auto cs : {k, u}) {
            const bool recover = v < 32 && v != 2 && v != 8 && v != 18;
            assert(x::RecoverProbe(true, v, cs) == recover);
            assert(!x::RecoverProbe(false, v, cs));
        }
    }
    // only the ring bits count
    assert(x::Classify(14, 0x1b) == Route::UserFault && x::Classify(14, 0x10) == Route::KernelFault);
    printf("routes: Ring 3 task faults apart, Ring 0 faults and NMI/#DF/#MC to panic: PASS\n");
}

static void text() {
    x::Frame f{};
    f.vector = 14; f.error = 0x4; f.rip = 0x400010; f.cs = 0x23;
    assert(describe(f, 0) == "#PF page fault (vector 14): page not present, read, Ring 3 at 0x0; RIP 0x400010 (Ring 3)");
    f.error = 0x11; f.cs = 0x08; f.rip = 0xffffffff80105000ull;
    assert(describe(f, 0xffffffff80112b50ull) ==
           "#PF page fault (vector 14): protection violation, read, instruction fetch, Ring 0 at 0xffffffff80112b50; "
           "RIP 0xffffffff80105000 (Ring 0)");
    f.error = 0x7 | 8; f.cs = 0x23;
    assert(describe(f, 0x400000) ==
           "#PF page fault (vector 14): protection violation, write, Ring 3, reserved bit set at 0x400000; RIP 0xffffffff80105000 (Ring 3)");
    x::Frame g{};
    g.vector = 13; g.error = 0; g.rip = 0x1234; g.cs = 0x08;
    assert(describe(g, 0) == "#GP general protection (vector 13): no selector; RIP 0x1234 (Ring 0)");
    g.error = 0x29;   // selector 0x28, GDT, external
    assert(describe(g, 0) == "#GP general protection (vector 13): selector 0x28 (GDT 5), external event; RIP 0x1234 (Ring 0)");
    g.error = (0x80 << 3) | 2;   // IDT vector 0x80
    assert(describe(g, 0) == "#GP general protection (vector 13): selector 0x400 (IDT vector 128); RIP 0x1234 (Ring 0)");
    g.vector = 6; g.error = 0;
    assert(describe(g, 0) == "#UD invalid opcode (vector 6): error code 0x0; RIP 0x1234 (Ring 0)");
    g.vector = 8;
    assert(describe(g, 0) == "#DF double fault (vector 8): error code 0x0; RIP 0x1234 (Ring 0)");
    // repeatable: the same frame gives the same bytes
    assert(describe(f, 7) == describe(f, 7));
    // bounded: never past the buffer, always terminated
    char small[16];
    x::Text t(small, sizeof small);
    x::DescribeFault(t, f, 0x400000);
    assert(strlen(small) == 15 && t.len == 15);
    char none[1];
    x::Text z(none, 1);
    z.Put("abc");
    assert(none[0] == 0);
    printf("fault text: #PF bits, selectors, other vectors, repeatable, bounded: PASS\n");
}

static void clock() {
    assert(x::PitDivisor(100) == 11932);                 // 1193182 / 100, rounded
    assert(x::PitDivisor(1000) == 1193 && x::PitDivisor(1193182) == 1);
    assert(x::PitDivisor(18) == 65535 && x::PitDivisor(0) == 0 && x::PitDivisor(5000000) == 1);
    assert(x::PitActualMilliHz(11932) == 99998);         // 99.998 Hz
    // LAPIC calibration
    assert(x::LapicCountPerTick(0xFFFFFFFFu, 0xFFFFFFFFu - 625000u, 10) == 62500);
    assert(x::LapicCountPerTick(0xFFFFFFFFu, 0xFFFFFFFFu - 5000u, 10) == 0);    // barely moved
    assert(x::LapicCountPerTick(100, 200, 10) == 0);                            // wrapped
    assert(x::LapicCountPerTick(0xFFFFFFFFu, 0, 0) == 0);                       // no ticks
    // from a 50 ms PIT one-shot: 3126567 counts in 59659 PIT counts = 625314 per 10 ms tick
    assert(x::kCalibrationPitCounts == 59659);
    assert(x::LapicCountPerTickFromPit(0xFFFFFFFFu, 0xFFFFFFFFu - 3126567u, 59659, 100) == 625314);
    assert(x::LapicCountPerTickFromPit(0xFFFFFFFFu, 0xFFFFFFFFu - 3126567u, 0, 100) == 0);
    assert(x::LapicCountPerTickFromPit(10, 20, 59659, 100) == 0);
    assert(x::LapicCountPerTickFromPit(0xFFFFFFFFu, 0, 1, 100) == 0);           // over 32 bits
    assert(x::Agree(100, 102, 2) && !x::Agree(100, 103, 2) && x::Agree(7, 5, 2));
    assert(x::SameRate(50, 47) && x::SameRate(50, 55) && !x::SameRate(50, 56) && !x::SameRate(50, 0));
    assert(x::SameRate(10, 13) && !x::SameRate(10, 14) && !x::SameRate(0, 0));
    assert(x::TicksToMs(250) == 2500);
    printf("clock: PIT divisor, LAPIC calibration, agreement: PASS\n");
}

int main() {
    frame_and_vectors();
    routes();
    text();
    clock();
    printf("x86-64 interrupts: all tests passed\n");
    return 0;
}
