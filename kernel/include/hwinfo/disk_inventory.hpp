#pragma once
#include <common/types.hpp>

// Disk inventory (#332): what the existing storage drivers can tell about
// each disk, kept apart from its partitions and from mounted volumes.
// Pure: decodes ATA IDENTIFY data and sector 0 handed over by the kernel,
// so it builds and runs on the host. Nothing here writes to a device.
namespace kos::hwinfo::disk {
using namespace kos::common;

// ---- ATA IDENTIFY DEVICE (ACS-3 field layout) -------------------------------

enum class Checksum : uint8_t { Absent, Valid, Bad };

struct Identity {
    char model[41] = {};      // words 27-46
    char firmware[9] = {};    // words 23-26
    char serial[21] = {};     // words 10-19; never logged
    uint64_t sectors = 0;     // user-addressable logical sectors
    uint32_t logical_bytes = 512;
    uint32_t physical_bytes = 512;
    bool lba48 = false;
    bool removable = false;   // word 0 bit 7
    Checksum checksum = Checksum::Absent;
};

// ATA strings hold two characters per word, high byte first, space padded.
// Non-printable bytes become '?'; leading and trailing spaces are removed.
inline void AtaString(const uint16_t* w, uint32_t first, uint32_t words, char* out, uint32_t cap) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < words && n + 2 < cap; ++i) {
        const uint16_t v = w[first + i];
        for (int half = 1; half >= 0; --half) {
            const char c = char((v >> (8 * half)) & 0xFF);
            out[n++] = (c >= 0x20 && c <= 0x7E) ? c : '?';
        }
    }
    while (n && out[n - 1] == ' ') --n;
    out[n] = 0;
    uint32_t lead = 0;
    while (out[lead] == ' ') ++lead;
    if (lead) {
        uint32_t i = 0;
        while (out[lead + i]) { out[i] = out[lead + i]; ++i; }
        out[i] = 0;
    }
}

// False when the block is not ATA IDENTIFY DEVICE data (word 0 bit 15 set,
// or an all-zero / all-ones block from a floating bus).
inline bool ParseIdentify(const uint16_t* w, Identity& id) {
    id = Identity{};
    bool zero = true, ones = true;
    for (uint32_t i = 0; i < 256; ++i) { zero &= w[i] == 0; ones &= w[i] == 0xFFFF; }
    if (zero || ones || (w[0] & 0x8000)) return false;
    id.removable = (w[0] & 0x0080) != 0;
    AtaString(w, 10, 10, id.serial, sizeof id.serial);
    AtaString(w, 23, 4, id.firmware, sizeof id.firmware);
    AtaString(w, 27, 20, id.model, sizeof id.model);
    // Word 83: bits 15:14 = 01 when valid; bit 10 = 48-bit addressing.
    id.lba48 = (w[83] & 0xC000) == 0x4000 && (w[83] & 0x0400);
    if (id.lba48)
        id.sectors = uint64_t(w[100]) | uint64_t(w[101]) << 16 | uint64_t(w[102]) << 32 | uint64_t(w[103]) << 48;
    if (!id.sectors) id.sectors = uint32_t(w[60]) | uint32_t(w[61]) << 16;
    // Word 106: bits 15:14 = 01 when valid; bit 12 = long logical sectors
    // (size in words 117-118); bit 13 = several logical per physical sector.
    if ((w[106] & 0xC000) == 0x4000) {
        if (w[106] & 0x1000) {
            const uint32_t words = uint32_t(w[117]) | uint32_t(w[118]) << 16;
            if (words >= 256 && words <= 32768) id.logical_bytes = words * 2;
        }
        id.physical_bytes = id.logical_bytes;
        if (w[106] & 0x2000) {
            const uint32_t shift = w[106] & 0xF;
            if (shift <= 6) id.physical_bytes = id.logical_bytes << shift;
        }
    }
    // Word 255: low byte A5h means the high byte makes all 512 bytes sum to 0.
    if ((w[255] & 0xFF) == 0xA5) {
        uint8_t sum = 0;
        for (uint32_t i = 0; i < 256; ++i) sum = uint8_t(sum + (w[i] & 0xFF) + (w[i] >> 8));
        id.checksum = sum == 0 ? Checksum::Valid : Checksum::Bad;
    }
    return true;
}

