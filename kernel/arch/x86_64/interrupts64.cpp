// x86-64 exceptions, interrupts and the clock (#384), with the decisions of
// kernel/include/interrupts/x64_interrupts.hpp.
//
// - IDT: 256 gates to the stubs of traps.S, DPL 0 (an `int n` from Ring 3 is
//   a #GP) except the system call gate 0x83 (DPL 3, #385); IST stacks for
//   #PF, #DF, NMI and #MC (vm64.cpp sets them).
// - kos64_interrupt: an armed nonfatal probe (#383) is recorded and resumed; then by
//   route: IRQ (8259, EOI; spurious IRQ 7/15 detected), local APIC timer,
//   APIC spurious, a Ring 3 fault (the running program ends, the kernel goes
//   on), a kernel fault or NMI/#DF/#MC (panic: diagnosis and registers on
//   the serial console, then halt), an unexpected vector (counted, logged).
// - The clock, as on i386: PIT channel 0 at 100 Hz on IRQ0 (vector 0x20),
//   the 8259 remapped to 0x20-0x2F with only IRQ0 unmasked; the local APIC
//   timer calibrated against a polled PIT channel 2 one-shot, then periodic at the
//   same rate on vector 0x40. Both must count the same interval.
// - A Ring 3 program runs with interrupts on until the timer has hit it 10
//   times, then faults: the user route ends it, its frames come back, and
//   the clock keeps going.
#include <interrupts/x64_interrupts.hpp>
#include <smp/x64_smp.hpp>

extern "C" {
#include "serial64.h"
}

namespace x = kos::x64irq;
using u64 = kos::common::uint64_t;
using u32 = kos::common::uint32_t;
using u16 = kos::common::uint16_t;
using u8 = kos::common::uint8_t;

extern "C" {
extern const u64 kos64_isr_table[256];
extern volatile u32 kos64_probe_armed;
extern u64 kos64_probe_rsp;
extern char kos64_probe_resume[];
struct kos64_fault { u64 vector, error, cr2, rip, cs; };
kos64_fault kos64_last_fault;
int kos64_probe(void (*fn)(void*), void* arg);
void kos64_enter_user(u64 rip, u64 rsp, u64 rdi, u64 rsi, u64 rflags);
extern char kos64_user_spin[];
// process64.cpp (#385)
x::Frame* kos64_proc_syscall(x::Frame* f);
x::Frame* kos64_proc_tick(x::Frame* f);
x::Frame* kos64_proc_guard_return(x::Frame* f);
x::Frame* kos64_proc_fault(x::Frame* f, u64 fault_cr2);
u64 kos64_proc_current_pid(void);
volatile u64* kos64_user_create(u64* root);
u64 kos64_user_entry(const char* entry);
u64 kos64_user_data(void);
u64 kos64_user_stack_top(void);
int kos64_user_destroy(void);
u64 kos64_lapic_va(void);
// smp64.cpp (#387)
u32 kos64_cpu_index(void);
u32 kos64_cpus_online(void);
void kos64_kernel_enter(void);
void kos64_input_irq(void);
void kos64_smp_stop_others(void);
extern volatile u32 kos64_smp_halting;
x::Frame* kos64_proc_ap_tick(x::Frame* f);
}

