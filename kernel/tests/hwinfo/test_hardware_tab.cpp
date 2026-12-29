// Host tests of the inventory text (kos/hw_inventory_format.h) and System
// Info's Hardware tab (#334): every view has data, an explanation or an
// access state; the copied summary never holds an identifier.
#include "inventory_fixture.hpp"
#include <hwinfo/hardware_tab.hpp>
#include <ui/clipboard_store.hpp>
#include <cassert>
#include <cstdio>
#include <string>
using namespace kos::hwinfo::tab;

struct Caller { const view::Sources* s; bool admin; };
static int32_t query(kos_hw_record_t& r, void* ctx) {
    const Caller* c = static_cast<const Caller*>(ctx);
    return view::Query(*c->s, c->admin, r);
}

static std::string joined(const Lines& l) {
    std::string s;
    for (uint32_t i = 0; i < l.count; ++i) { s += l.text[i]; s += '\n'; }
    return s;
}
static bool has(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }
static bool secret(const std::string& s) {
    for (const char* k : kSecrets) if (has(s, k)) return true;
    return false;
}
static Lines lines;

// The C names must match the kernel's C++ ones for every code.
static void names() {
    auto same = [](const char* a, const char* b) { return (!a && !b) || (a && b && !strcmp(a, b)); };
    for (unsigned c = 0; c < 256; ++c) {
        assert(same(kos_hw_chassis_type(c), smbios::ChassisTypeName(uint8_t(c))));
        assert(same(kos_hw_board_type(c), smbios::BoardTypeName(uint8_t(c))));
        assert(same(kos_hw_memory_type(c), smbios::MemoryTypeName(uint8_t(c))));
        assert(same(kos_hw_form_factor(c), smbios::FormFactorName(uint8_t(c))));
    }
    char b[32];
    kos_hw_out_t o;
    kos_hw_out_init(&o, b, sizeof b); kos_hw_put_kib(&o, 8u * 1024 * 1024, 0); assert(!strcmp(b, "8.0 GiB"));
    kos_hw_out_init(&o, b, sizeof b); kos_hw_put_kib(&o, 640, 0); assert(!strcmp(b, "640 KiB"));
    kos_hw_out_init(&o, b, sizeof b); kos_hw_put_kib(&o, 0, 1); assert(!strcmp(b, "4.0 TiB"));
    kos_hw_out_init(&o, b, sizeof b); kos_hw_put_sectors(&o, 262144, 0, 512); assert(!strcmp(b, "128.0 MiB"));
    kos_hw_out_init(&o, b, sizeof b); kos_hw_put_sectors(&o, 0x80000000u, 1, 4096); assert(!strcmp(b, "24.0 TiB"));
    kos_hw_out_init(&o, b, 6); kos_hw_put(&o, "truncated"); assert(!strcmp(b, "trunc"));
    puts("names and units: PASS");
}

