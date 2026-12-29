#pragma once
#include <hwinfo/smbios_decode.hpp>

// Firmware, boot mode, Secure Boot and virtualization (#330). Pure.
//
// Three things are kept apart on purpose:
//  - what the firmware *supports* (SMBIOS type 0 characteristics, such as
//    "UEFI is supported"), which says nothing about how this boot happened;
//  - how this boot *actually* happened, taken from the boot loader's signal
//    (Multiboot2 EFI tags), never from the board's capabilities;
//  - virtualization, claimed only on explicit evidence. Without evidence the
//    answer is "no evidence", never "physical".
namespace kos::hwinfo::smbios {

struct Bios {
    bool present = false;              // a type 0 structure exists
    Text vendor, version, date;
    char date_iso[11] = {};            // YYYY-MM-DD when the date parses, else ""
    uint16_t segment = 0;              // runtime segment (0: not reported, e.g. UEFI)
    uint64_t rom_kib = 0;              // 0: not reported
    uint8_t release_major = 0xFF, release_minor = 0xFF;   // 0xFF: not reported
    uint8_t ec_major = 0xFF, ec_minor = 0xFF;
    // Capabilities advertised by the board, not the state of this boot.
    Field uefi_supported = Field::NotReported;   // Reported: supported, NotApplicable: not supported
    bool vm_flag = false;              // extension byte 2, bit 4: "system is a virtual machine"
};

enum class BootMode : uint8_t {
    Bios,        // Multiboot2 from a BIOS loader: no EFI tags
    Uefi,        // Multiboot2 with an EFI system table or kept boot services
    Unverified,  // Multiboot1 or no loader information: no firmware signal
};

enum class SecureBoot : uint8_t {
    NotApplicable,   // BIOS boot: Secure Boot does not exist
    NotAvailable,    // UEFI boot, but the state cannot be read and verified on this path
    Unverified,      // no verified boot mode
};

struct Hypervisor {
    bool present = false;              // CPUID.1:ECX[31]
    char signature[13] = {};           // CPUID 0x40000000 EBX:ECX:EDX
};

enum class Virtual : uint8_t { Yes, NoEvidence };

struct FirmwareInfo {
    Bios bios;
    BootMode boot = BootMode::Unverified;
    SecureBoot secure_boot = SecureBoot::Unverified;
    Virtual virt = Virtual::NoEvidence;
    bool evidence_cpuid = false, evidence_smbios = false;
    char hypervisor[24] = {};          // a known product name or the raw signature
};

// "MM/DD/YYYY" (SMBIOS 2.3+) or "MM/DD/YY" (older, 19YY) to "YYYY-MM-DD".
inline bool ParseBiosDate(const char* s, char out[11]) {
    out[0] = 0;
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    uint32_t n = 0;
    while (s[n]) ++n;
    if ((n != 10 && n != 8) || !digit(s[0]) || !digit(s[1]) || s[2] != '/' ||
        !digit(s[3]) || !digit(s[4]) || s[5] != '/') return false;
    for (uint32_t i = 6; i < n; ++i) if (!digit(s[i])) return false;
    const int month = (s[0] - '0') * 10 + (s[1] - '0'), day = (s[3] - '0') * 10 + (s[4] - '0');
    if (month < 1 || month > 12 || day < 1 || day > 31) return false;
    if (n == 10) { for (int i = 0; i < 4; ++i) out[i] = s[6 + i]; }
    else { out[0] = '1'; out[1] = '9'; out[2] = s[6]; out[3] = s[7]; }
    out[4] = '-'; out[5] = s[0]; out[6] = s[1]; out[7] = '-'; out[8] = s[3]; out[9] = s[4]; out[10] = 0;
    return true;
}

inline void DecodeBios(const uint8_t* t, uint32_t len, uint32_t off, Bios& b) {
    const uint8_t l = Len(t, off);
    b.present = true;
    b.vendor = ReadText(t, len, off, 0x04);
    b.version = ReadText(t, len, off, 0x05);
    b.segment = Field16(t, off, 0x06);
    b.date = ReadText(t, len, off, 0x08);
    if (b.date.state == Field::Reported && !ParseBiosDate(b.date.value, b.date_iso))
        b.date_iso[0] = 0;
    if (l > 0x09) {
        const uint8_t rom = t[off + 0x09];
        if (rom != 0xFF) b.rom_kib = 64ull * (rom + 1);
        else if (l >= 0x1A) {
            // Extended ROM size (3.1): bits 13:0 size, bits 15:14 unit (0 MiB, 1 GiB).
            const uint16_t ext = Field16(t, off, 0x18);
            const uint64_t size = ext & 0x3FFF;
            b.rom_kib = (ext >> 14) == 0 ? size * 1024 : (ext >> 14) == 1 ? size * 1024 * 1024 : 0;
        }
    }
    // Characteristics extension byte 2 (SMBIOS 2.4+, offset 0x13).
    if (l > 0x13) {
        const uint8_t ext2 = t[off + 0x13];
        b.uefi_supported = (ext2 & 0x08) ? Field::Reported : Field::NotApplicable;
        b.vm_flag = (ext2 & 0x10) != 0;
    }
    if (l > 0x15) { b.release_major = t[off + 0x14]; b.release_minor = t[off + 0x15]; }
    if (l > 0x17) { b.ec_major = t[off + 0x16]; b.ec_minor = t[off + 0x17]; }
}

inline const char* KnownHypervisor(const char* sig) {
    static const struct { const char* sig; const char* name; } known[] = {
        {"TCGTCGTCGTCG", "QEMU (TCG)"}, {"KVMKVMKVM", "KVM"}, {"Microsoft Hv", "Hyper-V"},
        {"VMwareVMware", "VMware"}, {"VBoxVBoxVBox", "VirtualBox"}, {"XenVMMXenVMM", "Xen"},
        {"bhyve bhyve ", "bhyve"}, {"ACRNACRNACRN", "ACRN"}, {" QNXQVMBSQG ", "QNX"},
    };
    for (const auto& k : known) {
        uint32_t i = 0;
        while (k.sig[i] && k.sig[i] == sig[i]) ++i;
        if (!k.sig[i] && (i == 12 || !sig[i])) return k.name;
    }
    return nullptr;
}

// Combines the table (may be null), the loader's Multiboot information and
// the CPUID hypervisor leaf.
inline void DecodeFirmware(const uint8_t* t, uint32_t len, const BootInfo& loader, uint32_t magic,
                           const Hypervisor& hv, FirmwareInfo& f) {
    f = FirmwareInfo{};
    for (uint32_t off = 0; t && off < len;) {
        const uint32_t size = StructureSize(t, len, off);
        if (!size || t[off] == 127) break;
        if (t[off] == 0 && !f.bios.present) DecodeBios(t, len, off, f.bios);
        off += size;
    }
    // Boot mode from the loader only. Multiboot1 carries no firmware signal.
    if (magic == 0x36d76289u) f.boot = loader.firmware == Firmware::Uefi ? BootMode::Uefi : BootMode::Bios;
    else f.boot = BootMode::Unverified;
    // There is no Secure Boot under BIOS. Under UEFI the SecureBoot variable
    // needs EFI runtime services, which this i386 kernel does not call: the
    // state is not available rather than guessed from the board.
    f.secure_boot = f.boot == BootMode::Bios ? SecureBoot::NotApplicable
                  : f.boot == BootMode::Uefi ? SecureBoot::NotAvailable : SecureBoot::Unverified;
    f.evidence_cpuid = hv.present;
    f.evidence_smbios = f.bios.vm_flag;
    f.virt = (f.evidence_cpuid || f.evidence_smbios) ? Virtual::Yes : Virtual::NoEvidence;
    if (hv.present) {
        const char* known = KnownHypervisor(hv.signature);
        const char* src = known ? known : hv.signature;
        uint32_t i = 0;
        for (; src[i] && i + 1 < sizeof f.hypervisor; ++i)
            f.hypervisor[i] = (src[i] >= 0x20 && src[i] < 0x7F) ? src[i] : '?';
        f.hypervisor[i] = 0;
    }
}

inline const char* BootModeName(BootMode m) {
    switch (m) {
    case BootMode::Bios: return "BIOS (Multiboot2, no EFI tags)";
    case BootMode::Uefi: return "UEFI (Multiboot2 EFI system table)";
    case BootMode::Unverified: return "not verified (no loader firmware signal)";
    }
    return "?";
}
inline const char* SecureBootName(SecureBoot s) {
    switch (s) {
    case SecureBoot::NotApplicable: return "not applicable";
    case SecureBoot::NotAvailable: return "not available";
    case SecureBoot::Unverified: return "not verified";
    }
    return "?";
}

}  // namespace kos::hwinfo::smbios
