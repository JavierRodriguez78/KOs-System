// The x86-64 kernel's own address space (#383), built with the rules of
// kernel/include/memory/vm64.hpp, then checked on the CPU itself.
//
// 1. Features from CPUID: NX (EFER.NXE), PGE, SMEP, SMAP; only what the CPU
//    has is used or claimed.
// 2. A fresh space: the image page by page (text RX, rodata R, data/bss RW
//    NX), the direct map of RAM (2 MiB pages where aligned), the MMIO
//    regions (local APIC, framebuffer), kernel stacks above guard pages.
//    The low half stays empty: no identity map, no page 0.
// 3. Audit, then CR3: the boot tables and the identity map are gone. CR0.WP
//    on, so the kernel cannot write its own read-only pages either.
// 4. GDT with Ring 3 segments and a TSS (RSP0, IST1 for #PF and #DF, so a
//    stack overflow into a guard is reported, not a triple fault).
// 5. Probes: each access that must fault is made under kos64_probe and the
//    fault checked (vector, error code, CR2), from Ring 0 and from a Ring 3
//    program in its own space; then the program's space is destroyed and
//    every frame must be back.
#include <boot/boot_info.hpp>
#include <memory/vm64.hpp>
#include <smp/x64_smp.hpp>

extern "C" {
#include "serial64.h"
}

namespace vm = kos::vm64;
namespace smp = kos::x64smp;
using kos::boot::BootInfo;
using kos::boot::Type;
using u64 = kos::common::uint64_t;
using u32 = kos::common::uint32_t;
using u16 = kos::common::uint16_t;
using u8 = kos::common::uint8_t;

const BootInfo& kos64_boot_record();

extern "C" {
extern char kos_text_start[], kos_text_end[], kos_rodata_start[], kos_rodata_end[], kos_data_start[], kernel_end[];
struct kos64_fault { u64 vector, error, cr2, rip, cs; };
extern kos64_fault kos64_last_fault;
int kos64_probe(void (*fn)(void*), void* arg);
void kos64_enter_user(u64 rip, u64 rsp, u64 rdi, u64 rsi, u64 rflags);
void kos64_call_on_stack(u64 top, void (*fn)(void*), void* arg);
extern char kos64_user_blob[], kos64_user_blob_end[], kos64_user_read[], kos64_user_write[], kos64_user_jump[];
void kos64_idt_ist(int vector, int ist);
void kos64_after_vm(const char* cmdline);
u32 kos64_cpu_index(void);
u64 kos64_heap_grow(u64 bytes);
}

void* operator new(unsigned long, void* p) noexcept { return p; }

namespace {

constexpr u64 kKernelVma = vm::kKernelBase;
constexpr u64 kEarlyLimit = 1ull << 30;   // frames come from the boot identity map's reach

// ---- CPU

inline void cpuid(u32 leaf, u32 sub, u32& a, u32& b, u32& c, u32& d) {
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(sub));
}
inline u64 rdmsr(u32 msr) {
    u32 lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (u64(hi) << 32) | lo;
}
inline void wrmsr(u32 msr, u64 v) { __asm__ volatile("wrmsr" : : "c"(msr), "a"(u32(v)), "d"(u32(v >> 32))); }
inline u64 cr0() { u64 v; __asm__ volatile("mov %%cr0, %0" : "=r"(v)); return v; }
inline u64 cr3() { u64 v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v; }
inline u64 cr4() { u64 v; __asm__ volatile("mov %%cr4, %0" : "=r"(v)); return v; }
inline void set_cr0(u64 v) { __asm__ volatile("mov %0, %%cr0" : : "r"(v) : "memory"); }
inline void set_cr3(u64 v) { __asm__ volatile("mov %0, %%cr3" : : "r"(v) : "memory"); }
inline void set_cr4(u64 v) { __asm__ volatile("mov %0, %%cr4" : : "r"(v) : "memory"); }

void puts(const char* s) { kos64_puts(s); }
void hex(u64 v) { kos64_put_hex(v); }
void dec(u64 v) { kos64_put_dec(v); }

// ---- frames: the boot allocator, plus a free list kept in the freed frames

struct FramePool final : vm::Frames, vm::Phys {
    kos::boot::EarlyFrames early;
    u64 offset = 0;          // 0: identity (boot tables); kDirectMap after the switch
    u64 free_head = 0, in_use = 0;
    u64* Table(u64 pa) override { return reinterpret_cast<u64*>(pa + offset); }
    u64 Alloc() override {
        u64 pa = free_head;
        if (pa) free_head = *Table(pa);
        else pa = early.Alloc();
        if (pa) ++in_use;
        return pa;
    }
    void Free(u64 pa) override {
        *Table(pa) = free_head;
        free_head = pa;
        --in_use;
    }
};