static void views_for_user() {
    World w;
    Caller c{&w.s, false};
    for (uint32_t v = 0; v < kViews; ++v) {
        Build(query, &c, View(v), false, lines);
        const std::string s = joined(lines);
        assert(lines.count && !lines.truncated && !secret(s));
        assert(has(s, "Source\t"));
    }
    Build(query, &c, View::System, false, lines);
    std::string s = joined(lines);
    assert(has(s, "Manufacturer\tKOs Labs") && has(s, "Product\tTest PC"));
    assert(has(s, "Version\tplaceholder (\"To Be Filled By O.E.M.\")"));
    assert(has(s, "Serial number\t" KOS_HW_HIDDEN_ADMIN) && has(s, "UUID\t" KOS_HW_HIDDEN_ADMIN));
    assert(has(s, "Identifiers\thidden: only an administrator can reveal them"));
    assert(has(s, "Chassis type\tDesktop"));
    // Asking without the right changes nothing but the explanation.
    Build(query, &c, View::System, true, lines);
    s = joined(lines);
    assert(!secret(s) && has(s, "Identifiers\thidden: only an administrator can reveal them"));

    Build(query, &c, View::Memory, false, lines);
    s = joined(lines);
    assert(has(s, "DIMM A1\t8.0 GiB DDR4 DIMM 3200 MT/s, KOs RAM KR-8G"));
    assert(has(s, "Slot 2\tempty") && has(s, "Slot 3\tstate not reported"));
    assert(has(s, "Status\tpartial"));
    assert(has(s, "Identifiers\thidden"));   // DIMM A1's serial
    // A section whose identifiers are all absent has nothing to reveal.
    {
        World e;
        e.inv.slot[0].serial.state = smbios::Field::NotReported;
        e.inv.slot[0].serial.value[0] = 0;
        Caller ce{&e.s, true};
        Build(query, &ce, View::Memory, false, lines);
        assert(!has(joined(lines), "Identifiers"));
    }

    Build(query, &c, View::Firmware, false, lines);
    s = joined(lines);
    assert(has(s, "Vendor\tSeaBIOS") && has(s, "Release date\t2014-04-01"));
    assert(has(s, "Boot mode\tBIOS (from the boot loader)") && has(s, "Secure Boot\tnot applicable (BIOS boot)"));
    assert(has(s, "Virtual machine\tyes, QEMU TCG (CPUID)") && !has(s, "Identifiers"));

    Build(query, &c, View::Disks, false, lines);
    s = joined(lines);
    assert(has(s, "ata0-master\tQEMU HARDDISK, 128.0 MiB, firmware 2.5+; MBR"));
    assert(has(s, "  Partition 1\t") && has(s, "bootable"));
    assert(has(s, "ata1-master\tpacket device (ATAPI)"));
    assert(has(s, "Volume\tFAT32 on disk 1 partition 1, mounted"));
    assert(has(s, "Not read\t00:04.0") && has(s, "[8086:2922]: no driver reads it"));

    Build(query, &c, View::Pci, false, lines);
    s = joined(lines);
    assert(has(s, "00:03.0\tIntel 82540EM Gigabit Ethernet [8086:100e], driver e1000, link unknown, emulated (hypervisor)"));
    assert(has(s, "00:02.0\tQEMU Standard VGA (Bochs) [1234:1111], no driver, virtual device"));
    assert(has(s, "no driver") && has(s, "Source\tPCI configuration, drivers"));
    puts("views for an ordinary user: PASS");
}

static void views_for_admin() {
    World w;
    Caller c{&w.s, true};
    Build(query, &c, View::System, false, lines);
    std::string s = joined(lines);
    assert(!secret(s) && has(s, "Serial number\t" KOS_HW_HIDDEN_REVEAL));
    assert(has(s, "Identifiers\thidden: press Reveal IDs to show them"));
    Build(query, &c, View::System, true, lines);
    s = joined(lines);
    assert(has(s, "Serial number\tSYS-SERIAL-1") && has(s, "UUID\t00112233-4455-6677-8899-AABBCCDDEEFF"));
    assert(has(s, "Identifiers\tshown (revealed by an administrator)"));
    Build(query, &c, View::Disks, true, lines);
    assert(has(joined(lines), "  Serial number\tDISK-SN-6"));
    puts("views for an administrator: PASS");
}

static void absent_sections() {
    World w;
    w.result = smbios::Result{};
    w.result.status = smbios::Status::Missing;
    w.s.inventory = nullptr;
    w.fw = smbios::FirmwareInfo{};
    w.disks = disk::Inventory{};
    Caller c{&w.s, true};
    Build(query, &c, View::System, true, lines);
    std::string s = joined(lines);
    assert(has(s, "Status\tnot available: the firmware has no SMBIOS table"));
    Build(query, &c, View::Board, false, lines);
    assert(has(joined(lines), "not available: the firmware has no SMBIOS table"));
    Build(query, &c, View::Memory, false, lines);
    assert(has(joined(lines), "not available"));
    Build(query, &c, View::Firmware, false, lines);
    s = joined(lines);
    assert(has(s, "Firmware\tnot described: no SMBIOS type 0 structure"));
    assert(has(s, "Boot mode\tnot verified") && has(s, "Status\tpartial"));
    Build(query, &c, View::Disks, false, lines);
    assert(has(joined(lines), "Status\tno disk answered"));
    // A kernel without the inventory
    Build([](kos_hw_record_t&, void*) -> int32_t { return KOS_SC_E_OPERATION; }, nullptr, View::Pci, false, lines);
    assert(lines.count == 1 && has(joined(lines), "not available from the kernel"));
    puts("absent sections explained: PASS");
}

