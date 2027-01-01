// The firmware that booted this kernel, as the kernel itself sees it (#390):
// the CI publishes this line with each serial log, next to the host's
// package versions, so a result always names the firmware it came from.
//
//   KOS64: firmware: UEFI vendor "EDK II" revision 0x10000; SMBIOS 3.0 from the EFI configuration table:
//          BIOS "EFI Development Kit II / OVMF" version "0.0.0" date 2015-02-06
//   KOS64: firmware: SMBIOS 2.8 from the F0000-FFFFF scan: BIOS "SeaBIOS" version "1.16.3-..." date 2014-04-01
//
// The SMBIOS entry point and type 0 come from the shared, tested decoders of
// #330 (hwinfo/smbios.hpp, smbios_firmware.hpp). Firmware memory is read
// through the direct map (RAM) or the MMIO window (kos64_firmware_map), and
// only read. Nothing here decides anything: it is a report.
#include <boot/boot_info.hpp>
#include <hwinfo/smbios.hpp>
#include <hwinfo/smbios_firmware.hpp>
#include <memory/vm64.hpp>

extern "C" {
#include "serial64.h"
int kos64_in_direct_map(kos::common::uint64_t first, kos::common::uint64_t end);
kos::common::uint64_t kos64_firmware_map(kos::common::uint64_t pa, kos::common::uint64_t bytes);
}
const kos::boot::BootInfo& kos64_boot_record();

namespace {
namespace sm = kos::hwinfo::smbios;
using u64 = kos::common::uint64_t;
using u32 = kos::common::uint32_t;
using u16 = kos::common::uint16_t;
using u8 = kos::common::uint8_t;

struct FirmwareMemory final : sm::Reader {
    bool Read(u64 pa, void* out, u32 len) override {
        if (!len || pa + len < pa) return false;
        const u8* v = nullptr;
        if (kos64_in_direct_map(pa, pa + len)) v = reinterpret_cast<const u8*>(kos::vm64::kDirectMap + pa);
        else if (const u64 va = kos64_firmware_map(pa, len)) v = reinterpret_cast<const u8*>(va);
        if (!v) return false;
        for (u32 i = 0; i < len; ++i) static_cast<u8*>(out)[i] = v[i];
        return true;
    }
};

alignas(16) u8 g_table[sm::kMaxTable];

void Quoted(const char* s) {
    kos64_puts("\"");
    kos64_puts(s);
    kos64_puts("\"");
}

// The EFI system table's FirmwareVendor (UCS-2, printable ASCII kept) and
// FirmwareRevision. GRUB ended Boot Services; the table and the string stay
// in firmware memory, at their physical addresses (no SetVirtualAddressMap).
bool UefiVendor(FirmwareMemory& mem, const kos::boot::Efi& efi, char (&out)[64], u32& revision) {
    out[0] = 0;
    u8 h[40];
    if (!efi.system_table || !efi.efi64 || !mem.Read(efi.system_table, h, sizeof h)) return false;
    static const char sig[8] = {'I', 'B', 'I', ' ', 'S', 'Y', 'S', 'T'};
    for (u32 i = 0; i < 8; ++i)
        if (h[i] != u8(sig[i])) return false;
    u64 vendor = 0;
    for (u32 i = 0; i < 8; ++i) vendor |= u64(h[24 + i]) << (8 * i);
    revision = u32(h[32]) | u32(h[33]) << 8 | u32(h[34]) << 16 | u32(h[35]) << 24;
    u16 w[63];
    if (!vendor || !mem.Read(vendor, w, sizeof w)) return false;
    u32 n = 0;
    for (; n < 63 && w[n]; ++n) out[n] = (w[n] >= 0x20 && w[n] < 0x7F) ? char(w[n]) : '?';
    out[n] = 0;
    return n != 0;
}
}  // namespace

extern "C" void kos64_firmware_report() {
    const kos::boot::BootInfo& b = kos64_boot_record();
    FirmwareMemory mem;
    kos64_puts("KOS64: firmware:");
    const bool uefi = b.firmware == kos::boot::Firmware::Uefi;
    if (uefi) {
        char vendor[64];
        u32 revision = 0;
        if (UefiVendor(mem, b.efi, vendor, revision)) {
            kos64_puts(" UEFI vendor ");
            Quoted(vendor);
            kos64_puts(" revision ");
            kos64_put_hex(revision);
            kos64_puts(";");
        } else {
            kos64_puts(" UEFI vendor not readable;");
        }
    }
    sm::BootInfo boot;
    boot.firmware = uefi ? sm::Firmware::Uefi : b.firmware == kos::boot::Firmware::Bios ? sm::Firmware::Bios
                                                                                    : sm::Firmware::Unknown;
    boot.efi_system_table = b.efi.system_table;
    boot.efi64 = b.efi.efi64;
    const sm::Result r = sm::Discover(mem, boot, g_table, sizeof g_table);
    if (r.status != sm::Status::Valid) {
        kos64_puts(" SMBIOS ");
        kos64_puts(sm::StatusName(r.status));
        kos64_puts("\n");
        return;
    }
    kos64_puts(" SMBIOS ");
    kos64_put_dec(r.major);
    kos64_puts(".");
    kos64_put_dec(r.minor);
    kos64_puts(" from the ");
    kos64_puts(sm::SourceName(r.source));
    kos64_puts(":");
    u32 off = 0;
    while (off < r.length) {
        const u32 size = sm::StructureSize(g_table, r.length, off);
        if (!size) break;
        if (g_table[off] == 0) {
            sm::Bios bios;
            sm::DecodeBios(g_table, r.length, off, bios);
            kos64_puts(" BIOS ");
            Quoted(bios.vendor.state == sm::Field::Reported ? bios.vendor.value : "?");
            kos64_puts(" version ");
            Quoted(bios.version.state == sm::Field::Reported ? bios.version.value : "?");
            if (bios.date_iso[0]) {
                kos64_puts(" date ");
                kos64_puts(bios.date_iso);
            }
            kos64_puts("\n");
            return;
        }
        off += size;
    }
    kos64_puts(" no BIOS information (type 0)\n");
}