// Storage without constructors at boot (no global constructors run here)
alignas(16) u8 g_pool_mem[sizeof(FramePool)];
alignas(16) u8 g_space_mem[sizeof(vm::Space)];
alignas(16) u8 g_mmio_mem[sizeof(vm::MmioWindow)];
alignas(16) u8 g_stacks_mem[sizeof(vm::StackArea)];
FramePool* g_pool;
vm::StackArea* g_stacks;
vm::Space* g_kernel;
vm::MmioWindow* g_mmio;
vm::Features g_feat;

// ---- the boot map

bool IsRamType(Type t) {
    switch (t) {
    case Type::Usable: case Type::AcpiReclaimable: case Type::AcpiNvs: case Type::LowMemory:
    case Type::BootInfo: case Type::Module: case Type::Kernel: return true;
    default: return false;
    }
}
bool TouchesRam(void*, u64 first, u64 end) {
    const BootInfo& b = kos64_boot_record();
    for (u32 i = 0; i < b.map_count; ++i)
        if (IsRamType(b.map[i].type) && b.map[i].first < end && first < b.map[i].end) return true;
    return false;
}
// A user page's frame must be usable RAM handed out by the pool.
bool Attributed(void*, u64 pa) {
    const BootInfo& b = kos64_boot_record();
    for (u32 i = 0; i < b.map_count; ++i)
        if (b.map[i].type == Type::Usable && b.map[i].first <= pa && pa + vm::kPage <= b.map[i].end) return pa < kEarlyLimit;
    return false;
}

bool Check(const char* what, vm::Error e) {
    if (e == vm::Error::Ok) return true;
    puts("KOS64: error: vm: ");
    puts(what);
    puts(": ");
    puts(vm::ErrorName(e));
    puts("\n");
    return false;
}

bool MapImage() {
    const u64 t0 = u64(kos_text_start) & ~(vm::kPage - 1), t1 = (u64(kos_text_end) + vm::kPage - 1) & ~(vm::kPage - 1);
    const u64 r0 = u64(kos_rodata_start), r1 = (u64(kos_rodata_end) + vm::kPage - 1) & ~(vm::kPage - 1);
    const u64 d0 = u64(kos_data_start), d1 = u64(kernel_end);
    if (!Check("immutable physical image", g_kernel->ReserveKernelImageReadOnly(t0 - kKernelVma, r1 - t0))) return false;
    if (!Check("kernel text", g_kernel->Map(t0, t0 - kKernelVma, t1 - t0, vm::kRead | vm::kExec | vm::kGlobal))) return false;
    if (r1 > r0 && !Check("kernel rodata", g_kernel->Map(r0, r0 - kKernelVma, r1 - r0, vm::kRead | vm::kGlobal))) return false;
    if (!Check("kernel data", g_kernel->Map(d0, d0 - kKernelVma, d1 - d0, vm::kRead | vm::kWrite | vm::kGlobal))) return false;
    puts("KOS64: vm: kernel image ");
    hex(t0);
    puts("-");
    hex(d1);
    puts(": text RX, rodata R, data RW");
    puts(g_feat.nx ? " NX\n" : " (no NX on this CPU: data executable)\n");
    return true;
}

// RAM ranges, rounded out to pages and merged, at kDirectMap + physical.
bool MapDirect() {
    const BootInfo& b = kos64_boot_record();
    u64 first = 0, end = 0, bytes = 0, ranges = 0;
    auto flush = [&]() -> bool {
        if (end <= first) return true;
        if (end > vm::kDirectMapEnd - vm::kDirectMap) return Check("direct map", vm::Error::OutOfRegion);
        if (!Check("direct map", g_kernel->MapDirectRam(first, end - first)))
            return false;
        bytes += end - first;
        ++ranges;
        return true;
    };
    for (u32 i = 0; i < b.map_count; ++i) {
        if (!IsRamType(b.map[i].type)) continue;
        const u64 f = b.map[i].first & ~(vm::kPage - 1), e = (b.map[i].end + vm::kPage - 1) & ~(vm::kPage - 1);
        if (f <= end && end) { if (e > end) end = e; continue; }   // touches the previous one: merge
        if (!flush()) return false;
        first = f;
        end = e;
    }
    if (!flush()) return false;
    puts("KOS64: vm: direct map ");
    hex(vm::kDirectMap);
    puts(": ");
    dec(ranges);
    puts(" RAM ranges, ");
    dec(bytes >> 20);
    puts(g_feat.nx ? " MiB, RW NX (kernel text/rodata R)\n" : " MiB, RW (kernel text/rodata R; no NX)\n");
    return true;
}

u64 g_lapic = 0, g_fb = 0;