static void clipboard_text() {
    static char buf[8192];
    for (bool admin : {false, true}) {
        World w;
        Caller c{&w.s, admin};
        const uint32_t n = Summary(query, &c, buf, sizeof buf);
        const std::string s(buf, n);
        assert(n == strlen(buf) && !secret(s));
        assert(!has(s, "hidden") && !has(s, "Serial") && !has(s, "UUID:") && !has(s, "Asset"));
        assert(has(s, "== Computer ==") && has(s, "== PCI ==") && has(s, "Manufacturer: KOs Labs"));
        assert(has(s, "DIMM A1: 8.0 GiB") && has(s, "Boot mode: BIOS"));
        const uint32_t m = Identifiers(query, &c, buf, sizeof buf);
        const std::string ids(buf, m);
        if (!admin) assert(m == 0 && !buf[0]);
        else {
            assert(has(ids, "System serial number: SYS-SERIAL-1\n"));
            assert(has(ids, "System UUID: 00112233-4455-6677-8899-AABBCCDDEEFF\n"));
            assert(has(ids, "Board asset tag: ASSET-3\n") && has(ids, "Memory DIMM A1 serial number: DIMM-SN-5\n"));
            assert(has(ids, "Disk ata0-master serial number: DISK-SN-6\n"));
            assert(!has(ids, "Asset Tag"));   // placeholders are not identifiers worth copying
        }
    }
    // A small buffer truncates, still terminated.
    World w;
    Caller c{&w.s, false};
    char small[40];
    assert(Summary(query, &c, small, sizeof small) == strlen(small) && strlen(small) < sizeof small);
    puts("clipboard text: PASS");
}

// The desktop clipboard: owner, expiry of sensitive text, pasting as one line.
static void clipboard() {
    using namespace kos::ui::clipboard;
    static Store c;
    char out[64];
    assert(c.Set("text", 4, kNoOwner, false, 0) == 0 && c.Get(out, sizeof out, 0, 0) == 0);
    assert(c.Set("summary\nline", 12, 0, false, 1000) == 12);
    assert(c.Get(out, sizeof out, 1001, 2000) == 0 && !out[0]);        // another user
    assert(c.Get(out, sizeof out, 0, 999999) == 12 && !strcmp(out, "summary\nline"));   // plain text stays
    assert(c.Get(out, 5, 0, 1000) == 4 && !strcmp(out, "summ"));
    assert(c.Set("SERIAL-1", 8, 0, true, 5000) == 8);
    assert(c.Get(out, sizeof out, 0, 5000 + kSensitiveMs - 1) == 8);
    assert(c.Get(out, sizeof out, 0, 5000 + kSensitiveMs) == 0);       // expired, and wiped
    for (char ch : c.text) assert(!ch);
    assert(c.Set("x", 1, 0, true, 0xFFFFFFF0u) == 1 && c.Get(out, sizeof out, 0, 10) == 1);  // uptime wraps
    static char big[kCapacity + 100];
    memset(big, 'a', sizeof big);
    assert(c.Set(big, sizeof big, 0, false, 0) == kCapacity - 1);
    // One command line, never a control key
    const char in[] = "ls\n\n-l\tx\r\x03\x1b[2J\x7f\xc3\xa9z";
    assert(ForLine(in, sizeof in - 1, out, sizeof out) == strlen(out));
    assert(!strcmp(out, "ls -l x [2Jz"));
    assert(ForLine("abcdef", 6, out, 4) == 3 && !strcmp(out, "abc"));
    puts("clipboard: PASS");
}

int main() {
    clipboard();
    names();
    views_for_user();
    views_for_admin();
    absent_sections();
    clipboard_text();
    puts("hardware tab: all tests passed");
    return 0;
}
