// x86-64 application processors (#387), with the decisions of
// kernel/include/smp/x64_smp.hpp.
//
// 1. Discovery: the MADT through the loader's RSDP copy (BIOS and UEFI);
//    tables in RAM are read through the direct map, tables in a reserved
//    range (SeaBIOS) through the MMIO window. A failure is reported and the
//    kernel goes on with the boot CPU only.
// 2. Start, one AP at a time: its stacks and TSS (vm64.cpp), the trampoline
//    (boot/ap_trampoline.S) in a low page of usable RAM with its own small
//    page tables, INIT, STARTUP (twice if the AP did not answer), then a
//    wait for each stage the AP reports itself: real mode reached, long
//    mode in the kernel's own space, its APIC id read back from its own
//    local APIC, its timer started. Detection alone never counts as a CPU.
// 3. On every AP (kos64_ap_main): the kernel's CR3 (the trampoline tables
//    are freed once all are up), CR0/CR4 as the BSP's, FPU/SSE on, the
//    shared GDT with its own TSS, the shared IDT, its local APIC timer
//    periodic at the BSP's calibration on vector 0x40, then its idle loop.
//    Processes (process64.cpp) run on every CPU from then on.
// 4. One CPU at a time in the kernel: every interrupt entry takes one lock
//    (kos64_kernel_enter), released by traps.S once it is on the stack of
//    the context it resumes (kos64_kernel_leave). Ring 3 runs in parallel.
//    A panic stops the other CPUs with an NMI first.
#include <boot/boot_info.hpp>
#include <memory/vm64.hpp>
#include <smp/x64_smp.hpp>

extern "C" {
#include "serial64.h"
}

namespace vm = kos::vm64;
namespace sm = kos::x64smp;
using kos::boot::BootInfo;
using u64 = kos::common::uint64_t;
using u32 = kos::common::uint32_t;
using u16 = kos::common::uint16_t;
using u8 = kos::common::uint8_t;

const BootInfo& kos64_boot_record();
vm::Frames& kos64_frames();
vm::Features kos64_features();
u64 kos64_cpu_prepare(u32 cpu);
void* operator new(unsigned long, void* p) noexcept;

extern "C" {
u32 kos64_cpu_index(void);
void kos64_cpu_load(u32 cpu);
void kos64_idt_load(void);
u64 kos64_lapic_va(void);
u32 kos64_lapic_id(void);
u32 kos64_lapic_ap_start(void);
int kos64_lapic_ipi(u32 dest, u32 low);
u64 kos64_pit_ticks(void);
u64 kos64_lapic_ticks_of(u32 cpu);
void kos64_wait_ticks(u64 n);
u64 kos64_firmware_map(u64 pa, u64 bytes);
int kos64_in_direct_map(u64 first, u64 end);
extern const u8 kos64_ap_tramp[], kos64_ap_tramp_end[], kos64_ap_tramp_gdt[], kos64_ap_tramp_gdtr[];
extern const u8 kos64_ap_tramp_far32[], kos64_ap_tramp_far64[], kos64_ap_tramp_pm32[], kos64_ap_tramp_lm64[];
extern const u8 kos64_ap_tramp_cr3[], kos64_ap_tramp_efer[], kos64_ap_tramp_stack[], kos64_ap_tramp_arg[];
extern const u8 kos64_ap_tramp_alive[];
}

