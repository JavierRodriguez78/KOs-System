// The x86-64 kernel reads its boot information through the contract (#381):
// kernel/include/boot/boot_info.hpp builds one versioned record from
// Multiboot2, with the kernel image, the information block, the modules,
// the framebuffer and the first MiB reserved. This prints it, then takes
// frames from the early allocator and checks each against the map and by
// writing to it, so a reserved byte never comes back as free memory.
#include <boot/boot_info.hpp>

extern "C" {
#include "serial64.h"
}

using namespace kos::boot;

// The image's physical extent (linker.ld): it runs at KERNEL_VMA + these.
extern "C" char kos_image_phys_start[], kos_image_phys_end[];

// Freestanding C++ runtime pieces the contract's virtual Memory needs.
extern "C" void __cxa_pure_virtual() {
    kos64_puts("KOS64: error: pure virtual call\nKOS64: halted\n");
    for (;;) __asm__ volatile("cli; hlt");
}
void operator delete(void*) noexcept {}
void operator delete(void*, unsigned long) noexcept {}

namespace {

// The boot code identity maps the first 1 GiB: the information is read
// there, before vm64.cpp loads the kernel's own address space.
constexpr kos::common::uint64_t kMapped = 1ull << 30;

struct IdentityMemory : Memory {
    const kos::common::uint8_t* View(kos::common::uint64_t phys, kos::common::uint32_t len) override {
        if (phys >= kMapped || len > kMapped - phys) return nullptr;
        return reinterpret_cast<const kos::common::uint8_t*>(static_cast<kos::common::uintptr_t>(phys));
    }
    bool Read(kos::common::uint64_t phys, void* out, kos::common::uint32_t len) override {
        const kos::common::uint8_t* v = View(phys, len);
        if (!v) return false;
        for (kos::common::uint32_t i = 0; i < len; ++i) static_cast<kos::common::uint8_t*>(out)[i] = v[i];
        return true;
    }
};

BootInfo g_boot;

void range(const char* what, kos::common::uint64_t first, kos::common::uint64_t end) {
    kos64_puts(what);
    kos64_put_hex(first);
    kos64_puts("-");
    kos64_put_hex(end);
}

const char* LoaderName(Loader l) {
    switch (l) {
    case Loader::Multiboot1: return "Multiboot1";
    case Loader::Multiboot2: return "Multiboot2";
    case Loader::Uefi: return "UEFI";
    default: return "none";
    }
}
const char* SourceName(MapSource s) {
    switch (s) {
    case MapSource::Firmware: return "firmware map";
    case MapSource::BasicMemInfo: return "basic memory fields only";
    default: return "no memory information";
    }
}

// Every early frame must lie in a Usable range of the map, and writable.
bool CheckFrames(unsigned count) {
    EarlyFrames frames;
    frames.Init(g_boot, kMapped);
    kos::common::uint64_t lowest = 0, highest = 0;
    unsigned got = 0;
    for (; got < count; ++got) {
        const kos::common::uint64_t pa = frames.Alloc();
        if (!pa) break;
        for (kos::common::uint32_t i = 0; i < g_boot.map_count; ++i) {
            const Range& r = g_boot.map[i];
            const bool overlap = r.first < pa + kPage && pa < r.end;
            if (overlap && r.type != Type::Usable) {
                range("KOS64: error: early frame in ", r.first, r.end);
                kos64_puts(" (");
                kos64_puts(TypeName(r.type));
                kos64_puts(")\n");
                return false;
            }
        }
        if (pa < reinterpret_cast<kos::common::uintptr_t>(kos_image_phys_end) && reinterpret_cast<kos::common::uintptr_t>(kos_image_phys_start) < pa + kPage) {
            kos64_puts("KOS64: error: early frame inside the kernel image\n");
            return false;
        }
        volatile kos::common::uint64_t* p = reinterpret_cast<volatile kos::common::uint64_t*>(static_cast<kos::common::uintptr_t>(pa));
        p[0] = pa ^ 0x5A5A5A5A5A5A5A5Aull;
        p[kPage / 8 - 1] = ~pa;
        if (p[0] != (pa ^ 0x5A5A5A5A5A5A5A5Aull) || p[kPage / 8 - 1] != ~pa) {
            kos64_puts("KOS64: error: early frame not writable\n");
            return false;
        }
        if (!lowest) lowest = pa;
        highest = pa;
    }
    kos64_puts("KOS64: early frames: ");
    kos64_put_dec(got);
    kos64_puts(" taken below 1 GiB, ");
    range("", lowest, highest + kPage);
    kos64_puts(", none reserved\n");
    return got == count;
}

}  // namespace

// The record, for the virtual memory setup (vm64.cpp)
const BootInfo& kos64_boot_record() { return g_boot; }

