#pragma once
#include <kos/hw_inventory.h>
#include <hwinfo/smbios_firmware.hpp>
#include <hwinfo/pci_inventory.hpp>
#include <hwinfo/disk_inventory.hpp>

// The Ring 3 inventory view (#333). Pure: turns the kernel's inventories
// (#328-#332) into one kos_hw_record_t, so it builds and runs on the host.
//
// Identifier values (serial numbers, asset tags, UUIDs) are copied only when
// the request asks for them *and* the caller is the administrator; the
// kernel decides `administrator` from the calling process, never from the
// request. Nothing here keeps a pointer into the record or copies one out.
namespace kos::hwinfo::view {
using namespace kos::common;

struct Sources {
    const smbios::Result* smbios = nullptr;        // always set in the kernel
    const smbios::Inventory* inventory = nullptr;  // null unless the table is valid
    const smbios::FirmwareInfo* firmware = nullptr;
    const pci::Inventory* pci = nullptr;
    const disk::Inventory* disks = nullptr;
};

// The record copies these enums by value: keep their order in step with the ABI.
static_assert(uint8_t(smbios::Status::BadTable) == KOS_HW_SMBIOS_BAD_TABLE &&
              uint8_t(smbios::Status::Valid) == KOS_HW_SMBIOS_VALID, "SMBIOS status order");
static_assert(uint8_t(pci::Category::Other) == KOS_HW_CATEGORY_OTHER &&
              uint8_t(pci::Category::Audio) == KOS_HW_CATEGORY_AUDIO, "PCI category order");
static_assert(uint8_t(pci::DriverState::Failed) == KOS_HW_DRIVER_FAILED &&
              uint8_t(pci::DriverState::Detected) == KOS_HW_DRIVER_DETECTED, "driver state order");
static_assert(uint8_t(pci::Link::Down) == KOS_HW_LINK_DOWN && uint8_t(pci::Link::Up) == KOS_HW_LINK_UP, "link order");
static_assert(uint8_t(pci::Origin::Emulated) == KOS_HW_ORIGIN_EMULATED, "origin order");
static_assert(uint8_t(disk::Kind::Ata) == KOS_HW_DISK_ATA && uint8_t(disk::Kind::NoIdentity) == KOS_HW_DISK_NO_IDENTITY,
              "disk kind order");
static_assert(uint8_t(disk::Scheme::Gpt) == KOS_HW_SCHEME_GPT &&
              uint8_t(disk::Scheme::Unrecognised) == KOS_HW_SCHEME_UNRECOGNISED, "partition scheme order");
static_assert(uint8_t(disk::Checksum::Bad) == KOS_HW_CHECKSUM_BAD, "checksum order");

// ---- helpers

inline void Copy(char* out, uint32_t cap, const char* s) {
    uint32_t n = 0;
    while (s && s[n] && n + 1 < cap) { out[n] = s[n]; ++n; }
    out[n] = 0;
}

inline uint8_t State(smbios::Field f) {
    switch (f) {
    case smbios::Field::Reported: return KOS_HW_REPORTED;
    case smbios::Field::Generic: return KOS_HW_GENERIC;
    case smbios::Field::NotReported: return KOS_HW_NOT_REPORTED;
    case smbios::Field::NotApplicable: return KOS_HW_NOT_APPLICABLE;
    }
    return KOS_HW_NOT_REPORTED;
}

// What one record is allowed to carry, and what it ended up withholding.
struct Policy {
    bool include = false;     // asked for and granted
    bool withheld = false;    // some identifier value was left out
    bool any = false;         // the record has identifier fields at all
};

inline void Plain(kos_hw_text_t& t, const smbios::Text& x) {
    t.state = State(x.state);
    if (x.state == smbios::Field::Reported || x.state == smbios::Field::Generic) Copy(t.value, sizeof t.value, x.value);
}

// An identifier: its value only when included. A placeholder is not an
// identifier, but it is withheld the same way so that no rule about what
// counts as one can let a real value through.
inline void Ident(kos_hw_text_t& t, uint8_t state, const char* value, Policy& p) {
    p.any = true;
    if (state != KOS_HW_REPORTED && state != KOS_HW_GENERIC) { t.state = state; return; }
    if (p.include) { t.state = state; Copy(t.value, sizeof t.value, value); return; }
    t.state = KOS_HW_WITHHELD;
    p.withheld = true;
}
inline void Ident(kos_hw_text_t& t, const smbios::Text& x, Policy& p) { Ident(t, State(x.state), x.value, p); }

inline void Split(uint64_t v, uint32_t& lo, uint32_t& hi) { lo = uint32_t(v); hi = uint32_t(v >> 32); }

inline uint32_t Count(const Sources& s, uint32_t section) {
    const smbios::Inventory* inv = s.inventory;
    switch (section) {
    case KOS_HW_SUMMARY: case KOS_HW_FIRMWARE: return 1;
    case KOS_HW_SYSTEM: return inv && inv->has_system ? 1 : 0;
    case KOS_HW_BOARD: return inv ? inv->boards : 0;
    case KOS_HW_CHASSIS: return inv ? inv->chassis_count : 0;
    case KOS_HW_MEMORY: return inv ? inv->memory : 0;
    case KOS_HW_PCI: return s.pci ? s.pci->count : 0;
    case KOS_HW_DISK: return s.disks ? s.disks->disks : 0;
    case KOS_HW_VOLUME: return s.disks ? s.disks->volumes : 0;
    case KOS_HW_STORAGE_GAP: return s.disks ? s.disks->limits : 0;
    }
    return 0;
}

// ---- sections

inline void FillSummary(const Sources& s, kos_hw_record_t& r) {
    kos_hw_summary_t& m = r.u.summary;
    for (uint32_t i = 0; i < KOS_HW_SECTIONS; ++i) m.count[i] = Count(s, i);
    const bool table = s.inventory != nullptr;
    const uint8_t smbios_state = table ? (s.inventory->dropped ? KOS_HW_SECTION_TRUNCATED : KOS_HW_SECTION_OK)
                                       : KOS_HW_SECTION_UNAVAILABLE;
    m.state[KOS_HW_SYSTEM] = table && s.inventory->has_system ? KOS_HW_SECTION_OK : KOS_HW_SECTION_UNAVAILABLE;
    m.state[KOS_HW_BOARD] = m.state[KOS_HW_CHASSIS] = m.state[KOS_HW_MEMORY] = smbios_state;
    m.state[KOS_HW_FIRMWARE] = s.firmware && s.firmware->bios.present ? KOS_HW_SECTION_OK : KOS_HW_SECTION_UNAVAILABLE;
    m.state[KOS_HW_PCI] = !s.pci ? KOS_HW_SECTION_UNAVAILABLE : s.pci->truncated ? KOS_HW_SECTION_TRUNCATED : KOS_HW_SECTION_OK;
    m.state[KOS_HW_DISK] = m.state[KOS_HW_VOLUME] = m.state[KOS_HW_STORAGE_GAP] =
        s.disks ? KOS_HW_SECTION_OK : KOS_HW_SECTION_UNAVAILABLE;
    if (s.smbios) {
        m.smbios = uint8_t(s.smbios->status);       // same order as KOS_HW_SMBIOS_*
        m.smbios_source = uint8_t(s.smbios->source);
        if (s.smbios->status == smbios::Status::Valid) {
            m.smbios_major = s.smbios->major;
            m.smbios_minor = s.smbios->minor;
            m.smbios_structures = s.smbios->structures;
        }
    }
    if (table) {
        m.smbios_dropped = s.inventory->dropped;
        Split(s.inventory->installed_kib, m.installed_kib_lo, m.installed_kib_hi);
    }
    r.sources = (table ? KOS_HW_FROM_SMBIOS : 0) | KOS_HW_FROM_LOADER | KOS_HW_FROM_CPUID |
                (s.pci ? KOS_HW_FROM_PCI : 0) | (s.disks ? KOS_HW_FROM_ATA | KOS_HW_FROM_SECTOR0 | KOS_HW_FROM_MOUNT : 0);
    bool partial = false;
    for (uint32_t i = 1; i < KOS_HW_SECTIONS; ++i) partial |= m.state[i] != KOS_HW_SECTION_OK;
    r.status = partial ? KOS_HW_PARTIAL : KOS_HW_COMPLETE;
}

inline void FillSystem(const smbios::System& x, kos_hw_record_t& r, Policy& p) {
    kos_hw_system_t& o = r.u.system;
    Plain(o.manufacturer, x.manufacturer); Plain(o.product, x.product); Plain(o.version, x.version);
    Plain(o.sku, x.sku); Plain(o.family, x.family);
    Ident(o.serial, x.serial, p);
    char uuid[37] = {};
    if (x.uuid.state == smbios::Field::Reported) smbios::FormatUuid(x.uuid, uuid);
    Ident(o.uuid, State(x.uuid.state), uuid, p);
    r.sources = KOS_HW_FROM_SMBIOS;
}

inline void FillBoard(const smbios::Board& x, kos_hw_record_t& r, Policy& p) {
    kos_hw_board_t& o = r.u.board;
    Plain(o.manufacturer, x.manufacturer); Plain(o.product, x.product); Plain(o.version, x.version);
    Plain(o.location, x.location);
    Ident(o.serial, x.serial, p); Ident(o.asset, x.asset, p);
    o.board_type = x.board_type;
    r.sources = KOS_HW_FROM_SMBIOS;
}

inline void FillChassis(const smbios::Chassis& x, kos_hw_record_t& r, Policy& p) {
    kos_hw_chassis_t& o = r.u.chassis;
    Plain(o.manufacturer, x.manufacturer); Plain(o.version, x.version); Plain(o.sku, x.sku);
    Ident(o.serial, x.serial, p); Ident(o.asset, x.asset, p);
    o.type = x.type;
    o.lock = x.lock;
    r.sources = KOS_HW_FROM_SMBIOS;
}

inline void FillMemory(const smbios::Memory& x, kos_hw_record_t& r, Policy& p) {
    kos_hw_memory_t& o = r.u.memory;
    Plain(o.locator, x.locator); Plain(o.bank, x.bank); Plain(o.manufacturer, x.manufacturer); Plain(o.part, x.part);
    Ident(o.serial, x.serial, p); Ident(o.asset, x.asset, p);
    o.slot = x.slot == smbios::Slot::Installed ? KOS_HW_SLOT_INSTALLED :
             x.slot == smbios::Slot::Empty ? KOS_HW_SLOT_EMPTY : KOS_HW_SLOT_UNKNOWN;
    o.form_factor = x.form_factor; o.type = x.type; o.soldered = x.soldered;
    if (x.slot == smbios::Slot::Installed) Split(x.size_kib, o.size_kib_lo, o.size_kib_hi);
    o.speed = x.speed; o.configured_speed = x.configured_speed;
    o.type_detail = x.type_detail; o.data_width = x.data_width;
    o.speed_state = State(x.speed_state);
    r.sources = KOS_HW_FROM_SMBIOS;
    if (x.slot == smbios::Slot::Unknown) r.status = KOS_HW_PARTIAL;
}

inline void FillFirmware(const smbios::FirmwareInfo& f, kos_hw_record_t& r) {
    kos_hw_firmware_t& o = r.u.firmware;
    const smbios::Bios& b = f.bios;
    o.bios_present = b.present;
    if (b.present) {
        Plain(o.vendor, b.vendor); Plain(o.version, b.version); Plain(o.date, b.date);
        Copy(o.date_iso, sizeof o.date_iso, b.date_iso);
        o.uefi_supported = State(b.uefi_supported);
    } else {
        o.vendor.state = o.version.state = o.date.state = o.uefi_supported = KOS_HW_NOT_REPORTED;
    }
    o.vm_flag = b.vm_flag;
    o.release_major = b.release_major; o.release_minor = b.release_minor;
    o.ec_major = b.ec_major; o.ec_minor = b.ec_minor;
    o.segment = b.segment;
    Split(b.rom_kib, o.rom_kib_lo, o.rom_kib_hi);
    o.boot = f.boot == smbios::BootMode::Bios ? KOS_HW_BOOT_BIOS :
             f.boot == smbios::BootMode::Uefi ? KOS_HW_BOOT_UEFI : KOS_HW_BOOT_UNVERIFIED;
    o.secure_boot = f.secure_boot == smbios::SecureBoot::NotApplicable ? KOS_HW_SECURE_BOOT_NOT_APPLICABLE :
                    f.secure_boot == smbios::SecureBoot::NotAvailable ? KOS_HW_SECURE_BOOT_NOT_AVAILABLE :
                    KOS_HW_SECURE_BOOT_UNVERIFIED;
    o.virt = f.virt == smbios::Virtual::Yes ? KOS_HW_VIRTUAL_YES : KOS_HW_VIRTUAL_NO_EVIDENCE;
    o.evidence = uint8_t((f.evidence_cpuid ? KOS_HW_FROM_CPUID : 0) | (f.evidence_smbios ? KOS_HW_FROM_SMBIOS : 0));
    Copy(o.hypervisor, sizeof o.hypervisor, f.hypervisor);
    r.sources = (b.present ? KOS_HW_FROM_SMBIOS : 0) | KOS_HW_FROM_LOADER | KOS_HW_FROM_CPUID;
    if (!b.present || f.boot == smbios::BootMode::Unverified) r.status = KOS_HW_PARTIAL;
}

inline void FillPci(const pci::Device& d, kos_hw_record_t& r) {
    kos_hw_pci_t& o = r.u.pci;
    o.bus = d.bus; o.slot = d.slot; o.function = d.function; o.has_subsystem = d.has_subsystem;
    o.vendor = d.vendor; o.device = d.device;
    if (d.has_subsystem) { o.subsystem_vendor = d.subsystem_vendor; o.subsystem_device = d.subsystem_device; }
    o.class_id = d.class_id; o.subclass = d.subclass; o.prog_if = d.prog_if; o.revision = d.revision;
    o.category = uint8_t(pci::CategoryOf(d.class_id, d.subclass));   // same order as KOS_HW_CATEGORY_*
    o.driver_state = uint8_t(d.state);                                // same order as KOS_HW_DRIVER_*
    o.link = uint8_t(d.link);                                         // same order as KOS_HW_LINK_*
    o.origin = uint8_t(pci::OriginOf(d));                             // same order as KOS_HW_ORIGIN_*
    Copy(o.driver, sizeof o.driver, d.driver);
    Copy(o.vendor_name, sizeof o.vendor_name, pci::VendorName(d.vendor));
    Copy(o.device_name, sizeof o.device_name, pci::DeviceName(d.vendor, d.device));
    Copy(o.class_name, sizeof o.class_name, pci::ClassName(d.class_id, d.subclass, d.prog_if));
    r.sources = KOS_HW_FROM_PCI | (d.driver || d.state != pci::DriverState::None ? KOS_HW_FROM_DRIVER : 0);
}

inline void FillDisk(const disk::Disk& d, kos_hw_record_t& r, Policy& p) {
    kos_hw_disk_t& o = r.u.disk;
    Copy(o.location, sizeof o.location, d.location);
    Copy(o.bus, sizeof o.bus, d.bus);
    o.kind = uint8_t(d.kind);                 // same order as KOS_HW_DISK_* (Absent is never kept)
    o.scheme = uint8_t(d.table.scheme);       // same order as KOS_HW_SCHEME_*
    r.sources = KOS_HW_FROM_ATA;
    if (d.kind == disk::Kind::Ata) {
        const disk::Identity& id = d.id;
        Copy(o.model, sizeof o.model, id.model);
        Copy(o.firmware, sizeof o.firmware, id.firmware);
        Ident(o.serial, id.serial[0] ? KOS_HW_REPORTED : KOS_HW_NOT_REPORTED, id.serial, p);
        Split(id.sectors, o.sectors_lo, o.sectors_hi);
        o.logical_bytes = id.logical_bytes; o.physical_bytes = id.physical_bytes;
        o.lba48 = id.lba48; o.removable = id.removable;
        o.checksum = uint8_t(id.checksum);    // same order as KOS_HW_CHECKSUM_*
    } else {
        p.any = true;
        o.serial.state = KOS_HW_NOT_REPORTED;
        r.status = KOS_HW_PARTIAL;            // the driver could not identify it
    }
    if (d.table.scheme != disk::Scheme::NotRead) r.sources |= KOS_HW_FROM_SECTOR0;
    else if (d.kind == disk::Kind::Ata) r.status = KOS_HW_PARTIAL;
    o.partitions = d.table.count > 4 ? 4 : d.table.count;
    for (uint32_t i = 0; i < o.partitions; ++i) {
        const disk::Partition& s = d.table.part[i];
        kos_hw_partition_t& t = o.part[i];
        t.index = s.index; t.type = s.type; t.bootable = s.bootable; t.beyond_disk = s.beyond_disk;
        t.start = s.start; t.count = s.count;
        Copy(t.type_name, sizeof t.type_name, disk::PartitionTypeName(s.type));
    }
}

inline void FillVolume(const disk::Volume& v, kos_hw_record_t& r) {
    kos_hw_volume_t& o = r.u.volume;
    Copy(o.filesystem, sizeof o.filesystem, v.filesystem);
    o.disk = v.disk; o.start = v.start; o.partition = v.partition; o.mounted = v.mounted;
    r.sources = KOS_HW_FROM_MOUNT | KOS_HW_FROM_SECTOR0;
}

inline void FillGap(const disk::Limitation& l, kos_hw_record_t& r) {
    kos_hw_storage_gap_t& o = r.u.gap;
    o.bus = l.bus; o.slot = l.slot; o.function = l.function;
    o.vendor = l.vendor; o.device = l.device;
    o.class_id = l.class_id; o.subclass = l.subclass; o.prog_if = l.prog_if;
    Copy(o.controller, sizeof o.controller, disk::ControllerName(l.subclass, l.prog_if));
    r.sources = KOS_HW_FROM_PCI;
}

// ---- entry point

// Validates the request part of `r` (as copied from the caller) and fills
// the rest. Returns KOS_SC_OK or a KOS_SC_E_* code; on error the record is
// not meant to be copied back.
inline int32_t Query(const Sources& s, bool administrator, kos_hw_record_t& r) {
    if (r.size != sizeof(kos_hw_record_t)) return KOS_SC_E_ARGUMENT;
    if (r.version != KOS_HW_INVENTORY_VERSION) return KOS_SC_E_VERSION;
    if (r.section >= KOS_HW_SECTIONS || (r.flags & ~KOS_HW_WANT_IDENTIFIERS)) return KOS_SC_E_ARGUMENT;
    if (r.index >= Count(s, r.section)) return KOS_SC_E_NOT_FOUND;
    const uint32_t section = r.section, index = r.index, flags = r.flags;
    // Nothing the caller wrote past the request survives.
    for (uint32_t i = 0; i < sizeof r.u.raw; ++i) r.u.raw[i] = 0;
    r.result = r.status = r.sources = 0;
    const bool asked = (flags & KOS_HW_WANT_IDENTIFIERS) != 0;
    Policy p;
    p.include = asked && administrator;
    switch (section) {
    case KOS_HW_SUMMARY: FillSummary(s, r); break;
    case KOS_HW_SYSTEM: FillSystem(s.inventory->system, r, p); break;
    case KOS_HW_BOARD: FillBoard(s.inventory->board[index], r, p); break;
    case KOS_HW_CHASSIS: FillChassis(s.inventory->chassis[index], r, p); break;
    case KOS_HW_MEMORY: FillMemory(s.inventory->slot[index], r, p); break;
    case KOS_HW_FIRMWARE:
        if (s.firmware) FillFirmware(*s.firmware, r);
        else { r.status = KOS_HW_PARTIAL; r.u.firmware.boot = KOS_HW_BOOT_UNVERIFIED; }
        break;
    case KOS_HW_PCI: FillPci(s.pci->dev[index], r); break;
    case KOS_HW_DISK: FillDisk(s.disks->disk[index], r, p); break;
    case KOS_HW_VOLUME: FillVolume(s.disks->volume[index], r); break;
    case KOS_HW_STORAGE_GAP: FillGap(s.disks->limit[index], r); break;
    }
    r.section = section; r.index = index; r.flags = flags;
    r.size = sizeof r; r.version = KOS_HW_INVENTORY_VERSION;
    if (p.any && p.include) r.result |= KOS_HW_IDS_INCLUDED;
    if (p.withheld) r.result |= KOS_HW_IDS_WITHHELD;
    if (asked && !administrator) r.result |= KOS_HW_IDS_DENIED;
    if (administrator) r.result |= KOS_HW_CALLER_ADMIN;
    return KOS_SC_OK;
}

}  // namespace kos::hwinfo::view
