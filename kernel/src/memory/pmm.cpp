#include <memory/pmm.hpp>
#include <console/logger.hpp>
#include <common/panic.hpp>
#include <memory/boot_memory_map.hpp>
#include <graphics/framebuffer.hpp>
#include <boot/boot_info.hpp>
#include <boot/boot_exclusions.hpp>
#include <lib/stdio.hpp>

using namespace kos::common;
using namespace kos::console;
using namespace kos::memory;



// Simple static bitmap: supports up to 512 MiB by default (131072 frames)
// You can enlarge if needed. For now, detect based on memUpper and cap.
static uint32_t g_totalFrames = 0;
static uint32_t g_freeFrames = 0;
static uint32_t g_allocRover = 0;

static const uint32_t MAX_FRAMES = 1024 * 1024; // up to 4 GiB / 4KiB = 1,048,576 frames; cap to 1M
static uint32_t g_frameCap = 0; // frames managed

static uint32_t g_bitmapWords = 0;
static uint32_t* g_bitmap = nullptr;

// Reserve space for a reasonably large bitmap (1,048,576 frames -> 1,048,576 bits -> 131,072 bytes -> 32,768 uint32)
// We'll put a fixed array in BSS and use only what we need.
static uint32_t s_bitmap_storage[32768];
static uint32_t s_eligible[32768]; // immutable: FreeFrame cannot release a reserved page
static boot_map::Map s_firmware_map;
// The boot information contract (#381), built from the same Multiboot block.
static kos::boot::BootInfo s_boot_info;

namespace {
// PMM::Init runs before paging: physical memory below 4 GiB reads directly.
struct UnpagedMemory : kos::boot::Memory {
    const uint8_t* View(uint64_t phys, uint32_t len) override {
        if (phys >= boot_map::Limit || len > boot_map::Limit - phys) return nullptr;
        return reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(phys));
    }
    bool Read(uint64_t phys, void* out, uint32_t len) override {
        const uint8_t* v = View(phys, len);
        if (!v) return false;
        for (uint32_t i = 0; i < len; ++i) static_cast<uint8_t*>(out)[i] = v[i];
        return true;
    }
};

// Cross-check with the contract: a frame it reserves (kernel, modules,
// boot information, framebuffer, firmware types, the first MiB) must not be
// eligible here. Any such frame is withdrawn and counted. Gaps are left to
// the existing policy (the legacy path without a firmware map uses them).
uint32_t WithdrawContractReserved(uint32_t* eligible, uint32_t cap) {
    using namespace kos::boot;
    uint32_t withdrawn = 0;
    for (uint32_t i = 0; i < s_boot_info.map_count; ++i) {
        const Range& r = s_boot_info.map[i];
        if (r.type == Type::Usable || r.first >= uint64_t(cap) * PAGE_SIZE) continue;
        const uint32_t lo = uint32_t(r.first / PAGE_SIZE);
        const uint64_t hi64 = (r.end + PAGE_SIZE - 1) / PAGE_SIZE;
        const uint32_t hi = hi64 > cap ? cap : uint32_t(hi64);
        for (uint32_t f = lo; f < hi; ++f)
            if (eligible[f >> 5] & (1u << (f & 31u))) { eligible[f >> 5] &= ~(1u << (f & 31u)); ++withdrawn; }
    }
    return withdrawn;
}
}  // namespace

// Frames below 16 MiB are identity-mapped in every address space (the kernel
// image lives there too): they are kept for page directories and tables, which
// the kernel edits through their physical address. Everything else is handed
// out from above that line first.
static const uint32_t kLowWords = (16u * 1024u * 1024u / PAGE_SIZE) / 32u;

// Several CPUs (and preempted threads) allocate frames at once.
static volatile uint32_t g_pmmLock = 0;
namespace {
struct PmmGuard {
    uint32_t flags;
    PmmGuard() {
        asm volatile("pushf; pop %0; cli" : "=r"(flags) :: "memory");
        while (__sync_lock_test_and_set(&g_pmmLock, 1u)) asm volatile("pause");
    }
    ~PmmGuard() {
        __sync_lock_release(&g_pmmLock);
        if (flags & 0x200) asm volatile("sti" ::: "memory");
    }
};
}

