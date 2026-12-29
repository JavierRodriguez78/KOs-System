#pragma once
#include <hwinfo/pci_inventory.hpp>

// The kernel's PCI inventory (#331): filled by the boot PCI scan, annotated
// by drivers. Read-only for everyone else.
namespace kos::hwinfo {
using namespace kos::common;

void NotePciDevice(const pci::Device& device);
// Drivers call these when they bind (or give up on) a function. `driver`
// must be a string with static storage.
void BindPciDriver(uint8_t bus, uint8_t slot, uint8_t function, const char* driver, pci::DriverState state);
void SetPciLink(uint8_t bus, uint8_t slot, uint8_t function, bool up);
// One log line per display, network and audio function.
void LogPciInventory();
const pci::Inventory& PciInventory();

}  // namespace kos::hwinfo