bool MapDevices() {
    const BootInfo& b = kos64_boot_record();
    u32 a, bx, c, d;
    cpuid(1, 0, a, bx, c, d);
    if (d & (1u << 9)) {
        const u64 base = rdmsr(0x1B) & 0x000FFFFFFFFFF000ull;
        if (!Check("local APIC", g_mmio->Map("local APIC", base, 0x1000, TouchesRam, nullptr, g_lapic))) return false;
    }
    if (b.framebuffer.present && b.framebuffer.kind == 1 && b.framebuffer.Bytes()) {
        const vm::Error e = g_mmio->Map("framebuffer", b.framebuffer.address, b.framebuffer.Bytes(), TouchesRam, nullptr, g_fb);
        if (!Check("framebuffer", e)) return false;
    }
    for (u32 i = 0; i < g_mmio->Count(); ++i) {
        const vm::MmioRegion& r = (*g_mmio)[i];
        puts("KOS64: vm: mmio \"");
        puts(r.name);
        puts("\" ");
        hex(r.pa);
        puts(" -> ");
        hex(r.va);
        puts(" (");
        dec((r.bytes + 1023) >> 10);
        puts(g_feat.nx ? " KiB, uncached, supervisor, NX)\n" : " KiB, uncached, supervisor)\n");
    }
    return true;
}

// ---- GDT and TSS

struct __attribute__((packed)) Tss {
    u32 reserved0;
    u64 rsp[3];
    u64 reserved1;
    u64 ist[7];
    u64 reserved2;
    u16 reserved3, iomap;
};
static_assert(sizeof(Tss) == 104, "TSS layout");

// One GDT for every CPU (#387): the four segments, then a TSS descriptor
// per CPU (kernel/include/smp/x64_smp.hpp); each CPU has its own TSS, so its
// own RSP0 and IST stacks. STR tells a CPU which one it is.
alignas(16) Tss g_tss[smp::kMaxCpus];
alignas(16) u64 g_gdt[smp::kGdtEntries];
struct __attribute__((packed)) DescPtr { u16 limit; u64 base; };

