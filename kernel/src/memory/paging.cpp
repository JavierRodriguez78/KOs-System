#include <drivers/gpu/native_iommu_store.hpp>
#include <memory/paging.hpp>
#include <memory/uaccess.hpp>
#include <process/scheduler.hpp>
#include <memory/pmm.hpp>
#include <graphics/framebuffer.hpp>
#include <console/logger.hpp>
#include <common/panic.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>

// Linker-provided section boundary symbols (global C linkage)
extern "C" {
    extern uint8_t kernel_start, kernel_end;
    extern uint8_t text_end, rodata_start, rodata_end, data_start, bss_start, bss_end;
}

using namespace kos::common;
using namespace kos::console;
using namespace kos::memory;



// x86 32-bit paging structures (not PAE)
struct PageDirectoryEntry { uint32_t value; } __attribute__((packed));
struct PageTableEntry { uint32_t value; } __attribute__((packed));

static PageDirectoryEntry* g_pageDirectory = nullptr; // the kernel's directory (page-aligned)

// ---- Address spaces
// Every program gets its own page directory. It shares all of the kernel's
// page tables except two: its own copy of the first table (so the API page at
// 0x7F000, with the program's arguments and directory, is private) and its
// own tables for the program region (16-32 MiB), which start empty. Kernel
// changes to the other tables are therefore seen by every program at once;
// a new kernel table, or a change in the first one, is copied into each.
namespace {
    const uint32_t kPrivFirstPde = 4;     // 0x01000000
    const uint32_t kPrivEndPde = 8;       // 0x02000000
    const uint32_t kApiPte = 0x7F;        // 0x0007F000 in the first table
    const uint32_t kMaxSpaces = 96;

    struct Space {
        uint32_t pd;          // physical address of the directory, 0 = free slot
        uint32_t pt0;         // its private copy of the first page table
        uint32_t api;         // its API page
        uint32_t refs;        // threads using it + one while its program runs
        uint32_t owner;       // thread running its program (0 = none)
        uint32_t parent;      // the owner's reference to the space it came from
        bool isolated;       // no legacy API; shared kernel PDEs are supervisor
        bool scheduled;      // an isolated space already handed to a thread
    };
    Space s_spaces[kMaxSpaces];
    volatile uint32_t s_spaceCount = 0;
    bool s_paging_on = false;

    // Reserve an entire PDE for the single, boot-only 64 KiB lease. Its
    // permanent table is created before paging is enabled for other users.
    PageTableEntry* s_boot_mmio_table=nullptr;
    bool s_boot_mmio_sealed=false;
    uint32_t s_boot_mmio_sequence=0;
    struct BootMmioLease {
        uint64_t base,end;
        uint32_t first,pages,token;
    };
    BootMmioLease s_boot_mmio{};
    using RuntimeState=Paging::RuntimeMmioState;
    struct RuntimeLease {
        BootMmioLease range;
        uint32_t byte_offset,bytes;
        uint32_t pins[Paging::RuntimeMmioMaxPins];
        RuntimeState state;
    };
    RuntimeLease s_runtime{};
    uint32_t s_runtime_pin_sequence=0; // never recycled, even after close
    bool runtime_context() {
        namespace smp=kos::arch::x86::smp;
        uint32_t flags;
        asm volatile("pushfl; popl %0" : "=r"(flags) :: "memory");
        return (flags&0x200u) && smp::g_percpu_ready &&
               smp::CurrentCpu()==0 && !smp::This().irq_depth;
    }
    bool in_boot_mmio_pde(uint32_t va) {
        return va>=Paging::BootMmioBase && va<Paging::BootMmioBase+0x400000u;
    }
    bool boot_mmio_physical(uint32_t pa) {
        return (s_boot_mmio.token && uint64_t(pa)>=s_boot_mmio.base && uint64_t(pa)<s_boot_mmio.end) ||
            (s_runtime.state!=RuntimeState::Idle && uint64_t(pa)>=s_runtime.range.base &&
             uint64_t(pa)<s_runtime.range.end);
    }

    volatile uint32_t g_pagingLock = 0;
#if defined(KOS_RING3_PAGING_TEST) || defined(KOS_RING3_ELF_TEST)
    int32_t s_failAfter = -1;
#endif

    // Ring 3 program pages come from anywhere in memory, mostly above the
    // 64 MiB identity map, so the kernel reaches them through one page of
    // its own at kScratchVa, remapped for each use. Only with the paging
    // lock held (interrupts off): a single user at a time, and this CPU
    // flushes the entry before touching it.
    constexpr uint32_t kScratchVa = 0x15800000u;
    PageTableEntry* s_scratchPte = nullptr;
    uint8_t* scratch_map(uint32_t frame) {
        s_scratchPte->value = (frame & 0xFFFFF000u) | 0x3u;   // Present | RW, supervisor
        asm volatile("invlpg (%0)" : : "r"(kScratchVa) : "memory");
        return reinterpret_cast<uint8_t*>(kScratchVa);
    }

    phys_addr_t allocate_isolated(bool user_frame) {
#if defined(KOS_RING3_PAGING_TEST) || defined(KOS_RING3_ELF_TEST)
        if (s_failAfter == 0) return 0;
        if (s_failAfter > 0) --s_failAfter;
#endif
        if (!user_frame) return PMM::AllocLowFrame();   // tables: edited through the identity map
        if (!s_scratchPte) return PMM::AllocUserFrame();
        const phys_addr_t pa = PMM::AllocFrame();
        if (pa) {
            auto* p = reinterpret_cast<volatile uint32_t*>(scratch_map(pa));
            for (uint32_t i = 0; i < PAGE_SIZE / sizeof(uint32_t); ++i) p[i] = 0;
        }
        return pa;
    }
    struct PagingGuard {
        uint32_t flags;
        PagingGuard() {
            asm volatile("pushf; pop %0; cli" : "=r"(flags) :: "memory");
            while (__sync_lock_test_and_set(&g_pagingLock, 1u)) asm volatile("pause");
        }
        ~PagingGuard() {
            __sync_lock_release(&g_pagingLock);
            if (flags & 0x200) asm volatile("sti" ::: "memory");
        }
    };