static inline void bset(uint32_t idx) { g_bitmap[idx >> 5] |= (1u << (idx & 31)); }
static inline void bclr(uint32_t idx) { g_bitmap[idx >> 5] &= ~(1u << (idx & 31)); }
static inline bool bget(uint32_t idx) { return (g_bitmap[idx >> 5] >> (idx & 31)) & 1u; }

uint32_t PMM::TotalFrames() { return g_frameCap; }
uint32_t PMM::FreeFrames() { return g_freeFrames; }
bool PMM::FirmwareMapAvailable() { return s_firmware_map.valid; }
bool PMM::FirmwareRamOverlap(uint64_t base,uint64_t bytes) { return s_firmware_map.RamOverlap(base,bytes); }
bool PMM::FirmwareAcpiRange(uint64_t base,uint64_t bytes) { return s_firmware_map.AcpiRange(base,bytes); }
namespace {
kos::boot::Framebuffer ActiveBootFramebuffer() {
    if(!kos::gfx::IsAvailable()) return {};
    const auto& f=kos::gfx::GetInfo();
    return {true,f.addr,f.pitch,f.width,f.height,f.bpp,f.type};
}
}
bool PMM::BootResourceExclusionsAvailable() {
    return kos::boot::BootExclusionsComplete(s_boot_info,ActiveBootFramebuffer());
}
kos::boot::Exclusion PMM::BootResourceOverlap(uint64_t base,uint64_t bytes) {
    return kos::boot::BootResourceCheck(s_boot_info,ActiveBootFramebuffer(),base,bytes);
}


