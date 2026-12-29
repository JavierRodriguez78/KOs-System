#pragma once
#include <hwinfo/smbios_firmware.hpp>

// The kernel's copy of the SMBIOS table (#328), captured once at boot before
// the other CPUs start. Later readers (#329 onwards) use only this copy.
namespace kos::hwinfo {
using namespace kos::common;

// Locates, validates and copies the table. Must run with paging on and
// before SMP. Logs one status line (no serial numbers or UUIDs).
void CaptureSmbios(const void* multiboot_info, uint32_t multiboot_magic);

const smbios::Result& SmbiosResult();
// The copied table (SmbiosResult().length bytes), or nullptr unless valid.
const uint8_t* SmbiosTable();
// System, boards, chassis and memory devices decoded from the copy (#329),
// or nullptr unless the table is valid. Holds serials and UUIDs: callers
// outside the kernel go through the authorized inventory (#333).
const smbios::Inventory* SmbiosInventory();
// Firmware (type 0), boot mode from the loader, Secure Boot and virtualization
// evidence (#330). Always set after CaptureSmbios, even without a table.
const smbios::FirmwareInfo& FirmwareInformation();

}  // namespace kos::hwinfo