namespace {

inline u64 cr0() { u64 v; __asm__ volatile("mov %%cr0, %0" : "=r"(v)); return v; }
inline u64 cr3() { u64 v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v; }
inline u64 cr4() { u64 v; __asm__ volatile("mov %%cr4, %0" : "=r"(v)); return v; }
inline void set_cr0(u64 v) { __asm__ volatile("mov %0, %%cr0" : : "r"(v) : "memory"); }
inline void set_cr3(u64 v) { __asm__ volatile("mov %0, %%cr3" : : "r"(v) : "memory"); }
inline void set_cr4(u64 v) { __asm__ volatile("mov %0, %%cr4" : : "r"(v) : "memory"); }
inline u64 rdmsr(u32 msr) {
    u32 lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (u64(hi) << 32) | lo;
}

void puts(const char* s) { kos64_puts(s); }
void hex(u64 v) { kos64_put_hex(v); }
void dec(u64 v) { kos64_put_dec(v); }

// What each AP reached, written by the AP itself
enum Stage : u32 { kNone, kSent, kRealMode, kLongMode, kOnline };
const char* StageText(u32 s) {
    switch (s) {
    case kSent: return "INIT and STARTUP sent, no answer";
    case kRealMode: return "reached the trampoline (real mode), never long mode";
    case kLongMode: return "reached long mode, its local APIC not started";
    case kOnline: return "online";
    }
    return "not started";
}

struct alignas(64) CpuRec {
    u32 index = 0, apic_id = 0;
    volatile u32 stage = kNone;
    volatile u32 apic_seen = ~0u;     // its own local APIC's id register
    u64 stack = 0;
};

CpuRec g_cpu[sm::kMaxCpus];
volatile u32 g_online = 1;            // the BSP
u64 g_kernel_root, g_bsp_cr0, g_bsp_cr4;
volatile u32 g_lock;
volatile u32 g_owner = ~0u;
u32 g_depth;

// ACPI tables: RAM through the direct map, the rest through the MMIO window
struct AcpiMemory final : kos::boot::Memory {
    const u8* View(u64 pa, u32 len) override {
        if (!len || pa + len < pa) return nullptr;
        if (kos64_in_direct_map(pa, pa + len)) return reinterpret_cast<const u8*>(vm::kDirectMap + pa);
        const u64 va = kos64_firmware_map(pa, len);
        return va ? reinterpret_cast<const u8*>(va) : nullptr;
    }
    bool Read(u64 pa, void* out, u32 len) override {
        const u8* v = View(pa, len);
        if (!v) return false;
        for (u32 i = 0; i < len; ++i) static_cast<u8*>(out)[i] = v[i];
        return true;
    }
};

alignas(16) u8 g_topo_mem[sizeof(sm::Topology)];
alignas(16) u8 g_plan_mem[sizeof(sm::Plan)];

// The trampoline's own page tables: the kernel half shared, the trampoline
// page identity mapped read + execute. 0 on failure; frames[] to free.
u64 TrampolineTables(u64 page, u64 (&frames)[4]) {
    vm::Frames& pool = kos64_frames();
    for (u64& f : frames) {
        f = pool.Alloc();
        if (!f || f >= (1ull << 32)) return 0;                // a 32-bit CR3 load
        u64* t = reinterpret_cast<u64*>(vm::kDirectMap + f);
        for (u32 i = 0; i < vm::kEntries; ++i) t[i] = 0;
    }
    u64* pml4 = reinterpret_cast<u64*>(vm::kDirectMap + frames[0]);
    const u64* kernel = reinterpret_cast<const u64*>(vm::kDirectMap + (g_kernel_root & vm::kAddr));
    for (u32 i = vm::kEntries / 2; i < vm::kEntries; ++i) pml4[i] = kernel[i];
    pml4[vm::Index(page, 3)] = frames[1] | vm::kP | vm::kW;
    reinterpret_cast<u64*>(vm::kDirectMap + frames[1])[vm::Index(page, 2)] = frames[2] | vm::kP | vm::kW;
    reinterpret_cast<u64*>(vm::kDirectMap + frames[2])[vm::Index(page, 1)] = frames[3] | vm::kP | vm::kW;
    reinterpret_cast<u64*>(vm::kDirectMap + frames[3])[vm::Index(page, 0)] = page | vm::kP;   // R X, supervisor
    return frames[0];
}

template <typename T>
volatile T* Field(u8* page, const u8* sym) {
    return reinterpret_cast<volatile T*>(page + (sym - kos64_ap_tramp));
}

void PrintTopology(const sm::Topology& t, const sm::Plan& p, u32 bsp) {
    puts("KOS64: smp: ACPI ");
    puts(t.xsdt ? "XSDT " : "RSDT ");
    hex(t.root_pa);
    puts(" (");
    dec(t.tables);
    puts(" tables), MADT ");
    hex(t.madt_pa);
    puts(" (");
    dec(t.madt_bytes);
    puts(" bytes): ");
    dec(t.listed);
    puts(t.listed == 1 ? " processor listed, local APIC " : " processors listed, local APIC ");
    hex(t.lapic);
    puts(t.lapic_override ? " (override)" : "");
    puts(", ");
    dec(t.ioapics);
    puts(" I/O APIC, ");
    dec(t.overrides);
    puts(" interrupt overrides, ");
    dec(t.nmis);
    puts(" NMI entries");
    if (t.duplicates || t.over || t.unknown) {
        puts("; ");
        dec(t.duplicates);
        puts(" duplicates, ");
        dec(t.over);
        puts(" past the list, ");
        dec(t.unknown);
        puts(" unknown entries skipped");
    }
    puts("\n");
    for (u32 i = 0; i < t.count; ++i) {
        puts("KOS64: smp: MADT processor APIC ");
        dec(t.cpu[i].apic_id);
        puts(t.cpu[i].x2apic ? " (x2APIC entry)" : "");
        puts(": ");
        puts(sm::SkipText(p.why[i]));
        puts("\n");
    }
    if (!p.bsp_listed) {
        puts("KOS64: smp: the boot processor (APIC ");
        dec(bsp);
        puts(") is not in the MADT: the table is not trusted\n");
    }
}

// One AP: INIT, STARTUP, STARTUP again if it did not reach real mode, then
// up to 500 ms for it to report itself online.
u32 StartOne(CpuRec& c, u8* page, u64 page_pa) {
    *Field<u64>(page, kos64_ap_tramp_stack) = c.stack;
    *Field<u64>(page, kos64_ap_tramp_arg) = u64(&c);
    *Field<u32>(page, kos64_ap_tramp_alive) = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    c.stage = kSent;
    if (!kos64_lapic_ipi(sm::IcrDest(c.apic_id), sm::IcrInit())) return kNone;
    kos64_wait_ticks(1);                                     // 10 ms after INIT
    for (int sipi = 0; sipi < 2; ++sipi) {
        if (!kos64_lapic_ipi(sm::IcrDest(c.apic_id), sm::IcrStartup(page_pa))) return kSent;
        kos64_wait_ticks(1);                                 // more than the 200 us asked
        if (*Field<u32>(page, kos64_ap_tramp_alive)) break;
    }
    if (*Field<u32>(page, kos64_ap_tramp_alive) && c.stage < kRealMode) c.stage = kRealMode;
    const u64 end = kos64_pit_ticks() + 50;
    while (c.stage != kOnline && kos64_pit_ticks() < end) kos64_wait_ticks(1);
    return c.stage;
}

}  // namespace