void PMM::Init(uint32_t memLowerKB, uint32_t memUpperKB,
               phys_addr_t kernelStart, phys_addr_t kernelEnd,
               const void* multibootInfo, uint32_t multibootMagic)
{
    // memLowerKB: conventional memory below 1MiB
    // memUpperKB: amount of memory above 1MiB in KiB reported by Multiboot v1 (not accurate for > 4GiB)
    uint64_t totalBytes = (uint64_t)memLowerKB * 1024ull + (uint64_t)memUpperKB * 1024ull;
    if (memLowerKB == 0 && memUpperKB == 0) {
        // Fallback if multiboot memory not provided: assume 128 MiB total
        totalBytes = 128ull * 1024ull * 1024ull;
    }
    if (totalBytes < (1ull << 20)) totalBytes = (1ull << 20); // at least 1MiB

    // Keep the existing conservative capacity policy (including the old
    // MB2 128 MiB cap) for this change; the map removes holes, not expands RAM.
    const uint64_t frames=totalBytes/PAGE_SIZE;
    g_totalFrames=frames>MAX_FRAMES?MAX_FRAMES:uint32_t(frames);
    g_frameCap = g_totalFrames;
    g_bitmap = s_bitmap_storage;
    g_bitmapWords = (g_frameCap + 31u) / 32u;

    // GRUB supplies physical pointers before paging is enabled. Validate
    // bounds and copy the descriptors; no reliance on bootloader memory later.
    using namespace boot_map;
    Status status=Status::Missing;
    uint64_t info_bytes=0,map_addr=0,map_bytes=0,mods_addr=0,mods_bytes=0;
    const auto* info=static_cast<const uint8_t*>(multibootInfo);
    const uint64_t info_addr=reinterpret_cast<kos::common::uintptr_t>(info);
    const auto span=[](uint64_t addr,uint64_t size){
        return addr && size && addr<Limit && size<=Limit-addr;
    };
    s_firmware_map.Clear();
    if (info && multibootMagic==0x2BADB002u) {
        if (!span(info_addr,116)) kos::kernel::Panic("PMM: invalid Multiboot1 info range");
        info_bytes=116;
        const uint32_t flags=U32(info);
        if (flags&(1u<<6)) {
            map_bytes=U32(info+44);map_addr=U32(info+48);
            status=span(map_addr,map_bytes)&&map_bytes<=MaxBytes
                ?s_firmware_map.ParseV1(reinterpret_cast<const uint8_t*>(uint32_t(map_addr)),uint32_t(map_bytes))
                :Status::Invalid;
        }
        if (flags&(1u<<3)) {
            const uint32_t count=U32(info+20);
            mods_addr=U32(info+24);mods_bytes=uint64_t(count)*16;
            if (count>256 || (count && !span(mods_addr,mods_bytes)))
                kos::kernel::Panic("PMM: invalid Multiboot1 modules");
            if (count) {
                const auto* mods=reinterpret_cast<const uint8_t*>(uint32_t(mods_addr));
                for (uint32_t i=0;i<count;++i) {
                    const uint32_t start=U32(mods+i*16),end=U32(mods+i*16+4);
                    if (end<start || !s_firmware_map.Add(start,uint64_t(end)-start,2))
                        kos::kernel::Panic("PMM: invalid Multiboot1 module range");
                }
            }
        }
    } else if (info && multibootMagic==0x36d76289u) {
        if (!span(info_addr,8) || (info_addr&7u)) kos::kernel::Panic("PMM: invalid Multiboot2 info range");
        info_bytes=U32(info);
        status=span(info_addr,info_bytes)&&info_bytes<=MaxBytes
            ?s_firmware_map.ParseV2(info,uint32_t(info_bytes)):Status::Invalid;
    }
    if (status==Status::Invalid) kos::kernel::Panic("PMM: invalid advertised firmware memory map");
    if (status==Status::Valid) {
        Eligibility(s_firmware_map,s_eligible,g_frameCap);
        Logger::Log("PMM: firmware memory map accepted");
    } else {
        // Legacy compatibility only. This is NOT a native MMIO authority.
        for (uint32_t w=0;w<g_bitmapWords;++w) s_eligible[w]=~0u;
        if (g_bitmapWords && (g_frameCap&31u))
            s_eligible[g_bitmapWords-1]=(1u<<(g_frameCap&31u))-1u;
        for (uint32_t i=0;i<s_firmware_map.count;++i) {
            const auto& r=s_firmware_map.entries[i];
            if (r.type!=1) Paint(s_eligible,g_frameCap,r.first,r.end,false);
        }
        Logger::Log("PMM: firmware memory map unavailable; legacy RAM limit");
    }
    const auto reserve=[&](uint64_t base,uint64_t length) {
        if (length && base<Limit && length<=~uint64_t(0)-base)
            Paint(s_eligible,g_frameCap,base,base+length,false);
    };
    reserve(0,0x100000u);
    reserve(kernelStart,uint64_t(kernelEnd)-kernelStart);
    reserve(info_addr,info_bytes);
    reserve(map_addr,map_bytes);
    reserve(mods_addr,mods_bytes);
    if (kos::gfx::IsAvailable()) {
        const auto& fb=kos::gfx::GetInfo();
        reserve(fb.addr,uint64_t(fb.pitch)*fb.height);
    }
    {
        UnpagedMemory mem;
        kos::boot::Build(mem, multibootMagic, info_addr, kos::boot::Image{kernelStart, kernelEnd}, s_boot_info);
        const uint32_t withdrawn = WithdrawContractReserved(s_eligible, g_frameCap);
        uint64_t high = 0;
        for (uint32_t i = 0; i < s_boot_info.map_count; ++i) {
            const auto& r = s_boot_info.map[i];
            if (r.type == kos::boot::Type::Usable && r.end > Limit) high += r.end - (r.first > Limit ? r.first : Limit);
        }
        char line[160];
        kos::sys::snprintf(line, sizeof line, "PMM: boot information v%u %s, %u ranges, usable %u MiB (%u MiB above 4 GiB, not addressed by i386); %u reserved frames withdrawn",
                           unsigned(s_boot_info.version), kos::boot::StatusName(s_boot_info.status),
                           unsigned(s_boot_info.map_count), unsigned(s_boot_info.UsableBytes() >> 20),
                           unsigned(high >> 20), unsigned(withdrawn));
        Logger::Log(line);
    }
    for (uint32_t w=0;w<g_bitmapWords;++w) g_bitmap[w]=~s_eligible[w];

    // Count free frames
    uint32_t used = 0;
    for (uint32_t f = 0; f < g_frameCap; ++f) if (bget(f)) ++used;
    g_freeFrames = g_frameCap - used;
    g_allocRover = (g_bitmapWords > kLowWords) ? kLowWords : 0;

    char msg[80];
    // Simple decimal formatter
    auto utoa = [](uint32_t v, char* b){ char tmp[16]; int i=0; if(!v){b[0]='0';b[1]=0;return;} while(v){tmp[i++]='0'+(v%10);v/=10;} int j=0; while(i){b[j++]=tmp[--i];} b[j]=0; };
    char tf[16], ff[16]; utoa(g_frameCap, tf); utoa(g_freeFrames, ff);
    const char* prefix = "PMM: frames total=";
    int k = 0; for (const char* p = prefix; *p; ++p) msg[k++] = *p; for (int i=0; tf[i]; ++i) msg[k++]=tf[i]; msg[k++]=' ';
    const char* mid = "free="; for (const char* p = mid; *p; ++p) msg[k++] = *p; for (int i=0; ff[i]; ++i) msg[k++]=ff[i]; msg[k]=0;
    Logger::Log(msg);
}

