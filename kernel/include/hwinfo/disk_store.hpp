#pragma once
#include <hwinfo/disk_inventory.hpp>

// The kernel's disk inventory (#332), filled once at boot by the disk scan
// (kernel_fs.cpp). Read-only for everyone else.
namespace kos::hwinfo {
using namespace kos::common;

// Returns the disk's index, or -1 when the inventory is full.
int32_t NoteDisk(const disk::Disk& d);
void NoteVolume(const char* filesystem, int32_t disk, uint32_t start, bool mounted);
// PCI storage controllers that no driver here reads (from the PCI inventory).
void NoteStorageLimitations();
void LogDiskInventory();
const disk::Inventory& DiskInventory();

}  // namespace kos::hwinfo
