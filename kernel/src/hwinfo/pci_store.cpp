#include <hwinfo/pci_store.hpp>
#include <console/logger.hpp>

namespace kos::hwinfo {
namespace {
pci::Inventory s_pci;
volatile uint32_t s_lock = 0;

// Drivers may report from other CPUs (link events); i386 has no CAS, so a
// plain xchg spinlock.
struct Guard {
    Guard() { while (__atomic_exchange_n(&s_lock, 1u, __ATOMIC_ACQUIRE)) asm volatile("pause"); }
    ~Guard() { __atomic_store_n(&s_lock, 0u, __ATOMIC_RELEASE); }
};
}  // namespace

void NotePciDevice(const pci::Device& device) { Guard g; s_pci.Add(device); }

void BindPciDriver(uint8_t bus, uint8_t slot, uint8_t function, const char* driver, pci::DriverState state) {
    Guard g;
    s_pci.Bind(bus, slot, function, driver, state);
}

void SetPciLink(uint8_t bus, uint8_t slot, uint8_t function, bool up) {
    Guard g;
    s_pci.SetLink(bus, slot, function, up);
}

void LogPciInventory() {
    uint32_t shown = 0;
    for (uint32_t i = 0;; ++i) {
        char line[240];
        {
            Guard g;
            if (i >= s_pci.count) break;
            const auto& d = s_pci.dev[i];
            if (pci::CategoryOf(d.class_id, d.subclass) == pci::Category::Other) continue;
            char body[220];
            pci::Describe(d, body, sizeof body);
            int n = 0;
            for (const char* p = "PCI "; *p; ++p) line[n++] = *p;
            for (const char* p = body; *p && n + 1 < int(sizeof line); ++p) line[n++] = *p;
            line[n] = 0;
        }
        kos::console::Logger::Log(line);
        ++shown;
    }
    if (!shown) kos::console::Logger::Log("PCI: no display, network or audio function");
    if (s_pci.truncated) kos::console::Logger::Log("PCI: inventory truncated");
}

const pci::Inventory& PciInventory() { return s_pci; }

}  // namespace kos::hwinfo
