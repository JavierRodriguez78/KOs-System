// The x86-64 kernel's base drivers and first desktop (#388, tracker #378).
//
// After the processes of #385-#387 have run, on the BSP:
//
// - PCI: every function of configuration space (mechanism 1), its BARs
//   decoded with their real width (kernel/include/drivers/x64/pci64.hpp).
//   The display controller scanning out the framebuffer is named, never
//   probed.
// - Storage: every virtio-blk device (modern transport, the shared
//   drivers/virtio/virtio_pci.hpp) is started from its BARs wherever the
//   firmware put them (a 64-bit BAR above 4 GiB too: the MMIO window maps
//   any physical address), its queue and requests in DMA pages checked
//   against the device's own mask (64 bits: VIRTIO_F_VERSION_1). Each disk
//   is read; only a KOs test disk (blk64.hpp) is written, and only its
//   scratch sector. A real disk is never written.
// - Input: the i8042, keyboard (IRQ 1) and mouse (IRQ 12) through the 8259
//   on the BSP; the IRQ handler only queues the bytes (kos64_input_irq).
// - Desktop: on the firmware's framebuffer (32 bpp RGB: UEFI GOP, or VBE
//   set by GRUB under BIOS), x64_desktop.hpp: a bar, a
//   terminal window with the drivers' report, a pointer. Keys type into its
//   input line, Enter runs the line (help, pci, disks, cpus, or an echo), a
//   click focuses the window or not. Everything it does is also written to
//   the serial line, for tools/x64_desktop_test.py.
//
// The desktop loop is the BSP's idle loop: it sleeps in hlt between
// interrupts. Without a 32-bit RGB framebuffer (EGA text) there is no desktop.
#include <boot/boot_info.hpp>
#include <drivers/virtio/virtio_pci.hpp>
#include <drivers/x64/blk64.hpp>
#include <drivers/x64/dma64.hpp>
#include <drivers/x64/pci64.hpp>
#include <drivers/x64/ps2_64.hpp>
#include <graphics/x64_desktop.hpp>
#include <memory/vm64.hpp>

extern "C" {
#include "serial64.h"
}

namespace pci = kos::x64drv::pci;
namespace dma = kos::x64drv::dma;
namespace ps2 = kos::x64drv::ps2;
namespace blk = kos::x64drv::blk;
namespace vio = kos::drivers::virtio;
namespace gx = kos::x64gfx;
using kos::boot::BootInfo;
using u64 = kos::common::uint64_t;
using u32 = kos::common::uint32_t;
using u16 = kos::common::uint16_t;
using u8 = kos::common::uint8_t;
using i32 = kos::common::int32_t;

const BootInfo& kos64_boot_record();
void* operator new(unsigned long, void* p) noexcept;

extern "C" {
u64 kos64_mmio_map(const char* name, u64 pa, u64 bytes);
u64 kos64_fb_va(void);
u64 kos64_frame_alloc(void);
void kos64_frame_free(u64 pa);
u64 kos64_pit_ticks(void);
u32 kos64_cpus_online(void);
void kos64_kernel_lock(void);
void kos64_kernel_unlock(void);
}