namespace {

inline u64 cr0() { u64 v; __asm__ volatile("mov %%cr0, %0" : "=r"(v)); return v; }
inline u64 cr2() { u64 v; __asm__ volatile("mov %%cr2, %0" : "=r"(v)); return v; }
inline u64 cr3() { u64 v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v; }
inline u64 cr4() { u64 v; __asm__ volatile("mov %%cr4, %0" : "=r"(v)); return v; }
inline void set_cr3(u64 v) { __asm__ volatile("mov %0, %%cr3" : : "r"(v) : "memory"); }
inline void outb(u16 port, u8 v) { kos64_outb(port, v); }
inline u8 inb(u16 port) { return kos64_inb(port); }
inline void io_wait() { outb(0x80, 0); }

void puts(const char* s) { kos64_puts(s); }
void hex(u64 v) { kos64_put_hex(v); }
void dec(u64 v) { kos64_put_dec(v); }

// ---- IDT

struct __attribute__((packed)) Gate {
    u16 offset_low, selector;
    u8 ist, type_attr;
    u16 offset_mid;
    u32 offset_high, zero;
};
struct __attribute__((packed)) IdtPointer { u16 limit; u64 base; };
alignas(16) Gate g_idt[x::kVectors];

// ---- state

volatile u64 g_pit_ticks, g_lapic_ticks, g_apic_spurious, g_pic_spurious, g_unexpected;
volatile u64 g_lapic_ticks_of[kos::x64smp::kMaxCpus];   // per CPU (#387); g_lapic_ticks is the BSP's
u32 g_lapic_per_tick;                       // the calibration, for the APs' timers
volatile u64 g_ring3_ticks;                 // PIT ticks that interrupted Ring 3
volatile u64* g_user_counter;               // the running program's data page (kernel view)
volatile int g_user_running;                // a program runs: its faults end it
volatile int g_kfault_selftest;             // kos64.selftest=kfault-in-program
volatile int g_ap_fault_selftest;           // kos64.selftest=kfault-on-ap (#387)
u64 g_ap_fault_ticks;
u64 g_resume_rflags = 0x2;                  // IF on once the clock runs
u64 g_lapic;                                // its MMIO window address, 0 without one

inline u32 lapic_read(u32 reg) { return *reinterpret_cast<volatile u32*>(g_lapic + reg); }
inline void lapic_write(u32 reg, u32 v) { *reinterpret_cast<volatile u32*>(g_lapic + reg) = v; }
constexpr u32 kLapicTpr = 0x80, kLapicEoi = 0xB0, kLapicSvr = 0xF0, kLapicLvtTimer = 0x320;
constexpr u32 kLapicTimerInit = 0x380, kLapicTimerCur = 0x390, kLapicTimerDiv = 0x3E0;

// ---- routes

void Resume(x::Frame* f) {
    f->rip = u64(kos64_probe_resume);
    f->cs = 0x08;
    f->rflags = g_resume_rflags;
    f->rsp = kos64_probe_rsp;
    f->ss = 0x10;
}

void Record(const x::Frame* f, u64 fault_cr2) {
    kos64_last_fault = kos64_fault{f->vector, f->error, fault_cr2, f->rip, f->cs};
}

void Reg(const char* name, u64 v) {
    puts(" ");
    puts(name);
    puts(" ");
    hex(v);
}

[[noreturn]] void Panic(const x::Frame* f, x::Route route, u64 fault_cr2) {
    kos64_smp_stop_others();   // the other CPUs halt (NMI) before anything is printed
    char line[200];
    x::Text t(line, sizeof line);
    x::DescribeFault(t, *f, fault_cr2);
    puts("KOS64: kernel panic: ");
    puts(x::RouteName(route));
    puts(": ");
    puts(line);
    puts("\n");
    if (kos64_cpus_online() > 1) {
        puts("KOS64:   (on CPU ");
        dec(kos64_cpu_index());
        puts(" of ");
        dec(kos64_cpus_online());
        puts(" online; the others are stopped)\n");
    }
    if (g_user_running) puts("KOS64:   (a Ring 3 program was running: not its fault, the kernel stops)\n");
    if (const u64 pid = kos64_proc_current_pid()) {
        puts("KOS64:   (process ");
        dec(pid);
        puts(" was running: not its fault, the kernel stops)\n");
    }
    puts("KOS64:  ");
    Reg("RAX", f->rax); Reg("RBX", f->rbx); Reg("RCX", f->rcx); Reg("RDX", f->rdx);
    puts("\nKOS64:  ");
    Reg("RSI", f->rsi); Reg("RDI", f->rdi); Reg("RBP", f->rbp); Reg("RSP", f->rsp);
    puts("\nKOS64:  ");
    Reg("R8", f->r8); Reg("R9", f->r9); Reg("R10", f->r10); Reg("R11", f->r11);
    puts("\nKOS64:  ");
    Reg("R12", f->r12); Reg("R13", f->r13); Reg("R14", f->r14); Reg("R15", f->r15);
    puts("\nKOS64:  ");
    Reg("RIP", f->rip); Reg("CS", f->cs); Reg("RFLAGS", f->rflags); Reg("SS", f->ss);
    puts("\nKOS64:  ");
    Reg("CR0", cr0()); Reg("CR2", cr2()); Reg("CR3", cr3()); Reg("CR4", cr4());
    puts("\nKOS64: halted\n");
    for (;;) __asm__ volatile("cli; hlt");
}

void Irq(x::Frame* f) {
    const u32 irq = u32(f->vector - x::kIrqBase);
    // IRQ 7 / 15 with no bit in the in-service register: spurious, no EOI
    // (for 15 the master still saw the cascade and gets one)
    if (irq == 7 || irq == 15) {
        const u16 cmd = irq == 7 ? 0x20 : 0xA0;
        outb(cmd, 0x0B);
        if (!(inb(cmd) & 0x80)) {
            ++g_pic_spurious;
            if (irq == 15) outb(0x20, 0x20);
            return;
        }
    }
    if (irq == 0) {
        ++g_pit_ticks;
        if (f->FromUser()) {
            ++g_ring3_ticks;
            if (g_user_counter) *g_user_counter = g_ring3_ticks;
            if (g_kfault_selftest && g_ring3_ticks == 5) {
                puts("KOS64: self-test: kernel fault in the timer handler while a Ring 3 program runs\n");
                u64 v;
                __asm__ volatile("movq (%1), %0" : "=r"(v) : "r"(u64(0)) : "memory");
                (void)v;
            }
        }
    }
    if (irq == 1 || irq == 12) kos64_input_irq();   // PS/2 bytes, queued (#388)
    if (irq >= 8) outb(0xA0, 0x20);
    outb(0x20, 0x20);
}

}  // namespace

