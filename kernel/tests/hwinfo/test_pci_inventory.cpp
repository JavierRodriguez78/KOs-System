// Host tests of the PCI inventory of GPU, network and audio devices (#331).
#include <hwinfo/pci_inventory.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
using namespace kos::hwinfo::pci;

static Device dev(uint8_t slot, uint16_t v, uint16_t d, uint8_t cls, uint8_t sub, uint16_t sv = 0, uint16_t sd = 0,
                  bool subsys = true) {
    Device x;
    x.bus = 0; x.slot = slot; x.function = 0;
    x.vendor = v; x.device = d; x.class_id = cls; x.subclass = sub; x.revision = 3;
    x.has_subsystem = subsys; x.subsystem_vendor = sv; x.subsystem_device = sd;
    return x;
}
static std::string describe(const Device& d) { char b[256]; Describe(d, b, sizeof b); return b; }

static void categories_and_names() {
    assert(CategoryOf(0x03, 0x00) == Category::Display && CategoryOf(0x03, 0x02) == Category::Display);
    assert(CategoryOf(0x02, 0x00) == Category::Network && CategoryOf(0x02, 0x80) == Category::Network);
    assert(CategoryOf(0x0D, 0x80) == Category::Network && CategoryOf(0x0D, 0x00) == Category::Other);  // IrDA
    assert(CategoryOf(0x04, 0x03) == Category::Audio && CategoryOf(0x04, 0x01) == Category::Audio);
    assert(CategoryOf(0x04, 0x00) == Category::Other);   // video capture, not audio
    assert(CategoryOf(0x01, 0x01) == Category::Other && CategoryOf(0x06, 0x00) == Category::Other);
    assert(!strcmp(VendorName(0x10DE), "NVIDIA") && !VendorName(0x1011));
    assert(!strcmp(DeviceName(0x8086, 0x100E), "82540EM Gigabit Ethernet") && !DeviceName(0x8086, 0xFFFE));

    // Known everything.
    std::string s = describe(dev(3, 0x8086, 0x100E, 0x02, 0x00, 0x8086, 0x001E));
    assert(s == "00:03.0 network: Intel 82540EM Gigabit Ethernet [8086:100e] rev 03, subsystem 8086:001e, "
                "Ethernet controller; no driver; origin not known");
    // Known vendor, unknown model: IDs stay.
    s = describe(dev(4, 0x1022, 0x2000, 0x02, 0x00, 0, 0, false));
    assert(s == "00:04.0 network: AMD [1022:2000] rev 03, Ethernet controller; no driver; origin not known");
    // Nothing known: numeric IDs only.
    s = describe(dev(5, 0x1011, 0x0019, 0x02, 0x00, 0x1011, 0x0019));
    assert(s.find("unnamed device [1011:0019]") != std::string::npos);
    // Truncation is safe.
    char tiny[12];
    assert(Describe(dev(3, 0x8086, 0x100E, 0x02, 0), tiny, sizeof tiny) == 11 && !strcmp(tiny, "00:03.0 net"));
    puts("categories, names and numeric fallback: PASS");
}