    inline uint32_t read_cr3() { uint32_t v; asm volatile("mov %%cr3, %0" : "=r"(v)); return v & 0xFFFFF000u; }
    inline bool is_private(uint32_t pdi) { return pdi >= kPrivFirstPde && pdi < kPrivEndPde; }
    Space* find_space(uint32_t pd) {
        if (!pd) return nullptr;
        for (uint32_t i = 0; i < kMaxSpaces; ++i) if (s_spaces[i].pd == pd) return &s_spaces[i];
        return nullptr;
    }
}

// Flush this CPU's entry; other CPUs see the new generation and reload CR3.
static inline void invlpg(void* m) {
    asm volatile("invlpg (%0)" : : "r"(m) : "memory");
    asm volatile("lock incl %0" : "+m"(kos::arch::x86::smp::g_tlb_generation) :: "memory", "cc");
}

static inline void load_cr3(uint32_t phys) { asm volatile("mov %0, %%cr3" : : "r"(phys) : "memory"); }
static inline uint32_t read_cr0() { uint32_t v; asm volatile("mov %%cr0, %0" : "=r"(v)); return v; }
static inline void write_cr0(uint32_t v) { asm volatile("mov %0, %%cr0" : : "r"(v) : "memory"); }

static inline uint32_t pde_index(uint32_t addr) { return (addr >> 22) & 0x3FF; }
static inline uint32_t pte_index(uint32_t addr) { return (addr >> 12) & 0x3FF; }

static constexpr uint32_t kPageMask = 0xFFFFF000u;
static constexpr uint32_t kLargePage = 1u << 7;
static constexpr uint32_t kCr0Wp = 1u << 16;

static PageTableEntry* table_for(uint32_t pde) {
    if (!(pde & Paging::Present) || (pde & kLargePage)) return nullptr;
    return reinterpret_cast<PageTableEntry*>(pde & kPageMask);
}

static uint32_t walk_pte(const PageDirectoryEntry* dir, uint32_t va) {
    const auto* table = table_for(dir[pde_index(va)].value);
    return table ? table[pte_index(va)].value : 0;
}

static uint32_t effective(const PageDirectoryEntry* dir, uint32_t va) {
    const uint32_t pde = dir[pde_index(va)].value;
    // KOs uses 4 KiB pages; fail closed if an unsupported PDE is encountered.
    return pde & walk_pte(dir, va) & (Paging::Present | Paging::RW | Paging::User);
}

// The directory that maps `pdi`: the running program's own for the program
// region, the kernel's for everything else.
static PageDirectoryEntry* dirFor(uint32_t pdi) {
    if (s_paging_on && is_private(pdi)) return (PageDirectoryEntry*)read_cr3();
    return g_pageDirectory;
}

// A kernel directory entry changed: every address space shares it.
static void propagatePde(uint32_t pdi) {
    if (is_private(pdi) || pdi == 0) return;
    for (uint32_t i = 0; i < kMaxSpaces; ++i)
        if (s_spaces[i].pd) {
            uint32_t value = g_pageDirectory[pdi].value;
            if (s_spaces[i].isolated) value &= ~Paging::User;
            ((PageDirectoryEntry*)s_spaces[i].pd)[pdi].value = value;
        }
}

// An entry of the kernel's first table changed: copy it to every private copy.
static void propagatePte0(uint32_t pti) {
    if (pti == kApiPte) return;
    const PageTableEntry* k = (const PageTableEntry*)(g_pageDirectory[0].value & 0xFFFFF000u);
    for (uint32_t i = 0; i < kMaxSpaces; ++i)
        if (s_spaces[i].pt0 && (!s_spaces[i].isolated || pti != 0)) {
            ((PageTableEntry*)s_spaces[i].pt0)[pti].value =
                s_spaces[i].isolated ? k[pti].value & ~Paging::User : k[pti].value;
        }
}

static PageTableEntry* ensureTable(uint32_t vaddr, bool create, bool user=false)
{
    uint32_t pdi = pde_index(vaddr);
    PageDirectoryEntry* dir = dirFor(pdi);
    if (create && is_private(pdi)) {
        const Space* active = find_space(reinterpret_cast<uint32_t>(dir));
        if (active && active->isolated) return nullptr;
    }
    if (!(dir[pdi].value & 1)) {
        if (!create) return nullptr;
        // Tables are edited through their physical address: they come from
        // the low frames, identity-mapped in every address space.
        phys_addr_t frame = PMM::AllocLowFrame();
        if (frame == 0) return nullptr;  // Out of memory
        KASSERT((frame & (PAGE_SIZE - 1)) == 0);
        PageTableEntry* v = (PageTableEntry*)frame;
        for (int i = 0; i < 1024; ++i) v[i].value = 0;
        uint32_t pdeFlags = (Paging::Present | Paging::RW);
        if (user) pdeFlags |= Paging::User;
        dir[pdi].value = (frame & 0xFFFFF000) | pdeFlags;
        if (dir == g_pageDirectory) propagatePde(pdi);
        return v;
    }
    uint32_t ptPhys = dir[pdi].value & 0xFFFFF000;
    if (ptPhys >= 64*1024*1024) return nullptr;   // not reachable through the identity map
    return (PageTableEntry*)ptPhys;
}

void Paging::MapPage(virt_addr_t vaddr, phys_addr_t paddr, uint32_t flags)
{
    uint32_t va = (uint32_t)vaddr;
    // Invariants: physical address must be aligned
    KASSERT(((uint32_t)paddr & (PAGE_SIZE - 1)) == 0);
    PagingGuard g;
    if (in_boot_mmio_pde(va) || boot_mmio_physical(paddr)) return;
    uint32_t pdi = pde_index(va);
    PageTableEntry* pt = ensureTable(va, true, (flags & User) != 0);
    if (!pt) return;
    uint32_t pti = pte_index(va);
    // If mapping with User flag, ensure PDE also has User bit
    PageDirectoryEntry* dir = dirFor(pdi);
    if ((flags & User) && !(dir[pdi].value & User)) {
        dir[pdi].value |= User;
        if (dir == g_pageDirectory) propagatePde(pdi);
    }
    pt[pti].value = (paddr & 0xFFFFF000) | (flags & 0xFFF) | Present;
    if (pdi == 0) propagatePte0(pti);
    invlpg((void*)vaddr);
}

