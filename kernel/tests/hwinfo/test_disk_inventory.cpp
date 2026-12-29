// Host tests of the disk inventory (#332).
#include <hwinfo/disk_inventory.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
using namespace kos::hwinfo::disk;

static void put_string(uint16_t* w, int first, int words, const char* s) {
    char buf[64];
    memset(buf, ' ', sizeof buf);
    memcpy(buf, s, strlen(s));
    for (int i = 0; i < words; ++i) w[first + i] = uint16_t(uint8_t(buf[2 * i]) << 8 | uint8_t(buf[2 * i + 1]));
}

static void identify_block(uint16_t* w, const char* model, const char* fw, const char* serial) {
    memset(w, 0, 512);
    w[0] = 0x0040;   // fixed device
    put_string(w, 10, 10, serial);
    put_string(w, 23, 4, fw);
    put_string(w, 27, 20, model);
}

static void checksum(uint16_t* w) {
    w[255] = 0x00A5;
    uint8_t sum = 0;
    for (int i = 0; i < 256; ++i) sum = uint8_t(sum + (w[i] & 0xFF) + (w[i] >> 8));
    w[255] = uint16_t(uint8_t(-sum) << 8 | 0xA5);
}

static std::string disk_line(const Disk& d) { char b[300]; DescribeDisk(d, b, sizeof b); return b; }

static void identify() {
    uint16_t w[256];
    Identity id;

    // LBA28 only: capacity from words 60-61, strings swapped and trimmed.
    identify_block(w, "  OLD DISK", "FW1", "  SN-0042  ");
    w[60] = 0x0000; w[61] = 0x0010;            // 0x100000 sectors
    assert(ParseIdentify(w, id));
    assert(!strcmp(id.model, "OLD DISK") && !strcmp(id.firmware, "FW1") && !strcmp(id.serial, "SN-0042"));
    assert(id.sectors == 0x100000 && !id.lba48 && id.logical_bytes == 512 && id.physical_bytes == 512);
    assert(id.checksum == Checksum::Absent && !id.removable);

    // LBA48 with 512-byte logical, 4096-byte physical sectors; checksum valid.
    identify_block(w, "Samsung SSD 870 EVO 1TB", "SVT02B6Q", "S6PUNX0R123456");
    w[0] |= 0x0080;
    w[60] = 0xFFFF; w[61] = 0x0FFF;
    w[83] = 0x4400;
    w[100] = 0x6DB0; w[101] = 0x7470; w[102] = 0; w[103] = 0;   // 1953525168 sectors
    w[106] = 0x6003;
    checksum(w);
    assert(ParseIdentify(w, id));
    assert(id.lba48 && id.sectors == 1953525168ull && id.physical_bytes == 4096 && id.logical_bytes == 512);
    assert(id.checksum == Checksum::Valid && id.removable);
    w[10] ^= 1;
    assert(ParseIdentify(w, id) && id.checksum == Checksum::Bad);

    // 4Kn: long logical sectors (words 117-118 count words).
    identify_block(w, "4KN DISK", "1", "X");
    w[83] = 0x4400; w[100] = 1000;
    w[106] = 0x5000; w[117] = 2048; w[118] = 0;
    assert(ParseIdentify(w, id) && id.logical_bytes == 4096 && id.physical_bytes == 4096 && id.sectors == 1000);
    // Word 106 not valid: defaults stay.
    w[106] = 0x1000;
    assert(ParseIdentify(w, id) && id.logical_bytes == 512);
    // Word 83 not valid: LBA48 capacity ignored.
    w[83] = 0x0400; w[60] = 77;
    assert(ParseIdentify(w, id) && !id.lba48 && id.sectors == 77);

    // Not IDENTIFY DEVICE data.
    memset(w, 0, sizeof w);
    assert(!ParseIdentify(w, id));
    memset(w, 0xFF, sizeof w);
    assert(!ParseIdentify(w, id));
    identify_block(w, "ATAPI", "1", "1");
    w[0] = 0x85C0;
    assert(!ParseIdentify(w, id));

    // Control bytes are replaced, empty strings stay empty.
    identify_block(w, "", "", "");
    w[27] = 0x4101;   // "A\x01"
    assert(ParseIdentify(w, id) && !strcmp(id.model, "A?") && !id.serial[0] && !id.firmware[0]);
    puts("IDENTIFY decoding: PASS");
}

