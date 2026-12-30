// The hardware inventory's validation matrix (#336), on the host.
//
// Each machine starts as raw SMBIOS bytes and goes the whole way the kernel
// takes it: WalkTable -> Decode -> DecodeFirmware -> the Ring 3 record
// (view::Query) -> System Info's Hardware tab (tab::Build) and lshw (text
// and JSON). For every machine, caller (user, administrator) and request
// (identifiers or not), the three outputs must say the same thing, view by
// view, and identifiers may appear only for an administrator who asked.
//
// Machines: a QEMU-like BIOS guest; a UEFI desktop with 8 slots, soldered
// memory and four disks; firmware with blanks and OEM placeholders; more
// structures, slots and disks than the inventory keeps; a malformed table;
// no SMBIOS at all; an entry point above 4 GiB. MATRIX_DUMP=1 prints what
// root sees of each machine.
#include <cstdint>
#define LIBC__STDINT_H
#include <hwinfo/inventory_view.hpp>
#include <hwinfo/hardware_tab.hpp>
#include "../../user/lshw_report.h"
#include "lshw_json.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

using namespace kos::hwinfo;
using Bytes = std::vector<uint8_t>;
using Pairs = std::vector<std::pair<std::string, std::string>>;

// ---- raw SMBIOS structures

// One structure. Each string goes with the field that points at it; an empty
// string is not stored and its field stays 0 ("no string"), as SMBIOS wants.
struct Str { uint8_t field; const char* text; };
static void add(Bytes& t, uint8_t type, Bytes body, std::initializer_list<Str> strings) {
    static uint16_t handle = 0x200;
    Bytes set;
    uint8_t index = 0;
    for (const Str& s : strings) {
        if (!s.text || !*s.text) continue;
        body[s.field - 4] = ++index;
        set.insert(set.end(), s.text, s.text + strlen(s.text));
        set.push_back(0);
    }
    if (set.empty()) set.push_back(0);
    set.push_back(0);
    Bytes h = {type, uint8_t(body.size() + 4), uint8_t(handle), uint8_t(handle >> 8)};
    ++handle;
    t.insert(t.end(), h.begin(), h.end());
    t.insert(t.end(), body.begin(), body.end());
    t.insert(t.end(), set.begin(), set.end());
}
static Bytes body(size_t formatted) { return Bytes(formatted - 4, 0); }
static void at8(Bytes& b, size_t field, uint8_t v) { b[field - 4] = v; }
static void at16(Bytes& b, size_t field, uint16_t v) { b[field - 4] = uint8_t(v); b[field - 3] = uint8_t(v >> 8); }
using S = std::initializer_list<const char*>;
static const char* nth(S s, size_t i) { return i < s.size() ? s.begin()[i] : nullptr; }

// Type 0: vendor, version, date. ext2 bit 3: UEFI supported, bit 4: virtual machine.
static void bios(Bytes& t, uint8_t ext2, S s) {
    Bytes b = body(0x18);
    at16(b, 0x06, 0xE800); at8(b, 0x09, 0x0F); at8(b, 0x13, ext2);
    at8(b, 0x14, 0xFF); at8(b, 0x15, 0xFF); at8(b, 0x16, 0xFF); at8(b, 0x17, 0xFF);
    add(t, 0, b, {{0x04, nth(s, 0)}, {0x05, nth(s, 1)}, {0x08, nth(s, 2)}});
}
// Type 1: manufacturer, product, version, serial.
static void system(Bytes& t, S s, const uint8_t (*uuid)[16]) {
    Bytes b = body(0x1B);
    if (uuid) memcpy(&b[0x08 - 4], *uuid, 16);
    at8(b, 0x18, 6);                                   // wake-up: power switch
    add(t, 1, b, {{0x04, nth(s, 0)}, {0x05, nth(s, 1)}, {0x06, nth(s, 2)}, {0x07, nth(s, 3)}});
}
// Type 2: manufacturer, product, version, serial, asset.
static void board(Bytes& t, S s) {
    Bytes b = body(0x0F);
    at8(b, 0x0D, 0x0A);                                // motherboard
    add(t, 2, b, {{0x04, nth(s, 0)}, {0x05, nth(s, 1)}, {0x06, nth(s, 2)}, {0x07, nth(s, 3)}, {0x08, nth(s, 4)}});
}
// Type 3: manufacturer, version, serial, asset.
static void chassis(Bytes& t, uint8_t type, S s) {
    Bytes b = body(0x15);
    at8(b, 0x05, type);
    add(t, 3, b, {{0x04, nth(s, 0)}, {0x06, nth(s, 1)}, {0x07, nth(s, 2)}, {0x08, nth(s, 3)}});
}
// Type 17: size in MiB (0 = empty slot, 0xFFFF = unknown); strings
// locator, bank, manufacturer, serial, asset, part.
static void module(Bytes& t, uint16_t mib, uint8_t form, uint8_t type, uint16_t speed, S s) {
    Bytes b = body(0x28);
    at16(b, 0x08, 64); at16(b, 0x0A, 64); at16(b, 0x0C, mib);
    at8(b, 0x0E, form); at8(b, 0x12, type);
    at16(b, 0x15, speed); at16(b, 0x20, speed);
    add(t, 17, b, {{0x10, nth(s, 0)}, {0x11, nth(s, 1)}, {0x17, nth(s, 2)}, {0x18, nth(s, 3)},
                   {0x19, nth(s, 4)}, {0x1A, nth(s, 5)}});
}
static void end(Bytes& t) { add(t, 127, {}, {}); }