void TssDescriptor(u32 cpu) {
    const u64 base = u64(&g_tss[cpu]), limit = sizeof(Tss) - 1;
    const u32 at = smp::TssSelector(cpu) / 8;
    g_gdt[at] = (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (0x89ull << 40) | (((base >> 24) & 0xFF) << 56);
    g_gdt[at + 1] = base >> 32;
}

// lgdt, the segments reloaded, ltr: this CPU's own TSS
void LoadTables(u32 cpu) {
    const DescPtr p{sizeof g_gdt - 1, u64(g_gdt)};
    const u16 tr = u16(smp::TssSelector(cpu));
    __asm__ volatile(
        "lgdt %0\n"
        "pushq $0x08\n"
        "leaq 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1: movw $0x10, %%ax\n"
        "movw %%ax, %%ds\n movw %%ax, %%es\n movw %%ax, %%ss\n"
        "ltr %1\n"
        : : "m"(p), "r"(tr) : "rax", "memory");
}

void FillTss(u32 cpu, u64 rsp0, const u64 (&ist)[4]) {
    Tss& t = g_tss[cpu];
    t.rsp[0] = rsp0;
    for (int i = 0; i < 4; ++i) t.ist[i] = ist[i];
    t.iomap = sizeof(Tss);   // no I/O bitmap: Ring 3 has no port access
    TssDescriptor(cpu);
}

// ist[n-1]: IST n. 1 #PF (a kernel stack overflow hits a guard), 2 #DF,
// 3 NMI, 4 #MC: each on a stack of its own, whatever stack was in use.
void LoadGdt(u64 rsp0, const u64 (&ist)[4]) {
    g_gdt[0] = 0;
    g_gdt[1] = 0x00AF9A000000FFFFull;   // 0x08 kernel code 64
    g_gdt[2] = 0x00CF92000000FFFFull;   // 0x10 kernel data
    g_gdt[3] = 0x00CFF2000000FFFFull;   // 0x18 user data (0x1b)
    g_gdt[4] = 0x00AFFA000000FFFFull;   // 0x20 user code 64 (0x23)
    FillTss(0, rsp0, ist);              // 0x28 the BSP's TSS, 16 bytes
    LoadTables(0);
    kos64_idt_ist(14, 1);
    kos64_idt_ist(8, 2);
    kos64_idt_ist(2, 3);
    kos64_idt_ist(18, 4);
}

// ---- probes

struct Probe {
    const char* name;
    void (*fn)(void*);
    void* arg;
};
u32 g_failed = 0, g_passed = 0;

void Report(const char* name, bool ok, const char* detail = nullptr) {
    puts("KOS64: vm probe ");
    puts(name);
    puts(": ");
    if (detail) puts(detail);
    else {
        const kos64_fault& f = kos64_last_fault;
        puts(f.vector == 14 ? "#PF" : f.vector == 13 ? "#GP" : f.vector == 6 ? "#UD" : "vector ");
        if (f.vector != 14 && f.vector != 13 && f.vector != 6) dec(f.vector);
        puts(" error ");
        hex(f.error);
        if (f.vector == 14) { puts(" CR2 "); hex(f.cr2); }
        puts((f.cs & 3) ? " (Ring 3)" : " (Ring 0)");
    }
    puts(ok ? ": PASS\n" : ": FAIL\n");
    if (ok) ++g_passed;
    else ++g_failed;
}

// Expect a fault: vector, error code (or ~0 for any), CR2 (or ~0 for any)
void Expect(const char* name, void (*fn)(void*), void* arg, u64 vector, u64 error, u64 cr2, u64 ring = 0) {
    kos64_last_fault = kos64_fault{~0ull, 0, 0, 0, 0};
    const int faulted = kos64_probe(fn, arg);
    if (!faulted) { Report(name, false, "no fault"); return; }
    const kos64_fault& f = kos64_last_fault;
    Report(name, f.vector == vector && (error == ~0ull || f.error == error) && (cr2 == ~0ull || f.cr2 == cr2) &&
                     (f.cs & 3) == ring);
}

u64 Read(u64 va) { u64 v; __asm__ volatile("movq (%1), %0" : "=r"(v) : "r"(va) : "memory"); return v; }
void ReadAt(void* p) { (void)Read(u64(p)); }
void WriteAt(void* p) { __asm__ volatile("movb $0x90, (%0)" : : "r"(p) : "memory"); }
void CallAt(void* p) { reinterpret_cast<void (*)()>(p)(); }

u8 g_ret_in_data[16] = {0xC3};                     // a "ret" in .data
const u64 g_rodata_word __attribute__((used)) = 0x4B4F5336;

u64 g_guard = 0;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winfinite-recursion"
__attribute__((noinline)) u64 Deep(u64 n) {
    volatile u8 pad[256];
    pad[0] = u8(n);
    return Deep(n + 1) + pad[0];
}
#pragma GCC diagnostic pop
void Overflow(void*) { (void)Deep(0); }
void ExecOnStack(void*) {
    volatile u8 code[16] = {0xC3};
    CallAt(const_cast<u8*>(code));
}

// Ring 3: one program, its own space, the kernel half shared supervisor-only
constexpr u64 kUserCode = 0x400000, kUserData = 0x600000, kUserStack = 0x7FF000;
struct UserTry { u64 entry, target; };
void RunUser(void* p) {
    const UserTry* t = static_cast<const UserTry*>(p);
    kos64_enter_user(t->entry, kUserStack + vm::kPage - 16, t->target, kUserData, 0x2);
}

// One program at a time (the probes here, the interrupt test of #384)
alignas(16) u8 g_user_mem[sizeof(vm::Space)];
vm::Space* g_user;
u64 g_user_frames_before;

}  // namespace

// A program's space: the probe code (traps.S) at kUserCode (RX), a data page
// (RW) and a stack page, the kernel half shared. Null on failure.
extern "C" volatile u64* kos64_user_create(u64* root) {
    FramePool& pool = *g_pool;
    g_user_frames_before = pool.in_use;
    g_user = new (g_user_mem) vm::Space(pool, pool, g_feat);
    bool ok = Check("user space", g_user->Create());
    if (ok) {
        ok = Check("share kernel half", g_user->ShareKernelHalf(*g_kernel)) &&
             Check("user code", g_user->MapFresh(kUserCode, vm::kPage, vm::kRead | vm::kExec | vm::kUser)) &&
             Check("user data", g_user->MapFresh(kUserData, vm::kPage, vm::kRead | vm::kWrite | vm::kUser)) &&
             Check("user stack", g_user->MapFresh(kUserStack, vm::kPage, vm::kRead | vm::kWrite | vm::kUser));
    }
    if (!ok) { g_user->Destroy(); return nullptr; }
    // The program's code, written through the direct map (never through
    // its user address: SMAP would rightly refuse that)
    u8* code = reinterpret_cast<u8*>(vm::kDirectMap + g_user->Query(kUserCode).pa);
    for (const char* s = kos64_user_blob; s < kos64_user_blob_end; ++s) *code++ = u8(*s);
    *root = g_user->Root();
    return reinterpret_cast<volatile u64*>(vm::kDirectMap + g_user->Query(kUserData).pa);
}
// The program's address of a probe entry (kos64_user_read...)
extern "C" u64 kos64_user_entry(const char* entry) { return kUserCode + u64(entry - kos64_user_blob); }
extern "C" u64 kos64_user_data(void) { return kUserData; }
extern "C" u64 kos64_user_stack_top(void) { return kUserStack + vm::kPage - 16; }
// Frees the program's space; true when every frame came back.
extern "C" int kos64_user_destroy(void) {
    g_user->Destroy();
    return g_pool->in_use == g_user_frames_before;
}
extern "C" u64 kos64_lapic_va(void) { return g_lapic; }