static void sector0() {
    uint8_t s[512] = {};
    Table t;
    ParseSector0(s, 1000, t);
    assert(t.scheme == Scheme::Blank && t.count == 0);
    s[0] = 0x33;
    ParseSector0(s, 1000, t);
    assert(t.scheme == Scheme::NoTable);

    s[510] = 0x55; s[511] = 0xAA;
    auto entry = [&](int i, uint8_t flag, uint8_t type, uint32_t start, uint32_t count) {
        uint8_t* e = s + 446 + 16 * i;
        e[0] = flag; e[4] = type;
        memcpy(e + 8, &start, 4); memcpy(e + 12, &count, 4);
    };
    entry(0, 0x80, 0x0C, 2048, 500);
    entry(2, 0x00, 0x83, 2548, 600);   // slot 2 used, slot 1 empty
    ParseSector0(s, 3000, t);
    assert(t.scheme == Scheme::Mbr && t.count == 2);
    assert(t.part[0].index == 1 && t.part[0].bootable && t.part[0].start == 2048 && !t.part[0].beyond_disk);
    assert(t.part[1].index == 3 && t.part[1].type == 0x83 && t.part[1].beyond_disk);   // 2548+600 > 3000
    ParseSector0(s, 0, t);
    assert(!t.part[1].beyond_disk);   // capacity unknown: not judged

    entry(1, 0x00, 0xEE, 1, 0xFFFFFFFF);
    ParseSector0(s, 0, t);
    assert(t.scheme == Scheme::Gpt);

    entry(3, 0x12, 0x07, 1, 1);        // invalid boot flag
    ParseSector0(s, 3000, t);
    assert(t.scheme == Scheme::Unrecognised && t.count == 0);

    // FAT boot sector at LBA 0 (superfloppy): no partition table.
    uint8_t f[512] = {};
    f[0] = 0xEB; f[510] = 0x55; f[511] = 0xAA;
    memcpy(f + 0x52, "FAT32   ", 8);
    ParseSector0(f, 1000, t);
    assert(t.scheme == Scheme::WholeDisk && t.count == 0);
    memset(f + 0x52, 0, 8);
    memcpy(f + 0x36, "FAT16   ", 8);
    ParseSector0(f, 1000, t);
    assert(t.scheme == Scheme::WholeDisk);
    assert(!PartitionTypeName(0x42) && !strcmp(PartitionTypeName(0x0B), "FAT32"));
    puts("partition tables: PASS");
}

