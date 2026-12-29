#include <common/panic.hpp>
#include <arch/x86/memory/tss.hpp>
#ifdef KOS_RING3_TSS_TEST
#include "ring3_tss_probe.hpp"
#endif
// smp.cpp - processor discovery and application-processor start-up.
#include <arch/x86/hardware/cpu/smp.hpp>
#include <memory/paging.hpp>
#include <process/scheduler.hpp>
#include <process/thread.h>
#include <process/thread_manager.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>

using namespace kos::common;
using namespace kos::memory;
using namespace kos::process;
using kos::console::Logger;

extern "C" {
    extern uint8_t ap_trampoline_start[];
    extern uint8_t ap_trampoline_end[];
    extern uint8_t ap_tr_data[];
    void ap_main(uint32_t cpu);
}

namespace kos {
namespace arch {
namespace x86 {
namespace smp {
namespace xtss = kos::arch::x86::tss;

PerCpu g_cpus[kMaxCpus];
volatile bool g_percpu_ready = false;
volatile uint32_t g_tlb_generation = 0;

namespace {

constexpr uint32_t kTrampoline = 0x8000;
constexpr uint32_t kIdentityEnd = 64u * 1024u * 1024u;   // mapped by Paging::Init
constexpr uint32_t kApStack = 16u * 1024u;

// Local APIC registers (byte offsets)
constexpr uint32_t LAPIC_ID = 0x020;
constexpr uint32_t LAPIC_TPR = 0x080;
constexpr uint32_t LAPIC_EOI = 0x0B0;
constexpr uint32_t LAPIC_SVR = 0x0F0;
constexpr uint32_t LAPIC_ICR_LO = 0x300;
constexpr uint32_t LAPIC_ICR_HI = 0x310;
constexpr uint32_t LAPIC_LVT_TIMER = 0x320;
constexpr uint32_t LAPIC_TIMER_INIT = 0x380;
constexpr uint32_t LAPIC_TIMER_CUR = 0x390;
constexpr uint32_t LAPIC_TIMER_DIV = 0x3E0;

struct TrampolineData {          // layout of ap_tr_data in ap_trampoline.s
    uint32_t cr0, cr3, cr4, stack;
    uint32_t jump_offset;
    uint16_t jump_selector, pad0;
    uint32_t kernel_ds;
    uint16_t gdt_limit; uint32_t gdt_base; uint16_t pad1;
    uint16_t idt_limit; uint32_t idt_base; uint16_t pad2;
} __attribute__((packed));

struct DescriptorPointer { uint16_t limit; uint32_t base; } __attribute__((packed));

uint32_t s_detected = 1;
uint32_t s_apic_ids[kMaxCpus] = {0};
uint32_t s_lapic_phys = 0;
volatile uint32_t* s_lapic = nullptr;
uint32_t s_timer_count = 0;           // LAPIC timer count for one 10 ms tick
volatile uint32_t s_online = 1;
// One BSP-only request; online membership is fixed after successful startup.
// Per-CPU epochs (not recycled bit flags) disambiguate delayed/duplicate IPIs.
bool s_mmio_tlb_ready = false;
bool s_mmio_tlb_poisoned = false;
uint32_t s_mmio_tlb_sequence = 0;
uint32_t s_mmio_first = 0, s_mmio_pages = 0, s_mmio_targets = 0;
volatile uint32_t s_mmio_epoch = 0;
volatile uint32_t s_mmio_ack[kMaxCpus]{};
#ifdef KOS_RING3_SMP_TEST
volatile uint32_t s_mmio_probe_suppress = kMaxCpus;
MmioTlbResult s_mmio_last_probe_result{};
#endif
constexpr uint32_t kMmioAckPolls = 5000000u;
uint16_t s_gs_base_selector = 0;      // selector of g_cpus[0]'s segment
constexpr uint16_t kFirstTssIndex = xtss::kFirstGsIndex + kMaxCpus;
uint64_t s_gdt[kFirstTssIndex + kMaxCpus] __attribute__((aligned(8)));
xtss::TaskState s_tss[kMaxCpus] __attribute__((aligned(16)));

inline uint32_t lapic_read(uint32_t reg) { return s_lapic[reg / 4]; }
inline void lapic_write(uint32_t reg, uint32_t v) { s_lapic[reg / 4] = v; (void)s_lapic[LAPIC_ID / 4]; }

// ---------------------------------------------------------------- ACPI

// Identity-map [phys, phys+len) when it lies above the boot identity map.
// Returns false if a page there is already used for something else.
uint32_t s_temp_pages[32];
uint32_t s_temp_count = 0;
bool map_phys(uint32_t phys, uint32_t len) {
    if (len == 0) return true;
    uint32_t first = phys & ~0xFFFu;
    uint32_t last = (phys + len - 1) & ~0xFFFu;
    for (uint32_t p = first; ; p += 0x1000) {
        if (p >= kIdentityEnd) {
            uint32_t got = (uint32_t)Paging::GetPhys((virt_addr_t)p);
            if (!got) {
                Paging::MapPage((virt_addr_t)p, (phys_addr_t)p, Paging::Present);
                if (s_temp_count < 32) s_temp_pages[s_temp_count++] = p;
            } else if ((got & ~0xFFFu) != p) {
                return false;
            }
        }
        if (p == last) break;
    }
    return true;
}
void unmap_temp() {
    for (uint32_t i = 0; i < s_temp_count; ++i) Paging::UnmapPage((virt_addr_t)s_temp_pages[i]);
    s_temp_count = 0;
}

bool checksum_ok(const uint8_t* p, uint32_t len) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < len; ++i) sum = (uint8_t)(sum + p[i]);
    return sum == 0;
}

const uint8_t* find_rsdp_in(uint32_t start, uint32_t len) {
    for (uint32_t a = start; a + 20 <= start + len; a += 16) {
        const uint8_t* p = (const uint8_t*)a;
        if (p[0] == 'R' && p[1] == 'S' && p[2] == 'D' && p[3] == ' ' &&
            p[4] == 'P' && p[5] == 'T' && p[6] == 'R' && p[7] == ' ' && checksum_ok(p, 20))
            return p;
    }
    return nullptr;
}

const uint8_t* find_rsdp() {
    const uint32_t ebda = (uint32_t)(*(const uint16_t*)0x40E) << 4;
    if (ebda >= 0x80000 && ebda < 0xA0000) {
        if (const uint8_t* p = find_rsdp_in(ebda, 1024)) return p;
    }
    return find_rsdp_in(0xE0000, 0x20000);
}

// Map a whole ACPI table (header first, then its length).
const uint8_t* map_table(uint32_t phys) {
    if (!phys || !map_phys(phys, 36)) return nullptr;
    const uint32_t len = *(const uint32_t*)(phys + 4);
    if (len < 36 || len > 0x10000 || !map_phys(phys, len)) return nullptr;
    return (const uint8_t*)phys;
}

bool sig_is(const uint8_t* t, const char* s) {
    return t[0] == s[0] && t[1] == s[1] && t[2] == s[2] && t[3] == s[3];
}

const uint8_t* find_madt(const uint8_t* rsdp) {
    const uint8_t rev = rsdp[15];
    uint32_t root = *(const uint32_t*)(rsdp + 16);
    uint32_t entry_size = 4;
    if (rev >= 2) {
        const uint32_t xsdt_lo = *(const uint32_t*)(rsdp + 24);
        const uint32_t xsdt_hi = *(const uint32_t*)(rsdp + 28);
        if (xsdt_lo && !xsdt_hi) { root = xsdt_lo; entry_size = 8; }
    }
    const uint8_t* rt = map_table(root);
    if (!rt) return nullptr;
    const uint32_t len = *(const uint32_t*)(rt + 4);
    for (uint32_t off = 36; off + entry_size <= len; off += entry_size) {
        const uint32_t lo = *(const uint32_t*)(rt + off);
        if (entry_size == 8 && *(const uint32_t*)(rt + off + 4)) continue;   // above 4 GiB
        const uint8_t* t = map_table(lo);
        if (t && sig_is(t, "APIC")) return t;
    }
    return nullptr;
}

void parse_madt(const uint8_t* madt) {
    s_lapic_phys = *(const uint32_t*)(madt + 36);
    const uint32_t len = *(const uint32_t*)(madt + 4);
    uint32_t n = 0;
    for (uint32_t off = 44; off + 2 <= len; ) {
        const uint8_t type = madt[off], elen = madt[off + 1];
        if (elen < 2) break;
        if (type == 0 && elen >= 8) {                     // processor local APIC
            const uint32_t flags = *(const uint32_t*)(madt + off + 4);
            if ((flags & 1u) && n < kMaxCpus) s_apic_ids[n++] = madt[off + 3];
        } else if (type == 5 && elen >= 12) {             // local APIC address override
            const uint32_t lo = *(const uint32_t*)(madt + off + 4);
            if (!*(const uint32_t*)(madt + off + 8)) s_lapic_phys = lo;
        }
        off += elen;
    }
    if (n) s_detected = n;
}

// ---------------------------------------------------------------- helpers

uint64_t make_descriptor(uint32_t base, uint32_t limit, uint8_t access, uint8_t flags) {
    uint64_t d = limit & 0xFFFFu;
    d |= (uint64_t)(base & 0xFFFFFFu) << 16;
    d |= (uint64_t)access << 40;
    d |= (uint64_t)((limit >> 16) & 0xFu) << 48;
    d |= (uint64_t)(flags & 0xFu) << 52;
    d |= (uint64_t)(base >> 24) << 56;
    return d;
}

void wait_ticks(uint32_t ticks) {
    if (!g_scheduler) return;
    const uint32_t until = g_scheduler->GetCurrentTick() + ticks;
    while ((int32_t)(g_scheduler->GetCurrentTick() - until) < 0) asm volatile("sti; hlt" ::: "memory");
}

bool wait_icr_idle() {
    for (uint32_t i = 0; i < 1000000u; ++i) {
        if (!(lapic_read(LAPIC_ICR_LO) & (1u << 12))) return true;
        asm volatile("pause");
    }
    return false;
}

void send_ipi(uint32_t apic_id, uint32_t low) {
    wait_icr_idle();
    lapic_write(LAPIC_ICR_HI, apic_id << 24);
    lapic_write(LAPIC_ICR_LO, low);
    wait_icr_idle();
}

} // namespace

IdleClock g_idle_clock[kMaxCpus];

void SendWake(uint32_t cpu) {
    if (cpu >= kMaxCpus || !g_cpus[cpu].online || !g_percpu_ready || cpu == CurrentCpu()) return;
    __atomic_fetch_add(&g_idle_clock[CurrentCpu()].ipi_sent, 1u, __ATOMIC_RELAXED);
    // One ICR per CPU: keep an interrupt on this CPU from sending in between
    uint32_t flags;
    asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    send_ipi(g_cpus[cpu].apic_id, 0x4000u | kWakeVector);     // fixed delivery, assert
    asm volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
}

namespace {
void invalidate_mmio_pages(uint32_t first, uint32_t pages) {
    for (uint32_t i = 0; i < pages; ++i)
        asm volatile("invlpg (%0)" :: "r"(first + i * PAGE_SIZE) : "memory");
}

uint32_t mmio_ack_mask(uint32_t epoch, uint32_t targets) {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < kMaxCpus; ++i)
        if ((targets & (1u << i)) &&
            __atomic_load_n(&s_mmio_ack[i], __ATOMIC_ACQUIRE) == epoch)
            mask |= 1u << i;
    return mask;
}
} // namespace

void HandleMmioTlbIpi() {
    if (!g_percpu_ready) return;
    const uint32_t cpu = CurrentCpu();
    const uint32_t epoch = __atomic_load_n(&s_mmio_epoch, __ATOMIC_ACQUIRE);
    if (!epoch || cpu >= kMaxCpus || cpu == 0 ||
        __atomic_load_n(&s_mmio_ack[cpu], __ATOMIC_RELAXED) == epoch) return;
    if (!(s_mmio_targets & (1u << cpu))) return;
#ifdef KOS_RING3_SMP_TEST
    if (__atomic_load_n(&s_mmio_probe_suppress, __ATOMIC_RELAXED) == cpu) return;
#endif
    invalidate_mmio_pages(s_mmio_first, s_mmio_pages);
    __atomic_store_n(&s_mmio_ack[cpu], epoch, __ATOMIC_RELEASE);
}

bool CanInvalidateMmioWindow() {
    uint32_t flags;
    asm volatile("pushfl; popl %0" : "=r"(flags) :: "memory");
    return (flags & 0x200u) && g_percpu_ready && CurrentCpu() == 0 &&
           !This().irq_depth && s_mmio_tlb_ready && !s_mmio_tlb_poisoned &&
           s_mmio_tlb_sequence != 0xffffffffu;
}

MmioTlbResult InvalidateMmioWindow(uint32_t first, uint32_t pages) {
    constexpr uint32_t base = Paging::BootMmioBase;
    constexpr uint32_t bytes = Paging::BootMmioCapacity;
    if ((first & (PAGE_SIZE - 1)) || first < base || first >= base + bytes ||
        !pages || pages > (base + bytes - first) / PAGE_SIZE)
        return {MmioTlbStatus::Invalid, 0, 0, 0};

    uint32_t flags;
    asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    // Requests must not originate from an IRQ, AP, or an IRQ-off critical
    // section. No locks may be held by the caller when invoking this API.
    MmioTlbResult result{MmioTlbStatus::Unavailable, 0, 0, 0};
    if ((flags & 0x200u) && g_percpu_ready && CurrentCpu() == 0 &&
        !This().irq_depth && s_mmio_tlb_ready) {
        if (s_mmio_tlb_poisoned || s_mmio_tlb_sequence == 0xffffffffu) {
            result.status = MmioTlbStatus::Poisoned;
        } else {
            const uint32_t count = OnlineCount();
            // The readiness gate requires every detected CPU to have started.
            // There is no hotplug, hence no new CPU can join this target set.
            const uint32_t targets = (1u << count) - 1u;
            const uint32_t epoch = ++s_mmio_tlb_sequence;
            s_mmio_first = first;
            s_mmio_pages = pages;
            s_mmio_targets = targets;
            __atomic_store_n(&s_mmio_epoch, epoch, __ATOMIC_RELEASE);
            invalidate_mmio_pages(first, pages);
            __atomic_store_n(&s_mmio_ack[0], epoch, __ATOMIC_RELEASE);
            bool delivered = true;
            for (uint32_t cpu = 1; cpu < count; ++cpu) {
                // With IF=0 the BSP owns its local ICR pair. A busy ICR is an
                // error, not permission to overwrite a pending interrupt.
                if (!s_lapic || !wait_icr_idle()) { delivered = false; break; }
                lapic_write(LAPIC_ICR_HI, g_cpus[cpu].apic_id << 24);
                lapic_write(LAPIC_ICR_LO, 0x4000u | kMmioTlbVector);
                if (!wait_icr_idle()) { delivered = false; break; }
            }
            uint32_t ack = mmio_ack_mask(epoch, targets);
            if (delivered) {
                for (uint32_t i = 0; i < kMmioAckPolls && ack != targets; ++i) {
                    asm volatile("pause" ::: "memory");
                    ack = mmio_ack_mask(epoch, targets);
                }
            }
            result = { !delivered ? MmioTlbStatus::DeliveryFailed :
                        ack == targets ? MmioTlbStatus::Complete : MmioTlbStatus::Timeout,
                        epoch, targets, ack };
            // Do not overwrite or reuse an outstanding request on failure.
            // Late IPIs may finish it, but only reboot can restore admission.
            if (result.status != MmioTlbStatus::Complete) s_mmio_tlb_poisoned = true;
        }
    }
#ifdef KOS_RING3_SMP_TEST
    s_mmio_last_probe_result=result;
#endif
    asm volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
    return result;
}

#ifdef KOS_RING3_SMP_TEST
MmioTlbResult LastMmioTlbResultForProbe() { return s_mmio_last_probe_result; }
void SuppressMmioTlbAckForProbe(uint32_t cpu) {
    __atomic_store_n(&s_mmio_probe_suppress, cpu, __ATOMIC_RELAXED);
}
#endif

namespace {

// Measure how many LAPIC timer counts (divide by 16) elapse in one PIT tick.
void calibrate_timer() {
    lapic_write(LAPIC_TIMER_DIV, 0x3);
    lapic_write(LAPIC_LVT_TIMER, 0x10000u | kLapicTimerVector);   // masked, one-shot
    wait_ticks(1);                                                // align on a tick
    lapic_write(LAPIC_TIMER_INIT, 0xFFFFFFFFu);
    wait_ticks(10);
    const uint32_t elapsed = 0xFFFFFFFFu - lapic_read(LAPIC_TIMER_CUR);
    lapic_write(LAPIC_TIMER_INIT, 0);
    s_timer_count = elapsed / 10u;
    if (s_timer_count < 1000u) s_timer_count = 1000u;
}

void install_percpu_gdt() {
    DescriptorPointer cur;
    asm volatile("sgdt %0" : "=m"(cur));
    const uint64_t* old = (const uint64_t*)cur.base;
    uint32_t old_entries = (cur.limit + 1u) / 8u;
    if (old_entries > 4) old_entries = 4;
    for (uint32_t i = 0; i < 4; ++i) s_gdt[i] = i < old_entries ? old[i] : 0;
    // Keep the boot selectors, but SS0 must cover the guarded kernel
    // stack arena above the legacy 64 MiB segment limit.
    s_gdt[xtss::kKernelCodeIndex] = make_descriptor(0, 0xFFFFFu, 0x9A, 0xC);
    s_gdt[xtss::kKernelDataIndex] = make_descriptor(0, 0xFFFFFu, 0x92, 0xC);
    s_gdt[xtss::kUserCodeIndex] = make_descriptor(0, 0xFFFFFu, 0xFA, 0xC);
    s_gdt[xtss::kUserDataIndex] = make_descriptor(0, 0xFFFFFu, 0xF2, 0xC);
    for (uint32_t i = 0; i < kMaxCpus; ++i) {
        s_gdt[xtss::kFirstGsIndex + i] = make_descriptor((uint32_t)&g_cpus[i], 0xFFFFFu, 0x92, 0xC);
        // Present, DPL 0, available 32-bit TSS, byte granularity.
        s_tss[i].io_map_base = sizeof(xtss::TaskState);
        s_gdt[kFirstTssIndex + i] = make_descriptor((uint32_t)&s_tss[i],
                                                    sizeof(xtss::TaskState) - 1, 0x89, 0);
    }
    DescriptorPointer np = {(uint16_t)(sizeof(s_gdt) - 1), (uint32_t)s_gdt};
    asm volatile("lgdt %0" :: "m"(np) : "memory");
    s_gs_base_selector = xtss::kFirstGsIndex * 8;
}

void load_tss(uint32_t cpu) {
    s_tss[cpu].ss0 = xtss::kKernelData;
    s_tss[cpu].esp0 = 0;  // kernel-only tasks never enter from CPL3
    const uint16_t sel = (kFirstTssIndex + cpu) << 3;
    asm volatile("ltr %0" :: "r"(sel) : "memory");
}

void load_gs(uint32_t cpu) {
    const uint16_t sel = GsSelector(cpu);
    asm volatile("movw %0, %%gs" :: "r"(sel) : "memory");
}

void ap_idle_loop() {
    for (;;) {
        if (g_scheduler && g_scheduler->HasOtherReadyTask()) SchedulerAPI::YieldThread();
        else IdleHalt();
    }
}

bool start_ap(uint32_t cpu) {
    PerCpu& c = g_cpus[cpu];
    // The idle thread's stack doubles as the start-up stack: the AP adopts
    // the context it is running in as that thread.
    char name[16] = "idle-cpu";
    name[8] = (char)('0' + cpu / 10); name[9] = (char)('0' + cpu % 10); name[10] = 0;
    if (cpu < 10) { name[8] = (char)('0' + cpu); name[9] = 0; }
    Thread* idle = ThreadFactory::CreateThread(g_scheduler->AllocateTaskId(), (void*)&ap_idle_loop,
                                               kApStack, PRIORITY_IDLE, name);
    if (!idle) return false;
    idle->cpu_affinity = (int8_t)cpu;
    c.idle = idle;

    uint32_t* top = (uint32_t*)(((uint32_t)idle->stack_base + idle->stack_size) & ~0xFu);
    *--top = cpu;           // argument
    *--top = 0;             // return address (ap_main never returns)

    TrampolineData* d = (TrampolineData*)(kTrampoline + (uint32_t)(ap_tr_data - ap_trampoline_start));
    uint32_t v;
    asm volatile("mov %%cr0, %0" : "=r"(v)); d->cr0 = v;
    d->cr3 = kos::memory::AddressSpace::KernelDirectory();   // not a program's
    asm volatile("mov %%cr4, %0" : "=r"(v)); d->cr4 = v;
    d->stack = (uint32_t)top;
    d->jump_offset = (uint32_t)&ap_main;
    asm volatile("mov %%cs, %0" : "=r"(v)); d->jump_selector = (uint16_t)v;
    asm volatile("mov %%ds, %0" : "=r"(v)); d->kernel_ds = v & 0xFFFF;
    DescriptorPointer g, i;
    asm volatile("sgdt %0" : "=m"(g));
    asm volatile("sidt %0" : "=m"(i));
    d->gdt_limit = g.limit; d->gdt_base = g.base;
    d->idt_limit = i.limit; d->idt_base = i.base;

    const uint32_t apic = c.apic_id;
    send_ipi(apic, 0x0000C500u);            // INIT, level assert
    wait_ticks(1);
    send_ipi(apic, 0x00008500u);            // INIT de-assert (old CPUs)
    wait_ticks(1);
    for (int attempt = 0; attempt < 2 && !c.online; ++attempt) {
        send_ipi(apic, 0x00004600u | (kTrampoline >> 12));   // STARTUP
        for (int t = 0; t < 20 && !c.online; ++t) wait_ticks(1);
    }
    for (int t = 0; t < 80 && !c.online; ++t) wait_ticks(1);
    if (!c.online) {
        c.idle = nullptr;
        ThreadFactory::DestroyThread(idle);
        return false;
    }
    if (g_thread_manager)
        g_thread_manager->RegisterThread(idle, THREAD_IDLE, idle->GetName(), 0, true);
    return true;
}

} // namespace

uint32_t DetectedCount() { return s_detected; }
uint32_t OnlineCount() { return s_online; }
uint16_t GsSelector(uint32_t cpu) { return (uint16_t)(s_gs_base_selector + cpu * 8u); }

// Entry assembly calls this before touching GS. Keep this helper off
// scheduler/console/CurrentCpu paths; it may run with a user or null GS.
extern "C" uint32_t kos_smp_entry_gs() {
    if (!g_percpu_ready) return 0;
    if (!s_lapic) return GsSelector(0); // no AP started on the single-CPU path
    const auto id = lapic_read(LAPIC_ID) >> 24;
    for (uint32_t cpu = 0; cpu < s_detected && cpu < kMaxCpus; ++cpu)
        if (g_cpus[cpu].apic_id == id) return GsSelector(cpu);
    return 0;
}

void SetEntryThread(const kos::process::Thread* thread) {
    if (!g_percpu_ready) return;
    // Only the local CPU writes its TSS; scheduling calls with IRQs off.
    // The test path does the same. Clear on kernel-only/idle contexts.
    s_tss[CurrentCpu()].esp0 = thread ? thread->EntryStackTop() : 0;
}

void LapicEoi() {
    if (s_lapic) s_lapic[LAPIC_EOI / 4] = 0;
}

void Detect() {
    for (uint32_t i = 0; i < kMaxCpus; ++i) g_cpus[i].index = i;
    const uint8_t* rsdp = find_rsdp();
    if (rsdp) {
        if (const uint8_t* madt = find_madt(rsdp)) parse_madt(madt);
    }
    unmap_temp();
    if (!s_lapic_phys) s_lapic_phys = 0xFEE00000u;
    for (uint32_t i = 0; i < s_detected; ++i) g_cpus[i].apic_id = s_apic_ids[i];

    char msg[64];
    kos::sys::snprintf(msg, sizeof(msg), "SMP: %u processor(s) in ACPI MADT%s", s_detected,
                       rsdp ? "" : " (no ACPI: assuming 1)");
    Logger::Log(msg);
}

void StartAps() {
    // All boot-only mappings must be gone before another CPU can cache them.
    if (!Paging::SealBootMmio()) kos::kernel::Panic("Boot MMIO lease still active before SMP");
    // Per-CPU segments: CurrentCpu() reads %gs:0 from here on.
    install_percpu_gdt();
    g_cpus[0].online = 1;
    load_gs(0);
    load_tss(0);
    g_percpu_ready = true;
#ifdef KOS_RING3_TSS_TEST
    RunRing3TssProbe(0, kFirstTssIndex << 3, s_tss[0]);
#endif

    if (s_detected < 2) { s_mmio_tlb_ready = true; return; }

    // Local APIC of the BSP (needed to send the start-up IPIs).
    for (uint32_t off = 0; off < 0x1000; off += 0x1000)
        Paging::MapPage((virt_addr_t)(s_lapic_phys + off), (phys_addr_t)(s_lapic_phys + off),
                        Paging::Present | Paging::RW | Paging::CacheDisable | Paging::WriteThrough);
    s_lapic = (volatile uint32_t*)s_lapic_phys;
    const uint32_t bsp_apic = lapic_read(LAPIC_ID) >> 24;
    lapic_write(LAPIC_SVR, lapic_read(LAPIC_SVR) | 0x100u | kSpuriousVector);

    // Put the BSP first; the other entries become CPUs 1..n-1.
    uint32_t order[kMaxCpus], n = 0;
    order[n++] = bsp_apic;
    for (uint32_t i = 0; i < s_detected; ++i)
        if (s_apic_ids[i] != bsp_apic && n < kMaxCpus) order[n++] = s_apic_ids[i];
    for (uint32_t i = 0; i < n; ++i) g_cpus[i].apic_id = order[i];

    calibrate_timer();

    // Copy the trampoline (low memory below 1 MiB is reserved in the PMM).
    const uint32_t size = (uint32_t)(ap_trampoline_end - ap_trampoline_start);
    uint8_t* dst = (uint8_t*)kTrampoline;
    for (uint32_t i = 0; i < size; ++i) dst[i] = ap_trampoline_start[i];

    uint32_t online = 1;
    for (uint32_t cpu = 1; cpu < n; ++cpu) {
        // CPUs come up in order so that CPU indices stay dense.
        if (!start_ap(cpu)) {
            char msg[64];
            kos::sys::snprintf(msg, sizeof(msg), "SMP: CPU %u (APIC %u) did not start", cpu, g_cpus[cpu].apic_id);
            Logger::Log(msg);
            break;
        }
        online = cpu + 1;
        s_online = online;
    }
    s_mmio_tlb_ready = online == s_detected;
    char msg[80];
    kos::sys::snprintf(msg, sizeof(msg), "SMP: %u of %u CPUs online (LAPIC timer %u counts/tick)",
                       online, s_detected, s_timer_count);
    Logger::Log(msg);
}

} // namespace smp
} // namespace x86
} // namespace arch
} // namespace kos

using namespace kos::arch::x86::smp;

// First C code an AP runs (on its idle thread's stack, interrupts off).
extern "C" void ap_main(uint32_t cpu) {
    PerCpu& c = g_cpus[cpu];
    {
        const uint16_t sel = GsSelector(cpu);
        asm volatile("movw %0, %%gs" :: "r"(sel) : "memory");
    }
    load_tss(cpu);
    asm volatile("fninit");
    c.tlb_generation = g_tlb_generation;      // CR3 was just loaded
    lapic_write(LAPIC_SVR, 0x100u | kSpuriousVector);
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_TIMER_DIV, 0x3);
    lapic_write(LAPIC_LVT_TIMER, 0x20000u | kLapicTimerVector);   // periodic
    lapic_write(LAPIC_TIMER_INIT, s_timer_count);

    if (g_scheduler) g_scheduler->AdoptCurrentContext(c.idle, cpu);
#ifdef KOS_RING3_TSS_TEST
    RunRing3TssProbe(cpu, (kFirstTssIndex + cpu) << 3, s_tss[cpu]);
#endif
    __sync_synchronize();
    c.online = 1;
    ap_idle_loop();
}
