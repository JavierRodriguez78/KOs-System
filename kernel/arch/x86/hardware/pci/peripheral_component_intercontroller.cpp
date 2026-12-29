#include <console/logger.hpp>
#include <hwinfo/pci_store.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include "peripheral_component_intercontroller.hpp"
#include <arch/x86/hardware/pci/peripheral_component_inter_constants.hpp>


using namespace kos::common;
using namespace kos::drivers;
using namespace kos::console;
using namespace kos::arch::x86::hardware::pci;



namespace {
kos::arch::x86::smp::SpinLock pci_config_lock{};
struct PciConfigGuard {
    uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(pci_config_lock);
    ~PciConfigGuard() { kos::arch::x86::smp::SpinUnlockIrqRestore(pci_config_lock, flags); }
};
}

PeripheralComponentIntercontroller::PeripheralComponentIntercontroller()
: dataPort(PCI_DATA_PORT),
  commandPort(PCI_COMMAND_PORT)
{

};

PeripheralComponentIntercontroller::~PeripheralComponentIntercontroller()
{

};


uint32_t PeripheralComponentIntercontroller::Read(uint16_t bus, uint16_t device, uint16_t function, uint32_t registeroffset)
{
    PciConfigGuard guard;

    uint32_t id=
        PCI_ENABLE_BIT
        | ((bus & PCI_BUS_MASK) << PCI_BUS_SHIFT)
        | ((device & PCI_DEVICE_MASK) << PCI_DEVICE_SHIFT)
        | ((function & PCI_FUNCTION_MASK) << PCI_FUNCTION_SHIFT)
        | (registeroffset & PCI_REGISTER_MASK);
    commandPort.Write(id);
    uint32_t result = dataPort.Read();
    return result >> (8* (registeroffset % 4));


};
                
void PeripheralComponentIntercontroller::Write(uint16_t bus, uint16_t device, uint16_t function, uint32_t registeroffset, uint32_t value)
{
    PciConfigGuard guard;

    uint32_t id=
        PCI_ENABLE_BIT
        | ((bus & PCI_BUS_MASK) << PCI_BUS_SHIFT)
        | ((device & PCI_DEVICE_MASK) << PCI_DEVICE_SHIFT)
        | ((function & PCI_FUNCTION_MASK) << PCI_FUNCTION_SHIFT)
        | (registeroffset & PCI_REGISTER_MASK);
    commandPort.Write(id);
    dataPort.Write(value);
};

bool PeripheralComponentIntercontroller::DeviceHasFunctions(uint16_t bus, uint16_t device)
{
    return Read(bus, device, 0, PCI_HEADER_TYPE_OFFSET) & (1 << PCI_MULTI_FUNCTION_BIT);
};

void printf(int8_t* str);
void printfHex(uint8_t);

namespace {
kos_user_pci_entry_t boot_pci[KOS_USER_PCI_LIMIT]{};
uint32_t boot_pci_count = 0;
bool boot_pci_truncated = false;
}

uint32_t PeripheralComponentIntercontroller::InventoryCount() { return boot_pci_count; }
bool PeripheralComponentIntercontroller::InventoryTruncated() { return boot_pci_truncated; }
bool PeripheralComponentIntercontroller::InventoryEntry(uint32_t i, kos_user_pci_entry_t& out) {
    if (i >= boot_pci_count) return false;
    out = boot_pci[i];
    return true;
}

void PeripheralComponentIntercontroller::SelectDrivers(DriverManager* driveManager)
{
    Logger::Log("Scanning PCI bus...");
    boot_pci_count = 0;
    boot_pci_truncated = false;
    for(int32_t bus= 0 ; bus < PCI_MAX_BUSES; bus++)
    {
        for(int32_t device=0; device < PCI_MAX_DEVICES; device ++)
        {
            int32_t numFunctions = DeviceHasFunctions(bus, device) ? PCI_MAX_FUNCTIONS : 1;

            for(int32_t function=0; function< numFunctions; function++)
            {
                PeripheralComponentInterConnectDeviceDescriptor dev = GetDeviceDescriptor(bus, device, function);
                if (dev.vendor_id == PCI_INVALID_VENDOR_1 || dev.vendor_id == PCI_INVALID_VENDOR_2) {
                    if (function == 0) break;
                    continue;
                }
                if (boot_pci_count < KOS_USER_PCI_LIMIT) {
                    boot_pci[boot_pci_count++] = {
                        sizeof(kos_user_pci_entry_t), dev.vendor_id, dev.device_id,
                        static_cast<uint8_t>(bus), static_cast<uint8_t>(device),
                        static_cast<uint8_t>(function), dev.class_id, dev.subclass_id,
                        dev.interface_id, dev.revision, 0
                    };
                } else boot_pci_truncated = true;
                {
                    // Inventory (#331): identity plus, for type 0 functions,
                    // the subsystem register. No BAR or device register.
                    kos::hwinfo::pci::Device inv;
                    inv.bus = uint8_t(bus); inv.slot = uint8_t(device); inv.function = uint8_t(function);
                    inv.vendor = dev.vendor_id; inv.device = dev.device_id;
                    inv.class_id = dev.class_id; inv.subclass = dev.subclass_id;
                    inv.prog_if = dev.interface_id; inv.revision = dev.revision;
                    if ((Read(bus, device, function, PCI_HEADER_TYPE_OFFSET) & 0x7Fu) == 0) {
                        const uint32_t sub = Read(bus, device, function, 0x2C);
                        inv.has_subsystem = true;
                        inv.subsystem_vendor = uint16_t(sub);
                        inv.subsystem_device = uint16_t(sub >> 16);
                    }
                    kos::hwinfo::NotePciDevice(inv);
                }

                Logger::SetDebugEnabled(false);
                if (Logger::IsDebugEnabled()) {
                    tty.Write("PCI BUS ");
                    tty.WriteHex(bus & PCI_BUS_MASK);
    
                    tty.Write(", DEVICE ");
                    tty.WriteHex(device & PCI_DEVICE_MASK);
    
                    tty.Write(", FUNCTION ");
                    tty.WriteHex(function & PCI_FUNCTION_MASK);
    
                    tty.Write(" = VENDOR ");
                    tty.WriteHex((dev.vendor_id & 0xFF00) >>8);
                    tty.WriteHex(dev.vendor_id & 0xFF);
    
                    tty.Write(", DEVICE ");
                    tty.WriteHex((dev.device_id & 0xFF00)>>8);
                    tty.WriteHex(dev.device_id & 0xFF);
                    tty.Write("\n");
                }
            }
        }
    }
};

PeripheralComponentInterConnectDeviceDescriptor PeripheralComponentIntercontroller::GetDeviceDescriptor(uint16_t bus, uint16_t device, uint16_t function)
{
    PeripheralComponentInterConnectDeviceDescriptor result;
    result.bus = bus;
    result.device = device;
    result.function = function;

    result.vendor_id = Read(bus, device, function, PCI_VENDOR_ID_OFFSET);
    result.device_id = Read(bus, device, function, PCI_DEVICE_ID_OFFSET);

    result.class_id = Read(bus, device, function, PCI_CLASS_OFFSET);
    result.subclass_id = Read(bus, device, function, PCI_SUBCLASS_OFFSET);
    result.interface_id = Read(bus, device, function, PCI_PROG_IF_OFFSET);

    result.revision = Read(bus, device, function, PCI_REVISION_ID_OFFSET);
    result.interrupt = Read(bus, device, function, PCI_INTERRUPT_LINE_OFFSET);
    return result;
};