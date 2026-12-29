#include <hwinfo/disk_store.hpp>
#include <hwinfo/pci_store.hpp>
#include <console/logger.hpp>

namespace kos::hwinfo {
namespace {
// Written only by the boot disk scan, before other CPUs or threads read it.
disk::Inventory s_disks;

void Line(const char* prefix, const char* body) {
    char line[256];
    disk::Text(line, sizeof line).s(prefix).s(body);
    kos::console::Logger::Log(line);
}
}  // namespace

int32_t NoteDisk(const disk::Disk& d) { return s_disks.AddDisk(d); }

void NoteVolume(const char* filesystem, int32_t disk, uint32_t start, bool mounted) {
    s_disks.AddVolume(filesystem, int8_t(disk), start, mounted);
}

void NoteStorageLimitations() {
    const pci::Inventory& pci = PciInventory();
    for (uint32_t i = 0; i < pci.count; ++i) {
        const pci::Device& d = pci.dev[i];
        if (!disk::Unreached(d.class_id, d.subclass, d.prog_if)) continue;
        disk::Limitation l;
        l.bus = d.bus; l.slot = d.slot; l.function = d.function;
        l.vendor = d.vendor; l.device = d.device;
        l.class_id = d.class_id; l.subclass = d.subclass; l.prog_if = d.prog_if;
        s_disks.AddLimitation(l);
    }
}

void LogDiskInventory() {
    char body[240];
    uint32_t present = 0;
    for (uint32_t i = 0; i < s_disks.disks; ++i) {
        const disk::Disk& d = s_disks.disk[i];
        if (d.kind == disk::Kind::Absent) continue;
        ++present;
        disk::DescribeDisk(d, body, sizeof body);
        Line("Disk ", body);
        for (uint8_t p = 0; p < d.table.count; ++p) {
            disk::DescribePartition(d, d.table.part[p], body, sizeof body);
            Line("Disk ", body);
        }
    }
    if (!present) kos::console::Logger::Log("Disk: no device answered on the ATA ports");
    for (uint32_t i = 0; i < s_disks.volumes; ++i) {
        disk::DescribeVolume(s_disks, s_disks.volume[i], body, sizeof body);
        Line("Volume: ", body);
    }
    for (uint32_t i = 0; i < s_disks.limits; ++i) {
        disk::DescribeLimitation(s_disks.limit[i], body, sizeof body);
        Line("Storage ", body);
    }
}

const disk::Inventory& DiskInventory() { return s_disks; }

}  // namespace kos::hwinfo