// For the processes (#385): frames, the kernel space, kernel stacks, RSP0
vm::Frames& kos64_frames() { return *g_pool; }
vm::Phys& kos64_phys() { return *g_pool; }
const vm::Space& kos64_kernel_space() { return *g_kernel; }
vm::Features kos64_features() { return g_feat; }
u64 kos64_frames_in_use() { return g_pool->in_use; }
u64 kos64_stack_alloc(u64 pages) { return g_stacks->Alloc(pages); }
extern "C" u32 kos64_cpu_index(void) {
    u16 tr;
    __asm__ volatile("str %0" : "=r"(tr));
    return smp::CpuOfTr(tr);
}
void kos64_set_rsp0(u64 top) { g_tss[kos64_cpu_index()].rsp[0] = top; }

// An AP's stacks (#387), all above guard pages: its idle stack (returned),
// a Ring 0 entry stack and its four IST stacks, in its own TSS. Before it is
// started: the kernel half only gains mappings, so no CPU holds a stale one.
u64 kos64_cpu_prepare(u32 cpu) {
    if (!cpu || cpu >= smp::kMaxCpus) return 0;
    vm::StackArea& stacks = *g_stacks;
    const u64 top = stacks.Alloc(8), rsp0 = stacks.Alloc(4);
    const u64 ist[4] = {stacks.Alloc(4), stacks.Alloc(4), stacks.Alloc(2), stacks.Alloc(2)};
    if (!top || !rsp0 || !ist[0] || !ist[1] || !ist[2] || !ist[3]) return 0;
    FillTss(cpu, rsp0, ist);
    return top;
}
// On the AP itself: the shared GDT, its own TSS
extern "C" void kos64_cpu_load(u32 cpu) { LoadTables(cpu); }

// ACPI tables outside RAM (#387): SeaBIOS keeps them in a "reserved" range,
// so they are not in the direct map. The whole range of the boot map that
// holds [pa, pa + bytes) goes into the MMIO window once (at most 1 MiB);
// RAM is refused (it is read through the direct map). The virtual address
// of pa, 0 when it cannot be mapped.
extern "C" u64 kos64_firmware_map(u64 pa, u64 bytes) {
    const BootInfo& b = kos64_boot_record();
    if (!bytes || pa + bytes < pa) return 0;
    static struct { u64 first, end, va; } maps[4];
    static u32 count;
    for (u32 i = 0; i < count; ++i)
        if (maps[i].first <= pa && pa + bytes <= maps[i].end) return maps[i].va + (pa - maps[i].first);
    u64 first = pa & ~(vm::kPage - 1), end = (pa + bytes + vm::kPage - 1) & ~(vm::kPage - 1);
    for (u32 i = 0; i < b.map_count; ++i) {
        const kos::boot::Range& r = b.map[i];
        if (r.first <= pa && pa + bytes <= r.end && !IsRamType(r.type) && r.end - r.first <= (1ull << 20)) {
            first = r.first & ~(vm::kPage - 1);
            end = (r.end + vm::kPage - 1) & ~(vm::kPage - 1);
            break;
        }
    }
    if (count == 4 || end - first > (1ull << 20)) return 0;
    u64 va = 0;
    if (g_mmio->Map("ACPI tables", first, end - first, TouchesRam, nullptr, va) != vm::Error::Ok) return 0;
    maps[count++] = {first, end, va};
    return va + (pa - first);
}
// A device's registers (#388): [pa, pa + bytes) of a PCI BAR into the MMIO
// window, uncached, never over RAM; anywhere in the physical address space
// (a 64-bit BAR above 4 GiB too). Its virtual address, 0 when refused.
extern "C" u64 kos64_mmio_map(const char* name, u64 pa, u64 bytes) {
    u64 va = 0;
    const vm::Error e = g_mmio->Map(name, pa, bytes, TouchesRam, nullptr, va);
    if (e != vm::Error::Ok) {
        puts("KOS64: vm: mmio \"");
        puts(name);
        puts("\" ");
        hex(pa);
        puts(" refused: ");
        puts(vm::ErrorName(e));
        puts("\n");
        return 0;
    }
    return va;
}
// The kernel heap (#389): fresh frames, RW, NX, appended at its top. The
// old top (the new memory's first byte), 0 when the region or RAM is full.
u64 g_heap_top = vm::kHeapBase;
extern "C" u64 kos64_heap_grow(u64 bytes) {
    bytes = (bytes + vm::kPage - 1) & ~(vm::kPage - 1);
    if (!bytes || bytes > vm::kHeapEnd - g_heap_top) return 0;
    if (g_kernel->MapFresh(g_heap_top, bytes, vm::kRead | vm::kWrite) != vm::Error::Ok) return 0;
    const u64 old = g_heap_top;
    g_heap_top += bytes;
    return old;
}
// The GOP framebuffer's address in the MMIO window, 0 without one
extern "C" u64 kos64_fb_va(void) { return g_fb; }
// Kernel frames for device memory (#388); the direct map reaches them
extern "C" u64 kos64_frame_alloc(void) { return g_pool->Alloc(); }
extern "C" void kos64_frame_free(u64 pa) { g_pool->Free(pa); }
// True when [first, end) is RAM of the boot map, all of it (direct map)
extern "C" int kos64_in_direct_map(u64 first, u64 end) {
    const BootInfo& b = kos64_boot_record();
    u64 at = first;
    for (u32 i = 0; i < b.map_count && at < end; ++i) {
        const kos::boot::Range& r = b.map[i];
        if (r.end <= at) continue;
        if (r.first > at || !IsRamType(r.type)) return 0;
        at = r.end;
    }
    return at >= end;
}