// ---- the lock

extern "C" volatile u32 kos64_smp_halting;
volatile u32 kos64_smp_halting = 0;

extern "C" void kos64_kernel_enter(void) {
    const u32 me = kos64_cpu_index();
    if (g_owner == me) { ++g_depth; return; }   // a fault inside the kernel: it panics
    while (__atomic_exchange_n(&g_lock, 1u, __ATOMIC_ACQUIRE))
        while (g_lock) __asm__ volatile("pause");
    g_owner = me;
    g_depth = 1;
}
extern "C" void kos64_kernel_leave(void) {
    if (--g_depth) return;
    g_owner = ~0u;
    __atomic_store_n(&g_lock, 0u, __ATOMIC_RELEASE);
}
// For code outside an interrupt (the BSP's loops): interrupts off while held
extern "C" void kos64_kernel_lock(void) {
    __asm__ volatile("cli" ::: "memory");
    kos64_kernel_enter();
}
extern "C" void kos64_kernel_unlock(void) {
    kos64_kernel_leave();
    __asm__ volatile("sti" ::: "memory");
}

// A panic: every other CPU halts (an NMI reaches it even with interrupts
// off, spinning on the lock)
extern "C" void kos64_smp_stop_others(void) {
    if (g_online < 2 || kos64_smp_halting) return;
    kos64_smp_halting = 1;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    kos64_lapic_ipi(0, sm::IcrNmiOthers());
}

