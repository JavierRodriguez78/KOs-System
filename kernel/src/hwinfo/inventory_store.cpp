#include <hwinfo/inventory_store.hpp>
#include <hwinfo/inventory_view.hpp>
#include <hwinfo/smbios_store.hpp>
#include <hwinfo/pci_store.hpp>
#include <hwinfo/disk_store.hpp>

namespace kos::hwinfo {

// Runs on CPU 0, where drivers update the PCI inventory; the SMBIOS and disk
// inventories do not change after boot. Logs nothing: records may hold
// identifiers.
int32_t QueryInventory(kos_hw_record_t& record, bool administrator) {
    view::Sources s;
    s.smbios = &SmbiosResult();
    s.inventory = SmbiosInventory();
    s.firmware = &FirmwareInformation();
    s.pci = &PciInventory();
    s.disks = &DiskInventory();
    return view::Query(s, administrator, record);
}

}  // namespace kos::hwinfo
