#pragma once
#include <common/types.hpp>

// x86-64 exceptions, interrupts and the clock (#384, tracker #378): the
// decisions, pure and host-tested; kernel/arch/x86_64/interrupts64.cpp acts
// on them.
//
// Vectors, as on i386 (interrupt_constants.hpp, smp.hpp):
//   0x00-0x1F  CPU exceptions
//   0x20-0x2F  8259 IRQ 0-15 (remapped); IRQ0 = PIT, the system tick, 100 Hz
//   0x40       local APIC timer (calibrated against the PIT, periodic)
//   0xFF       local APIC spurious
// Routes: an exception a task can cause, raised in Ring 3, ends that program
// (the same set as i386's IsTaskException); any exception in Ring 0, and
// NMI, #DF and #MC from anywhere, is a kernel panic with a register dump.
namespace kos::x64irq {
using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::uint64_t;

constexpr uint32_t kVectors = 256;
constexpr uint8_t kIrqBase = 0x20, kIrqCount = 16;
constexpr uint8_t kPitVector = kIrqBase + 0;
constexpr uint8_t kLapicTimerVector = 0x40;
constexpr uint8_t kSpuriousVector = 0xFF;
constexpr uint8_t kSyscallVector = 0x83;    // the only gate Ring 3 may use (#385)
constexpr uint32_t kTickHz = 100;
constexpr uint32_t kPitHz = 1193182;

// The stubs' frame: what traps.S pushes, then what the CPU pushed.
struct Frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error;
    uint64_t rip, cs, rflags, rsp, ss;
    bool FromUser() const { return (cs & 3) == 3; }
};
static_assert(sizeof(Frame) == 22 * 8, "frame layout must match traps.S");

// The CPU pushes an error code for these; the stub pushes 0 for the rest.
inline bool HasErrorCode(uint32_t v) {
    return v == 8 || (v >= 10 && v <= 14) || v == 17 || v == 21 || v == 29 || v == 30;
}

enum class Route : uint8_t { Irq, LapicTimer, Spurious, UserFault, KernelFault, Fatal, Unexpected, Syscall };

// Exceptions a program can cause by itself (i386: IsTaskException)
inline bool IsTaskException(uint64_t v) {
    switch (v) {
    case 0: case 1: case 3: case 4: case 5: case 6: case 7:
    case 10: case 11: case 12: case 13: case 14: case 16: case 17: case 19:
        return true;
    default:
        return false;
    }
}

inline Route Classify(uint64_t vector, uint64_t cs) {
    if (vector < 32) {
        if (vector == 2 || vector == 8 || vector == 18) return Route::Fatal;   // NMI, #DF, #MC
        if ((cs & 3) == 3 && IsTaskException(vector)) return Route::UserFault;
        return Route::KernelFault;
    }
    if (vector >= kIrqBase && vector < kIrqBase + kIrqCount) return Route::Irq;
    if (vector == kLapicTimerVector) return Route::LapicTimer;
    if (vector == kSpuriousVector) return Route::Spurious;
    if (vector == kSyscallVector && (cs & 3) == 3) return Route::Syscall;   // from Ring 0: a bug
    return Route::Unexpected;
}
// A diagnostic probe never overrides an unrecoverable exception. IRQs and
// other interrupts must still reach their normal dispatcher.
inline bool RecoverProbe(bool armed, uint64_t vector, uint64_t cs) {
    return armed && vector < 32 && Classify(vector, cs) != Route::Fatal;
}
inline const char* RouteName(Route r) {
    switch (r) {
    case Route::Irq: return "IRQ";
    case Route::LapicTimer: return "local APIC timer";
    case Route::Spurious: return "spurious";
    case Route::UserFault: return "user fault";
    case Route::KernelFault: return "kernel fault";
    case Route::Fatal: return "fatal";
    case Route::Unexpected: return "unexpected";
    case Route::Syscall: return "system call";
    }
    return "?";
}

inline const char* ExceptionName(uint64_t v) {
    static const char* const names[32] = {
        "#DE divide error", "#DB debug", "NMI", "#BP breakpoint", "#OF overflow", "#BR bound range",
        "#UD invalid opcode", "#NM no FPU", "#DF double fault", "coprocessor overrun", "#TS invalid TSS",
        "#NP segment not present", "#SS stack fault", "#GP general protection", "#PF page fault", "reserved",
        "#MF x87 error", "#AC alignment check", "#MC machine check", "#XM SIMD error", "#VE virtualization",
        "#CP control protection", "reserved", "reserved", "reserved", "reserved", "reserved", "reserved",
        "#HV hypervisor injection", "#VC VMM communication", "#SX security", "reserved",
    };
    return v < 32 ? names[v] : "interrupt";
}

// ---- repeatable text: a bounded writer, no allocation, no locale