// ---- Sector 0: partition table ----------------------------------------------

enum class Scheme : uint8_t {
    NotRead,        // the driver could not read sector 0
    Blank,          // all zero
    NoTable,        // no 55AA signature
    Mbr,
    Gpt,            // protective MBR; GPT itself is not decoded
    WholeDisk,      // a FAT boot sector at LBA 0, no partition table
    Unrecognised,   // 55AA, but not a valid MBR
};

struct Partition {
    uint8_t index = 0;        // 1-4
    uint8_t type = 0;
    bool bootable = false;
    uint32_t start = 0, count = 0;
    bool beyond_disk = false;
};

struct Table {
    Scheme scheme = Scheme::NotRead;
    Partition part[4];
    uint8_t count = 0;
};

inline uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

inline bool FatBootSector(const uint8_t* s) {
    if (s[0] != 0xEB && s[0] != 0xE9) return false;
    auto at = [&](uint32_t off, const char* tag) {
        for (uint32_t i = 0; tag[i]; ++i) if (s[off + i] != uint8_t(tag[i])) return false;
        return true;
    };
    return at(0x52, "FAT32") || at(0x36, "FAT1");
}

inline void ParseSector0(const uint8_t* s, uint64_t disk_sectors, Table& t) {
    t = Table{};
    bool zero = true;
    for (uint32_t i = 0; i < 512; ++i) zero &= s[i] == 0;
    if (zero) { t.scheme = Scheme::Blank; return; }
    if (s[510] != 0x55 || s[511] != 0xAA) { t.scheme = Scheme::NoTable; return; }
    if (FatBootSector(s)) { t.scheme = Scheme::WholeDisk; return; }
    bool gpt = false;
    for (uint8_t i = 0; i < 4; ++i) {
        const uint8_t* e = s + 446 + 16 * i;
        if (e[0] != 0x00 && e[0] != 0x80) { t = Table{}; t.scheme = Scheme::Unrecognised; return; }
        if (e[4] == 0) continue;
        if (e[4] == 0xEE) gpt = true;
        Partition& p = t.part[t.count++];
        p.index = uint8_t(i + 1);
        p.type = e[4];
        p.bootable = e[0] == 0x80;
        p.start = Le32(e + 8);
        p.count = Le32(e + 12);
        p.beyond_disk = disk_sectors && uint64_t(p.start) + p.count > disk_sectors;
    }
    t.scheme = gpt ? Scheme::Gpt : Scheme::Mbr;
}

inline const char* PartitionTypeName(uint8_t type) {
    switch (type) {
    case 0x01: return "FAT12";
    case 0x04: case 0x06: case 0x0E: return "FAT16";
    case 0x05: case 0x0F: case 0x85: return "extended";
    case 0x07: return "NTFS/exFAT";
    case 0x0B: case 0x0C: return "FAT32";
    case 0x82: return "Linux swap";
    case 0x83: return "Linux";
    case 0x8E: return "Linux LVM";
    case 0xA5: return "FreeBSD";
    case 0xEE: return "GPT protective";
    case 0xEF: return "EFI system";
    case 0xFD: return "Linux RAID";
    default: return nullptr;
    }
}

inline const char* SchemeName(Scheme s) {
    switch (s) {
    case Scheme::NotRead: return "partition table not read";
    case Scheme::Blank: return "blank (sector 0 all zero)";
    case Scheme::NoTable: return "no partition table";
    case Scheme::Mbr: return "MBR";
    case Scheme::Gpt: return "GPT (protective MBR; GPT entries not decoded)";
    case Scheme::WholeDisk: return "no partition table, FAT volume on the whole disk";
    case Scheme::Unrecognised: return "unrecognised sector 0 (55AA but no valid MBR)";
    }
    return "?";
}

// ---- Inventory ----------------------------------------------------------------

enum class Kind : uint8_t {
    Absent,       // nothing answered at this position
    Ata,          // ATA disk with IDENTIFY data
    Packet,       // ATAPI (CD/DVD) device: this driver does not identify it
    NoIdentity,   // answered, but no usable identity
};

struct Disk {
    const char* location = nullptr;   // static, e.g. "ata0-master"
    const char* bus = nullptr;        // static, e.g. "ATA PIO"
    Kind kind = Kind::Absent;
    Identity id;
    Table table;
};