// Returns the command line, or null when the boot must stop.
extern "C" const char* kos64_boot_info(kos::common::uint32_t magic, kos::common::uint32_t info) {
    IdentityMemory mem;
    Build(mem, magic, info,
          Image{reinterpret_cast<kos::common::uintptr_t>(kos_image_phys_start), reinterpret_cast<kos::common::uintptr_t>(kos_image_phys_end)}, g_boot);
    kos64_puts("KOS64: boot information v");
    kos64_put_dec(g_boot.version);
    kos64_puts(": ");
    kos64_puts(LoaderName(g_boot.loader));
    kos64_puts(", ");
    kos64_puts(SourceName(g_boot.source));
    kos64_puts(", status ");
    kos64_puts(StatusName(g_boot.status));
    kos64_puts("; ");
    kos64_put_dec(g_boot.map_count);
    kos64_puts(" ranges, usable ");
    kos64_put_dec(g_boot.UsableBytes() >> 20);
    kos64_puts(" MiB, highest usable end ");
    kos64_put_hex(g_boot.HighestUsableEnd());
    kos64_puts("\n");
    if (g_boot.rejected_ranges || g_boot.dropped_ranges || g_boot.dropped_modules) {
        kos64_puts("KOS64: boot information: ");
        kos64_put_dec(g_boot.rejected_ranges);
        kos64_puts(" ranges rejected (overflow), ");
        kos64_put_dec(g_boot.dropped_ranges);
        kos64_puts(" ranges and ");
        kos64_put_dec(g_boot.dropped_modules);
        kos64_puts(" modules over capacity\n");
    }
    for (kos::common::uint32_t i = 0; i < g_boot.map_count; ++i) {
        range("KOS64: map ", g_boot.map[i].first, g_boot.map[i].end);
        kos64_puts(" ");
        kos64_puts(TypeName(g_boot.map[i].type));
        kos64_puts("\n");
    }
    for (kos::common::uint32_t i = 0; i < g_boot.module_count; ++i) {
        range("KOS64: module ", g_boot.module[i].first, g_boot.module[i].end);
        kos64_puts(" \"");
        kos64_puts(g_boot.module[i].name);
        kos64_puts("\"\n");
    }
    if (g_boot.framebuffer.present) {
        kos64_puts("KOS64: framebuffer ");
        kos64_put_hex(g_boot.framebuffer.address);
        kos64_puts(" ");
        kos64_put_dec(g_boot.framebuffer.width);
        kos64_puts("x");
        kos64_put_dec(g_boot.framebuffer.height);
        kos64_puts("x");
        kos64_put_dec(g_boot.framebuffer.bpp);
        kos64_puts("\n");
    }
    kos64_puts("KOS64: ACPI RSDP ");
    if (g_boot.acpi.revision) {
        kos64_puts(g_boot.acpi.revision == 2 ? "2.0+, XSDT " : "1.0, RSDT ");
        kos64_put_hex(g_boot.acpi.revision == 2 ? g_boot.acpi.xsdt : g_boot.acpi.rsdt);
        kos64_puts("\n");
    } else {
        kos64_puts("not given by the loader\n");
    }

    // Firmware (#382): the loader's signal, as #330 reads it. GRUB ends Boot
    // Services, so its map is final; the firmware's own map must agree on
    // how much RAM is free.
    kos64_puts("KOS64: firmware ");
    kos64_puts(FirmwareName(g_boot.firmware));
    if (g_boot.firmware == Firmware::Uefi) {
        if (g_boot.efi.system_table) {
            kos64_puts(g_boot.efi.efi64 ? ", EFI64 system table " : ", EFI32 system table ");
            kos64_put_hex(g_boot.efi.system_table);
        }
        kos64_puts(g_boot.efi.boot_services ? ", boot services still running" : ", boot services ended by the loader");
        if (g_boot.efi.map_given) {
            kos64_puts(", EFI map ");
            kos64_put_dec(g_boot.efi.map_descriptors);
            kos64_puts(" descriptors, ");
            kos64_put_dec(g_boot.efi.map_free_bytes >> 10);
            kos64_puts(" KiB free");
        }
    }
    // As #330: no Secure Boot under BIOS; under UEFI its state is not read here.
    kos64_puts(g_boot.firmware == Firmware::Uefi ? "; Secure Boot not verified\n"
               : g_boot.firmware == Firmware::Bios ? "; Secure Boot not applicable\n" : "\n");
    if (g_boot.efi.boot_services) {
        // Boot Services memory would show as usable while the firmware owns it.
        kos64_puts("KOS64: error: the loader left UEFI Boot Services running; this kernel needs them ended\n");
        return nullptr;
    }
    if (g_boot.efi.map_given) {
        kos::common::uint64_t loader_free = 0;   // tag 6's usable RAM, before the kernel's reservations
        for (kos::common::uint32_t i = 0; i < g_boot.raw_count; ++i)
            if (g_boot.raw[i].type == Type::Usable) loader_free += g_boot.raw[i].Bytes();
        kos64_puts("KOS64: final map: loader ");
        kos64_put_dec(loader_free >> 10);
        kos64_puts(" KiB usable, EFI map ");
        kos64_put_dec(g_boot.efi.map_free_bytes >> 10);
        kos64_puts(loader_free == g_boot.efi.map_free_bytes ? " KiB free: consistent\n" : " KiB free: different\n");
    }

    if (g_boot.status == Status::Invalid || g_boot.status == Status::Missing) {
        kos64_puts("KOS64: error: no usable memory information (");
        kos64_puts(StatusName(g_boot.status));
        kos64_puts(")\n");
        return nullptr;
    }
    if (!CheckFrames(256)) return nullptr;
    return g_boot.cmdline;
}