struct Text {
    char* buf;
    uint32_t cap, len = 0;
    Text(char* b, uint32_t c) : buf(b), cap(c) { if (cap) buf[0] = 0; }
    Text& Put(const char* s) {
        while (*s && len + 1 < cap) buf[len++] = *s++;
        if (cap) buf[len] = 0;
        return *this;
    }
    Text& Hex(uint64_t v) {
        char d[19] = "0x";
        int n = 2;
        bool started = false;
        for (int shift = 60; shift >= 0; shift -= 4) {
            const unsigned x = unsigned(v >> shift) & 0xF;
            if (!x && !started && shift) continue;
            started = true;
            d[n++] = char(x < 10 ? '0' + x : 'a' + x - 10);
        }
        d[n] = 0;
        return Put(d);
    }
    Text& Dec(uint64_t v) {
        char d[21];
        int i = 20;
        d[i] = 0;
        do { d[--i] = char('0' + v % 10); v /= 10; } while (v);
        return Put(&d[i]);
    }
};

// What the error code says, in words: #PF bits, or a selector for the
// segment exceptions. The same input gives the same text, byte for byte.
inline void DescribeError(Text& t, uint64_t vector, uint64_t error, uint64_t cr2) {
    if (vector == 14) {
        t.Put(error & 1 ? "protection violation" : "page not present");
        t.Put(error & 2 ? ", write" : ", read");
        if (error & 16) t.Put(", instruction fetch");
        t.Put(error & 4 ? ", Ring 3" : ", Ring 0");
        if (error & 8) t.Put(", reserved bit set");
        if (error & 32) t.Put(", protection key");
        if (error & (1u << 15)) t.Put(", SGX");
        t.Put(" at ").Hex(cr2);
        return;
    }
    if (HasErrorCode(uint32_t(vector)) && vector != 8 && vector != 17 && vector != 21) {
        if (!error) { t.Put("no selector"); return; }
        const uint64_t index = (error >> 3) & 0x1FFF;
        t.Put("selector ").Hex(error & 0xFFF8).Put(error & 2 ? " (IDT vector " : (error & 4) ? " (LDT " : " (GDT ");
        t.Dec(index).Put(")");
        if (error & 1) t.Put(", external event");
        return;
    }
    t.Put("error code ").Hex(error);
}

// One line: "<name> (vector n): <error in words> at RIP <rip> (Ring r)"
inline void DescribeFault(Text& t, const Frame& f, uint64_t cr2) {
    t.Put(ExceptionName(f.vector)).Put(" (vector ").Dec(f.vector).Put("): ");
    DescribeError(t, f.vector, f.error, cr2);
    t.Put("; RIP ").Hex(f.rip).Put(f.FromUser() ? " (Ring 3)" : " (Ring 0)");
}

// ---- the clock

// PIT channel 0 divisor for hz (rate generator): rounded, within 1..65535
// (65536 is written as 0). hz below 19 cannot be reached.
inline uint32_t PitDivisor(uint32_t hz) {
    if (!hz) return 0;
    uint64_t d = (uint64_t(kPitHz) + hz / 2) / hz;
    if (d < 1) d = 1;
    if (d > 65535) d = 65535;
    return uint32_t(d);
}
inline uint64_t PitActualMilliHz(uint32_t divisor) { return divisor ? uint64_t(kPitHz) * 1000 / divisor : 0; }

// Local APIC counts per PIT tick from a measurement over `ticks` ticks
// (counting down from `start`, `left` remaining). 0 when the measurement
// is unusable (no ticks, the counter wrapped or barely moved).
inline uint32_t LapicCountPerTick(uint32_t start, uint32_t left, uint32_t ticks) {
    if (!ticks || left > start) return 0;
    const uint64_t per = uint64_t(start - left) / ticks;
    if (per < 1000 || per > 0xFFFFFFFFull) return 0;
    return uint32_t(per);
}

// The same from a PIT channel 2 one-shot of `pit_counts` (polled, no
// interrupts: both counters follow the same clock, so a late or merged IRQ
// cannot skew it): counts in one tick of `hz`.
inline uint32_t LapicCountPerTickFromPit(uint32_t start, uint32_t left, uint32_t pit_counts, uint32_t hz) {
    if (!pit_counts || !hz || left > start) return 0;
    const uint64_t per = uint64_t(start - left) * kPitHz / (uint64_t(pit_counts) * hz);
    if (per < 1000 || per > 0xFFFFFFFFull) return 0;
    return uint32_t(per);
}
constexpr uint32_t kCalibrationPitCounts = kPitHz / 20;   // 50 ms (59659)

// Two clocks counted over the same interval agree within `slack` ticks
inline bool Agree(uint64_t a, uint64_t b, uint64_t slack) { return a > b ? a - b <= slack : b - a <= slack; }
// The same rate: within 10% of the reference, at least 3 ticks. Under an
// emulator (QEMU TCG without icount) both follow the host's clock and a
// busy host delays or merges ticks of one but not the other.
inline bool SameRate(uint64_t reference, uint64_t other) {
    const uint64_t slack = reference / 10 > 3 ? reference / 10 : 3;
    return reference && Agree(reference, other, slack);
}

inline uint64_t TicksToMs(uint64_t ticks) { return ticks * 1000 / kTickHz; }

}  // namespace kos::x64irq