struct Volume {
    const char* filesystem = nullptr; // static, e.g. "FAT32"
    int8_t disk = -1;                 // index into Inventory::disk
    uint8_t partition = 0;            // 1-4, 0 = whole disk or not found
    uint32_t start = 0;
    bool mounted = false;
};

// A storage controller no driver here reads: its disks are not identified.
struct Limitation {
    uint8_t bus = 0, slot = 0, function = 0;
    uint16_t vendor = 0, device = 0;
    uint8_t class_id = 0, subclass = 0, prog_if = 0;
};

constexpr uint32_t kMaxDisks = 8;
constexpr uint32_t kMaxVolumes = 4;
constexpr uint32_t kMaxLimitations = 8;

struct Inventory {
    Disk disk[kMaxDisks];
    uint32_t disks = 0;
    Volume volume[kMaxVolumes];
    uint32_t volumes = 0;
    Limitation limit[kMaxLimitations];
    uint32_t limits = 0;

    int32_t AddDisk(const Disk& d) {
        for (uint32_t i = 0; i < disks; ++i)
            if (disk[i].location == d.location) { disk[i] = d; return int32_t(i); }
        if (disks >= kMaxDisks) return -1;
        disk[disks] = d;
        return int32_t(disks++);
    }
    // The volume's partition is found by its start sector.
    bool AddVolume(const char* fs, int8_t on_disk, uint32_t start, bool mounted) {
        if (!fs || on_disk < 0 || uint32_t(on_disk) >= disks || volumes >= kMaxVolumes) return false;
        Volume& v = volume[volumes++];
        v.filesystem = fs; v.disk = on_disk; v.start = start; v.mounted = mounted; v.partition = 0;
        const Table& t = disk[uint32_t(on_disk)].table;
        for (uint8_t i = 0; i < t.count; ++i)
            if (t.part[i].start == start && start) v.partition = t.part[i].index;
        return true;
    }
    bool AddLimitation(const Limitation& l) {
        for (uint32_t i = 0; i < limits; ++i)
            if (limit[i].bus == l.bus && limit[i].slot == l.slot && limit[i].function == l.function) return true;
        if (limits >= kMaxLimitations) return false;
        limit[limits++] = l;
        return true;
    }
};

// Whether a PCI storage controller is outside what the drivers read: the
// ATA PIO driver only uses the legacy IDE ports, so an IDE controller in
// native mode on both channels, AHCI, NVMe, SCSI/virtio-blk, RAID, SAS and
// the rest are not reached.
inline bool Unreached(uint8_t class_id, uint8_t subclass, uint8_t prog_if) {
    if (class_id != 0x01) return false;
    if (subclass == 0x01) return (prog_if & 0x05) == 0x05;   // both channels native
    return true;
}

inline const char* ControllerName(uint8_t subclass, uint8_t prog_if) {
    switch (subclass) {
    case 0x00: return "SCSI storage controller";
    case 0x01: return "IDE controller in native mode";
    case 0x04: return "RAID controller";
    case 0x05: return "ATA controller (ADMA)";
    case 0x06: return prog_if == 0x01 ? "SATA controller (AHCI)" : "SATA controller";
    case 0x07: return "SAS controller";
    case 0x08: return prog_if == 0x02 ? "NVMe controller" : "non-volatile memory controller";
    case 0x09: return "UFS controller";
    default: return "storage controller";
    }
}

// ---- Text ---------------------------------------------------------------------