namespace {

void puts(const char* s) { kos64_puts(s); }
void hex(u64 v) { kos64_put_hex(v); }
void dec(u64 v) { kos64_put_dec(v); }

inline void outl(u16 port, u32 v) { __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(port)); }
inline u32 inl(u16 port) {
    u32 v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

// ---- text for the window

struct Line {
    char s[gx::Desktop::kCols] = {};
    u32 n = 0;
    Line& Add(const char* t) {
        while (*t && n + 1 < sizeof s) s[n++] = *t++;
        s[n] = 0;
        return *this;
    }
    Line& Dec(u64 v) {
        char b[24];
        int i = 0;
        do { b[i++] = char('0' + v % 10); v /= 10; } while (v);
        while (i && n + 1 < sizeof s) s[n++] = b[--i];
        s[n] = 0;
        return *this;
    }
    Line& Hex(u64 v, int digits = 0) {
        static const char k[] = "0123456789abcdef";
        Add("0x");
        int d = 16;
        while (d > 1 && !((v >> (4 * (d - 1))) & 0xF) && d > digits) --d;
        for (int i = d - 1; i >= 0; --i)
            if (n + 1 < sizeof s) s[n++] = k[(v >> (4 * i)) & 0xF];
        s[n] = 0;
        return *this;
    }
};

// What the drivers found, shown in the window once it is drawn
constexpr u32 kReport = 24;
Line g_report[kReport];
u32 g_reports;
void Report(const Line& l) {
    if (g_reports < kReport) g_report[g_reports++] = l;
}

// ---- PCI configuration space, mechanism 1

struct PortConfig final : pci::Config {
    static u32 Address(u8 b, u8 s, u8 f, u8 off) {
        return 0x80000000u | u32(b) << 16 | u32(s & 31) << 11 | u32(f & 7) << 8 | (off & 0xFC);
    }
    u32 Read32(u8 b, u8 s, u8 f, u8 off) override {
        outl(0xCF8, Address(b, s, f, off));
        return inl(0xCFC);
    }
    void Write32(u8 b, u8 s, u8 f, u8 off, u32 v) override {
        outl(0xCF8, Address(b, s, f, off));
        outl(0xCFC, v);
    }
};

alignas(16) u8 g_bus_mem[sizeof(pci::Bus)];
pci::Bus* g_bus;
PortConfig g_cfg;

void Bdf(const pci::Function& f) {
    static const char k[] = "0123456789abcdef";
    const char t[] = {k[f.bus >> 4], k[f.bus & 15], ':', k[f.slot >> 4], k[f.slot & 15], '.', char('0' + f.fn), 0};
    puts(t);
}
Line& Bdf(Line& l, const pci::Function& f) {
    static const char k[] = "0123456789abcdef";
    const char t[] = {k[f.bus >> 4], k[f.bus & 15], ':', k[f.slot >> 4], k[f.slot & 15], '.', char('0' + f.fn), 0};
    return l.Add(t);
}
void Hex4(u16 v) {
    static const char k[] = "0123456789abcdef";
    const char t[] = {k[(v >> 12) & 15], k[(v >> 8) & 15], k[(v >> 4) & 15], k[v & 15], 0};
    puts(t);
}

void PciScan() {
    g_bus = new (g_bus_mem) pci::Bus();
    pci::Enumerate(g_cfg, *g_bus);
    const BootInfo& b = kos64_boot_record();
    u32 above = 0, mem64 = 0;
    for (u32 i = 0; i < g_bus->count; ++i) {
        const pci::Function& f = g_bus->f[i];
        puts("KOS64: pci: ");
        Bdf(f);
        puts(" ");
        Hex4(f.vendor);
        puts(":");
        Hex4(f.device);
        puts(" ");
        puts(pci::ClassName(f.cls, f.sub));
        for (u8 k = 0; k < f.bars; ++k) {
            const pci::Bar& bar = f.bar[k];
            puts("; BAR");
            dec(bar.index);
            puts(" ");
            puts(pci::BarName(bar));
            puts(" ");
            hex(bar.base);
            if (bar.sized) {
                puts(" ");
                dec(bar.size >= 1024 ? bar.size / 1024 : bar.size);
                puts(bar.size >= 1024 ? " KiB" : " bytes");
                if (!bar.usable) puts(" (unusable)");
            } else {
                puts(" (not probed)");
            }
            if (bar.kind == pci::BarKind::Mem64) ++mem64;
            if (bar.kind == pci::BarKind::Mem64 && bar.base >> 32) ++above;
        }
        puts("\n");
        // The controller whose BAR holds the firmware's framebuffer: never touched
        if (f.Display() && b.framebuffer.present)
            for (u8 k = 0; k < f.bars; ++k)
                if (f.bar[k].base && f.bar[k].base <= b.framebuffer.address &&
                    b.framebuffer.address - f.bar[k].base < (u64(1) << 32)) {
                    puts("KOS64: pci: the firmware's framebuffer ");
                    hex(b.framebuffer.address);
                    puts(" is in BAR");
                    dec(f.bar[k].index);
                    puts(" of display controller ");
                    Bdf(f);
                    puts(": scanned out by the firmware's mode, its BARs never probed\n");
                    break;
                }
    }
    puts("KOS64: pci: ");
    dec(g_bus->count);
    puts(" functions");
    if (g_bus->over) {
        puts(" (");
        dec(g_bus->over);
        puts(" more not kept)");
    }
    puts(", ");
    dec(mem64);
    puts(" 64-bit memory BARs (");
    dec(above);
    puts(" above 4 GiB), ");
    dec(g_bus->invalid_bars);
    puts(" unusable BARs\n");
    Line l;
    l.Add("PCI: ").Dec(g_bus->count).Add(" functions, ").Dec(mem64).Add(" 64-bit BARs (").Dec(above).Add(" above 4 GiB)");
    Report(l);
}

// ---- virtio-blk

struct FuncConfig final : vio::ConfigSpace {
    const pci::Function* f = nullptr;
    u32 Read32(u32 off) override { return g_cfg.Read32(f->bus, f->slot, f->fn, u8(off)); }
};

struct MmioIo final : vio::RegisterIo {
    volatile u8* base[4] = {nullptr, nullptr, nullptr, nullptr};
    u32 limit[4] = {0, 0, 0, 0};
    bool Ok(vio::Area a, u32 o, u32 n) const { return base[int(a)] && o + n >= o && o + n <= limit[int(a)]; }
    volatile u8* At(vio::Area a, u32 o) const { return base[int(a)] + o; }
    u8 Read8(vio::Area a, u32 o) override { return Ok(a, o, 1) ? *At(a, o) : 0xFF; }
    u16 Read16(vio::Area a, u32 o) override { return Ok(a, o, 2) ? *reinterpret_cast<volatile u16*>(At(a, o)) : 0xFFFF; }
    u32 Read32(vio::Area a, u32 o) override { return Ok(a, o, 4) ? *reinterpret_cast<volatile u32*>(At(a, o)) : ~0u; }
    void Write8(vio::Area a, u32 o, u8 v) override { if (Ok(a, o, 1)) *At(a, o) = v; }
    void Write16(vio::Area a, u32 o, u16 v) override { if (Ok(a, o, 2)) *reinterpret_cast<volatile u16*>(At(a, o)) = v; }
    void Write32(vio::Area a, u32 o, u32 v) override { if (Ok(a, o, 4)) *reinterpret_cast<volatile u32*>(At(a, o)) = v; }
    u32 NowUs() override { return u32(kos64_pit_ticks() * 10000u); }   // the 100 Hz clock
    void Relax() override { __asm__ volatile("pause" ::: "memory"); }
};

// Kernel frames, taken under the kernel lock (the APs share the pool)
struct KernelFrames final : dma::Source {
    u64 Alloc() override {
        kos64_kernel_lock();
        const u64 pa = kos64_frame_alloc();
        kos64_kernel_unlock();
        return pa;
    }
    void Free(u64 pa) override {
        kos64_kernel_lock();
        kos64_frame_free(pa);
        kos64_kernel_unlock();
    }
};
KernelFrames g_frames;

inline u8* Direct(u64 pa) { return reinterpret_cast<u8*>(kos::vm64::kDirectMap + pa); }

struct Disk {
    const pci::Function* f = nullptr;
    FuncConfig cfg;
    MmioIo io;
    vio::Device dev;
    vio::Virtqueue q;
    blk::Geometry g;
    blk::TestDisk t;
    u64 mask = 0;
    u64 queue_pa = 0, req_pa = 0, data_pa = 0;   // the request: header at 0, status at 16
    u32 reads = 0, writes = 0, refused = 0;
};
constexpr u32 kMaxDisks = 4;
alignas(16) u8 g_disk_mem[kMaxDisks][sizeof(Disk)];
Disk* g_disk[kMaxDisks];
u32 g_disks;

// One request of `count` sectors at `sector`, through the data page. A
// write is made only when the test disk's rule allows it, else refused.
bool Request(Disk& d, u32 type, u64 sector, u32 count) {
    if (!blk::InRange(d.g, sector, count)) return false;
    if (type == blk::kOut && !blk::MayWrite(d.t, d.g, sector, count)) {
        ++d.refused;
        return false;
    }
    blk::Header* h = reinterpret_cast<blk::Header*>(Direct(d.req_pa));
    h->type = type;
    h->reserved = 0;
    h->sector = sector;
    volatile u8* status = Direct(d.req_pa) + 16;
    *status = 0xFF;
    const vio::Segment segs[3] = {
        {d.req_pa, 16, false}, {d.data_pa, count * blk::kSector, type == blk::kIn}, {d.req_pa + 16, 1, true}};
    u32 written = 0;
    const vio::QueueResult r = d.q.Call(segs, 3, 2000000, &written);
    if (r != vio::QueueResult::Ok || *status != blk::kOk) {
        puts("KOS64: blk: request failed: ");
        puts(vio::QueueResultName(r));
        puts(", status ");
        dec(*status);
        puts("\n");
        return false;
    }
    if (type == blk::kIn) ++d.reads;
    else ++d.writes;
    return true;
}

// The largest queue that fits one page, at most what the transport keeps
u16 QueueEntries() {
    u16 n = vio::Virtqueue::kMaxEntries;
    while (n > 2 && vio::QueueBytes(n) > dma::kPage) n = u16(n / 2);
    return n;
}

bool MapCaps(Disk& d, const vio::Caps& caps) {
    const vio::Region* r[4] = {&caps.common, &caps.notify, &caps.isr, &caps.device};
    u8 mapped_bar[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    u64 mapped_va[6] = {};
    for (int i = 0; i < 4; ++i) {
        if (!r[i]->present) continue;
        const pci::Bar* bar = nullptr;
        for (u8 k = 0; k < d.f->bars; ++k)
            if (d.f->bar[k].index == r[i]->bar) bar = &d.f->bar[k];
        if (!bar || !bar->usable || bar->kind == pci::BarKind::Io || u64(r[i]->offset) + r[i]->length > bar->size) {
            puts("KOS64: blk: a virtio structure is not in a usable memory BAR\n");
            return false;
        }
        int slot = -1;
        for (int k = 0; k < 6; ++k)
            if (mapped_bar[k] == r[i]->bar) slot = k;
        if (slot < 0) {
            for (int k = 0; k < 6 && slot < 0; ++k)
                if (mapped_bar[k] == 0xFF) slot = k;
            const u64 bytes = bar->size > (1u << 20) ? (1u << 20) : bar->size;
            if (u64(r[i]->offset) + r[i]->length > bytes) return false;
            mapped_va[slot] = kos64_mmio_map("virtio-blk", bar->base, bytes);
            if (!mapped_va[slot]) return false;
            mapped_bar[slot] = r[i]->bar;
            puts("KOS64: blk: ");
            Bdf(*d.f);
            puts(" BAR");
            dec(bar->index);
            puts(" (");
            puts(pci::BarName(*bar));
            puts(") ");
            hex(bar->base);
            puts(" mapped at ");
            hex(mapped_va[slot]);
            puts("\n");
        }
        d.io.base[i] = reinterpret_cast<volatile u8*>(mapped_va[slot] + r[i]->offset);
        d.io.limit[i] = r[i]->length;
    }
    return true;
}

bool StartDisk(Disk& d) {
    // Memory decoding and bus mastering on, INTx off: completions are polled
    const u32 cmd = g_cfg.Read32(d.f->bus, d.f->slot, d.f->fn, 0x04);
    g_cfg.Write32(d.f->bus, d.f->slot, d.f->fn, 0x04,
                  (cmd & 0xFFFF) | pci::kCommandMemory | pci::kCommandMaster | pci::kCommandIntxOff);
    d.cfg.f = d.f;
    vio::Caps caps;
    const vio::CapResult cr = vio::ParseCaps(d.cfg, &caps);
    if (cr != vio::CapResult::Ok) {
        puts("KOS64: blk: no modern virtio capabilities: ");
        puts(vio::CapResultName(cr));
        puts("\n");
        return false;
    }
    if (!MapCaps(d, caps)) return false;
    const vio::InitResult ir = d.dev.Init(d.io, caps.notify_multiplier, blk::kFeatureRo | blk::kFeatureBlkSize, 0);
    if (ir != vio::InitResult::Ok) {
        puts("KOS64: blk: device refused: ");
        puts(vio::InitResultName(ir));
        puts("\n");
        return false;
    }
    // VIRTIO_F_VERSION_1 negotiated: 64-bit ring and buffer addresses
    d.mask = dma::MaskOf(dma::Kind::VirtioModern);
    dma::Pool pool(g_frames, d.mask);
    d.queue_pa = pool.Page();
    d.req_pa = pool.Page();
    d.data_pa = pool.Page();
    if (!d.queue_pa || !d.req_pa || !d.data_pa) {
        puts("KOS64: blk: no DMA page within the device's mask\n");
        d.dev.Fail();
        return false;
    }
    for (u32 i = 0; i < dma::kPage; ++i) Direct(d.queue_pa)[i] = Direct(d.req_pa)[i] = Direct(d.data_pa)[i] = 0;
    const vio::DmaBuffer mem{Direct(d.queue_pa), d.queue_pa, u32(dma::kPage)};
    const vio::QueueResult qr = d.dev.SetupQueue(0, mem, QueueEntries(), &d.q);
    if (qr != vio::QueueResult::Ok) {
        puts("KOS64: blk: queue 0: ");
        puts(vio::QueueResultName(qr));
        puts("\n");
        d.dev.Fail();
        return false;
    }
    d.dev.DriverOk();
    u8 raw[24] = {};
    if (!d.dev.ReadDeviceConfig(0, raw, sizeof raw)) {
        puts("KOS64: blk: its configuration kept changing\n");
        d.dev.Fail();
        return false;
    }
    d.g = blk::ParseConfig(raw, d.dev.Features());
    puts("KOS64: blk: ");
    Bdf(*d.f);
    puts(" virtio-blk ");
    Hex4(d.f->device);
    puts(": ");
    dec(d.g.sectors);
    puts(" sectors (");
    dec(d.g.sectors / 2048);
    puts(" MiB), block ");
    dec(d.g.block);
    puts(d.g.read_only ? ", read-only" : "");
    puts("; queue of ");
    dec(d.q.Size());
    puts(" entries; DMA mask ");
    dec(dma::Bits(d.mask));
    puts(" bits (VIRTIO_F_VERSION_1), pages ");
    hex(d.queue_pa);
    puts(" ");
    hex(d.req_pa);
    puts(" ");
    hex(d.data_pa);
    puts(" within it\n");
    return true;
}

void CheckDisk(Disk& d) {
    Line l;
    Bdf(l.Add("Disk "), *d.f).Add(": ").Dec(d.g.sectors / 2048).Add(" MiB");
    if (!Request(d, blk::kIn, 0, 1)) {
        puts("KOS64: blk: sector 0 unreadable\n");
        Report(l.Add(", unreadable"));
        return;
    }
    d.t = blk::ParseTestDisk(Direct(d.data_pa), d.g.sectors);
    if (!d.t.valid) {
        // Not ours: only read. Say what it holds, as a hint for the reader
        const u8* s = Direct(d.data_pa);
        const bool mbr = s[510] == 0x55 && s[511] == 0xAA;
        puts("KOS64: blk: ");
        Bdf(*d.f);
        puts(": not a KOs test disk");
        puts(mbr ? " (sector 0 has a boot signature)" : "");
        puts(": only read, never written\n");
        Report(l.Add(", not a test disk: read-only"));
        return;
    }
    // Its pattern sectors, 8 at a time
    u32 bad = 0, checked = 0;
    for (u64 s = 1; s <= d.t.pattern; s += 8) {
        const u32 n = u32(d.t.pattern + 1 - s < 8 ? d.t.pattern + 1 - s : 8);
        if (!Request(d, blk::kIn, s, n)) { ++bad; break; }
        for (u32 k = 0; k < n; ++k) {
            const u8* p = Direct(d.data_pa) + k * blk::kSector;
            for (u32 i = 0; i < blk::kSector; ++i)
                if (p[i] != blk::PatternByte(s + k, i)) { ++bad; break; }
            ++checked;
        }
    }
    puts("KOS64: blk: ");
    Bdf(*d.f);
    puts(": KOs test disk, ");
    dec(checked);
    puts(" pattern sectors read, ");
    if (bad) {
        dec(bad);
        puts(" wrong: FAIL\n");
    } else {
        puts("all match\n");
    }
    l.Add(", test disk: ").Dec(checked).Add(bad ? " WRONG" : " match");
    // The rule holds in the driver itself: sector 0 is never written
    const bool refused = !Request(d, blk::kOut, 0, 1) && d.refused == 1;
    puts("KOS64: blk: a write to sector 0 refused by the test-disk rule: ");
    puts(refused ? "PASS\n" : "FAIL\n");
    if (!d.t.writable) {
        puts("KOS64: blk: the test disk does not allow writes: only read\n");
        Report(l);
        return;
    }
    // The scratch sector: a nonce from the TSC, written, read back
    u32 lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    const u64 nonce = (u64(hi) << 32 | lo) ^ 0x5A5A5A5A5A5A5A5Aull;
    u8* p = Direct(d.data_pa);
    static const char tag[16] = {'K', 'O', 'S', '6', '4', ' ', 'S', 'C', 'R', 'A', 'T', 'C', 'H', ' ', ' ', ' '};
    for (u32 i = 0; i < 16; ++i) p[i] = u8(tag[i]);
    for (u32 i = 0; i < 8; ++i) p[16 + i] = u8(nonce >> (8 * i));
    for (u32 i = 24; i < blk::kSector; ++i) p[i] = u8(nonce >> (8 * (i & 7))) ^ u8(i);
    bool ok = Request(d, blk::kOut, d.t.scratch, 1);
    for (u32 i = 0; i < blk::kSector; ++i) p[i] = 0;
    ok = ok && Request(d, blk::kIn, d.t.scratch, 1);
    for (u32 i = 0; ok && i < blk::kSector; ++i) {
        const u8 want = i < 16 ? u8(tag[i]) : i < 24 ? u8(nonce >> (8 * (i - 16))) : u8(u8(nonce >> (8 * (i & 7))) ^ u8(i));
        if (p[i] != want) ok = false;
    }
    puts("KOS64: blk: ");
    Bdf(*d.f);
    puts(": scratch sector ");
    dec(d.t.scratch);
    puts(" written with nonce ");
    hex(nonce);
    puts(" and read back: ");
    puts(ok ? "PASS\n" : "FAIL\n");
    l.Add(ok ? ", scratch ok" : ", scratch FAILED");
    Report(l);
}

void Disks() {
    for (u32 i = 0; i < g_bus->count && g_disks < kMaxDisks; ++i) {
        const pci::Function& f = g_bus->f[i];
        if (f.vendor != vio::kPciVendorVirtio || (f.device != blk::kDeviceModern && f.device != blk::kDeviceTransitional))
            continue;
        Disk* d = new (g_disk_mem[g_disks]) Disk();
        d->f = &f;
        if (!StartDisk(*d)) continue;
        g_disk[g_disks++] = d;
        CheckDisk(*d);
    }
    u32 written = 0, reads = 0;
    for (u32 i = 0; i < g_disks; ++i) {
        written += g_disk[i]->writes;
        reads += g_disk[i]->reads;
    }
    puts("KOS64: blk: ");
    dec(g_disks);
    puts(g_disks == 1 ? " virtio disk, " : " virtio disks, ");
    dec(reads);
    puts(" reads, ");
    dec(written);
    puts(" writes (test disks' scratch sectors only)\n");
}

// ---- PS/2

constexpr u16 kData = 0x60, kStatus = 0x64;
bool WaitIn() {
    for (u32 i = 0; i < 1000000; ++i)
        if (!(kos64_inb(kStatus) & 2)) return true;
    return false;
}
bool WaitOut() {
    for (u32 i = 0; i < 1000000; ++i)
        if (kos64_inb(kStatus) & 1) return true;
    return false;
}
void Command(u8 c) { WaitIn(); kos64_outb(kStatus, c); }
void Data(u8 d) { WaitIn(); kos64_outb(kData, d); }
int Answer() { return WaitOut() ? kos64_inb(kData) : -1; }
void Flush() {
    for (int i = 0; i < 64 && (kos64_inb(kStatus) & 1); ++i) (void)kos64_inb(kData);
}

// Bytes from the IRQ handler: bit 8 set for the mouse
constexpr u32 kRing = 512;
volatile u16 g_ring[kRing];
volatile u32 g_head, g_tail;
volatile u32 g_lost;
bool g_ps2;

bool Ps2Start() {
    if (kos64_inb(kStatus) == 0xFF) {
        puts("KOS64: ps2: no i8042 controller\n");
        return false;
    }
    Command(0xAD);               // both ports off while configuring
    Command(0xA7);
    Flush();
    Command(0x20);
    const int cfg = Answer();
    if (cfg < 0) {
        puts("KOS64: ps2: the controller does not answer\n");
        return false;
    }
    u8 c = u8(cfg);
    c = u8((c & ~0x03u) | 0x40u);   // no IRQs yet, scancode translation to set 1
    Command(0x60);
    Data(c);
    Command(0xA8);               // the mouse port
    Command(0xD4);
    Data(0xF6);                  // defaults
    const int a1 = Answer();
    Command(0xD4);
    Data(0xF4);                  // streaming on
    const int a2 = Answer();
    Command(0xAE);               // the keyboard port
    Data(0xF4);                  // scanning on
    const int a3 = Answer();
    Flush();
    c = u8((c | 0x03u) & ~0x30u);   // both IRQs, both clocks
    Command(0x60);
    Data(c);
    // The 8259: IRQ 1, the cascade, IRQ 12
    kos64_outb(0x21, u8(kos64_inb(0x21) & ~0x06u));
    kos64_outb(0xA1, u8(kos64_inb(0xA1) & ~0x10u));
    puts("KOS64: ps2: i8042 keyboard (IRQ 1, ");
    puts(a3 == 0xFA ? "acknowledged" : "no answer");
    puts(") and mouse (IRQ 12, ");
    puts(a1 == 0xFA && a2 == 0xFA ? "acknowledged" : "no answer");
    puts(") enabled, scancode set 1 by translation\n");
    Line l;
    Report(l.Add("Input: PS/2 keyboard and mouse (i8042, IRQ 1 and 12)"));
    return true;
}

// ---- the desktop

alignas(16) u8 g_desk_mem[sizeof(gx::Desktop)];
gx::Desktop* g_desk;
gx::Canvas g_canvas;

void Say(const char* t) {
    g_desk->AddLine(t);
    puts("KOS64: desktop: answer \"");
    puts(t);
    puts("\"\n");
}

bool Same(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return !*a && !*b;
}

void Run(const char* line) {
    puts("KOS64: desktop: line \"");
    puts(line);
    puts("\"\n");
    Line echo;
    g_desk->AddLine(echo.Add("> ").Add(line).s);
    if (Same(line, "help")) {
        Say("commands: help, pci, disks, cpus, clear");
    } else if (Same(line, "pci")) {
        for (u32 i = 0; i < g_bus->count && i < 16; ++i) {
            const pci::Function& f = g_bus->f[i];
            Line l;
            Bdf(l, f).Add(" ").Hex(f.vendor, 4).Add(":").Hex(f.device, 4).Add(" ").Add(pci::ClassName(f.cls, f.sub));
            Say(l.s);
        }
    } else if (Same(line, "disks")) {
        for (u32 i = 0; i < g_disks; ++i) {
            const Disk& d = *g_disk[i];
            Line l;
            Bdf(l, *d.f).Add(" ").Dec(d.g.sectors).Add(" sectors, ").Add(d.t.valid ? "test disk" : "read-only");
            l.Add(", ").Dec(d.reads).Add(" reads, ").Dec(d.writes).Add(" writes");
            Say(l.s);
        }
        if (!g_disks) Say("no virtio disks");
    } else if (Same(line, "cpus")) {
        Line l;
        Say(l.Dec(kos64_cpus_online()).Add(" CPUs online").s);
    } else if (Same(line, "clear")) {
        g_desk->Clear();
    } else if (line[0]) {
        Line l;
        Say(l.Add("echo: ").Add(line).s);
    }
}

void Desktop() {
    const BootInfo& b = kos64_boot_record();
    const u64 fb = kos64_fb_va();
    if (!fb || b.framebuffer.kind != 1 || b.framebuffer.bpp != 32 || b.framebuffer.pitch % 4) {
        puts("KOS64: desktop: no 32-bit RGB framebuffer (text mode or none): no desktop\n");
        return;
    }
    g_canvas.px = reinterpret_cast<u32*>(fb);
    g_canvas.stride = b.framebuffer.pitch / 4;
    g_canvas.w = i32(b.framebuffer.width);
    g_canvas.h = i32(b.framebuffer.height);
    g_desk = new (g_desk_mem) gx::Desktop();
    g_desk->Init(g_canvas.w, g_canvas.h, "Terminal");
    const bool uefi = b.firmware == kos::boot::Firmware::Uefi;
    g_desk->SetBarRight(uefi ? "x86-64  -  UEFI GOP framebuffer" : "x86-64  -  BIOS VBE framebuffer");
    g_desk->AddLine("KOs x86-64: first desktop (#388)");
    for (u32 i = 0; i < g_reports; ++i) g_desk->AddLine(g_report[i].s);
    {
        Line l;
        g_desk->AddLine(l.Dec(kos64_cpus_online()).Add(" CPUs online. Type 'help' and Enter.").s);
    }
    g_desk->DrawAll(g_canvas);
    // Read back: the bar, the window's title, the pointer
    const gx::Rect w = g_desk->Window();
    const bool drawn = g_canvas.Get(g_canvas.w - 1, 2) == gx::color::kBar &&
                       g_canvas.Get(w.x + w.w - 3, w.y + 2) == gx::color::kTitleActive &&
                       g_canvas.Get(g_desk->X(), g_desk->Y()) == gx::color::kPointerEdge;
    puts(uefi ? "KOS64: desktop: drawn on the UEFI GOP framebuffer " : "KOS64: desktop: drawn on the BIOS VBE framebuffer ");
    dec(b.framebuffer.width);
    puts("x");
    dec(b.framebuffer.height);
    puts(" (pitch ");
    dec(b.framebuffer.pitch);
    puts("), window ");
    dec(u64(w.w));
    puts("x");
    dec(u64(w.h));
    puts(" at (");
    dec(u64(w.x));
    puts(", ");
    dec(u64(w.y));
    puts("), pointer at (");
    dec(u64(g_desk->X()));
    puts(", ");
    dec(u64(g_desk->Y()));
    puts("), read back: ");
    puts(drawn ? "PASS\n" : "FAIL\n");
}

ps2::Keyboard g_kbd;
ps2::Mouse g_mouse;
u8 g_buttons;

void Handle(u16 v, bool& moved, bool& typed) {
    if (v & 0x100) {
        const ps2::Move m = g_mouse.Feed(u8(v));
        if (!m.valid) return;
        if (g_desk && (m.dx || m.dy)) {
            g_desk->MoveBy(g_canvas, m.dx, m.dy);
            moved = true;
        }
        const bool down = (m.buttons & 1) && !(g_buttons & 1);
        g_buttons = m.buttons;
        if (down && g_desk) {
            g_desk->Click(g_canvas);
            puts("KOS64: desktop: click at (");
            dec(u64(g_desk->X()));
            puts(", ");
            dec(u64(g_desk->Y()));
            puts("): window ");
            puts(g_desk->Active() ? "active\n" : "inactive\n");
        }
        return;
    }
    const ps2::Key k = g_kbd.Feed(u8(v));
    if (!k.valid || !k.pressed || !k.ch) return;
    puts("KOS64: desktop: key ");
    hex(k.code);
    puts("\n");
    if (!g_desk) return;
    char line[gx::Desktop::kCols];
    if (g_desk->Key(k.ch, line)) Run(line);
    typed = true;
}

}  // namespace

// IRQ 1 and IRQ 12 (interrupts64.cpp, before the EOI): the bytes waiting,
// queued; the desktop loop decodes them
extern "C" void kos64_input_irq(void) {
    for (int i = 0; i < 16; ++i) {
        const u8 st = kos64_inb(kStatus);
        if (!(st & 1)) break;
        const u8 b = kos64_inb(kData);
        if (!g_ps2) continue;
        const u32 next = (g_head + 1) % kRing;
        if (next == g_tail) { ++g_lost; continue; }
        g_ring[g_head] = u16(b | ((st & 0x20) ? 0x100 : 0));
        g_head = next;
    }
}

// Before "kernel ready": PCI, the disks, the input devices, the desktop
extern "C" void kos64_drivers_start(const char* cmdline) {
    (void)cmdline;
    __asm__ volatile("sti");     // the clock times the devices
    PciScan();
    Disks();
    g_ps2 = Ps2Start();
    Desktop();
}

// The BSP's idle loop from here on: input to the desktop, hlt between
extern "C" void kos64_desktop_loop(void) {
    if (g_desk) puts("KOS64: desktop: waiting for the keyboard and the mouse\n");
    for (;;) {
        u16 batch[64];
        u32 n = 0;
        __asm__ volatile("cli" ::: "memory");
        while (g_tail != g_head && n < 64) {
            batch[n++] = g_ring[g_tail];
            g_tail = (g_tail + 1) % kRing;
        }
        if (!n) {
            __asm__ volatile("sti; hlt" ::: "memory");   // an interrupt wakes it
            continue;
        }
        __asm__ volatile("sti" ::: "memory");
        bool moved = false, typed = false;
        for (u32 i = 0; i < n; ++i) Handle(batch[i], moved, typed);
        if (typed && g_desk) g_desk->Refresh(g_canvas);
        if (moved && g_tail == g_head) {
            puts("KOS64: desktop: pointer at (");
            dec(u64(g_desk->X()));
            puts(", ");
            dec(u64(g_desk->Y()));
            puts(")\n");
        }
    }
}