void Paging::UnmapPage(virt_addr_t vaddr)
{
    PagingGuard g;
    if (in_boot_mmio_pde(vaddr)) return;
    if (is_private(pde_index(vaddr))) {
        const Space* active = find_space(read_cr3());
        if (active && active->isolated) return;
    }
    PageTableEntry* pt = ensureTable((uint32_t)vaddr, false);
    if (!pt) return;
    uint32_t pti = pte_index((uint32_t)vaddr);
    pt[pti].value = 0;
    if (pde_index((uint32_t)vaddr) == 0) propagatePte0(pti);
    invlpg((void*)vaddr);
}

void Paging::UnmapRange(virt_addr_t vaddr, uint32_t size)
{
    uint32_t off = 0;
    while (off < size) {
        UnmapPage(vaddr + off);
        off += PAGE_SIZE;
    }
}

phys_addr_t Paging::GetPhys(virt_addr_t vaddr)
{
    PagingGuard g;
    PageTableEntry* pt = ensureTable((uint32_t)vaddr, false);
    if (!pt) return 0;
    uint32_t pti = pte_index((uint32_t)vaddr);
    if (!(pt[pti].value & Present)) return 0;
    return (pt[pti].value & 0xFFFFF000) | ((uint32_t)vaddr & 0xFFF);
}

uint32_t Paging::GetFlags(virt_addr_t vaddr)
{
    PagingGuard g;
    PageTableEntry* pt = ensureTable((uint32_t)vaddr, false);
    if (!pt) return 0;
    uint32_t pti = pte_index((uint32_t)vaddr);
    if (!(pt[pti].value & Present)) return 0;
    return pt[pti].value & 0xFFF;
}

void Paging::MapRange(virt_addr_t vaddr, phys_addr_t paddr, uint32_t size, uint32_t flags)
{
    uint32_t off = 0;
    while (off < size) {
        MapPage(vaddr + off, paddr + off, flags);
        const uint32_t expect = ((uint32_t)(paddr + off)) & 0xFFFFF000u;
        const uint32_t got = ((uint32_t)GetPhys(vaddr + off)) & 0xFFFFF000u;
        if (got != expect) {
            Logger::Log("Paging::MapRange aborted: page map failed");
            break;
        }
        off += PAGE_SIZE;
    }
}

void Paging::RemapPageFlags(virt_addr_t vaddr, uint32_t flags)
{
    PagingGuard g;
    if (in_boot_mmio_pde(vaddr)) return;
    if (is_private(pde_index(vaddr))) {
        const Space* active = find_space(read_cr3());
        if (active && active->isolated) return;
    }
    PageTableEntry* pt = ensureTable((uint32_t)vaddr, (flags & User) != 0, (flags & User) != 0);
    if (!pt) return;
    uint32_t pti = pte_index((uint32_t)vaddr);
    if (!(pt[pti].value & Present)) return;
    uint32_t phys = pt[pti].value & 0xFFFFF000;
    pt[pti].value = phys | (flags & 0xFFF) | Present;
    if (pde_index((uint32_t)vaddr) == 0) propagatePte0(pti);
    invlpg((void*)vaddr);
}

void Paging::RemapRangeFlags(virt_addr_t vaddr, uint32_t size, uint32_t flags)
{
    uint32_t off = 0;
    while (off < size) {
        RemapPageFlags(vaddr + off, flags);
        off += PAGE_SIZE;
    }
}

void Paging::FlushAll()
{
    // Reload CR3 to flush TLB
    asm volatile("mov %%cr3, %%eax\n\tmov %%eax, %%cr3" ::: "eax", "memory");
}

void Paging::Init(phys_addr_t kernelStart, phys_addr_t kernelEnd)
{
    // Allocate one frame for page directory
    phys_addr_t pdPhys = PMM::AllocLowFrame();
    if (!pdPhys) { Logger::Log("Paging: failed to allocate page directory"); return; }
    g_pageDirectory = (PageDirectoryEntry*)pdPhys; // identity map is active until we enable paging
    // clear directory
    for (int i = 0; i < 1024; ++i) g_pageDirectory[i].value = 0;

    // Identity map the first 64 MiB to be safe for device/DMA and early allocations
    const uint32_t ID_MAP_END = 64 * 1024 * 1024;
    for (uint32_t addr = 0; addr < ID_MAP_END; addr += PAGE_SIZE) {
        MapPage(addr, addr, Present | RW);
    }

    // Permanent supervisor-only table for the boot window, not a device map.
    s_boot_mmio_table=ensureTable(BootMmioBase,true);
    // Ensure kernel range is mapped (it already is, due to identity maps)
    // Load CR3 with PD physical address
    load_cr3((uint32_t)pdPhys);

    // Enable paging bit (CR0.PG = 1)
    uint32_t cr0 = read_cr0();
    cr0 |= 0x80000000u; // PG
    write_cr0(cr0);

    s_paging_on = true;
    Logger::Log("Paging enabled (32-bit)");

    // After paging is on, set page protections for kernel sections if they are identity mapped
    extern uint8_t text_end, rodata_start, rodata_end, data_start;
    // Make .text read+execute (RW cleared). On x86 without NX, we can only drop write.
    RemapRangeFlags((virt_addr_t)0x00100000, (virt_addr_t)&::text_end - (virt_addr_t)0x00100000, Present /*no RW*/);
    // Make .rodata read-only
    RemapRangeFlags((virt_addr_t)&::rodata_start, (uint32_t)((virt_addr_t)&::rodata_end - (virt_addr_t)&::rodata_start), Present /*no RW*/);

    // NOTE: Don't clear identity mappings yet - our page tables might be allocated there
    // and we need to access them. We'll handle this in the ELF loader instead.
    // UnmapRange((virt_addr_t)0x01000000, 4 * 1024 * 1024);

    // The window onto Ring 3 frames; every later address space shares its table
    if (PageTableEntry* t = ensureTable(kScratchVa, true))
        s_scratchPte = &t[pte_index(kScratchVa)];
}


void Paging::EnableWriteProtection() {
    write_cr0(read_cr0() | kCr0Wp);
}

