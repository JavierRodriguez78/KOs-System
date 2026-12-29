// Host tests of firmware, boot mode, Secure Boot and virtualization (#330).
#include <hwinfo/smbios_firmware.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <vector>
using namespace kos::hwinfo::smbios;
using Bytes = std::vector<uint8_t>;

static void add(Bytes& t, uint8_t type, Bytes body, std::initializer_list<const char*> strings) {
    Bytes s = {type, uint8_t(body.size() + 4), 0, 0};
    s.insert(s.end(), body.begin(), body.end());
    for (const char* str : strings) { s.insert(s.end(), str, str + strlen(str)); s.push_back(0); }
    if (!strings.size()) s.push_back(0);
    s.push_back(0);
    t.insert(t.end(), s.begin(), s.end());
}
// Type 0 body (offsets minus the 4-byte header).
static Bytes bios(size_t len, uint8_t rom, uint8_t ext2, uint16_t ext_rom = 0) {
    Bytes b(len - 4, 0);
    b[0] = 1; b[1] = 2; b[2] = 0x00; b[3] = 0xF0; b[4] = 3;   // vendor, version, segment F000, date
    b[5] = rom;
    b[6] = 0x80;                                               // characteristics: PCI etc.
    if (len > 0x13) b[0x13 - 4] = ext2;
    if (len > 0x15) { b[0x14 - 4] = 5; b[0x15 - 4] = 27; }
    if (len > 0x17) { b[0x16 - 4] = 0xFF; b[0x17 - 4] = 0xFF; }
    if (len >= 0x1A) { b[0x18 - 4] = uint8_t(ext_rom); b[0x19 - 4] = uint8_t(ext_rom >> 8); }
    return b;
}
static Bytes table(Bytes body, std::initializer_list<const char*> strings) {
    Bytes t; add(t, 0, body, strings); add(t, 127, {}, {}); return t;
}
static Bytes mb2(uint32_t tag) {
    Bytes b(8, 0);
    if (tag) { Bytes t = {uint8_t(tag), 0, 0, 0, 16, 0, 0, 0, 0, 0, 0, 7, 0, 0, 0, 0}; b.insert(b.end(), t.begin(), t.end()); }
    Bytes e = {0, 0, 0, 0, 8, 0, 0, 0}; b.insert(b.end(), e.begin(), e.end());
    b[0] = uint8_t(b.size());
    return b;
}
static constexpr uint32_t MB2 = 0x36d76289u, MB1 = 0x2BADB002u;
static FirmwareInfo run(const Bytes* t, const Bytes& info, uint32_t magic, Hypervisor hv = {}) {
    FirmwareInfo f;
    DecodeFirmware(t ? t->data() : nullptr, t ? uint32_t(t->size()) : 0,
                   ReadBoot(info.data(), magic), magic, hv, f);
    return f;
}

static void type0() {
    const Bytes t = table(bios(0x1A, 0xFF, 0x08, 0x0020), {"American Megatrends International, LLC.", "1.A0", "08/15/2023"});
    const FirmwareInfo f = run(&t, mb2(0), MB2);
    const Bios& b = f.bios;
    assert(b.present && !strcmp(b.vendor.value, "American Megatrends International, LLC."));
    assert(!strcmp(b.version.value, "1.A0") && !strcmp(b.date_iso, "2023-08-15") && b.segment == 0xF000);
    assert(b.rom_kib == 32 * 1024 && b.release_major == 5 && b.release_minor == 27 && b.ec_major == 0xFF);
    assert(b.uefi_supported == Field::Reported && !b.vm_flag);

    // SMBIOS 2.0 type 0 (0x12 bytes): no extension bytes, no release numbers.
    const Bytes old = table(bios(0x12, 0x0F, 0), {"Award Software", "6.00 PG", "01/02/99"});
    const Bios o = run(&old, mb2(0), MB2).bios;
    assert(o.uefi_supported == Field::NotReported && o.release_major == 0xFF && o.rom_kib == 1024);
    assert(!strcmp(o.date_iso, "1999-01-02"));

    // Placeholder vendor, missing version (index 0), unparsable date kept raw.
    Bytes body = bios(0x18, 0x00, 0x00);
    body[1] = 0; body[4] = 2;
    const Bytes odd = table(body, {"To Be Filled By O.E.M.", "2023-08-15"});
    const Bios p = run(&odd, mb2(0), MB2).bios;
    assert(p.vendor.state == Field::Generic && p.version.state == Field::NotReported);
    assert(p.date.state == Field::Reported && !p.date_iso[0] && p.uefi_supported == Field::NotApplicable);
    puts("type 0 fields, old and odd tables: PASS");
}