// Returns the frame to resume: `f`, or another context's (#385: a process
// switch). traps.S restores the registers from it and iretq's.
extern "C" x::Frame* kos64_interrupt(x::Frame* f) {
    // Another CPU panicked and stops this one (#387): no lock, no output
    if (f->vector == 2 && kos64_smp_halting)
        for (;;) __asm__ volatile("cli; hlt");
    const u64 fault_cr2 = f->vector == 14 ? cr2() : 0;
    // One CPU at a time in the kernel (#387); traps.S leaves it once on the
    // stack it resumes from (kos64_kernel_leave)
    kos64_kernel_enter();
    if (x::RecoverProbe(kos64_probe_armed != 0, f->vector, f->cs)) {   // nonfatal probe: recorded, resumed
        kos64_probe_armed = 0;
        Record(f, fault_cr2);
        Resume(f);
        return f;
    }
    const x::Route route = x::Classify(f->vector, f->cs);
    switch (route) {
    case x::Route::Irq:
        Irq(f);
        return f->vector == x::kPitVector ? kos64_proc_tick(f) : kos64_proc_guard_return(f);
    case x::Route::LapicTimer: {
        const u32 cpu = kos64_cpu_index();
        ++g_lapic_ticks_of[cpu];
        lapic_write(kLapicEoi, 0);
        if (cpu == 0) {                  // the BSP: the PIT schedules it
            ++g_lapic_ticks;
            return kos64_proc_guard_return(f);
        }
        // The last AP's timer handler faults while a process runs on it:
        // a kernel panic on that CPU, every other one stopped
        if (g_ap_fault_selftest && cpu + 1 == kos64_cpus_online() && f->FromUser() && kos64_proc_current_pid() &&
            ++g_ap_fault_ticks == 20) {
            puts("KOS64: self-test: kernel fault in an AP's timer handler while processes run\n");
            u64 v;
            __asm__ volatile("movq (%1), %0" : "=r"(v) : "r"(u64(0)) : "memory");
            (void)v;
        }
        return kos64_proc_ap_tick(f);    // an AP: its own timer schedules it
    }
    case x::Route::Spurious:
        ++g_apic_spurious;   // no EOI for the APIC's spurious vector
        return kos64_proc_guard_return(f);
    case x::Route::Syscall:
        return kos64_proc_syscall(f);
    case x::Route::UserFault:
        if (g_user_running) {
            char line[200];
            x::Text t(line, sizeof line);
            x::DescribeFault(t, *f, fault_cr2);
            puts("KOS64: user fault: ");
            puts(line);
            puts(": program terminated, the kernel goes on\n");
            g_user_running = 0;
            g_user_counter = nullptr;
            Record(f, fault_cr2);
            Resume(f);
            return f;
        }
        if (x::Frame* next = kos64_proc_fault(f, fault_cr2)) return next;   // a process ends
        Panic(f, x::Route::KernelFault, fault_cr2);   // Ring 3 with no program: the kernel's own bug
    case x::Route::KernelFault:
    case x::Route::Fatal:
        Panic(f, route, fault_cr2);
    case x::Route::Unexpected:
        if (++g_unexpected <= 8) {
            puts("KOS64: unexpected interrupt vector ");
            dec(f->vector);
            puts(f->FromUser() ? " from Ring 3\n" : " from Ring 0\n");
        }
        return kos64_proc_guard_return(f);
    }
    return kos64_proc_guard_return(f);
}