bool Paging::WriteProtectionEnabled() {
    return (read_cr0() & kCr0Wp) != 0;
}

// Boot MMIO: this phase deliberately excludes APs and private address spaces.
// Every page-table operation is serialized with the actual paging lock. The
// active resource cannot get a new generic alias before the lease closes.
// Future runtime support needs acknowledged cross-CPU TLB invalidation.
uint32_t Paging::OpenBootMmio(uint64_t base,uint64_t size,uint32_t first,uint32_t pages) {
    PagingGuard guard;
    namespace smp=kos::arch::x86::smp;
    constexpr uint64_t limit=0x100000000ull;
    if (!s_paging_on || !WriteProtectionEnabled() || !s_boot_mmio_table ||
        s_boot_mmio_sealed || smp::g_percpu_ready || s_spaceCount || s_boot_mmio.token ||
        s_boot_mmio_sequence==0xffffffffu) return 0;
    if (!base || size<PAGE_SIZE || (size&(size-1)) || (base&(size-1)) ||
        base>=limit || size>limit-base || (first&(PAGE_SIZE-1)) ||
        !pages || pages>BootMmioCapacity/PAGE_SIZE) return 0;
    const uint64_t end=base+size, mapped_end=uint64_t(first)+uint64_t(pages)*PAGE_SIZE;
    if (uint64_t(first)<base || mapped_end>end ||
        PMM::FirmwareRamOverlap(base,size) ||
        kos::drivers::gpu::iommu_firmware::McfgBlocksMmio(base,size)) return 0;
    if (kos::gfx::IsAvailable()) {
        const auto& fb=kos::gfx::GetInfo();
        const uint64_t len=uint64_t(fb.pitch)*fb.height;
        if (!len || len>~uint64_t(0)-fb.addr || (base<fb.addr+len && fb.addr<end)) return 0;
    }
    // Reject any alias of ANY page of the certified extent. No program
    // directories exist yet, and generic mappings cannot race this walk.
    for (uint32_t pdi=0;pdi<1024;++pdi) {
        const uint32_t pde=g_pageDirectory[pdi].value;
        if (!(pde&Present)) continue;
        const auto* table=table_for(pde);
        if (!table || (pde&kPageMask)>=64u*1024u*1024u) return 0;
        for (uint32_t i=0;i<1024;++i) {
            const uint32_t entry=table[i].value;
            if ((entry&Present) && uint64_t(entry&kPageMask)>=base &&
                uint64_t(entry&kPageMask)<end) return 0;
        }
    }
    // Entire dedicated table must be empty; never overwrite a PTE.
    for (uint32_t i=0;i<1024;++i) if (s_boot_mmio_table[i].value) return 0;
    const uint32_t token=++s_boot_mmio_sequence;
    s_boot_mmio={base,end,first,pages,token};
    for (uint32_t i=0;i<pages;++i) {
        s_boot_mmio_table[i].value=(first+i*PAGE_SIZE)|Present|WriteThrough|CacheDisable;
        invlpg(reinterpret_cast<void*>(BootMmioBase+i*PAGE_SIZE));
    }
    return token;
}

bool Paging::CloseBootMmio(uint32_t token) {
    PagingGuard guard;
    if (!token || token!=s_boot_mmio.token || s_boot_mmio_sealed ||
        kos::arch::x86::smp::g_percpu_ready) return false;
    for (uint32_t i=0;i<s_boot_mmio.pages;++i) {
        const uint32_t expected=(s_boot_mmio.first+i*PAGE_SIZE)|Present|WriteThrough|CacheDisable;
        // A CPU may set Accessed on a read. Never clear a foreign entry.
        if ((s_boot_mmio_table[i].value&~Accessed)!=expected)
            kos::kernel::Panic("Boot MMIO lease page changed");
    }
    for (uint32_t i=0;i<s_boot_mmio.pages;++i) {
        s_boot_mmio_table[i].value=0;
        invlpg(reinterpret_cast<void*>(BootMmioBase+i*PAGE_SIZE));
    }
    s_boot_mmio={};
    return true;
}

bool Paging::SealBootMmio() {
    PagingGuard guard;
    if (s_boot_mmio.token) return false;
    s_boot_mmio_sealed=true;
    return true;
}

// Runtime MMIO. All state and PTE changes use the paging lock, but no
// IPI wait occurs while holding it. The entire resource is reserved
// before installing any PTE and remains reserved through revocation or
// permanent quarantine. A token is only exposed after a successful
// all-CPU invalidation, never after merely writing a PTE.
namespace {
bool runtime_resource_ok(uint64_t base,uint64_t size,uint32_t first,uint32_t pages,
                         uint32_t offset,uint32_t bytes) {
    constexpr uint64_t limit=0x100000000ull;
    if (!base || size<PAGE_SIZE || (size&(size-1)) || (base&(size-1)) ||
        base>=limit || size>limit-base || (first&(PAGE_SIZE-1)) ||
        !pages || pages>Paging::BootMmioCapacity/PAGE_SIZE ||
        offset>=PAGE_SIZE || !bytes || uint64_t(offset)+bytes>uint64_t(pages)*PAGE_SIZE ||
        uint64_t(offset)+bytes<=uint64_t(pages-1)*PAGE_SIZE) return false;
    const uint64_t end=base+size;
    if (uint64_t(first)<base || uint64_t(first)+uint64_t(pages)*PAGE_SIZE>end ||
        PMM::FirmwareRamOverlap(base,size) ||
        kos::drivers::gpu::iommu_firmware::McfgBlocksMmio(base,size)) return false;
    if (kos::gfx::IsAvailable()) {
        const auto& fb=kos::gfx::GetInfo();
        const uint64_t len=uint64_t(fb.pitch)*fb.height;
        if (!len || len>~uint64_t(0)-fb.addr || (base<fb.addr+len && fb.addr<end)) return false;
    }
    return true;
}

bool directory_has_no_alias(const PageDirectoryEntry* dir,uint64_t base,uint64_t end,
                            bool kernel) {
    // All registered directories must share the permanent supervisor PDE.
    const uint32_t window=dir[pde_index(Paging::BootMmioBase)].value;
    if (!(window&Paging::Present) || (window&(Paging::User|kLargePage)) ||
        table_for(window)!=s_boot_mmio_table) return false;
    for (uint32_t i=0;i<1024;++i) {
        const uint32_t pde=dir[i].value;
        if (!(pde&Paging::Present)) continue;
        const auto* table=table_for(pde);
        if (!table || !(pde&kPageMask) || (pde&kPageMask)>=64u*1024u*1024u) return false;
        // Already inspected the same physical table in the kernel directory.
        if (!kernel && table==table_for(g_pageDirectory[i].value)) continue;
        for (uint32_t j=0;j<1024;++j) {
            const uint32_t entry=table[j].value;
            if ((entry&Paging::Present) && uint64_t(entry&kPageMask)>=base &&
                uint64_t(entry&kPageMask)<end) return false;
        }
    }
    return true;
}

void clear_runtime_ptes() {
    for (uint32_t i=0;i<s_runtime.range.pages;++i) {
        const uint32_t expected=(s_runtime.range.first+i*PAGE_SIZE)|
            Paging::Present|Paging::WriteThrough|Paging::CacheDisable;
        if ((s_boot_mmio_table[i].value&~Paging::Accessed)!=expected)
            kos::kernel::Panic("Runtime MMIO lease page changed");
    }
    for (uint32_t i=0;i<s_runtime.range.pages;++i) {
        s_boot_mmio_table[i].value=0;
        invlpg(reinterpret_cast<void*>(Paging::BootMmioBase+i*PAGE_SIZE));
    }
}
} // namespace