// ---- a machine

struct Machine {
    const char* name;
    Bytes table;                       // the structure table as the firmware gives it
    smbios::Status entry = smbios::Status::Valid;   // what discovery found before walking
    smbios::Firmware firmware = smbios::Firmware::Bios;
    uint32_t magic = 0x36d76289u;      // Multiboot2
    smbios::Hypervisor hv;
    std::vector<std::string> secrets;  // identifiers that must stay hidden
    // filled in by Build()
    smbios::Result result;
    smbios::Inventory inv;
    smbios::FirmwareInfo fw;
    pci::Inventory pci;
    disk::Inventory disks;
    view::Sources s;
};

static void build(Machine& m) {
    smbios::Result& r = m.result;
    r = smbios::Result{};
    r.firmware = m.firmware;
    r.source = m.firmware == smbios::Firmware::Uefi ? smbios::Source::EfiTable : smbios::Source::LegacyScan;
    r.status = m.entry;
    r.v3 = true; r.major = 3; r.minor = 2;
    const bool walked = m.entry == smbios::Status::Valid && !m.table.empty();
    if (walked) r.status = smbios::WalkTable(m.table.data(), uint32_t(m.table.size()), r);
    if (m.entry == smbios::Status::Missing) r.source = smbios::Source::None;
    const bool valid = r.status == smbios::Status::Valid;
    if (valid) smbios::Decode(m.table.data(), r.length, r.major, r.minor, m.inv);
    smbios::BootInfo boot;
    boot.firmware = m.firmware;
    // The kernel decodes firmware only from a valid table, otherwise from nothing.
    smbios::DecodeFirmware(valid ? m.table.data() : nullptr, valid ? r.length : 0, boot, m.magic, m.hv, m.fw);
    m.s.smbios = &m.result;
    m.s.inventory = valid ? &m.inv : nullptr;
    m.s.firmware = &m.fw;
    m.s.pci = &m.pci;
    m.s.disks = &m.disks;
}

static disk::Disk ata(const char* where, const char* model, const char* serial, uint32_t sectors) {
    disk::Disk d;
    d.location = where; d.bus = "ATA PIO"; d.kind = disk::Kind::Ata;
    strncpy(d.id.model, model, sizeof d.id.model - 1);
    strncpy(d.id.firmware, "1.0", sizeof d.id.firmware - 1);
    strncpy(d.id.serial, serial, sizeof d.id.serial - 1);
    d.id.sectors = sectors; d.id.lba48 = true;
    return d;
}
static void qemu_pci(pci::Inventory& p) {
    { pci::Device h; h.slot = 0; h.vendor = 0x8086; h.device = 0x1237; h.class_id = 0x06; p.Add(h); }
    { pci::Device v; v.slot = 2; v.vendor = 0x1234; v.device = 0x1111; v.class_id = 0x03; v.revision = 2; p.Add(v); }
    pci::Device nic;
    nic.slot = 3; nic.vendor = 0x8086; nic.device = 0x100E; nic.class_id = 0x02;
    nic.has_subsystem = true; nic.subsystem_vendor = 0x1AF4; nic.subsystem_device = 0x1100;
    p.Add(nic);
    p.Bind(0, 3, 0, "e1000", pci::DriverState::Active);
}

