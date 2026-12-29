// Host tests of the Ring 3 inventory view (#333): validation, redaction of
// identifiers, origin and status of partial results.
// <kos/hw_inventory.h> brings the OS's own <lib/libc/stdint.h>; on the host the system one is used.
#include <cstdint>
#define LIBC__STDINT_H
#include <hwinfo/inventory_view.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
using namespace kos::hwinfo;
using view::Query;

static const char* kSecrets[] = {"SYS-SERIAL-1", "BOARD-SN-2", "ASSET-3", "CHASSIS-SN-4", "DIMM-SN-5",
                                 "DISK-SN-6", "00112233-4455-6677-8899-AABBCCDDEEFF"};

static void text(smbios::Text& t, const char* v, smbios::Field f = smbios::Field::Reported) {
    t.state = f;
    strncpy(t.value, v, sizeof t.value - 1);
}

struct World {
    smbios::Result result;
    smbios::Inventory inv;
    smbios::FirmwareInfo fw;
    pci::Inventory pci;
    disk::Inventory disks;
    view::Sources s;
    World() {
        result.status = smbios::Status::Valid; result.source = smbios::Source::LegacyScan;
        result.major = 3; result.minor = 0; result.structures = 12;
        result.entry = 0xF5A10; result.table = 0x3FFFEEC0;    // must never reach a record
        inv.has_system = true;
        text(inv.system.manufacturer, "KOs Labs"); text(inv.system.product, "Test PC");
        text(inv.system.version, "To Be Filled By O.E.M.", smbios::Field::Generic);
        text(inv.system.serial, kSecrets[0]);
        inv.system.uuid.state = smbios::Field::Reported;
        const uint8_t u[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                               0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
        memcpy(inv.system.uuid.bytes, u, 16);
        inv.boards = 1;
        text(inv.board[0].manufacturer, "KOs Labs"); text(inv.board[0].product, "KB-1");
        text(inv.board[0].serial, kSecrets[1]); text(inv.board[0].asset, kSecrets[2]);
        inv.board[0].board_type = 0x0A;
        inv.chassis_count = 1;
        text(inv.chassis[0].serial, kSecrets[3]);
        text(inv.chassis[0].asset, "Asset Tag", smbios::Field::Generic);
        inv.chassis[0].type = 3;
        inv.memory = 3;
        smbios::Memory& m = inv.slot[0];
        m.slot = smbios::Slot::Installed; m.size_kib = 8ull * 1024 * 1024;
        text(m.locator, "DIMM A1"); text(m.manufacturer, "KOs RAM"); text(m.part, "KR-8G");
        text(m.serial, kSecrets[4]); m.serial.state = smbios::Field::Reported;
        m.type = 0x1A; m.form_factor = 0x09; m.speed = 3200; m.speed_state = smbios::Field::Reported;
        inv.slot[1].slot = smbios::Slot::Empty;
        inv.slot[1].serial.state = smbios::Field::NotApplicable;
        inv.slot[2].slot = smbios::Slot::Unknown;
        inv.installed_kib = m.size_kib;
        fw.bios.present = true;
        text(fw.bios.vendor, "SeaBIOS"); text(fw.bios.version, "1.16.3"); text(fw.bios.date, "04/01/2014");
        strcpy(fw.bios.date_iso, "2014-04-01");
        fw.boot = smbios::BootMode::Bios; fw.secure_boot = smbios::SecureBoot::NotApplicable;
        fw.virt = smbios::Virtual::Yes; fw.evidence_cpuid = true; strcpy(fw.hypervisor, "QEMU TCG");
        pci::Device nic;
        nic.slot = 3; nic.vendor = 0x8086; nic.device = 0x100E; nic.class_id = 0x02;
        nic.has_subsystem = true; nic.subsystem_vendor = 0x1AF4; nic.subsystem_device = 0x1100;
        pci.Add(nic);
        pci.Bind(0, 3, 0, "e1000", pci::DriverState::Active);
        { pci::Device vga; vga.slot = 2; vga.vendor = 0x1234; vga.device = 0x1111; vga.class_id = 0x03; vga.revision = 2; pci.Add(vga); }
        disk::Disk a;
        a.location = "ata0-master"; a.bus = "ATA PIO"; a.kind = disk::Kind::Ata;
        strcpy(a.id.model, "QEMU HARDDISK"); strcpy(a.id.firmware, "2.5+"); strcpy(a.id.serial, kSecrets[5]);
        a.id.sectors = 262144; a.id.lba48 = true;
        a.table.scheme = disk::Scheme::Mbr; a.table.count = 1;
        a.table.part[0] = disk::Partition{1, 0x0C, true, 2048, 260096, false};
        disks.AddDisk(a);
        disk::Disk cd;
        cd.location = "ata1-master"; cd.bus = "ATA PIO"; cd.kind = disk::Kind::Packet;
        disks.AddDisk(cd);
        disks.AddVolume("FAT32", 0, 2048, true);
        disks.AddLimitation(disk::Limitation{0, 4, 0, 0x8086, 0x2922, 0x01, 0x06, 0x01});
        s.smbios = &result; s.inventory = &inv; s.firmware = &fw; s.pci = &pci; s.disks = &disks;
    }
};

static kos_hw_record_t request(uint32_t section, uint32_t index = 0, uint32_t flags = 0) {
    kos_hw_record_t r;
    memset(&r, 0xA5, sizeof r);   // garbage past the request must not survive
    r.size = sizeof r; r.version = KOS_HW_INVENTORY_VERSION;
    r.section = section; r.index = index; r.flags = flags;
    return r;
}

static bool contains(const void* data, size_t n, const char* needle) {
    const size_t k = strlen(needle);
    for (size_t i = 0; i + k <= n; ++i)
        if (!memcmp(static_cast<const char*>(data) + i, needle, k)) return true;
    return false;
}
static bool any_secret(const kos_hw_record_t& r) {
    for (const char* s : kSecrets) if (contains(&r, sizeof r, s)) return true;
    return false;
}

static void validation() {
    World w;
    kos_hw_record_t r = request(KOS_HW_SUMMARY);
    r.size = sizeof r - 4;
    assert(Query(w.s, false, r) == KOS_SC_E_ARGUMENT);
    r = request(KOS_HW_SUMMARY); r.version = 2;
    assert(Query(w.s, false, r) == KOS_SC_E_VERSION);
    r = request(KOS_HW_SECTIONS);
    assert(Query(w.s, false, r) == KOS_SC_E_ARGUMENT);
    r = request(KOS_HW_SUMMARY, 0, 0x2);
    assert(Query(w.s, false, r) == KOS_SC_E_ARGUMENT);
    r = request(KOS_HW_SUMMARY, 1);
    assert(Query(w.s, false, r) == KOS_SC_E_NOT_FOUND);
    r = request(KOS_HW_BOARD, 1);
    assert(Query(w.s, true, r) == KOS_SC_E_NOT_FOUND);
    r = request(KOS_HW_PCI, 2);
    assert(Query(w.s, false, r) == KOS_SC_E_NOT_FOUND);
    r = request(KOS_HW_MEMORY, 0xFFFFFFFFu);
    assert(Query(w.s, false, r) == KOS_SC_E_NOT_FOUND);
    puts("validation: PASS");
}

static void summary() {
    World w;
    kos_hw_record_t r = request(KOS_HW_SUMMARY);
    assert(Query(w.s, false, r) == KOS_SC_OK);
    const kos_hw_summary_t& m = r.u.summary;
    assert(m.count[KOS_HW_SUMMARY] == 1 && m.count[KOS_HW_SYSTEM] == 1 && m.count[KOS_HW_BOARD] == 1);
    assert(m.count[KOS_HW_MEMORY] == 3 && m.count[KOS_HW_FIRMWARE] == 1 && m.count[KOS_HW_PCI] == 2);
    assert(m.count[KOS_HW_DISK] == 2 && m.count[KOS_HW_VOLUME] == 1 && m.count[KOS_HW_STORAGE_GAP] == 1);
    for (uint32_t i = 1; i < KOS_HW_SECTIONS; ++i) assert(m.state[i] == KOS_HW_SECTION_OK);
    assert(m.smbios == KOS_HW_SMBIOS_VALID && m.smbios_major == 3 && m.smbios_structures == 12);
    assert(m.installed_kib_lo == 8u * 1024 * 1024 && m.installed_kib_hi == 0);
    assert(r.status == KOS_HW_COMPLETE && (r.sources & KOS_HW_FROM_SMBIOS));
    assert(!(r.result & KOS_HW_CALLER_ADMIN));
    // No physical address of the table ends up anywhere in the record.
    const uint32_t entry = 0xF5A10, table = 0x3FFFEEC0;
    assert(!contains(&r, sizeof r, std::string(reinterpret_cast<const char*>(&entry), 4).c_str()));
    assert(!contains(&r, sizeof r, std::string(reinterpret_cast<const char*>(&table), 4).c_str()));
    // Pointers inside the record would be 4- or 8-byte copies of these.
    for (uint32_t i = 0; i + sizeof(void*) <= sizeof r.u.raw; ++i) {
        uintptr_t v; memcpy(&v, r.u.raw + i, sizeof v);
        assert(v != reinterpret_cast<uintptr_t>(&w.inv) && v != reinterpret_cast<uintptr_t>(&w.disks));
    }
    r = request(KOS_HW_SUMMARY);
    assert(Query(w.s, true, r) == KOS_SC_OK && (r.result & KOS_HW_CALLER_ADMIN));
    puts("summary: PASS");
}

// Every section that has identifiers, under every combination of request and caller.
static void redaction() {
    World w;
    const uint32_t sections[][2] = {{KOS_HW_SYSTEM, 0}, {KOS_HW_BOARD, 0}, {KOS_HW_CHASSIS, 0},
                                    {KOS_HW_MEMORY, 0}, {KOS_HW_DISK, 0}};
    for (const auto& sec : sections) {
        // Normal user, summary view: nothing.
        kos_hw_record_t r = request(sec[0], sec[1]);
        assert(Query(w.s, false, r) == KOS_SC_OK);
        assert(!any_secret(r) && (r.result & KOS_HW_IDS_WITHHELD) && !(r.result & KOS_HW_IDS_INCLUDED));
        assert(!(r.result & KOS_HW_IDS_DENIED));
        // Normal user asking for the detailed view: still nothing, and told why.
        r = request(sec[0], sec[1], KOS_HW_WANT_IDENTIFIERS);
        assert(Query(w.s, false, r) == KOS_SC_OK);
        assert(!any_secret(r) && (r.result & KOS_HW_IDS_DENIED) && (r.result & KOS_HW_IDS_WITHHELD));
        // Administrator without an explicit request: nothing.
        r = request(sec[0], sec[1]);
        assert(Query(w.s, true, r) == KOS_SC_OK);
        assert(!any_secret(r) && (r.result & KOS_HW_IDS_WITHHELD) && (r.result & KOS_HW_CALLER_ADMIN));
        // Administrator with an explicit request: complete.
        r = request(sec[0], sec[1], KOS_HW_WANT_IDENTIFIERS);
        assert(Query(w.s, true, r) == KOS_SC_OK);
        assert(any_secret(r) && (r.result & KOS_HW_IDS_INCLUDED) && !(r.result & KOS_HW_IDS_WITHHELD));
        assert(!(r.result & KOS_HW_IDS_DENIED));
    }
    // The detail of the redaction, and that plain fields stay.
    kos_hw_record_t r = request(KOS_HW_SYSTEM, 0, KOS_HW_WANT_IDENTIFIERS);
    assert(Query(w.s, false, r) == KOS_SC_OK);
    assert(r.u.system.serial.state == KOS_HW_WITHHELD && !r.u.system.serial.value[0]);
    assert(r.u.system.uuid.state == KOS_HW_WITHHELD && !r.u.system.uuid.value[0]);
    assert(!strcmp(r.u.system.manufacturer.value, "KOs Labs") && r.u.system.manufacturer.state == KOS_HW_REPORTED);
    assert(r.u.system.version.state == KOS_HW_GENERIC && !strcmp(r.u.system.version.value, "To Be Filled By O.E.M."));
    assert(r.u.system.sku.state == KOS_HW_NOT_REPORTED);
    r = request(KOS_HW_SYSTEM, 0, KOS_HW_WANT_IDENTIFIERS);
    assert(Query(w.s, true, r) == KOS_SC_OK);
    assert(!strcmp(r.u.system.serial.value, kSecrets[0]) && r.u.system.serial.state == KOS_HW_REPORTED);
    assert(!strcmp(r.u.system.uuid.value, "00112233-4455-6677-8899-AABBCCDDEEFF"));
    // Placeholders in identifier fields are withheld too; their state comes back with the grant.
    r = request(KOS_HW_CHASSIS);
    assert(Query(w.s, false, r) == KOS_SC_OK && r.u.chassis.asset.state == KOS_HW_WITHHELD);
    r = request(KOS_HW_CHASSIS, 0, KOS_HW_WANT_IDENTIFIERS);
    assert(Query(w.s, true, r) == KOS_SC_OK && r.u.chassis.asset.state == KOS_HW_GENERIC);
    // Absent identifiers say so, for everyone: nothing to withhold.
    r = request(KOS_HW_MEMORY, 1);
    assert(Query(w.s, false, r) == KOS_SC_OK);
    assert(r.u.memory.serial.state == KOS_HW_NOT_APPLICABLE && r.u.memory.slot == KOS_HW_SLOT_EMPTY);
    assert(r.u.memory.asset.state == KOS_HW_NOT_REPORTED && !(r.result & KOS_HW_IDS_WITHHELD));
    // Sections without identifiers never claim any.
    r = request(KOS_HW_PCI, 0, KOS_HW_WANT_IDENTIFIERS);
    assert(Query(w.s, true, r) == KOS_SC_OK && !(r.result & (KOS_HW_IDS_INCLUDED | KOS_HW_IDS_WITHHELD)));
    r = request(KOS_HW_PCI, 0, KOS_HW_WANT_IDENTIFIERS);
    assert(Query(w.s, false, r) == KOS_SC_OK && (r.result & KOS_HW_IDS_DENIED));
    puts("redaction: PASS");
}

static void records() {
    World w;
    kos_hw_record_t r = request(KOS_HW_MEMORY, 0);
    assert(Query(w.s, false, r) == KOS_SC_OK);
    assert(r.u.memory.slot == KOS_HW_SLOT_INSTALLED && r.u.memory.size_kib_lo == 8u * 1024 * 1024);
    assert(r.u.memory.speed == 3200 && r.u.memory.type == 0x1A && !strcmp(r.u.memory.part.value, "KR-8G"));
    assert(r.status == KOS_HW_COMPLETE && r.sources == KOS_HW_FROM_SMBIOS);
    r = request(KOS_HW_MEMORY, 2);
    assert(Query(w.s, false, r) == KOS_SC_OK && r.status == KOS_HW_PARTIAL && r.u.memory.slot == KOS_HW_SLOT_UNKNOWN);

    r = request(KOS_HW_FIRMWARE);
    assert(Query(w.s, false, r) == KOS_SC_OK);
    assert(!strcmp(r.u.firmware.vendor.value, "SeaBIOS") && !strcmp(r.u.firmware.date_iso, "2014-04-01"));
    assert(r.u.firmware.boot == KOS_HW_BOOT_BIOS && r.u.firmware.secure_boot == KOS_HW_SECURE_BOOT_NOT_APPLICABLE);
    assert(r.u.firmware.virt == KOS_HW_VIRTUAL_YES && r.u.firmware.evidence == KOS_HW_FROM_CPUID);
    assert(!strcmp(r.u.firmware.hypervisor, "QEMU TCG") && r.status == KOS_HW_COMPLETE);
    assert(r.sources == (KOS_HW_FROM_SMBIOS | KOS_HW_FROM_LOADER | KOS_HW_FROM_CPUID));

    r = request(KOS_HW_PCI, 0);
    assert(Query(w.s, false, r) == KOS_SC_OK);
    const kos_hw_pci_t& n = r.u.pci;
    assert(n.slot == 3 && n.vendor == 0x8086 && n.device == 0x100E && n.subsystem_vendor == 0x1AF4);
    assert(n.category == KOS_HW_CATEGORY_NETWORK && n.driver_state == KOS_HW_DRIVER_ACTIVE);
    assert(n.origin == KOS_HW_ORIGIN_EMULATED && !strcmp(n.driver, "e1000"));
    assert(!strcmp(n.vendor_name, "Intel") && !strcmp(n.device_name, "82540EM Gigabit Ethernet"));
    assert(!strcmp(n.class_name, "Ethernet controller") && r.sources == (KOS_HW_FROM_PCI | KOS_HW_FROM_DRIVER));
    r = request(KOS_HW_PCI, 1);
    assert(Query(w.s, false, r) == KOS_SC_OK && r.u.pci.category == KOS_HW_CATEGORY_DISPLAY);
    assert(!r.u.pci.driver[0] && r.sources == KOS_HW_FROM_PCI && r.u.pci.origin == KOS_HW_ORIGIN_PARAVIRTUAL);

    r = request(KOS_HW_DISK, 0);
    assert(Query(w.s, false, r) == KOS_SC_OK);
    const kos_hw_disk_t& d = r.u.disk;
    assert(!strcmp(d.location, "ata0-master") && !strcmp(d.model, "QEMU HARDDISK") && !strcmp(d.firmware, "2.5+"));
    assert(d.kind == KOS_HW_DISK_ATA && d.scheme == KOS_HW_SCHEME_MBR && d.sectors_lo == 262144 && d.lba48);
    assert(d.partitions == 1 && d.part[0].type == 0x0C && d.part[0].bootable && d.part[0].start == 2048);
    assert(d.part[0].type_name[0]);
    assert(r.status == KOS_HW_COMPLETE && r.sources == (KOS_HW_FROM_ATA | KOS_HW_FROM_SECTOR0));
    r = request(KOS_HW_DISK, 1);
    assert(Query(w.s, false, r) == KOS_SC_OK);
    assert(r.u.disk.kind == KOS_HW_DISK_PACKET && r.status == KOS_HW_PARTIAL && r.u.disk.serial.state == KOS_HW_NOT_REPORTED);
    assert(r.sources == KOS_HW_FROM_ATA);

    r = request(KOS_HW_VOLUME);
    assert(Query(w.s, false, r) == KOS_SC_OK && !strcmp(r.u.volume.filesystem, "FAT32"));
    assert(r.u.volume.disk == 0 && r.u.volume.partition == 1 && r.u.volume.mounted);
    r = request(KOS_HW_STORAGE_GAP);
    assert(Query(w.s, false, r) == KOS_SC_OK && r.u.gap.device == 0x2922 && r.u.gap.controller[0]);
    assert(r.sources == KOS_HW_FROM_PCI);
    puts("records: PASS");
}

// What a machine without SMBIOS, disks or a full PCI scan looks like.
static void partial_sources() {
    World w;
    w.result = smbios::Result{};
    w.result.status = smbios::Status::BadEntry;
    w.s.inventory = nullptr;
    w.fw = smbios::FirmwareInfo{};      // no type 0, boot unverified
    w.pci.truncated = true;
    w.s.disks = nullptr;
    kos_hw_record_t r = request(KOS_HW_SUMMARY);
    assert(Query(w.s, false, r) == KOS_SC_OK);
    const kos_hw_summary_t& m = r.u.summary;
    assert(m.smbios == KOS_HW_SMBIOS_BAD_ENTRY && m.smbios_major == 0);
    assert(m.count[KOS_HW_SYSTEM] == 0 && m.count[KOS_HW_MEMORY] == 0 && m.count[KOS_HW_DISK] == 0);
    assert(m.state[KOS_HW_SYSTEM] == KOS_HW_SECTION_UNAVAILABLE && m.state[KOS_HW_MEMORY] == KOS_HW_SECTION_UNAVAILABLE);
    assert(m.state[KOS_HW_FIRMWARE] == KOS_HW_SECTION_UNAVAILABLE && m.state[KOS_HW_PCI] == KOS_HW_SECTION_TRUNCATED);
    assert(m.state[KOS_HW_DISK] == KOS_HW_SECTION_UNAVAILABLE && m.count[KOS_HW_FIRMWARE] == 1);
    assert(r.status == KOS_HW_PARTIAL && !(r.sources & (KOS_HW_FROM_SMBIOS | KOS_HW_FROM_ATA)));
    r = request(KOS_HW_SYSTEM);
    assert(Query(w.s, true, r) == KOS_SC_E_NOT_FOUND);
    r = request(KOS_HW_DISK);
    assert(Query(w.s, true, r) == KOS_SC_E_NOT_FOUND);
    r = request(KOS_HW_FIRMWARE);
    assert(Query(w.s, false, r) == KOS_SC_OK && r.status == KOS_HW_PARTIAL);
    assert(!r.u.firmware.bios_present && r.u.firmware.vendor.state == KOS_HW_NOT_REPORTED);
    assert(r.u.firmware.boot == KOS_HW_BOOT_UNVERIFIED && r.u.firmware.secure_boot == KOS_HW_SECURE_BOOT_UNVERIFIED);
    assert(r.u.firmware.virt == KOS_HW_VIRTUAL_NO_EVIDENCE && !(r.sources & KOS_HW_FROM_SMBIOS));
    // A truncated SMBIOS decode is reported as such.
    World t;
    t.inv.dropped = 2;
    r = request(KOS_HW_SUMMARY);
    assert(Query(t.s, false, r) == KOS_SC_OK && r.u.summary.state[KOS_HW_MEMORY] == KOS_HW_SECTION_TRUNCATED);
    assert(r.u.summary.smbios_dropped == 2 && r.status == KOS_HW_PARTIAL);
    puts("partial sources: PASS");
}

int main() {
    validation();
    summary();
    redaction();
    records();
    partial_sources();
    puts("inventory view: all tests passed");
    return 0;
}