uint32_t Paging::OpenRuntimeMmio(uint64_t base,uint64_t size,uint32_t first,uint32_t pages,
                                 uint32_t offset,uint32_t bytes) {
    namespace smp=kos::arch::x86::smp;
    if (!runtime_context() || !smp::CanInvalidateMmioWindow()) return 0;
    uint32_t token=0;
    {
        PagingGuard guard;
        if (!s_paging_on || !WriteProtectionEnabled() || !s_boot_mmio_table ||
            !s_boot_mmio_sealed || s_boot_mmio.token || s_runtime.state!=RuntimeState::Idle ||
            s_boot_mmio_sequence==0xffffffffu ||
            !runtime_resource_ok(base,size,first,pages,offset,bytes)) return 0;
        const uint64_t end=base+size;
        if (!directory_has_no_alias(g_pageDirectory,base,end,true)) return 0;
        for (const auto& space:s_spaces) {
            if (!space.pd) continue;
            if (space.pd>=64u*1024u*1024u ||
                !directory_has_no_alias(reinterpret_cast<const PageDirectoryEntry*>(space.pd),base,end,false))
                return 0;
        }
        for (uint32_t i=0;i<1024;++i) if (s_boot_mmio_table[i].value) return 0;
        token=++s_boot_mmio_sequence;
        s_runtime={{base,end,first,pages,token},offset,bytes,{},RuntimeState::Installing};
        for (uint32_t i=0;i<pages;++i) {
            s_boot_mmio_table[i].value=(first+i*PAGE_SIZE)|Present|WriteThrough|CacheDisable;
            invlpg(reinterpret_cast<void*>(BootMmioBase+i*PAGE_SIZE));
        }
    }
    const auto result=smp::InvalidateMmioWindow(BootMmioBase,pages);
    {
        PagingGuard guard;
        KASSERT(s_runtime.state==RuntimeState::Installing && s_runtime.range.token==token);
        if (result.status!=smp::MmioTlbStatus::Complete) {
            clear_runtime_ptes();
            s_runtime.state=RuntimeState::Quarantined;
            return 0; // no client token was ever published; retain reservation
        }
        s_runtime.state=RuntimeState::Active;
    }
    return token;
}

Paging::RuntimeMmioPin Paging::PinRuntimeMmio(uint32_t token,uint32_t offset,uint32_t bytes) {
    if (!runtime_context()) return {};
    PagingGuard guard;
    if (s_runtime.state!=RuntimeState::Active || !token || token!=s_runtime.range.token ||
        !bytes || offset>=s_runtime.bytes || bytes>s_runtime.bytes-offset ||
        s_runtime_pin_sequence==0xffffffffu) return {};
    for (auto& pin:s_runtime.pins) {
        if (pin) continue;
        pin=++s_runtime_pin_sequence;
        return {pin,BootMmioBase+s_runtime.byte_offset+offset};
    }
    return {};
}

bool Paging::UnpinRuntimeMmio(uint32_t token,uint32_t ticket) {
    if (!runtime_context()) return false;
    PagingGuard guard;
    if (s_runtime.state!=RuntimeState::Active || !token || token!=s_runtime.range.token || !ticket)
        return false;
    for (auto& pin:s_runtime.pins) if (pin==ticket) {pin=0;return true;}
    return false;
}

bool Paging::CloseRuntimeMmio(uint32_t token) {
    namespace smp=kos::arch::x86::smp;
    if (!runtime_context()) return false;
    uint32_t pages;
    {
        PagingGuard guard;
        if (!token || token!=s_runtime.range.token || s_runtime.state!=RuntimeState::Active) return false;
        for (auto pin:s_runtime.pins) if (pin) return false;
        s_runtime.state=RuntimeState::Revoking;
        pages=s_runtime.range.pages;
        clear_runtime_ptes();
    }
    const auto result=smp::InvalidateMmioWindow(BootMmioBase,pages);
    {
        PagingGuard guard;
        KASSERT(s_runtime.state==RuntimeState::Revoking && s_runtime.range.token==token);
        if (result.status!=smp::MmioTlbStatus::Complete) {
            s_runtime.state=RuntimeState::Quarantined;
            return false; // no accessible PTE or new permit, but stale remote translation may exist
        }
        s_runtime={};
    }
    return true;
}

Paging::RuntimeMmioState Paging::GetRuntimeMmioState() {
    PagingGuard guard;
    return s_runtime.state;
}

// ---- AddressSpace

uint32_t AddressSpace::KernelDirectory() { return (uint32_t)g_pageDirectory; }