static void origin() {
    assert(OriginOf(dev(1, 0x1AF4, 0x1050, 0x03, 0x80)) == Origin::Paravirtual);       // virtio GPU
    assert(OriginOf(dev(1, 0x1AF4, 0x1000, 0x02, 0x00)) == Origin::Paravirtual);       // virtio net (legacy)
    assert(OriginOf(dev(1, 0x1AF4, 0x1110, 0x05, 0x00)) == Origin::NotKnown);          // ivshmem: not virtio range
    assert(OriginOf(dev(1, 0x1234, 0x1111, 0x03, 0x00)) == Origin::Paravirtual);       // QEMU VGA
    assert(OriginOf(dev(1, 0x15AD, 0x0405, 0x03, 0x00)) == Origin::Paravirtual);       // VMware SVGA
    assert(OriginOf(dev(1, 0x8086, 0x100E, 0x02, 0x00, 0x1AF4, 0x1100)) == Origin::Emulated);   // QEMU e1000
    assert(OriginOf(dev(1, 0x8086, 0x100F, 0x02, 0x00, 0x15AD, 0x0750)) == Origin::Emulated);   // VMware e1000
    // Real chip, vendor subsystem: no evidence either way. Never "physical".
    assert(OriginOf(dev(1, 0x10DE, 0x2182, 0x03, 0x00, 0x1043, 0x86F1)) == Origin::NotKnown);
    // Bridge (no subsystem register): a 1AF4 value there means nothing.
    assert(OriginOf(dev(1, 0x8086, 0x244E, 0x06, 0x04, 0x1AF4, 0x1100, false)) == Origin::NotKnown);
    assert(!strstr(OriginName(Origin::NotKnown), "physical"));
    puts("virtual only on evidence: PASS");
}

static void inventory() {
    Inventory inv;
    assert(inv.Add(dev(3, 0x8086, 0x100E, 0x02, 0x00, 0x1AF4, 0x1100)));
    assert(inv.Add(dev(5, 0x8086, 0x2668, 0x04, 0x03)));
    assert(!inv.Add(dev(6, 0xFFFF, 0xFFFF, 0x02, 0x00)) && !inv.Add(dev(6, 0, 0, 0x02, 0x00)));
    Device bad = dev(40, 0x8086, 0x100E, 2, 0);
    assert(!inv.Add(bad));
    assert(inv.count == 2);

    // Bindings only for known functions.
    assert(!inv.Bind(0, 9, 0, "ghost", DriverState::Active));
    assert(!inv.Bind(0, 3, 0, nullptr, DriverState::Active));
    assert(inv.Bind(0, 3, 0, "e1000", DriverState::Active));
    assert(inv.dev[0].link == Link::Unknown);                // network: link now matters
    assert(inv.SetLink(0, 3, 0, true) && inv.dev[0].link == Link::Up);
    assert(!inv.SetLink(0, 5, 0, true));                     // audio has no link
    assert(inv.Bind(0, 5, 0, "hda", DriverState::Failed) && inv.Bind(0, 5, 0, "hda", DriverState::Active));
    assert(inv.dev[1].state == DriverState::Active && inv.dev[1].link == Link::NotApplicable);

    // Rescanning the same function updates, keeps the driver, never duplicates.
    Device again = dev(3, 0x8086, 0x100E, 0x02, 0x00, 0x1AF4, 0x1100);
    again.revision = 4;
    assert(inv.Add(again) && inv.count == 2);
    assert(inv.dev[0].revision == 4 && !strcmp(inv.dev[0].driver, "e1000") && inv.dev[0].link == Link::Up);
    std::string s = describe(inv.dev[0]);
    assert(s.find("driver e1000, active, link up; virtual (emulated, hypervisor subsystem)") != std::string::npos);
    assert(inv.SetLink(0, 3, 0, false) && describe(inv.dev[0]).find("link down") != std::string::npos);

    // Same slot, other function: a separate entry.
    Device fn1 = dev(5, 0x8086, 0x2668, 0x04, 0x03); fn1.function = 1;
    assert(inv.Add(fn1) && inv.count == 3);

    // Capacity.
    Inventory full;
    for (uint32_t i = 0; i < kMaxDevices; ++i) {
        Device d = dev(uint8_t(i % 32), 0x10EC, 0x8139, 2, 0);
        d.bus = uint8_t(i / 32);
        assert(full.Add(d));
    }
    Device extra = dev(0, 0x10EC, 0x8139, 2, 0); extra.bus = 200;
    assert(!full.Add(extra) && full.truncated && full.count == kMaxDevices);
    puts("one entry per function, driver bindings and link: PASS");
}

int main() {
    categories_and_names();
    origin();
    inventory();
    puts("PCI inventory host tests: PASS");
}