extern "C" void kos64_idt_install(void) {
    for (u32 v = 0; v < x::kVectors; ++v) {
        const u64 a = kos64_isr_table[v];
        g_idt[v] = Gate{u16(a), 0x08, 0, 0x8E, u16(a >> 16), u32(a >> 32), 0};   // present, DPL 0, interrupt gate
    }
    g_idt[x::kSyscallVector].type_attr = 0xEE;   // DPL 3: the one gate Ring 3 may use (#385)
    const IdtPointer p{sizeof g_idt - 1, u64(g_idt)};
    __asm__ volatile("lidt %0" : : "m"(p));
}
extern "C" void kos64_idt_ist(int vector, int ist) { g_idt[vector].ist = u8(ist); }
// An AP (#387): the same IDT
extern "C" void kos64_idt_load(void) {
    const IdtPointer p{sizeof g_idt - 1, u64(g_idt)};
    __asm__ volatile("lidt %0" : : "m"(p));
}

namespace {

void WaitTicks(u64 n) {
    const u64 end = g_pit_ticks + n;
    while (g_pit_ticks < end) __asm__ volatile("sti; hlt" ::: "memory");
}

void PicInit() {
    const u8 m1 = 0xFF, m2 = 0xFF;
    outb(0x20, 0x11); io_wait(); outb(0xA0, 0x11); io_wait();    // ICW1: init, ICW4 needed
    outb(0x21, x::kIrqBase); io_wait(); outb(0xA1, x::kIrqBase + 8); io_wait();
    outb(0x21, 0x04); io_wait(); outb(0xA1, 0x02); io_wait();    // cascade on IR2
    outb(0x21, 0x01); io_wait(); outb(0xA1, 0x01); io_wait();    // 8086 mode
    outb(0x21, m1 & ~1u); outb(0xA1, m2);                          // IRQ0 only
}

void PitInit(u32 divisor) {
    outb(0x43, 0x34);                     // channel 0, lobyte/hibyte, mode 2 (rate generator)
    outb(0x40, u8(divisor));
    outb(0x40, u8(divisor >> 8));
}

// Counts of the local APIC timer (divide by 16) in one 100 Hz tick, from a
// 50 ms PIT channel 2 one-shot polled on port 0x61: no interrupt involved.
// (Counting IRQ0 ticks instead was off by up to 54% under QEMU TCG on a
// busy host: late PIT interrupts are merged, the APIC counter is not.)
u32 LapicCalibrate() {
    lapic_write(kLapicSvr, 0x100u | x::kSpuriousVector);   // enabled, spurious vector
    lapic_write(kLapicTpr, 0);
    lapic_write(kLapicTimerDiv, 0x3);
    lapic_write(kLapicLvtTimer, 0x10000u | x::kLapicTimerVector);   // masked, one-shot
    const u8 p61 = inb(0x61);
    outb(0x61, u8((p61 & ~0x02) | 0x01));             // speaker off, channel 2 gate on
    outb(0x43, 0xB0);                                 // channel 2, lobyte/hibyte, mode 0
    outb(0x42, u8(x::kCalibrationPitCounts));
    outb(0x42, u8(x::kCalibrationPitCounts >> 8));    // counting starts now
    lapic_write(kLapicTimerInit, 0xFFFFFFFFu);
    u64 spins = 0;
    while (!(inb(0x61) & 0x20) && ++spins < 100000000ull) {}   // OUT2 goes high at 0
    const bool elapsed = (inb(0x61) & 0x20) != 0;
    const u32 left = lapic_read(kLapicTimerCur);
    lapic_write(kLapicTimerInit, 0);
    outb(0x61, p61);
    if (!elapsed) return 0;
    return x::LapicCountPerTickFromPit(0xFFFFFFFFu, left, x::kCalibrationPitCounts, x::kTickHz);
}

}  // namespace