uint32_t AddressSpace::Create() {
    // Frames first (the allocator has its own lock)
    const uint32_t pd = (uint32_t)PMM::AllocLowFrame();
    const uint32_t pt0 = (uint32_t)PMM::AllocLowFrame();
    const uint32_t api = (uint32_t)PMM::AllocLowFrame();
    if (!pd || !pt0 || !api) {
        if (pd) PMM::FreeFrame(pd);
        if (pt0) PMM::FreeFrame(pt0);
        if (api) PMM::FreeFrame(api);
        return 0;
    }
    PagingGuard g;
    if (s_boot_mmio.token) {
        PMM::FreeFrame(pd);PMM::FreeFrame(pt0);PMM::FreeFrame(api);
        return 0;
    }
    Space* slot = nullptr;
    for (uint32_t i = 0; i < kMaxSpaces; ++i) if (!s_spaces[i].pd) { slot = &s_spaces[i]; break; }
    if (!slot) {
        PMM::FreeFrame(pd); PMM::FreeFrame(pt0); PMM::FreeFrame(api);
        return 0;
    }
    PageDirectoryEntry* d = (PageDirectoryEntry*)pd;
    for (uint32_t i = 0; i < 1024; ++i) d[i].value = g_pageDirectory[i].value;
    for (uint32_t i = kPrivFirstPde; i < kPrivEndPde; ++i) d[i].value = 0;
    const PageTableEntry* k0 = (const PageTableEntry*)(g_pageDirectory[0].value & 0xFFFFF000u);
    PageTableEntry* t0 = (PageTableEntry*)pt0;
    for (uint32_t i = 0; i < 1024; ++i) t0[i].value = k0[i].value;
    t0[kApiPte].value = api | Paging::Present | Paging::RW | Paging::User;
    d[0].value = pt0 | (g_pageDirectory[0].value & 0xFFFu);
    // The new program starts with the caller's API page (table, arguments, directory)
    const uint8_t* from = (const uint8_t*)(kApiPte << 12);
    uint8_t* to = (uint8_t*)api;
    for (uint32_t i = 0; i < PAGE_SIZE; ++i) to[i] = from[i];
    slot->pd = pd; slot->pt0 = pt0; slot->api = api; slot->refs = 1; slot->owner = 0; slot->parent = 0; slot->isolated = false; slot->scheduled = false;
    s_spaceCount = s_spaceCount + 1;
    return pd;
}

uint32_t AddressSpace::CreateUser() {
    if (!s_paging_on || !Paging::WriteProtectionEnabled()) return 0;
    PagingGuard guard;
    if (s_boot_mmio.token) return 0;
    Space* slot = nullptr;
    for (auto& space : s_spaces) if (!space.pd) { slot = &space; break; }
    if (!slot) return 0;
    const uint32_t pd = allocate_isolated(false);
    if (!pd) return 0;
    const uint32_t pt0 = allocate_isolated(false);
    if (!pt0) { PMM::FreeFrame(pd); return 0; }

    auto* directory = reinterpret_cast<PageDirectoryEntry*>(pd);
    auto* low = reinterpret_cast<PageTableEntry*>(pt0);
    const auto* source = table_for(g_pageDirectory[0].value);
    for (uint32_t i = 0; i < 1024; ++i) {
        directory[i].value = is_private(i) ? 0 : g_pageDirectory[i].value & ~Paging::User;
        low[i].value = (i == 0 || i == kApiPte) ? 0 : source[i].value & ~Paging::User;
    }
    directory[0].value = pt0 | (g_pageDirectory[0].value & 0xFFFu & ~Paging::User);
    *slot = {pd, pt0, 0, 1, 0, 0, true, false};
    s_spaceCount = s_spaceCount + 1;
    return pd;
}

bool AddressSpace::MapUserPages(uint32_t pd, virt_addr_t first, uint32_t count, bool writable) {
    if (!count || (first & (PAGE_SIZE - 1)) || first < kProgramBase ||
        first >= kProgramEnd || count > (kProgramEnd - first) / PAGE_SIZE) return false;

    PagingGuard guard;
    const auto* space = find_space(pd);
    if (!space || !space->isolated || space->scheduled || space->refs != 1 || space->owner || read_cr3() == pd) return false;
    auto* dir = reinterpret_cast<PageDirectoryEntry*>(pd);
    for (uint32_t i = 0; i < count; ++i)
        if (walk_pte(dir, first + i * PAGE_SIZE) & Paging::Present) return false;

    uint32_t added = 0;
    uint32_t new_tables = 0;
    for (; added < count; ++added) {
        const uint32_t va = first + added * PAGE_SIZE;
        const uint32_t pdi = pde_index(va);
        auto* table = table_for(dir[pdi].value);
        if (!table) {
            const uint32_t pt = allocate_isolated(false);
            if (!pt) break;
            table = reinterpret_cast<PageTableEntry*>(pt);
            for (uint32_t i = 0; i < 1024; ++i) table[i].value = 0;
            dir[pdi].value = pt | Paging::Present | Paging::RW | Paging::User;
            new_tables |= 1u << (pdi - kPrivFirstPde);
        }
        const uint32_t pa = allocate_isolated(true);
        if (!pa) break;
        table[pte_index(va)].value = pa | Paging::Present | Paging::User |
            (writable ? uint32_t(Paging::RW) : 0u);
    }
    if (added == count) return true;

    while (added) {
        const uint32_t va = first + (--added) * PAGE_SIZE;
        auto* table = table_for(dir[pde_index(va)].value);
        const uint32_t pti = pte_index(va);
        const uint32_t frame = table[pti].value & kPageMask;
        table[pti].value = 0;
        PMM::FreeFrame(frame);
    }
    for (uint32_t pdi = kPrivFirstPde; pdi < kPrivEndPde; ++pdi) {
        if (!(new_tables & (1u << (pdi - kPrivFirstPde)))) continue;
        const uint32_t frame = dir[pdi].value & kPageMask;
        dir[pdi].value = 0;
        PMM::FreeFrame(frame);
    }
    return false;
}