struct Text {
    char* out; uint32_t cap; uint32_t n = 0;
    Text(char* o, uint32_t c) : out(o), cap(c) { if (cap) out[0] = 0; }
    Text& s(const char* t) { while (t && *t && n + 1 < cap) out[n++] = *t++; if (cap) out[n] = 0; return *this; }
    Text& u(uint64_t v) {
        char b[21]; int i = 0;
        do { b[i++] = char('0' + v % 10); v /= 10; } while (v);
        while (i && n + 1 < cap) out[n++] = b[--i];
        if (cap) out[n] = 0;
        return *this;
    }
    Text& hex(uint32_t v, int digits) {
        for (int i = digits - 1; i >= 0; --i) {
            const uint32_t x = (v >> (4 * i)) & 15;
            if (n + 1 < cap) out[n++] = char(x < 10 ? '0' + x : 'a' + x - 10);
        }
        if (cap) out[n] = 0;
        return *this;
    }
    // Binary units, one decimal: "1.0 GiB", "511.9 MiB", "4096 B".
    Text& size(uint64_t bytes) {
        static const char* unit[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
        uint32_t k = 0;
        uint64_t whole = bytes, rest = 0;
        while (whole >= 1024 && k < 5) { rest = whole & 1023; whole >>= 10; ++k; }
        u(whole);
        if (k) { s("."); u(rest * 10 / 1024); }
        return s(" ").s(unit[k]);
    }
};

// "ata0-master: QEMU HARDDISK, firmware 2.5+, serial reported, 1.0 GiB
//  (2097152 sectors of 512 B), LBA48; MBR"
inline uint32_t DescribeDisk(const Disk& d, char* out, uint32_t cap) {
    Text t(out, cap);
    t.s(d.location).s(" (").s(d.bus).s("): ");
    switch (d.kind) {
    case Kind::Absent: return t.s("no device").n;
    case Kind::Packet: return t.s("packet device (ATAPI, e.g. optical); the ATA PIO driver does not identify it").n;
    case Kind::NoIdentity: return t.s("device answered without usable identity data").n;
    case Kind::Ata: break;
    }
    const Identity& id = d.id;
    t.s(id.model[0] ? id.model : "model not reported");
    t.s(", firmware ").s(id.firmware[0] ? id.firmware : "not reported");
    t.s(id.serial[0] ? ", serial reported" : ", serial not reported");
    t.s(", ").size(id.sectors * id.logical_bytes).s(" (").u(id.sectors).s(" sectors of ").u(id.logical_bytes).s(" B");
    if (id.physical_bytes != id.logical_bytes) t.s(", physical ").u(id.physical_bytes).s(" B");
    t.s(")");
    if (id.lba48) t.s(", LBA48");
    if (id.removable) t.s(", removable media");
    if (id.checksum == Checksum::Bad) t.s(", identify checksum bad");
    if (id.sectors > 0x0FFFFFFFull) t.s(", beyond the driver's 28-bit addressing");
    return t.s("; ").s(SchemeName(d.table.scheme)).n;
}

// "ata0-master partition 1: FAT32 (type 0c), start 2048, 2095104 sectors
//  (1023.0 MiB), bootable"
inline uint32_t DescribePartition(const Disk& d, const Partition& p, char* out, uint32_t cap) {
    Text t(out, cap);
    t.s(d.location).s(" partition ").u(p.index).s(": ");
    const char* name = PartitionTypeName(p.type);
    t.s(name ? name : "unknown type").s(" (type ").hex(p.type, 2).s("), start ").u(p.start).s(", ").u(p.count);
    t.s(" sectors (").size(uint64_t(p.count) * (d.id.logical_bytes ? d.id.logical_bytes : 512)).s(")");
    if (p.bootable) t.s(", bootable");
    if (p.beyond_disk) t.s(", extends beyond the end of the disk");
    return t.n;
}

// "FAT32 on ata0-master partition 1 (start 2048), mounted"
inline uint32_t DescribeVolume(const Inventory& inv, const Volume& v, char* out, uint32_t cap) {
    Text t(out, cap);
    t.s(v.filesystem).s(" on ").s(inv.disk[uint32_t(v.disk)].location);
    if (v.partition) t.s(" partition ").u(v.partition);
    else if (!v.start) t.s(" (whole disk)");
    else t.s(" (start ").u(v.start).s(", no matching partition entry)");
    if (v.partition) t.s(" (start ").u(v.start).s(")");
    return t.s(v.mounted ? ", mounted" : ", not mounted").n;
}

// "00:1f.2 SATA controller (AHCI) [8086:2922]: no driver here; its disks are not identified"
inline uint32_t DescribeLimitation(const Limitation& l, char* out, uint32_t cap) {
    Text t(out, cap);
    t.hex(l.bus, 2).s(":").hex(l.slot, 2).s(".").hex(l.function, 1).s(" ").s(ControllerName(l.subclass, l.prog_if));
    t.s(" [").hex(l.vendor, 4).s(":").hex(l.device, 4).s("]: no driver reads it; disks behind it are not identified");
    return t.n;
}

}  // namespace kos::hwinfo::disk