// For smp64.cpp (#387)
extern "C" u64 kos64_pit_ticks(void) { return g_pit_ticks; }
extern "C" u64 kos64_lapic_ticks_of(u32 cpu) { return cpu < kos::x64smp::kMaxCpus ? g_lapic_ticks_of[cpu] : 0; }
// Waits n PIT ticks with interrupts on (outside the kernel lock)
extern "C" void kos64_wait_ticks(u64 n) { WaitTicks(n); }
// An AP's own local APIC: enabled, its timer periodic at the BSP's rate on
// the same vector. Its id, read back from its own register.
extern "C" u32 kos64_lapic_ap_start(void) {
    lapic_write(kLapicSvr, 0x100u | x::kSpuriousVector);
    lapic_write(kLapicTpr, 0);
    lapic_write(kLapicTimerDiv, 0x3);
    lapic_write(kLapicLvtTimer, 0x20000u | x::kLapicTimerVector);
    lapic_write(kLapicTimerInit, g_lapic_per_tick);
    return lapic_read(0x20) >> 24;
}
extern "C" u32 kos64_lapic_id(void) { return g_lapic ? lapic_read(0x20) >> 24 : 0; }
// The local APIC's ICR (xAPIC): waits until the previous IPI was sent
extern "C" int kos64_lapic_ipi(u32 dest, u32 low) {
    for (u64 spin = 0; lapic_read(kos::x64smp::kIcrLow) & kos::x64smp::kIcrPending; ++spin)
        if (spin > 10000000ull) return 0;
    lapic_write(kos::x64smp::kIcrHigh, dest);
    lapic_write(kos::x64smp::kIcrLow, low);
    for (u64 spin = 0; lapic_read(kos::x64smp::kIcrLow) & kos::x64smp::kIcrPending; ++spin)
        if (spin > 10000000ull) return 0;
    return 1;
}

namespace {

// Exercise the vector-2 dispatch with a software interrupt, not a physical NMI.
void ProbeNmi(void*) { __asm__ volatile("int $2" ::: "memory"); }

void RunProgram(void* p) {
    const u64 entry = *static_cast<const u64*>(p);
    kos64_probe_armed = 0;          // kos64_probe keeps the context; faults go the user route
    g_user_running = 1;
    kos64_enter_user(entry, kos64_user_stack_top(), 0, kos64_user_data(), 0x202);   // IF on in Ring 3
}

bool HasWord(const char* s, const char* w) {
    u32 n = 0;
    while (w[n]) ++n;
    for (const char* p = s; *p; ++p) {
        if (p != s && p[-1] != ' ') continue;
        u32 i = 0;
        while (i < n && p[i] == w[i]) ++i;
        if (i == n && (p[n] == 0 || p[n] == ' ')) return true;
    }
    return false;
}

}  // namespace