namespace {

void UserProbes(u64 kernel_root) {
    u64 root = 0;
    volatile u64* counter = kos64_user_create(&root);
    if (!counter) { ++g_failed; return; }
    vm::Space& u = *g_user;
    const vm::Space::Report rep = u.Audit(Attributed, nullptr);
    puts("KOS64: vm: user space: ");
    dec(rep.user_pages);
    puts(" pages of its own, kernel half shared; audit ");
    dec(rep.bad);
    puts(" violations\n");
    if (rep.bad) ++g_failed;

    const u64 rd = kos64_user_entry(kos64_user_read), wr = kos64_user_entry(kos64_user_write),
              jmp = kos64_user_entry(kos64_user_jump);
    set_cr3(root);
    UserTry t{rd, u64(kos_text_start)};
    Expect("Ring 3 reads kernel text", RunUser, &t, 14, 0x5, u64(kos_text_start), 3);
    t = UserTry{rd, 0};
    Expect("Ring 3 reads page 0", RunUser, &t, 14, 0x4, 0, 3);
    t = UserTry{rd, vm::kDirectMap + 0x100000};
    Expect("Ring 3 reads the direct map", RunUser, &t, 14, 0x5, vm::kDirectMap + 0x100000, 3);
    if (g_lapic) {
        t = UserTry{rd, g_lapic};
        Expect("Ring 3 reads MMIO (local APIC)", RunUser, &t, 14, 0x5, g_lapic, 3);
    }
    // The CPU raises #GP. QEMU 8.2's TCG walks the tables instead (PML4 slot
    // 256, supervisor) and raises #PF with that CR2: no access either way.
    t = UserTry{rd, 0x0000800000000000ull};
    kos64_last_fault = kos64_fault{~0ull, 0, 0, 0, 0};
    {
        const int hit = kos64_probe(RunUser, &t);
        const kos64_fault& f = kos64_last_fault;
        const bool gp = f.vector == 13 && f.error == 0, tcg = f.vector == 14 && f.cr2 == 0x0000800000000000ull && (f.error & 4);
        Report("Ring 3 non-canonical read", hit && (f.cs & 3) == 3 && (gp || tcg),
               gp ? nullptr : tcg ? "#PF with the non-canonical CR2 (QEMU TCG; the CPU raises #GP)" : nullptr);
    }
    t = UserTry{wr, kUserCode};
    Expect("Ring 3 writes its own code (RX)", RunUser, &t, 14, 0x7, kUserCode, 3);
    t = UserTry{jmp, u64(kos_text_start)};
    // the I/D bit is reported only with NX or SMEP on
    Expect("Ring 3 jumps into kernel text", RunUser, &t, 14, (g_feat.nx || g_feat.smep) ? 0x15 : 0x5, u64(kos_text_start), 3);
    t = UserTry{jmp, kUserData};
    if (g_feat.nx) Expect("Ring 3 executes its data (NX)", RunUser, &t, 14, 0x15, kUserData, 3);
    const u64 tries = g_lapic ? 8 : 7;
    Report("Ring 3 uses its own pages", *counter == tries - (g_feat.nx ? 0 : 1), *counter ? "data page counter matches" : "counter 0");

    // Ring 0 against user pages: SMAP / SMEP, only when the CPU has them
    if (g_feat.smap) {
        Expect("Ring 0 reads a user page (SMAP)", ReadAt, reinterpret_cast<void*>(kUserData), 14, 0x1, kUserData);
    } else {
        puts("KOS64: vm probe Ring 0 reads a user page: SMAP not on this CPU, not claimed\n");
    }
    if (g_feat.smep) {
        Expect("Ring 0 executes a user page (SMEP)", CallAt, reinterpret_cast<void*>(kUserCode), 14, 0x11, kUserCode);
    } else {
        puts("KOS64: vm probe Ring 0 executes a user page: SMEP not on this CPU, not claimed\n");
    }
    set_cr3(kernel_root);

    const bool clean = kos64_user_destroy();
    puts("KOS64: vm: user space destroyed: frames in use ");
    dec(g_pool->in_use);
    puts(clean ? ", as before it: no leaks\n" : ", not as before it: leaked\n");
    if (!clean) ++g_failed;
}

void Probes(u64 kernel_root) {
    Expect("Ring 0 reads page 0", ReadAt, nullptr, 14, 0x0, 0);
    Expect("Ring 0 reads the old identity map", ReadAt, reinterpret_cast<void*>(0x100000), 14, 0x0, 0x100000);
    Expect("Ring 0 writes kernel text (WP)", WriteAt, reinterpret_cast<void*>(kos_text_start), 14, 0x3, u64(kos_text_start));
    Expect("Ring 0 writes kernel rodata (WP)", WriteAt, const_cast<u64*>(&g_rodata_word), 14, 0x3, u64(&g_rodata_word));
    const u64 text_alias = vm::kDirectMap + u64(kos_text_start) - kKernelVma;
    const u64 rodata_alias = vm::kDirectMap + u64(&g_rodata_word) - kKernelVma;
    Expect("Ring 0 writes kernel text direct alias (WP)", WriteAt, reinterpret_cast<void*>(text_alias), 14, 0x3, text_alias);
    Expect("Ring 0 writes kernel rodata direct alias (WP)", WriteAt, reinterpret_cast<void*>(rodata_alias), 14, 0x3, rodata_alias);
    if (g_feat.nx) {
        Expect("Ring 0 executes kernel data (NX)", CallAt, g_ret_in_data, 14, 0x11, u64(g_ret_in_data));
        Expect("Ring 0 executes its stack (NX)", ExecOnStack, nullptr, 14, 0x11, ~0ull);
        Expect("Ring 0 executes the direct map (NX)", CallAt, reinterpret_cast<void*>(vm::kDirectMap + u64(g_ret_in_data) - kKernelVma),
               14, 0x11, vm::kDirectMap + u64(g_ret_in_data) - kKernelVma);
    } else {
        Report("Ring 0 executes kernel data", kos64_probe(CallAt, g_ret_in_data) == 0, "no NX on this CPU: it runs, as reported");
    }
    Expect("Ring 0 non-canonical read", ReadAt, reinterpret_cast<void*>(0x0000800000000000ull), 13, 0, ~0ull);
    Expect("Ring 0 reads the MMIO window's guard", ReadAt, reinterpret_cast<void*>(vm::kMmioBase + 0x1000), 14, 0x0, vm::kMmioBase + 0x1000);
    kos64_last_fault = kos64_fault{~0ull, 0, 0, 0, 0};
    const int hit = kos64_probe(Overflow, nullptr);
    const kos64_fault& f = kos64_last_fault;
    Report("kernel stack overflow hits its guard", hit && f.vector == 14 && f.cr2 >= g_guard && f.cr2 < g_guard + vm::kPage);

    if (g_lapic) {
        const u32 version = *reinterpret_cast<volatile u32*>(g_lapic + 0x30);
        puts("KOS64: vm: local APIC version ");
        hex(version & 0xFF);
        puts(", ");
        dec(((version >> 16) & 0xFF) + 1);
        puts(" LVT entries (read through the MMIO window)\n");
    }
    if (g_fb) {
        const BootInfo& b = kos64_boot_record();
        volatile u32* px = reinterpret_cast<volatile u32*>(g_fb);
        const u32 rows = b.framebuffer.height < 8 ? b.framebuffer.height : 8;
        for (u32 y = 0; y < rows; ++y)
            for (u32 x = 0; x < b.framebuffer.width; ++x)
                px[y * (b.framebuffer.pitch / 4) + x] = 0x00204080u + (x & 0xFF);
        const bool back = px[0] == 0x00204080u && px[b.framebuffer.width - 1] == 0x00204080u + ((b.framebuffer.width - 1) & 0xFF);
        Report("framebuffer drawn and read back", back, back ? "8 rows through the MMIO window" : "wrong pixels");
    }
    UserProbes(kernel_root);
}

struct Continue { const char* cmdline; u64 root; };

void OnNewStack(void* p) {
    const Continue* c = static_cast<const Continue*>(p);
    Probes(c->root);
    if (g_failed) {
        puts("KOS64: error: vm: ");
        dec(g_failed);
        puts(" probes failed\n");
        return;
    }
    puts("KOS64: vm: all ");
    dec(g_passed);
    puts(" probes passed\n");
    kos64_after_vm(c->cmdline);
}

}  // namespace