static void dates() {
    char d[11];
    assert(ParseBiosDate("12/31/2026", d) && !strcmp(d, "2026-12-31"));
    assert(ParseBiosDate("04/01/2014", d) && !strcmp(d, "2014-04-01"));
    assert(ParseBiosDate("01/02/99", d) && !strcmp(d, "1999-01-02"));
    for (const char* bad : {"13/01/2020", "00/10/2020", "01/32/2020", "1/2/2020", "2020-01-02", "01/02/2020x", "", "01-02-2020"})
        assert(!ParseBiosDate(bad, d) && !d[0]);
    puts("release dates: PASS");
}

static void boot_mode() {
    const Bytes t = table(bios(0x1A, 0xFF, 0x08, 0x0020), {"Vendor", "1.0", "01/01/2024"});
    // The board advertises UEFI, but the loader says BIOS: the boot is BIOS.
    FirmwareInfo f = run(&t, mb2(0), MB2);
    assert(f.bios.uefi_supported == Field::Reported && f.boot == BootMode::Bios && f.secure_boot == SecureBoot::NotApplicable);
    // EFI system table tags: UEFI boot, Secure Boot state not readable here.
    for (uint32_t tag : {11u, 12u}) {
        f = run(&t, mb2(tag), MB2);
        assert(f.boot == BootMode::Uefi && f.secure_boot == SecureBoot::NotAvailable);
    }
    // Board without UEFI support booted... by the loader's word only.
    const Bytes legacy = table(bios(0x1A, 0xFF, 0x00), {"Vendor", "1.0", "01/01/2010"});
    f = run(&legacy, mb2(12), MB2);
    assert(f.bios.uefi_supported == Field::NotApplicable && f.boot == BootMode::Uefi);
    // Multiboot1: no firmware signal at all.
    f = run(&t, mb2(0), MB1);
    assert(f.boot == BootMode::Unverified && f.secure_boot == SecureBoot::Unverified);
    // No SMBIOS table: boot mode still known, firmware metadata absent.
    f = run(nullptr, mb2(0), MB2);
    assert(!f.bios.present && f.boot == BootMode::Bios && f.bios.vendor.state == Field::NotReported);
    // A table without type 0.
    Bytes no0; add(no0, 1, Bytes(4, 0), {}); add(no0, 127, {}, {});
    assert(!run(&no0, mb2(0), MB2).bios.present);
    puts("boot mode from the loader, not the board: PASS");
}

static void virtualization() {
    const Bytes plain = table(bios(0x18, 0x00, 0x08), {"V", "1", "01/01/2024"});
    const Bytes flagged = table(bios(0x18, 0x00, 0x08 | 0x10), {"SeaBIOS", "1.16", "04/01/2014"});
    Hypervisor tcg; tcg.present = true; memcpy(tcg.signature, "TCGTCGTCGTCG", 13);
    Hypervisor kvm; kvm.present = true; memcpy(kvm.signature, "KVMKVMKVM\0\0\0", 13);
    Hypervisor odd; odd.present = true; memcpy(odd.signature, "ABCD\x01" "FGHIJKL", 13);

    FirmwareInfo f = run(&plain, mb2(0), MB2);
    assert(f.virt == Virtual::NoEvidence && !f.evidence_cpuid && !f.evidence_smbios && !f.hypervisor[0]);
    f = run(&flagged, mb2(0), MB2);
    assert(f.virt == Virtual::Yes && f.evidence_smbios && !f.evidence_cpuid);
    f = run(&plain, mb2(0), MB2, tcg);
    assert(f.virt == Virtual::Yes && f.evidence_cpuid && !strcmp(f.hypervisor, "QEMU (TCG)"));
    f = run(&flagged, mb2(0), MB2, kvm);
    assert(f.evidence_cpuid && f.evidence_smbios && !strcmp(f.hypervisor, "KVM"));
    f = run(nullptr, mb2(0), MB2, odd);
    assert(f.virt == Virtual::Yes && !strcmp(f.hypervisor, "ABCD?FGHIJKL"));
    // Hypervisor bit clear: a signature alone is ignored, and the answer is
    // "no evidence", never "physical".
    Hypervisor stale = tcg; stale.present = false;
    assert(run(nullptr, mb2(0), MB2, stale).virt == Virtual::NoEvidence);
    puts("virtualization only on explicit evidence: PASS");
}

int main() {
    type0();
    dates();
    boot_mode();
    virtualization();
    puts("firmware host tests: PASS");
}