bool AddressSpace::ClaimUserStart(uint32_t pd, virt_addr_t ip, virt_addr_t top) {
    // At least one aligned stack word, within the private program region.
    if (ip < kProgramBase || ip >= kProgramEnd || top <= kProgramBase ||
        top > kProgramEnd || (top & 15u)) return false;
    PagingGuard guard;
    auto* s = find_space(pd);
    if (!s || !s->isolated || s->scheduled || s->refs != 1 || s->owner || read_cr3() == pd) return false;
    const auto* dir = reinterpret_cast<const PageDirectoryEntry*>(pd);
    constexpr uint32_t mapped = Paging::Present | Paging::User;
    constexpr uint32_t writable = mapped | Paging::RW;
    if ((effective(dir, ip) & writable) != mapped ||
        (effective(dir, top - sizeof(uint32_t)) & writable) != writable) return false;
    s->scheduled = true;
    return true;
}

uint32_t AddressSpace::EffectiveFlags(uint32_t pd, virt_addr_t address) {
    PagingGuard guard;
    const auto* s = find_space(pd);
    const auto* dir = s ? reinterpret_cast<PageDirectoryEntry*>(pd) :
                         (pd == 0 ? g_pageDirectory : nullptr);
    if (!dir) return 0;
    const uint32_t flags = effective(dir, address);
    return flags & Paging::Present ? flags : 0;
}

bool AddressSpace::InitializeUserPage(uint32_t pd, virt_addr_t page, const void* src,
                                     uint32_t bytes, uint32_t offset) {
    if (!src || offset >= PAGE_SIZE || bytes > PAGE_SIZE - offset || page < kProgramBase ||
        page >= kProgramEnd || (page & (PAGE_SIZE - 1))) return false;
    PagingGuard guard;
    const auto* s = find_space(pd);
    if (!s || !s->isolated || s->scheduled || s->refs != 1 || s->owner || read_cr3() == pd) return false;
    const auto* dir = reinterpret_cast<PageDirectoryEntry*>(pd);
    if ((effective(dir, page) & (Paging::Present | Paging::User)) !=
        (Paging::Present | Paging::User)) return false;
    const uint32_t frame = walk_pte(dir, page) & kPageMask;
    auto* to = (s_scratchPte ? scratch_map(frame) : reinterpret_cast<uint8_t*>(frame)) + offset;
    auto* from = static_cast<const uint8_t*>(src);
    for (uint32_t i = 0; i < bytes; ++i) to[i] = from[i];
    return true;
}

#if defined(KOS_RING3_PAGING_TEST) || defined(KOS_RING3_ELF_TEST)
void AddressSpace::TestFailAllocAfter(int32_t successful) { s_failAfter = successful; }
phys_addr_t AddressSpace::TestPhysicalAddress(uint32_t pd, virt_addr_t address) {
    PagingGuard guard;
    if (!find_space(pd)) return 0;
    const uint32_t pte = walk_pte(reinterpret_cast<PageDirectoryEntry*>(pd), address);
    return pte & Paging::Present ? (pte & kPageMask) | (address & (PAGE_SIZE - 1)) : 0;
}
bool AddressSpace::TestReadUserPage(uint32_t pd, virt_addr_t page, void* out, uint32_t bytes) {
    PagingGuard guard;
    if (!find_space(pd) || bytes > PAGE_SIZE || !s_scratchPte) return false;
    const uint32_t pte = walk_pte(reinterpret_cast<PageDirectoryEntry*>(pd), page);
    if (!(pte & Paging::Present)) return false;
    const auto* from = scratch_map(pte & kPageMask);
    auto* to = static_cast<uint8_t*>(out);
    for (uint32_t i = 0; i < bytes; ++i) to[i] = from[i];
    return true;
}
#endif

namespace kos::memory::uaccess {
namespace {
    // All callers hold PagingGuard. Do not select or activate a directory
    // from a user-supplied argument. IRQ masking and exclusive CPU pinning
    // prevent migration/scheduling; the guard excludes mapping edits.
    const PageDirectoryEntry* CurrentUserDirectory() {
        const auto* scheduler = process::g_scheduler;
        if (!scheduler) return nullptr;
        const auto* task = scheduler->GetCurrentTask();
        if (!task || task->cpu_affinity != (int32_t)kos::arch::x86::smp::CurrentCpu() ||
            task->state != process::TASK_RUNNING ||
            (task->context.cs & 3u) != 3u || !task->EntryStackTop() ||
            task->page_dir != read_cr3()) return nullptr;
        const auto* space = find_space(task->page_dir);
        return space && space->isolated && space->scheduled
            ? reinterpret_cast<const PageDirectoryEntry*>(space->pd) : nullptr;
    }

    Result CheckPage(const PageDirectoryEntry* dir, virt_addr_t va, bool write) {
        const auto permissions = effective(dir, va);
        if (!(permissions & Paging::Present)) return Result::Unmapped;
        if (!(permissions & Paging::User) || (write && !(permissions & Paging::RW)))
            return Result::PermissionDenied;
        return Result::Ok;
    }

    Result CheckRange(const PageDirectoryEntry* dir, virt_addr_t first, uint32_t bytes, bool write) {
        if (!bytes) return Result::Ok;
        // Subtract only after validating first; no unchecked end computation.
        if (first < AddressSpace::kProgramBase || first >= AddressSpace::kProgramEnd ||
            bytes > AddressSpace::kProgramEnd - first) return Result::InvalidRange;
        const auto last_page = (first + bytes - 1) & kPageMask;
        for (auto page = first & kPageMask; ; page += PAGE_SIZE) {
            const auto checked = CheckPage(dir, page, write);
            if (checked != Result::Ok) return checked;
            if (page == last_page) return Result::Ok;
        }
    }

