#pragma once
#include <common/types.hpp>

// PCI inventory of GPU, network and audio devices (#331). Pure.
//
// It reuses the boot PCI scan: identity, class, revision, address and, for
// ordinary (type 0) functions, the subsystem IDs. No BAR or device register
// is read for the inventory. Drivers report which function they bound and,
// when they know it, the link state. PCI IDs identify a model, never a unit:
// they are not serial numbers.
namespace kos::hwinfo::pci {
using namespace kos::common;

constexpr uint32_t kMaxDevices = 96;

enum class Category : uint8_t { Display, Network, Audio, Other };

enum class DriverState : uint8_t {
    None,       // no kernel driver bound
    Active,     // a driver runs the device
    Detected,   // a scaffold driver recognised it but does not run it
    Failed,     // a driver tried and gave up
};

enum class Link : uint8_t { NotApplicable, Unknown, Up, Down };

// What is known about the device being virtual. Never "physical": a real
// chip ID proves nothing, since hypervisors emulate real chips.
enum class Origin : uint8_t {
    NotKnown,
    Paravirtual,  // a device that only exists in virtual machines (virtio, VMware SVGA...)
    Emulated,     // a real chip's ID with a hypervisor's subsystem ID
};

struct Device {
    uint8_t bus = 0, slot = 0, function = 0;
    uint16_t vendor = 0, device = 0;
    uint8_t class_id = 0, subclass = 0, prog_if = 0, revision = 0;
    bool has_subsystem = false;          // type 0 header only
    uint16_t subsystem_vendor = 0, subsystem_device = 0;
    // From drivers
    const char* driver = nullptr;        // static string, e.g. "e1000"
    DriverState state = DriverState::None;
    Link link = Link::NotApplicable;
};

inline Category CategoryOf(uint8_t cls, uint8_t sub) {
    if (cls == 0x03) return Category::Display;
    if (cls == 0x02 || (cls == 0x0D && (sub == 0x80 || sub >= 0x20))) return Category::Network;
    if (cls == 0x04 && (sub == 0x01 || sub == 0x03 || sub == 0x80)) return Category::Audio;
    return Category::Other;
}

inline const char* CategoryName(Category c) {
    switch (c) {
    case Category::Display: return "display";
    case Category::Network: return "network";
    case Category::Audio: return "audio";
    case Category::Other: return "other";
    }
    return "?";
}

inline const char* ClassName(uint8_t cls, uint8_t sub, uint8_t prog_if) {
    switch (cls) {
    case 0x02:
        switch (sub) {
        case 0x00: return "Ethernet controller";
        case 0x80: return "Network controller";
        default: return "Network controller";
        }
    case 0x03:
        if (sub == 0x00) return prog_if == 0x01 ? "8514-compatible controller" : "VGA compatible controller";
        if (sub == 0x01) return "XGA controller";
        if (sub == 0x02) return "3D controller";
        return "Display controller";
    case 0x04:
        if (sub == 0x01) return "Multimedia audio controller";
        if (sub == 0x03) return "Audio device";
        return "Multimedia controller";
    case 0x0D:
        return "Wireless controller";
    }
    return "Device";
}

inline const char* VendorName(uint16_t v) {
    switch (v) {
    case 0x8086: return "Intel";
    case 0x1022: return "AMD";
    case 0x1002: return "AMD/ATI";
    case 0x10DE: return "NVIDIA";
    case 0x10EC: return "Realtek";
    case 0x14E4: return "Broadcom";
    case 0x168C: return "Qualcomm Atheros";
    case 0x17CB: return "Qualcomm";
    case 0x1969: return "Qualcomm Atheros";
    case 0x1AF4: return "Red Hat (virtio)";
    case 0x1B36: return "Red Hat (QEMU)";
    case 0x1234: return "QEMU";
    case 0x15AD: return "VMware";
    case 0x80EE: return "VirtualBox";
    case 0x1414: return "Microsoft";
    case 0x1013: return "Cirrus Logic";
    case 0x1274: return "Ensoniq";
    case 0x1102: return "Creative Labs";
    case 0x13F6: return "C-Media";
    case 0x1106: return "VIA";
    case 0x1912: return "Renesas";
    }
    return nullptr;
}

inline const char* DeviceName(uint16_t v, uint16_t d) {
    static const struct { uint16_t v, d; const char* name; } k[] = {
        {0x8086, 0x100E, "82540EM Gigabit Ethernet"}, {0x8086, 0x100F, "82545EM Gigabit Ethernet"},
        {0x8086, 0x1004, "82543GC Gigabit Ethernet"}, {0x8086, 0x10D3, "82574L Gigabit Ethernet"},
        {0x8086, 0x15B8, "Ethernet Connection I219-V"}, {0x8086, 0x2723, "Wi-Fi 6 AX200"},
        {0x8086, 0x2668, "82801FB HD Audio (ICH6)"}, {0x8086, 0x293E, "82801I HD Audio (ICH9)"},
        {0x8086, 0x2415, "82801AA AC'97 Audio"},
        {0x10EC, 0x8139, "RTL8139 Fast Ethernet"}, {0x10EC, 0x8168, "RTL8111/8168 Gigabit Ethernet"},
        {0x10EC, 0x8169, "RTL8169 Gigabit Ethernet"}, {0x10EC, 0xB822, "RTL8822BE Wi-Fi"},
        {0x1AF4, 0x1000, "virtio network (legacy)"}, {0x1AF4, 0x1041, "virtio network"},
        {0x1AF4, 0x1050, "virtio GPU"}, {0x1AF4, 0x1059, "virtio sound"},
        {0x1234, 0x1111, "Standard VGA (Bochs)"}, {0x1B36, 0x0100, "QXL paravirtual graphics"},
        {0x15AD, 0x0405, "SVGA II"}, {0x15AD, 0x07B0, "VMXNET3 Ethernet"},
        {0x80EE, 0xBEEF, "VirtualBox Graphics Adapter"}, {0x1013, 0x00B8, "GD 5446"},
        {0x1274, 0x5000, "ES1370 AudioPCI"},
        {0x10DE, 0x2182, "TU116 [GeForce GTX 1660 Ti]"},
    };
    for (const auto& e : k) if (e.v == v && e.d == d) return e.name;
    return nullptr;
}

// Evidence that the device is virtual: paravirtual vendors and device IDs,
// or a hypervisor's subsystem on an emulated real chip.
inline Origin OriginOf(const Device& d) {
    if (d.vendor == 0x1AF4 && d.device >= 0x1000 && d.device <= 0x107F) return Origin::Paravirtual;
    if (d.vendor == 0x1B36 || d.vendor == 0x1234 || d.vendor == 0x15AD || d.vendor == 0x80EE)
        return Origin::Paravirtual;
    if (d.vendor == 0x1414 && d.device == 0x5353) return Origin::Paravirtual;   // Hyper-V video
    if (d.has_subsystem && (d.subsystem_vendor == 0x1AF4 || d.subsystem_vendor == 0x15AD ||
                            d.subsystem_vendor == 0x80EE))
        return Origin::Emulated;
    return Origin::NotKnown;
}

inline const char* OriginName(Origin o) {
    switch (o) {
    case Origin::NotKnown: return "origin not known";
    case Origin::Paravirtual: return "virtual (paravirtual device)";
    case Origin::Emulated: return "virtual (emulated, hypervisor subsystem)";
    }
    return "?";
}

inline const char* StateName(DriverState s) {
    switch (s) {
    case DriverState::None: return "no driver";
    case DriverState::Active: return "active";
    case DriverState::Detected: return "recognised, not operated";
    case DriverState::Failed: return "driver failed";
    }
    return "?";
}

inline const char* LinkName(Link l) {
    switch (l) {
    case Link::NotApplicable: return nullptr;
    case Link::Unknown: return "link unknown";
    case Link::Up: return "link up";
    case Link::Down: return "link down";
    }
    return nullptr;
}

// One entry per bus/slot/function. Adding the same function twice updates
// it instead of duplicating; bindings for unknown functions are refused.
struct Inventory {
    Device dev[kMaxDevices];
    uint32_t count = 0;
    bool truncated = false;

