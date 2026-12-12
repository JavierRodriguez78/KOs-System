#include <memory/paging.hpp>
#include <memory/pmm.hpp>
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
    };
    Space s_spaces[kMaxSpaces];
    volatile uint32_t s_spaceCount = 0;
    bool s_paging_on = false;

    volatile uint32_t g_pagingLock = 0;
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
    kos::arch::x86::smp::g_tlb_generation = kos::arch::x86::smp::g_tlb_generation + 1;
}

static inline void load_cr3(uint32_t phys) { asm volatile("mov %0, %%cr3" : : "r"(phys) : "memory"); }
static inline uint32_t read_cr0() { uint32_t v; asm volatile("mov %%cr0, %0" : "=r"(v)); return v; }
static inline void write_cr0(uint32_t v) { asm volatile("mov %0, %%cr0" : : "r"(v) : "memory"); }

static inline uint32_t pde_index(uint32_t addr) { return (addr >> 22) & 0x3FF; }
static inline uint32_t pte_index(uint32_t addr) { return (addr >> 12) & 0x3FF; }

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
        if (s_spaces[i].pd) ((PageDirectoryEntry*)s_spaces[i].pd)[pdi].value = g_pageDirectory[pdi].value;
}

// An entry of the kernel's first table changed: copy it to every private copy.
static void propagatePte0(uint32_t pti) {
    if (pti == kApiPte) return;
    const PageTableEntry* k = (const PageTableEntry*)(g_pageDirectory[0].value & 0xFFFFF000u);
    for (uint32_t i = 0; i < kMaxSpaces; ++i)
        if (s_spaces[i].pt0) ((PageTableEntry*)s_spaces[i].pt0)[pti].value = k[pti].value;
}

static PageTableEntry* ensureTable(uint32_t vaddr, bool create, bool user=false)
{
    uint32_t pdi = pde_index(vaddr);
    PageDirectoryEntry* dir = dirFor(pdi);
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
    slot->pd = pd; slot->pt0 = pt0; slot->api = api; slot->refs = 1; slot->owner = 0; slot->parent = 0;
    s_spaceCount = s_spaceCount + 1;
    return pd;
}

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
    for (uint32_t i = 0; i < 3; ++i) PMM::FreeFrame(frames[i]);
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