static const uint8_t kUuid[16] = {0x33, 0x22, 0x11, 0x00, 0x55, 0x44, 0x77, 0x66,
                                  0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};

// A QEMU guest under SeaBIOS: BIOS boot, CPUID hypervisor, one DIMM.
static void qemu_guest(Machine& m) {
    m.name = "QEMU BIOS guest";
    bios(m.table, 0x10, {"SeaBIOS", "1.16.3", "04/01/2014"});
    system(m.table, {"QEMU", "Standard PC (i440FX + PIIX, 1996)", "pc-i440fx-9.0", "MX-SYS-QEMU"}, &kUuid);
    chassis(m.table, 1, {"QEMU", "pc-i440fx-9.0", "MX-CHS-QEMU", "MX-AST-QEMU"});
    module(m.table, 128, 0x09, 0x07, 0, {"DIMM 0", "", "QEMU", "MX-DIMM-QEMU", "", ""});
    end(m.table);
    m.hv.present = true; memcpy(m.hv.signature, "TCGTCGTCGTCG", 12);
    m.secrets = {"MX-SYS-QEMU", "MX-CHS-QEMU", "MX-AST-QEMU", "MX-DIMM-QEMU", "MX-DSK-QEMU",
                 "00112233-4455-6677-8899-AABBCCDDEEFF"};
    qemu_pci(m.pci);
    m.disks.AddDisk(ata("ata0-master", "QEMU HARDDISK", "MX-DSK-QEMU", 262144));
    disk::Disk cd; cd.location = "ata1-master"; cd.bus = "ATA PIO"; cd.kind = disk::Kind::Packet;
    m.disks.AddDisk(cd);
    m.disks.AddVolume("FAT32", 0, 0, true);
}

// A desktop booted through UEFI: no hypervisor, 8 slots (4 filled, one
// soldered, one with an unknown size), four disks and an AHCI controller.
static void uefi_desktop(Machine& m) {
    m.name = "UEFI desktop, 8 slots, 4 disks";
    m.firmware = smbios::Firmware::Uefi;
    bios(m.table, 0x08, {"KOs Firmware Inc.", "F.42", "11/30/2026"});
    system(m.table, {"KOs Labs", "Desk 800", "Rev B", "MX-SYS-DESK"}, &kUuid);
    board(m.table, {"KOs Labs", "DB-800", "1.02", "MX-BRD-DESK", "MX-BAS-DESK"});
    chassis(m.table, 3, {"KOs Labs", "1.0", "MX-CHS-DESK", "Default string"});
    const char* const slots[] = {"DIMM_A1", "DIMM_A2", "DIMM_B1", "DIMM_B2", "DIMM_C1", "DIMM_C2"};
    const char* const serials[] = {"MX-MEM-A1", "", "MX-MEM-B1", "", "MX-MEM-C1", ""};
    for (int i = 0; i < 6; ++i) {
        if (serials[i][0]) module(m.table, 16384, 0x09, 0x1A, 3200, {slots[i], "BANK 0", "KOs RAM", serials[i], "", "KR-16G"});
        else module(m.table, 0, 0x09, 0x02, 0, {slots[i], "BANK 1"});
    }
    module(m.table, 8192, 0x0B, 0x22, 4800, {"Onboard", "BANK 2", "KOs RAM", "MX-MEM-SOLD", "", "KR-LP5"});   // soldered
    module(m.table, 0xFFFF, 0x02, 0x02, 0, {"DIMM_D1", "BANK 3", "Unknown", "Unknown", "", ""});
    end(m.table);
    m.secrets = {"MX-SYS-DESK", "MX-BRD-DESK", "MX-BAS-DESK", "MX-CHS-DESK", "MX-MEM-A1", "MX-MEM-B1",
                 "MX-MEM-C1", "MX-MEM-SOLD", "MX-DSK-1", "MX-DSK-2", "MX-DSK-3",
                 "00112233-4455-6677-8899-AABBCCDDEEFF"};
    { pci::Device h; h.slot = 0; h.vendor = 0x8086; h.device = 0x29C0; h.class_id = 0x06; m.pci.Add(h); }
    { pci::Device g; g.slot = 1; g.vendor = 0x10DE; g.device = 0x2484; g.class_id = 0x03; m.pci.Add(g); }
    { pci::Device a; a.slot = 0x1B; a.vendor = 0x8086; a.device = 0x293E; a.class_id = 0x04; a.subclass = 0x03; m.pci.Add(a); }
    m.pci.Bind(0, 0x1B, 0, "intel-hda", pci::DriverState::Active);
    const char* const where[] = {"ata0-master", "ata0-slave", "ata1-master"};
    const char* const dsk[] = {"MX-DSK-1", "MX-DSK-2", "MX-DSK-3"};
    for (int i = 0; i < 3; ++i) {
        disk::Disk d = ata(where[i], "KOs SSD 512", dsk[i], 1000215216u);
        d.table.scheme = i == 0 ? disk::Scheme::Gpt : i == 1 ? disk::Scheme::Mbr : disk::Scheme::Blank;
        if (i == 1) { d.table.count = 2; d.table.part[0] = {1, 0x83, true, 2048, 409600, false};
                      d.table.part[1] = {2, 0x07, false, 411648, 1000, false}; }
        m.disks.AddDisk(d);
    }
    disk::Disk nid; nid.location = "ata1-slave"; nid.bus = "ATA PIO"; nid.kind = disk::Kind::NoIdentity;
    m.disks.AddDisk(nid);
    m.disks.AddVolume("FAT32", 1, 2048, false);
    m.disks.AddLimitation(disk::Limitation{0, 0x1F, 2, 0x8086, 0x2922, 0x01, 0x06, 0x01});
}