extern "C" void kos64_vm_start(const char* cmdline) {
    u32 a, b, c, d;
    cpuid(0x80000001, 0, a, b, c, d);
    g_feat.nx = d & (1u << 20);
    cpuid(1, 0, a, b, c, d);
    g_feat.global = d & (1u << 13);
    cpuid(0, 0, a, b, c, d);
    if (a >= 7) {
        cpuid(7, 0, a, b, c, d);
        g_feat.smep = b & (1u << 7);
        g_feat.smap = b & (1u << 20);
    }
    if (g_feat.nx) wrmsr(0xC0000080, rdmsr(0xC0000080) | (1ull << 11));   // EFER.NXE: before any NX bit
    puts("KOS64: vm: NX ");
    puts(g_feat.nx ? "yes" : "no");
    puts(", global pages ");
    puts(g_feat.global ? "yes" : "no");
    puts(", SMEP ");
    puts(g_feat.smep ? "yes" : "no");
    puts(", SMAP ");
    puts(g_feat.smap ? "yes" : "no");
    puts("\n");

    g_pool = new (g_pool_mem) FramePool();
    g_pool->early.Init(kos64_boot_record(), kEarlyLimit);
    g_kernel = new (g_space_mem) vm::Space(*g_pool, *g_pool, g_feat);
    g_mmio = new (g_mmio_mem) vm::MmioWindow(*g_kernel);
    if (!Check("kernel space", g_kernel->Create()) || !MapImage() || !MapDirect() || !MapDevices()) return;

    g_stacks = new (g_stacks_mem) vm::StackArea(*g_kernel);
    vm::StackArea& stacks = *g_stacks;
    const u64 top = stacks.Alloc(8, &g_guard), rsp0 = stacks.Alloc(4);
    const u64 ist[4] = {stacks.Alloc(4), stacks.Alloc(4), stacks.Alloc(2), stacks.Alloc(2)};
    const u64 ist1 = ist[0];
    if (!top || !rsp0 || !ist[0] || !ist[1] || !ist[2] || !ist[3]) { Check("kernel stacks", vm::Error::NoMemory); return; }
    puts("KOS64: vm: stacks above guard pages: kernel ");
    hex(top);
    puts(" (guard ");
    hex(g_guard);
    puts("), IST1 ");
    hex(ist1);
    puts(", IST2-4 (#DF, NMI, #MC) ");
    hex(ist[1]);
    puts(" ");
    hex(ist[2]);
    puts(" ");
    hex(ist[3]);
    puts(", Ring 0 entry ");
    hex(rsp0);
    puts("\n");

    // The kernel heap's first page (#389): its page-table branch exists
    // before any process space copies the kernel half, so later growth is
    // seen by every space
    if (!kos64_heap_grow(vm::kPage)) { Check("kernel heap", vm::Error::NoMemory); return; }

    const vm::Space::Report rep = g_kernel->Audit(Attributed, nullptr);
    puts("KOS64: vm: audit of the kernel space: ");
    dec(rep.kernel_pages);
    puts(" kernel leaves (");
    dec(rep.large_pages);
    puts(" of 2 MiB), ");
    dec(rep.user_pages);
    puts(" user pages, ");
    dec(rep.bad);
    puts(" violations\n");
    if (rep.bad || rep.user_pages) {
        puts("KOS64: error: vm: the kernel space breaks a rule at ");
        hex(rep.first_bad);
        puts(": ");
        puts(rep.why ? rep.why : "user pages present");
        puts("\n");
        return;
    }

    const u64 old = cr3();
    set_cr0(cr0() | (1ull << 16));                           // WP: read-only means read-only in Ring 0 too
    set_cr3(g_kernel->Root());
    g_pool->offset = vm::kDirectMap;                         // the boot identity map is gone
    u64 flags = cr4();
    if (g_feat.global) flags |= 1ull << 7;                   // PGE
    if (g_feat.smep) flags |= 1ull << 20;
    if (g_feat.smap) flags |= 1ull << 21;
    set_cr4(flags);
    LoadGdt(rsp0, ist);
    puts("KOS64: vm: address space loaded: CR3 ");
    hex(g_kernel->Root());
    puts(" (boot tables at ");
    hex(old & vm::kAddr);
    puts(" dropped), low half empty, ");
    dec(g_kernel->Tables());
    puts(" page tables, ");
    dec(g_pool->in_use);
    puts(" frames in use\n");

    Continue cont{cmdline, g_kernel->Root()};
    kos64_call_on_stack(top, OnNewStack, &cont);
}