static void inventory_and_text() {
    Inventory inv;
    Disk a;
    a.location = "ata0-master"; a.bus = "ATA PIO"; a.kind = Kind::Ata;
    strcpy(a.id.model, "QEMU HARDDISK"); strcpy(a.id.firmware, "2.5+"); strcpy(a.id.serial, "QM00001");
    a.id.sectors = 2097152; a.id.lba48 = true;
    a.table.scheme = Scheme::Mbr; a.table.count = 1;
    a.table.part[0].index = 1; a.table.part[0].type = 0x0C; a.table.part[0].start = 2048; a.table.part[0].count = 2095104;
    assert(inv.AddDisk(a) == 0);
    Disk again = a; again.id.sectors = 4;
    assert(inv.AddDisk(again) == 0 && inv.disks == 1 && inv.disk[0].id.sectors == 4);   // same position: replaced
    inv.disk[0].id.sectors = 2097152;

    Disk cd; cd.location = "ata1-master"; cd.bus = "ATA PIO"; cd.kind = Kind::Packet;
    Disk none; none.location = "ata1-slave"; none.bus = "ATA PIO";
    Disk odd; odd.location = "ata0-slave"; odd.bus = "ATA PIO"; odd.kind = Kind::NoIdentity;
    assert(inv.AddDisk(cd) == 1 && inv.AddDisk(none) == 2 && inv.AddDisk(odd) == 3);
    static const char* const filler[] = {"f0", "f1", "f2", "f3", "f4", "f5", "f6", "f7"};
    for (uint32_t i = inv.disks; i < kMaxDisks; ++i) { Disk x; x.location = filler[i]; assert(inv.AddDisk(x) >= 0); }
    Disk extra; extra.location = "extra";
    assert(inv.AddDisk(extra) == -1);

    // Disk line: identity without the serial value.
    std::string s = disk_line(inv.disk[0]);
    assert(s == "ata0-master (ATA PIO): QEMU HARDDISK, firmware 2.5+, serial reported, 1.0 GiB "
                "(2097152 sectors of 512 B), LBA48; MBR");
    assert(s.find("QM00001") == std::string::npos);
    assert(disk_line(cd).find("packet device (ATAPI") != std::string::npos);
    assert(disk_line(none) == "ata1-slave (ATA PIO): no device");
    assert(disk_line(odd).find("without usable identity") != std::string::npos);
    Disk bare = a; bare.id = Identity{}; bare.id.sectors = 0x10000000; bare.table.scheme = Scheme::NotRead;
    s = disk_line(bare);
    assert(s.find("model not reported, firmware not reported, serial not reported, 128.0 GiB") != std::string::npos);
    assert(s.find("beyond the driver's 28-bit addressing; partition table not read") != std::string::npos);

    char b[200];
    DescribePartition(inv.disk[0], inv.disk[0].table.part[0], b, sizeof b);
    assert(!strcmp(b, "ata0-master partition 1: FAT32 (type 0c), start 2048, 2095104 sectors (1023.0 MiB)"));

    // Volumes: matched to the partition by start sector.
    assert(inv.AddVolume("FAT32", 0, 2048, true) && inv.volume[0].partition == 1);
    DescribeVolume(inv, inv.volume[0], b, sizeof b);
    assert(!strcmp(b, "FAT32 on ata0-master partition 1 (start 2048), mounted"));
    assert(inv.AddVolume("FAT16", 0, 0, false) && inv.volume[1].partition == 0);
    DescribeVolume(inv, inv.volume[1], b, sizeof b);
    assert(!strcmp(b, "FAT16 on ata0-master (whole disk), not mounted"));
    assert(inv.AddVolume("FAT32", 0, 63, true));
    DescribeVolume(inv, inv.volume[2], b, sizeof b);
    assert(strstr(b, "(start 63, no matching partition entry)"));
    assert(!inv.AddVolume(nullptr, 0, 0, true) && !inv.AddVolume("FAT32", 99, 0, true) && !inv.AddVolume("FAT32", -1, 0, true));

    // Controllers no driver reads.
    assert(!Unreached(0x01, 0x01, 0x80) && !Unreached(0x01, 0x01, 0x8A) && !Unreached(0x01, 0x01, 0x01));
    assert(Unreached(0x01, 0x01, 0x8F) && Unreached(0x01, 0x06, 0x01) && Unreached(0x01, 0x08, 0x02));
    assert(!Unreached(0x02, 0x00, 0x00) && !Unreached(0x0C, 0x03, 0x00));
    Limitation l; l.slot = 0x1F; l.function = 2; l.vendor = 0x8086; l.device = 0x2922; l.class_id = 1; l.subclass = 6; l.prog_if = 1;
    assert(inv.AddLimitation(l) && inv.AddLimitation(l) && inv.limits == 1);
    DescribeLimitation(l, b, sizeof b);
    assert(!strcmp(b, "00:1f.2 SATA controller (AHCI) [8086:2922]: no driver reads it; disks behind it are not identified"));
    for (uint8_t i = 1; i < kMaxLimitations; ++i) { Limitation x = l; x.slot = i; assert(inv.AddLimitation(x)); }
    Limitation y = l; y.slot = 30;
    assert(!inv.AddLimitation(y));

    // Sizes and truncation.
    char t[32];
    Text(t, sizeof t).size(4096);
    assert(!strcmp(t, "4.0 KiB"));
    Text(t, sizeof t).size(511);
    assert(!strcmp(t, "511 B"));
    Text(t, sizeof t).size(1000204886016ull);
    assert(!strcmp(t, "931.5 GiB"));
    Text(t, sizeof t).u(18446744073709551615ull);
    assert(!strcmp(t, "18446744073709551615"));
    char tiny[8];
    assert(DescribeDisk(inv.disk[0], tiny, sizeof tiny) == 7 && !strcmp(tiny, "ata0-ma"));
    puts("inventory, volumes, limitations and text: PASS");
}

int main() {
    identify();
    sector0();
    inventory_and_text();
    puts("disk inventory host tests: PASS");
}