extern "C" int kos64_interrupts_start(const char* cmdline) {
    g_kfault_selftest = HasWord(cmdline, "kos64.selftest=kfault-in-program");
    g_ap_fault_selftest = HasWord(cmdline, "kos64.selftest=kfault-on-ap");
    g_lapic = kos64_lapic_va();
    const u32 divisor = x::PitDivisor(x::kTickHz);
    PicInit();
    PitInit(divisor);
    puts("KOS64: interrupts: IDT 256 vectors (DPL 0), IST1 #PF, IST2 #DF, IST3 NMI, IST4 #MC; "
         "8259 remapped to 0x20-0x2f, IRQ0 only\n");
    g_resume_rflags = 0x202;
    __asm__ volatile("sti");

    // The PIT advances
    const u64 t0 = g_pit_ticks;
    WaitTicks(5);
    if (g_pit_ticks < t0 + 5) { puts("KOS64: error: the PIT does not tick\n"); return 0; }

    u32 per_tick = 0;
    if (g_lapic) {
        per_tick = LapicCalibrate();
        if (!per_tick) { puts("KOS64: error: local APIC timer calibration failed\n"); return 0; }
        lapic_write(kLapicLvtTimer, 0x20000u | x::kLapicTimerVector);   // periodic
        lapic_write(kLapicTimerInit, per_tick);
        g_lapic_per_tick = per_tick;
    }
    puts("KOS64: timer: PIT ");
    dec(x::PitActualMilliHz(divisor) / 1000);
    puts(".");
    const u64 frac = x::PitActualMilliHz(divisor) % 1000;
    if (frac < 100) puts("0");
    if (frac < 10) puts("0");
    dec(frac);
    puts(" Hz (divisor ");
    dec(divisor);
    puts(") on vector 0x20");
    if (g_lapic) {
        puts("; local APIC timer ");
        dec(per_tick);
        puts(" counts per tick (divide by 16), periodic on vector 0x40");
    } else {
        puts("; no local APIC");
    }
    puts("\n");

    // Both clocks over the same 50 PIT ticks (500 ms)
    WaitTicks(1);
    const u64 p0 = g_pit_ticks, l0 = g_lapic_ticks;
    WaitTicks(50);
    const u64 dp = g_pit_ticks - p0, dl = g_lapic_ticks - l0;
    puts("KOS64: timer: ");
    dec(dp);
    puts(" PIT ticks (");
    dec(x::TicksToMs(dp));
    puts(" ms)");
    if (g_lapic) {
        puts(", local APIC timer ");
        dec(dl);
        puts(" ticks");
        const bool agree = x::SameRate(dp, dl);
        puts(agree ? ": agree\n" : ": disagree\n");
        if (!agree) { puts("KOS64: error: the two clocks disagree\n"); return 0; }
    } else {
        puts("\n");
    }

    // A Ring 3 program with interrupts on, ended by its own fault
    u64 root = 0;
    g_user_counter = kos64_user_create(&root);
    if (!g_user_counter) { puts("KOS64: error: no user program\n"); return 0; }
    const u64 kernel_root = cr3();
    const u64 entry = kos64_user_entry(kos64_user_spin);
    g_ring3_ticks = 0;
    *g_user_counter = 0;
    kos64_last_fault = kos64_fault{~0ull, 0, 0, 0, 0};
    set_cr3(root);
    const u64 before = g_pit_ticks;
    const int ended = kos64_probe(RunProgram, const_cast<u64*>(&entry));
    set_cr3(kernel_root);
    g_user_running = 0;
    g_user_counter = nullptr;
    const kos64_fault& f = kos64_last_fault;
    puts("KOS64: user program: ");
    dec(g_ring3_ticks);
    puts(" timer interrupts taken in Ring 3 (");
    dec(g_pit_ticks - before);
    puts(" ticks in all)\n");
    const bool clean = kos64_user_destroy();
    const bool by_fault = ended && f.vector == 14 && f.error == 0x4 && f.cr2 == 0 && (f.cs & 3) == 3;
    if (!by_fault || g_ring3_ticks < 10) {
        puts("KOS64: error: the program did not end by its own fault after 10 ticks\n");
        return 0;
    }
    puts(clean ? "KOS64: user program ended by its fault: space destroyed, every frame back\n"
               : "KOS64: error: the program's frames did not all come back\n");
    if (!clean) return 0;

    const u64 after = g_pit_ticks;
    WaitTicks(10);
    puts("KOS64: timer: still advancing after the program (");
    dec(g_pit_ticks - after);
    puts(" ticks); spurious: ");
    dec(g_pic_spurious);
    puts(" 8259, ");
    dec(g_apic_spurious);
    puts(" APIC; unexpected vectors: ");
    dec(g_unexpected);
    puts("\n");
    if (HasWord(cmdline, "kos64.selftest=nmi-in-probe")) {
        puts("KOS64: self-test: NMI vector with an armed probe\n");
        (void)kos64_probe(ProbeNmi, nullptr);
        puts("KOS64: error: fatal probe resumed\n");
        return 0;
    }
    return 1;
}