extern "C" u32 kos64_cpus_online(void) { return g_online; }
extern "C" u32 kos64_cpu_apic(u32 cpu) { return cpu < sm::kMaxCpus ? g_cpu[cpu].apic_id : 0; }

// ---- an AP, in the kernel's text, on its own stack

extern "C" [[noreturn]] void kos64_ap_main(CpuRec* c) {
    set_cr3(g_kernel_root);                       // off the trampoline tables
    // as the BSP, with the FPU/SSE bits process64.cpp sets on it: MP on, EM
    // and TS off, OSFXSR and OSXMMEXCPT
    set_cr0((g_bsp_cr0 & ~((1ull << 2) | (1ull << 3))) | (1ull << 1));
    set_cr4(g_bsp_cr4 | (1ull << 9) | (1ull << 10));
    c->stage = kLongMode;
    kos64_cpu_load(c->index);
    kos64_idt_load();
    const u32 mxcsr = 0x1F80;
    __asm__ volatile("fninit\n ldmxcsr %0" : : "m"(mxcsr));
    c->apic_seen = kos64_lapic_ap_start();
    __atomic_store_n(&c->stage, u32(kOnline), __ATOMIC_RELEASE);
    for (;;) __asm__ volatile("sti; hlt" ::: "memory");   // the idle loop: its timer schedules
}

// ---- the start