    Device* Find(uint8_t bus, uint8_t slot, uint8_t fn) {
        for (uint32_t i = 0; i < count; ++i)
            if (dev[i].bus == bus && dev[i].slot == slot && dev[i].function == fn) return &dev[i];
        return nullptr;
    }
    bool Add(const Device& d) {
        if (d.vendor == 0xFFFF || d.vendor == 0x0000 || d.slot >= 32 || d.function >= 8) return false;
        if (Device* old = Find(d.bus, d.slot, d.function)) {
            // Keep what drivers reported; refresh the identity.
            const char* driver = old->driver; const DriverState s = old->state; const Link l = old->link;
            *old = d;
            old->driver = driver; old->state = s; old->link = l;
            return true;
        }
        if (count == kMaxDevices) { truncated = true; return false; }
        dev[count++] = d;
        return true;
    }
    bool Bind(uint8_t bus, uint8_t slot, uint8_t fn, const char* driver, DriverState state) {
        Device* d = Find(bus, slot, fn);
        if (!d || !driver) return false;
        d->driver = driver;
        d->state = state;
        if (CategoryOf(d->class_id, d->subclass) == Category::Network && d->link == Link::NotApplicable)
            d->link = Link::Unknown;
        return true;
    }
    bool SetLink(uint8_t bus, uint8_t slot, uint8_t fn, bool up) {
        Device* d = Find(bus, slot, fn);
        if (!d || CategoryOf(d->class_id, d->subclass) != Category::Network) return false;
        d->link = up ? Link::Up : Link::Down;
        return true;
    }
};

// "00:03.0 network: Intel 82540EM Gigabit Ethernet [8086:100e] rev 03,
//  subsystem 1af4:1100, Ethernet controller; driver e1000, active, link up;
//  virtual (emulated, hypervisor subsystem)". Unknown names show the IDs only.
inline uint32_t Describe(const Device& d, char* out, uint32_t cap) {
    uint32_t n = 0;
    auto put = [&](const char* s) { while (*s && n + 1 < cap) out[n++] = *s++; };
    auto hex = [&](uint32_t v, int digits) {
        for (int i = digits - 1; i >= 0; --i) {
            const uint32_t x = (v >> (4 * i)) & 15;
            if (n + 1 < cap) out[n++] = char(x < 10 ? '0' + x : 'a' + x - 10);
        }
    };
    if (!cap) return 0;
    hex(d.bus, 2); put(":"); hex(d.slot, 2); put("."); hex(d.function, 1); put(" ");
    put(CategoryName(CategoryOf(d.class_id, d.subclass))); put(": ");
    const char* vendor = VendorName(d.vendor);
    const char* model = DeviceName(d.vendor, d.device);
    if (vendor) { put(vendor); put(" "); }
    if (model) { put(model); put(" "); }
    if (!vendor && !model) put("unnamed device ");
    put("["); hex(d.vendor, 4); put(":"); hex(d.device, 4); put("] rev "); hex(d.revision, 2);
    if (d.has_subsystem) { put(", subsystem "); hex(d.subsystem_vendor, 4); put(":"); hex(d.subsystem_device, 4); }
    put(", "); put(ClassName(d.class_id, d.subclass, d.prog_if));
    put("; ");
    if (d.driver) { put("driver "); put(d.driver); put(", "); }
    put(StateName(d.state));
    if (const char* link = LinkName(d.link)) { put(", "); put(link); }
    put("; "); put(OriginName(OriginOf(d)));
    out[n] = 0;
    return n;
}

}  // namespace kos::hwinfo::pci
