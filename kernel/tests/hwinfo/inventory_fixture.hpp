#pragma once
// A machine for the inventory host tests (#333, #334): SMBIOS with test
// identifiers, firmware, two PCI functions, an identified disk and a CD.
// <kos/hw_inventory.h> brings the OS's own <lib/libc/stdint.h>; on the host the system one is used.
#include <cstdint>
#define LIBC__STDINT_H
#include <hwinfo/inventory_view.hpp>
#include <cstring>
using namespace kos::hwinfo;

static const char* const kSecrets[] = {"SYS-SERIAL-1", "BOARD-SN-2", "ASSET-3", "CHASSIS-SN-4", "DIMM-SN-5",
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