// Returns 0 only when the kernel must stop; a machine whose ACPI cannot be
// trusted, or with one CPU, goes on with the boot CPU.
extern "C" int kos64_smp_start(const char* /*cmdline*/) {
    const BootInfo& b = kos64_boot_record();
    g_kernel_root = cr3();
    g_bsp_cr0 = cr0();
    g_bsp_cr4 = cr4();
    const u32 bsp = kos64_lapic_id();
    g_cpu[0].apic_id = bsp;
    g_cpu[0].stage = kOnline;
    if (!kos64_lapic_va()) {
        puts("KOS64: smp: no local APIC: the boot CPU only\n");
        return 1;
    }
    sm::Topology& t = *new (g_topo_mem) sm::Topology();
    AcpiMemory mem;
    const sm::Error e = sm::Discover(mem, b.acpi, t);
    if (e != sm::Error::Ok) {
        puts("KOS64: smp: ACPI: ");
        puts(sm::ErrorText(e));
        puts(": the boot CPU only\n");
        return 1;
    }
    sm::Plan& p = *new (g_plan_mem) sm::Plan(sm::MakePlan(t, bsp));
    PrintTopology(t, p, bsp);
    const u64 lapic_msr = rdmsr(0x1B) & 0x000FFFFFFFFFF000ull;
    if (t.lapic != lapic_msr) {
        puts("KOS64: smp: the MADT's local APIC ");
        hex(t.lapic);
        puts(" is not the CPU's (");
        hex(lapic_msr);
        puts("): the boot CPU only\n");
        return 1;
    }
    if (!p.bsp_listed) return 1;
    if (!p.starts) {
        puts("KOS64: smp: no other processor to start: 1 CPU online\n");
        return 1;
    }

    const u64 page_pa = sm::Trampoline(b);
    if (!page_pa) {
        puts("KOS64: smp: no usable page below 1 MiB for the trampoline: the boot CPU only\n");
        return 1;
    }
    u64 frames[4] = {0, 0, 0, 0};
    const u64 tables = TrampolineTables(page_pa, frames);
    if (!tables) {
        for (u64 f : frames) if (f) kos64_frames().Free(f);
        puts("KOS64: error: smp: no frames below 4 GiB for the trampoline tables\n");
        return 0;
    }
    u8* page = reinterpret_cast<u8*>(vm::kDirectMap + page_pa);
    const u64 bytes = u64(kos64_ap_tramp_end - kos64_ap_tramp);
    for (u64 i = 0; i < vm::kPage; ++i) page[i] = i < bytes ? kos64_ap_tramp[i] : 0;
    *Field<u32>(page, kos64_ap_tramp_gdtr + 2) = u32(page_pa + u64(kos64_ap_tramp_gdt - kos64_ap_tramp));
    *Field<u32>(page, kos64_ap_tramp_far32) = u32(page_pa + u64(kos64_ap_tramp_pm32 - kos64_ap_tramp));
    *Field<u32>(page, kos64_ap_tramp_far64) = u32(page_pa + u64(kos64_ap_tramp_lm64 - kos64_ap_tramp));
    *Field<u32>(page, kos64_ap_tramp_cr3) = u32(tables);
    *Field<u32>(page, kos64_ap_tramp_efer) = (1u << 8) | (kos64_features().nx ? (1u << 11) : 0u);
    puts("KOS64: smp: trampoline at ");
    hex(page_pa);
    puts(" (STARTUP vector ");
    hex(page_pa >> 12);
    puts("), its own page tables at ");
    hex(tables);
    puts("; starting ");
    dec(p.starts);
    puts(p.starts == 1 ? " processor\n" : " processors\n");

    u32 started = 0, failed = 0;
    for (u32 k = 0; k < p.starts; ++k) {
        const u32 index = started + 1;
        CpuRec& c = g_cpu[index];
        c.index = index;
        c.apic_id = t.cpu[p.start[k]].apic_id;
        c.stack = kos64_cpu_prepare(index);
        if (!c.stack) {
            puts("KOS64: error: smp: no stacks for another CPU\n");
            ++failed;
            break;
        }
        const u32 stage = StartOne(c, page, page_pa);
        const bool ok = stage == kOnline && c.apic_seen == c.apic_id;
        puts("KOS64: smp: CPU ");
        dec(index);
        puts(" (APIC ");
        dec(c.apic_id);
        puts("): ");
        if (ok) {
            puts("INIT and STARTUP sent, reached the trampoline, long mode in the kernel's space, own TSS and IST "
                 "stacks, APIC id ");
            dec(c.apic_seen);
            puts(" read back from its own local APIC, its timer started: online\n");
            ++started;
            __atomic_store_n(&g_online, started + 1, __ATOMIC_RELEASE);
            continue;
        }
        if (stage == kOnline) {
            puts("its own local APIC says id ");
            dec(c.apic_seen);
            puts(": not the MADT's; not used\n");
        } else {
            puts(StageText(stage));
            puts("\n");
        }
        ++failed;
        if (stage >= kRealMode) break;    // it may still run: the next one cannot use the page
        c.stage = kNone;
    }
    // Every AP that got this far runs on the kernel's own tables now
    for (u64 f : frames) kos64_frames().Free(f);
    for (u64 i = 0; i < vm::kPage; ++i) page[i] = 0;

    // Detection is not execution: each AP's own timer must have run
    u64 before[sm::kMaxCpus];
    for (u32 i = 0; i < g_online; ++i) before[i] = kos64_lapic_ticks_of(i);
    kos64_wait_ticks(10);
    u32 ticking = 0;
    puts("KOS64: smp: local APIC timer ticks over 10 PIT ticks:");
    for (u32 i = 0; i < g_online; ++i) {
        const u64 d = kos64_lapic_ticks_of(i) - before[i];
        puts(" CPU ");
        dec(i);
        puts(" ");
        dec(d);
        ticking += d >= 3 && d <= 20;   // running at about the BSP's rate
    }
    puts("\n");
    puts("KOS64: smp: ");
    dec(g_online);
    puts(g_online == 1 ? " CPU online (" : " CPUs online (");
    dec(started);
    puts(" of ");
    dec(p.starts);
    puts(" started");
    if (failed) {
        puts(", ");
        dec(failed);
        puts(" failed");
    }
    puts("), ");
    dec(ticking);
    puts(ticking == g_online ? " with their own clock running\n" : " with their own clock running: not all\n");
    if (ticking != g_online) {
        puts("KOS64: error: smp: a CPU's local APIC timer does not run\n");
        return 0;
    }
    return 1;
}