// Firmware that fills in little: a type 0 without strings, OEM placeholders,
// no board or chassis, a Multiboot1 boot (no firmware signal), no
// hypervisor bit.
static void sparse_firmware(Machine& m) {
    m.name = "sparse firmware, Multiboot1";
    m.magic = 0x2BADB002u;
    bios(m.table, 0x00, {});
    system(m.table, {"To Be Filled By O.E.M.", "System Product Name", "", "To be filled by O.E.M."}, nullptr);
    module(m.table, 4096, 0x09, 0x18, 0, {"ChannelA-DIMM0", "", "", "", "", ""});
    end(m.table);
    m.secrets = {};
    m.disks = disk::Inventory{};       // no disk answered
}

// More than the inventory keeps: 6 boards (4 kept), 3 chassis (2 kept), 40
// memory devices (32 kept) and 10 disks (8 kept).
static std::vector<std::string> g_names;   // keeps strings alive for the initializer lists
static void overflow(Machine& m) {
    m.name = "overflow: 40 modules, 10 disks";
    bios(m.table, 0x10, {"SeaBIOS", "1.16.3", "04/01/2014"});
    system(m.table, {"KOs Labs", "Big Iron", "1", "MX-SYS-BIG"}, &kUuid);
    for (int i = 0; i < 6; ++i) board(m.table, {"KOs Labs", "Riser", "1", "MX-BRD-BIG", ""});
    for (int i = 0; i < 3; ++i) chassis(m.table, 0x17, {"KOs Labs", "1", "MX-CHS-BIG", ""});
    g_names.reserve(128);
    for (int i = 0; i < 40; ++i) {
        g_names.push_back("SLOT" + std::to_string(i));
        g_names.push_back("MX-MEM-BIG" + std::to_string(i));
        const char* loc = g_names[g_names.size() - 2].c_str();
        const char* sn = g_names.back().c_str();
        if (i % 2) module(m.table, 0, 0x09, 0x02, 0, {loc, ""});
        else module(m.table, 16384, 0x09, 0x1A, 2933, {loc, "", "KOs RAM", sn, "", "KR-16G"});
        if (i % 2 == 0 && i < int(smbios::kMaxMemory)) m.secrets.push_back(sn);   // the rest is dropped
    }
    end(m.table);
    m.secrets.insert(m.secrets.end(), {"MX-SYS-BIG", "MX-BRD-BIG", "MX-CHS-BIG", "00112233-4455-6677-8899-AABBCCDDEEFF"});
    qemu_pci(m.pci);
    static const char* const where[] = {"d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9"};
    for (int i = 0; i < 10; ++i) {
        g_names.push_back("MX-DSK-BIG" + std::to_string(i));
        m.disks.AddDisk(ata(where[i], "KOs HDD", g_names.back().c_str(), 1u << 20));
        if (i < 8) m.secrets.push_back(g_names.back());
    }
}

