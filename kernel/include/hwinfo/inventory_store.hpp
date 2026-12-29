#pragma once
#include <kos/hw_inventory.h>

// The Ring 3 inventory (#333): one record from the kernel's SMBIOS, firmware,
// PCI and disk inventories. `administrator` comes from the calling process
// (UID 0), never from the request; see hwinfo/inventory_view.hpp.
namespace kos::hwinfo {

int32_t QueryInventory(kos_hw_record_t& record, bool administrator);

}  // namespace kos::hwinfo