    Result CheckBuffer(const void* ptr, uint32_t capacity, uint32_t bytes) {
        if (bytes > kMaxCopy) return Result::TooLarge;
        if (bytes > capacity || (bytes && !ptr)) return Result::InvalidArgument;
        return Result::Ok;
    }
}

Result CopyFromUser(void* kernel_dst, uint32_t capacity, virt_addr_t user_src, uint32_t bytes) {
    const auto buffer = CheckBuffer(kernel_dst, capacity, bytes);
    if (buffer != Result::Ok) return buffer;
    PagingGuard guard;
    const auto* dir = CurrentUserDirectory();
    if (!dir) return Result::NoUserContext;
    const auto checked = CheckRange(dir, user_src, bytes, false);
    if (checked != Result::Ok) return checked;
    const auto* src = reinterpret_cast<const volatile uint8_t*>(user_src);
    auto* dst = static_cast<uint8_t*>(kernel_dst);
    for (uint32_t i = 0; i < bytes; ++i) dst[i] = src[i];
    return Result::Ok;
}

Result CheckWritable(virt_addr_t user_dst, uint32_t bytes) {
    if (bytes > kMaxCopy) return Result::TooLarge;
    PagingGuard guard;
    const auto* dir = CurrentUserDirectory();
    return dir ? CheckRange(dir, user_dst, bytes, true) : Result::NoUserContext;
}

Result CheckSpan(virt_addr_t user_addr, uint32_t bytes, bool write) {
    PagingGuard guard;
    const auto* dir = CurrentUserDirectory();
    return dir ? CheckRange(dir, user_addr, bytes, write) : Result::NoUserContext;
}

Result CopyToUser(virt_addr_t user_dst, const void* kernel_src, uint32_t capacity, uint32_t bytes) {
    const auto buffer = CheckBuffer(kernel_src, capacity, bytes);
    if (buffer != Result::Ok) return buffer;
    PagingGuard guard;
    const auto* dir = CurrentUserDirectory();
    if (!dir) return Result::NoUserContext;
    const auto checked = CheckRange(dir, user_dst, bytes, true);
    if (checked != Result::Ok) return checked;
    const auto* src = static_cast<const uint8_t*>(kernel_src);
    auto* dst = reinterpret_cast<volatile uint8_t*>(user_dst);
    for (uint32_t i = 0; i < bytes; ++i) dst[i] = src[i];
    return Result::Ok;
}

Result CopyStringFromUser(char* kernel_dst, uint32_t capacity, virt_addr_t user_src, uint32_t& len) {
    const auto buffer = CheckBuffer(kernel_dst, capacity, capacity);
    if (buffer != Result::Ok) return buffer;
    if (!capacity) return Result::InvalidArgument;
    PagingGuard guard;
    const auto* dir = CurrentUserDirectory();
    if (!dir) return Result::NoUserContext;
    if (user_src < AddressSpace::kProgramBase || user_src >= AddressSpace::kProgramEnd)
        return Result::InvalidRange;
    const auto available = AddressSpace::kProgramEnd - user_src;
    const auto* src = reinterpret_cast<const volatile char*>(user_src);
    // Find a NUL under the same guard before touching the destination.
    // Validation stops at that NUL, not at the caller's full capacity.
    for (uint32_t i = 0; i < capacity; ++i) {
        if (i >= available) return Result::InvalidRange;
        if (!i || !((user_src + i) & (PAGE_SIZE - 1))) {
            const auto checked = CheckPage(dir, user_src + i, false);
            if (checked != Result::Ok) return checked;
        }
        if (src[i] != '\0') continue;
        for (uint32_t j = 0; j < i; ++j) kernel_dst[j] = src[j];
        kernel_dst[i] = '\0';
        len = i;
        return Result::Ok;
    }
    return Result::Unterminated;
}
} // namespace kos::memory::uaccess

void AddressSpace::Retain(uint32_t pd) {
    PagingGuard g;
    if (Space* s = find_space(pd)) ++s->refs;
}

void AddressSpace::Release(uint32_t pd) {
    uint32_t frames[3] = {0, 0, 0};
    PageDirectoryEntry* d = nullptr;
    {
        PagingGuard g;
        Space* s = find_space(pd);
        if (!s || !s->refs) return;
        if (--s->refs) return;
        // Nobody runs in it any more (switching threads loads their own directory)
        d = (PageDirectoryEntry*)s->pd;
        frames[0] = s->pd; frames[1] = s->pt0; frames[2] = s->api;
        s->pd = 0; s->pt0 = 0; s->api = 0; s->owner = 0; s->parent = 0;
        s_spaceCount = s_spaceCount - 1;
    }
    // The program's pages and tables, then the directory itself
    for (uint32_t pdi = kPrivFirstPde; pdi < kPrivEndPde; ++pdi) {
        if (!(d[pdi].value & Paging::Present)) continue;
        PageTableEntry* t = (PageTableEntry*)(d[pdi].value & 0xFFFFF000u);
        for (uint32_t i = 0; i < 1024; ++i)
            if (t[i].value & Paging::Present) PMM::FreeFrame(t[i].value & 0xFFFFF000u);
        PMM::FreeFrame((uint32_t)t);
    }
    for (auto frame : frames) if (frame) PMM::FreeFrame(frame);
}

void AddressSpace::SetOwner(uint32_t pd, uint32_t tid, uint32_t parent) {
    PagingGuard g;
    if (Space* s = find_space(pd)) { s->owner = tid; s->parent = parent; }
}

void AddressSpace::ReleaseOwnedBy(uint32_t tid) {
    if (!tid) return;
    for (;;) {
        uint32_t pd = 0, parent = 0;
        {
            PagingGuard g;
            for (uint32_t i = 0; i < kMaxSpaces; ++i)
                if (s_spaces[i].pd && s_spaces[i].owner == tid) {
                    pd = s_spaces[i].pd; parent = s_spaces[i].parent;
                    s_spaces[i].owner = 0; s_spaces[i].parent = 0;
                    break;
                }
        }
        if (!pd) return;
        Release(pd);
        if (parent) Release(parent);
    }
}

void AddressSpace::Activate(uint32_t pd) {
    const uint32_t want = pd ? pd : (uint32_t)g_pageDirectory;
    if (!want || !s_paging_on) return;
    if (read_cr3() != want) load_cr3(want);
}

uint32_t AddressSpace::Count() { return s_spaceCount; }

uint32_t AddressSpace::ProgramPages(uint32_t pd) {
    PagingGuard g;
    Space* s = find_space(pd);
    if (!s) return 0;
    const PageDirectoryEntry* d = (const PageDirectoryEntry*)s->pd;
    uint32_t n = 0;
    for (uint32_t pdi = kPrivFirstPde; pdi < kPrivEndPde; ++pdi) {
        if (!(d[pdi].value & Paging::Present)) continue;
        const PageTableEntry* t = (const PageTableEntry*)(d[pdi].value & 0xFFFFF000u);
        for (uint32_t i = 0; i < 1024; ++i) if (t[i].value & Paging::Present) ++n;
    }
    return n;
}