// A table whose last structure claims more bytes than there are.
static void malformed(Machine& m) {
    m.name = "malformed structure table";
    bios(m.table, 0x10, {"SeaBIOS", "1.16.3", "04/01/2014"});
    system(m.table, {"KOs Labs", "Broken", "1", "MX-SYS-BAD"}, &kUuid);
    m.table.push_back(17); m.table.push_back(0x28);   // header of a cut-off type 17
    m.table.push_back(0); m.table.push_back(3);
    m.secrets = {"MX-SYS-BAD", "SeaBIOS"};            // nothing from a rejected table may show
    qemu_pci(m.pci);
    m.disks.AddDisk(ata("ata0-master", "QEMU HARDDISK", "MX-DSK-BAD", 262144));
    m.secrets.push_back("MX-DSK-BAD");
}

static void no_smbios(Machine& m) {
    m.name = "no SMBIOS";
    m.entry = smbios::Status::Missing;
    m.secrets = {"MX-DSK-NONE"};
    qemu_pci(m.pci);
    m.disks.AddDisk(ata("ata0-master", "QEMU HARDDISK", "MX-DSK-NONE", 262144));
}

static void above_4g(Machine& m) {
    m.name = "SMBIOS 3 table above 4 GiB (UEFI)";
    m.entry = smbios::Status::OutOfRange;
    m.firmware = smbios::Firmware::Uefi;
    qemu_pci(m.pci);
}

// ---- the three outputs

struct Caller { const view::Sources* s; bool admin; };
static int32_t query(kos_hw_record_t* r, void* ctx) {
    const Caller* c = static_cast<const Caller*>(ctx);
    return view::Query(*c->s, c->admin, *r);
}
static int32_t tab_query(kos_hw_record_t& r, void* ctx) { return query(&r, ctx); }
static int into_string(void* ctx, const char* bytes, unsigned n) {
    static_cast<std::string*>(ctx)->append(bytes, n);
    return 1;
}
static std::string lshw(Caller& c, bool json, bool serials, unsigned views, int* code = nullptr) {
    static lshw_out_t o;
    std::string out;
    lshw_out_init(&o, into_string, &out);
    lshw_report_t rep{query, &c, views, serials, 0, 0};
    const int rc = json ? lshw_json(&rep, &o) : lshw_text(&rep, &o);
    assert(!o.failed);
    if (code) *code = rc;
    return out;
}
static std::string trim(const std::string& s) {
    const size_t a = s.find_first_not_of(' ');
    return a == std::string::npos ? std::string() : s.substr(a);
}
static bool has(const std::string& s, const std::string& needle) { return s.find(needle) != std::string::npos; }

// The desktop and the terminal word two things differently on purpose:
// how to reveal identifiers. Everything else must be identical.
static std::string as_terminal(const std::string& value) {
    return value == KOS_HW_HIDDEN_REVEAL ? "hidden (lshw --serials shows it)" : value;
}

// One view: the tab's lines, the text section and the JSON fields.
struct ViewOut { Pairs tab, text, json; bool truncated; std::string raw; };
static ViewOut one_view(Caller& c, unsigned v, bool reveal) {
    using namespace kos::hwinfo::tab;
    static Lines lines;
    ViewOut out;
    Build(tab_query, &c, View(v), reveal, lines);
    out.truncated = lines.truncated;
    for (uint32_t i = 0; i < lines.count; ++i) {
        const std::string line = lines.text[i];
        const size_t t = line.find('\t');
        if (t == std::string::npos) { out.tab.emplace_back(trim(line), ""); continue; }   // heading
        std::string label = trim(line.substr(0, t));
        if (label == "Identifiers") continue;                // wording differs, checked apart
        out.tab.emplace_back(label, as_terminal(line.substr(t + 1)));
    }
    out.raw = lshw(c, false, reveal, 1u << v);
    size_t pos = out.raw.find(" ==\n");
    assert(pos != std::string::npos);
    for (pos += 4; pos < out.raw.size();) {
        size_t nl = out.raw.find('\n', pos);
        if (nl == std::string::npos) nl = out.raw.size();
        const std::string line = out.raw.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.empty()) break;                             // the denial note follows a blank line
        if (line.compare(0, 2, "  ")) { out.text.emplace_back(line, ""); continue; }
        const size_t colon = line.find(": ");
        const std::string label = trim(colon == std::string::npos ? line : line.substr(0, colon));
        if (label == "Identifiers") continue;
        out.text.emplace_back(label, colon == std::string::npos ? "" : line.substr(colon + 2));
    }
    const std::string js = lshw(c, true, reveal, 1u << v);
    Json j{js};
    if (!j.parse()) { fprintf(stderr, "bad JSON:\n%s\n", js.c_str()); assert(false); }
    out.json = j.fields;
    return out;
}