void PMM::markRangeUsed(phys_addr_t start, phys_addr_t end)
{
    if (end <= start) return;
    PmmGuard g;
    uint32_t s = (uint32_t)(start / PAGE_SIZE);
    uint32_t e = (uint32_t)((end + PAGE_SIZE - 1) / PAGE_SIZE);
    if (e > g_frameCap) e = g_frameCap;
    for (uint32_t f = s; f < e; ++f) if (!bget(f)) { bset(f); if (g_freeFrames) --g_freeFrames; }
}

void PMM::markRangeFree(phys_addr_t start, phys_addr_t end)
{
    if (end <= start) return;
    PmmGuard g;
    uint32_t s = (uint32_t)(start / PAGE_SIZE);
    uint32_t e = (uint32_t)((end + PAGE_SIZE - 1) / PAGE_SIZE);
    if (e > g_frameCap) e = g_frameCap;
    for (uint32_t f = s; f < e; ++f) if ((s_eligible[f>>5]&(1u<<(f&31u))) && bget(f)) { bclr(f); ++g_freeFrames; }
}

// First free frame in bitmap words [from, to), or 0.
static phys_addr_t take_frame(uint32_t from, uint32_t to)
{
    for (uint32_t w = from; w < to; ++w) {
        const uint32_t word = g_bitmap[w];
        if (word == 0xFFFFFFFFu) continue;
        const uint32_t frame = (w << 5) + (uint32_t)__builtin_ctz(~word);
        if (frame >= g_frameCap) return 0;
        bset(frame);
        if (g_freeFrames) --g_freeFrames;
        return (phys_addr_t)frame * PAGE_SIZE;
    }
    return 0;
}

phys_addr_t PMM::AllocFrame()
{
    PmmGuard g;
    if (!g_freeFrames || !g_bitmapWords) return 0;
    // Above 16 MiB first (from the rover), then the low frames as a last resort.
    const uint32_t lo = (g_bitmapWords > kLowWords) ? kLowWords : 0;
    if (g_allocRover < lo) g_allocRover = lo;
    phys_addr_t pa = take_frame(g_allocRover, g_bitmapWords);
    if (!pa) pa = take_frame(lo, g_allocRover);
    if (!pa) pa = take_frame(0, lo);
    if (pa && (uint32_t)(pa / PAGE_SIZE / 32) >= lo) g_allocRover = (uint32_t)(pa / PAGE_SIZE / 32);
    KASSERT((pa & (PAGE_SIZE - 1)) == 0);
    return pa;
}

phys_addr_t PMM::AllocLowFrame()
{
    PmmGuard g;
    if (!g_freeFrames || !g_bitmapWords) return 0;
    const uint32_t lo = (g_bitmapWords > kLowWords) ? kLowWords : g_bitmapWords;
    return take_frame(0, lo);
}

phys_addr_t PMM::AllocUserFrame()
{
    const phys_addr_t pa = AllocLowFrame();
    if (pa) {
        auto* p = reinterpret_cast<volatile uint32_t*>(pa);
        for (uint32_t i = 0; i < PAGE_SIZE / sizeof(uint32_t); ++i) p[i] = 0;
    }
    return pa;
}

void PMM::FreeFrame(phys_addr_t addr)
{
    if (!addr) return;  // 0 is the allocation failure sentinel, never a frame to free.
    // Invariant: freeing must be page-aligned
    KASSERT(((uint32_t)addr & (PAGE_SIZE - 1)) == 0);
    uint32_t f = (uint32_t)(addr / PAGE_SIZE);
    PmmGuard g;
    if (f < g_frameCap && (s_eligible[f>>5]&(1u<<(f&31u))) && bget(f)) { bclr(f); ++g_freeFrames; }
}