static bool leaks(const Machine& m, const std::string& s) {
    for (const std::string& k : m.secrets) if (!k.empty() && has(s, k)) return true;
    return false;
}

static void dump(const char* what, const Pairs& p) {
    fprintf(stderr, "  %s (%zu):\n", what, p.size());
    for (const auto& kv : p) fprintf(stderr, "    [%s] = [%s]\n", kv.first.c_str(), kv.second.c_str());
}

struct Totals { unsigned checks = 0, machines = 0; };
static Totals g;

static void check_machine(Machine& m) {
    build(m);
    ++g.machines;
    for (int admin = 0; admin < 2; ++admin) {
        for (int reveal = 0; reveal < 2; ++reveal) {
            Caller c{&m.s, admin != 0};
            std::string all;
            for (unsigned v = 0; v < KOS_HW_VIEWS; ++v) {
                ViewOut o = one_view(c, v, reveal != 0);
                // The tab never silently drops lines lshw shows.
                if (o.truncated) {
                    fprintf(stderr, "%s, view %s: the tab ran out of lines\n", m.name, kos_hw_view_name(v));
                    assert(false);
                }
                // Tab and text: identical lines, in order.
                if (o.tab != o.text) {
                    fprintf(stderr, "%s, view %s, admin=%d reveal=%d: tab and lshw text differ\n",
                            m.name, kos_hw_view_name(v), admin, reveal);
                    dump("tab", o.tab); dump("text", o.text);
                    assert(false);
                }
                // JSON: the same fields without headings, sources, statuses.
                Pairs fields;
                for (const auto& kv : o.text)
                    if (!kv.second.empty() && kv.first != "Source" && kv.first != "Status") fields.push_back(kv);
                if (fields != o.json) {
                    fprintf(stderr, "%s, view %s, admin=%d reveal=%d: lshw text and JSON differ\n",
                            m.name, kos_hw_view_name(v), admin, reveal);
                    dump("text", fields); dump("json", o.json);
                    assert(false);
                }
                // Every view says something: data or an explanation.
                assert(!o.tab.empty());
                all += o.raw;
                g.checks += 3;
            }
            // Redaction.
            const bool may_show = admin && reveal;
            if (!may_show && leaks(m, all)) {
                fprintf(stderr, "%s, admin=%d reveal=%d: an identifier leaked\n", m.name, admin, reveal);
                assert(false);
            }
            if (may_show) {
                for (const std::string& k : m.secrets) {
                    // Identifiers of a rejected table are never shown, even to root.
                    if (m.s.inventory == nullptr && k.compare(0, 6, "MX-DSK")) continue;
                    if (!has(all, k)) { fprintf(stderr, "%s: %s missing for root\n%s\n", m.name, k.c_str(), getenv("MATRIX_DUMP") ? all.c_str() : ""); assert(false); }
                }
            }
            int code = 0;
            lshw(c, false, reveal != 0, LSHW_ALL_VIEWS, &code);
            // --serials is refused only to a user, and only when there was something to withhold.
            if (admin || !reveal) assert(code == LSHW_EXIT_OK);
            else assert(code == LSHW_EXIT_DENIED || (code == LSHW_EXIT_OK && !leaks(m, lshw(c, false, true, LSHW_ALL_VIEWS)) &&
                                                     m.secrets.empty()));
            ++g.checks;
        }
        // The copied summary never carries an identifier, for anyone.
        Caller c{&m.s, admin != 0};
        static char text[16384];
        kos::hwinfo::tab::Summary(tab_query, &c, text, sizeof text);
        assert(!leaks(m, text) && has(text, "KOs hardware summary"));
        assert(strlen(text) + 1 < sizeof text);
        // Copy IDs: everything for root (from a valid table), nothing for a user.
        kos::hwinfo::tab::Identifiers(tab_query, &c, text, sizeof text);
        if (!admin) assert(!text[0]);
        g.checks += 2;
    }
    printf("  %-34s SMBIOS %-26s PASS\n", m.name, smbios::StatusName(m.result.status));
    if (getenv("MATRIX_DUMP")) {
        Caller c{&m.s, true};
        fputs(lshw(c, false, false, LSHW_ALL_VIEWS).c_str(), stdout);
    }
}

// Expectations on top of coherence: what each machine must say.
static std::string view_text(Machine& m, unsigned v, bool admin = true, bool reveal = false) {
    Caller c{&m.s, admin};
    return lshw(c, false, reveal, 1u << v);
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    printf("hardware inventory matrix:\n");
    {
        Machine m; qemu_guest(m); check_machine(m);
        assert(has(view_text(m, KOS_HW_VIEW_FIRMWARE), "SeaBIOS"));
        assert(has(view_text(m, KOS_HW_VIEW_FIRMWARE), "yes, QEMU (TCG) (CPUID, SMBIOS)"));
        assert(has(view_text(m, KOS_HW_VIEW_MEMORY), "DIMM 0"));
        assert(has(view_text(m, KOS_HW_VIEW_DISKS), "ata0-master"));
    }
    {
        Machine m; uefi_desktop(m); check_machine(m);
        const std::string fw = view_text(m, KOS_HW_VIEW_FIRMWARE), mem = view_text(m, KOS_HW_VIEW_MEMORY);
        assert(has(fw, "UEFI boot") || has(fw, "UEFI"));
        assert(!has(fw, "QEMU"));
        for (const char* s : {"DIMM_A1", "DIMM_C2", "Onboard", "DIMM_D1"}) assert(has(mem, s));
        assert(m.inv.memory == 8 && m.inv.installed_kib == (3ull * 16384 + 8192) * 1024);
        const std::string d = view_text(m, KOS_HW_VIEW_DISKS);
        for (const char* s : {"ata0-master", "ata0-slave", "ata1-master", "ata1-slave", "GPT"}) assert(has(d, s));
    }
    {
        Machine m; sparse_firmware(m); check_machine(m);
        const std::string fw = view_text(m, KOS_HW_VIEW_FIRMWARE), pc = view_text(m, KOS_HW_VIEW_COMPUTER);
        assert(has(fw, "not verified") || has(fw, "unverified"));
        assert(has(pc, "Manufacturer: placeholder (\"To Be Filled By O.E.M.\")"));   // flagged, not presented as data
        assert(has(pc, "Chassis\n  Status: not available"));                          // the absent section is named
        assert(has(view_text(m, KOS_HW_VIEW_DISKS), "Status:"));
    }
    {
        Machine m; overflow(m); check_machine(m);
        assert(m.inv.memory == smbios::kMaxMemory && m.inv.boards == smbios::kMaxBoards);
        assert(m.inv.dropped == 8 + 2 + 1);
        assert(m.disks.disks == disk::kMaxDisks);
        const std::string mem = view_text(m, KOS_HW_VIEW_MEMORY);
        assert(has(mem, "SLOT31") && !has(mem, "SLOT32"));
    }
    {
        Machine m; malformed(m); check_machine(m);
        assert(m.result.status == smbios::Status::BadTable);
        assert(has(view_text(m, KOS_HW_VIEW_COMPUTER), "malformed"));
    }
    {
        Machine m; no_smbios(m); check_machine(m);
        assert(has(view_text(m, KOS_HW_VIEW_MEMORY), "no SMBIOS table"));
        assert(has(view_text(m, KOS_HW_VIEW_DISKS), "QEMU HARDDISK"));
    }
    {
        Machine m; above_4g(m); check_machine(m);
        assert(has(view_text(m, KOS_HW_VIEW_COMPUTER), "4 GiB"));
    }
    printf("hardware inventory matrix: %u machines, %u checks: all passed\n", g.machines, g.checks);
    return 0;
}
