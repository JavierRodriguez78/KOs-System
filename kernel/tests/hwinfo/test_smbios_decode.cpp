// Host tests of SMBIOS types 1, 2, 3 and 17 decoding (#329).
#include <hwinfo/smbios_decode.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>
using namespace kos::hwinfo::smbios;
using Bytes = std::vector<uint8_t>;

// One structure: formatted area (type, length and handle filled in) and strings.
static void add(Bytes& t, uint8_t type, Bytes body, std::initializer_list<const char*> strings) {
    static uint16_t handle = 0x100;
    Bytes s = {type, uint8_t(body.size() + 4), uint8_t(handle), uint8_t(handle >> 8)};
    ++handle;
    s.insert(s.end(), body.begin(), body.end());
    for (const char* str : strings) { s.insert(s.end(), str, str + strlen(str)); s.push_back(0); }
    if (!strings.size()) s.push_back(0);
    s.push_back(0);
    t.insert(t.end(), s.begin(), s.end());
}
static void end(Bytes& t) { add(t, 127, {}, {}); }
static void put16(Bytes& b, size_t at, uint16_t v) { b[at] = uint8_t(v); b[at + 1] = uint8_t(v >> 8); }
static void put32(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b[at + i] = uint8_t(v >> (8 * i)); }
// Body offsets are structure offsets minus the 4-byte header.
static Bytes body(size_t formatted) { return Bytes(formatted - 4, 0); }

static Inventory decode(const Bytes& t, uint8_t major = 3, uint8_t minor = 0) {
    Result r; r.v3 = major >= 3;
    assert(WalkTable(t.data(), uint32_t(t.size()), r) == Status::Valid);
    static Inventory inv;
    Decode(t.data(), r.length, major, minor, inv);
    return inv;
}
static std::string uuid(const Uuid& u) { char s[37]; FormatUuid(u, s); return s; }

static Bytes system_body(size_t len) {
    Bytes b = body(len);
    b[0] = 1; b[1] = 2; b[2] = 3; b[3] = 4;           // strings 1-4
    const uint8_t raw[16] = {0x33, 0x22, 0x11, 0x00, 0x55, 0x44, 0x77, 0x66,
                             0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    if (len >= 0x18) memcpy(&b[0x08 - 4], raw, 16);
    if (len > 0x19) b[0x19 - 4] = 5;
    if (len > 0x1A) b[0x1A - 4] = 6;
    return b;
}

static void system_and_uuid() {
    Bytes t;
    add(t, 1, system_body(0x1B), {"Framework", "Laptop 13", "A6", "FRANDGCP123", "FRANDGCPSKU", "Laptop"});
    end(t);
    Inventory inv = decode(t, 3, 4);
    assert(inv.has_system);
    const System& s = inv.system;
    assert(s.manufacturer.state == Field::Reported && !strcmp(s.manufacturer.value, "Framework"));
    assert(!strcmp(s.product.value, "Laptop 13") && !strcmp(s.version.value, "A6"));
    assert(s.serial.state == Field::Reported && !strcmp(s.serial.value, "FRANDGCP123"));
    assert(!strcmp(s.sku.value, "FRANDGCPSKU") && !strcmp(s.family.value, "Laptop"));
    // 2.6+: first three fields little-endian.
    assert(s.uuid.state == Field::Reported && uuid(s.uuid) == "00112233-4455-6677-8899-AABBCCDDEEFF");
    // Before 2.6: network order, as stored.
    assert(uuid(decode(t, 2, 5).system.uuid) == "33221100-5544-7766-8899-AABBCCDDEEFF");
    assert(uuid(decode(t, 2, 6).system.uuid) == "00112233-4455-6677-8899-AABBCCDDEEFF");

    // UUID all 00 (absent) or all FF (not set).
    for (uint8_t fill : {0x00, 0xFF}) {
        Bytes b = system_body(0x1B);
        memset(&b[0x08 - 4], fill, 16);
        Bytes u; add(u, 1, b, {"A", "B", "C", "D", "E", "F"}); end(u);
        assert(decode(u).system.uuid.state == Field::NotReported);
    }
    // SMBIOS 2.0 type 1 (length 8): no UUID, SKU or family.
    Bytes old; add(old, 1, system_body(0x08), {"Acme", "Box", "1", "S1"}); end(old);
    Inventory o = decode(old, 2, 0);
    assert(o.system.uuid.state == Field::NotReported && o.system.sku.state == Field::NotReported &&
           o.system.family.state == Field::NotReported && !strcmp(o.system.serial.value, "S1"));
    // No type 1 at all.
    Bytes none; end(none);
    assert(!decode(none).has_system);
    puts("system and UUID byte order: PASS");
}

static void generic_strings() {
    for (const char* g : {"To Be Filled By O.E.M.", "Default string", "Not Specified", "System Serial Number",
                          "0123456789", "00000000", "FFFFFFFF", "   ", "N/A", "None", "Unknown", "O.E.M.",
                          "Type2 - Board Serial Number", "Chassis Manufacture", "xxxxxxxxx"}) {
        if (!strcmp(g, "Chassis Manufacture")) { assert(!IsGeneric(g)); continue; }   // not in the list
        assert(IsGeneric(g));
    }
    for (const char* r : {"ASUSTeK COMPUTER INC.", "LENOVO", "20XW0055SP", "QEMU", "PF2ABC12", "1"})
        assert(!IsGeneric(r));
    Bytes b = system_body(0x1B);
    b[3] = 0;                                         // serial: string index 0
    Bytes t; add(t, 1, b, {"To Be Filled By O.E.M.", "Default string", "1.0", "unused", "SKU", "Family"}); end(t);
    Inventory inv = decode(t);
    assert(inv.system.manufacturer.state == Field::Generic && inv.system.product.state == Field::Generic);
    assert(inv.system.version.state == Field::Reported && inv.system.serial.state == Field::NotReported);
    // An index past the string set is not reported, not garbage.
    Bytes bad = system_body(0x1B); bad[0] = 9;
    Bytes u; add(u, 1, bad, {"A", "B", "C", "D", "E", "F"}); end(u);
    assert(decode(u).system.manufacturer.state == Field::NotReported);
    puts("placeholder, missing and dangling strings: PASS");
}

static void boards_and_chassis() {
    Bytes t;
    Bytes board = body(0x0F);
    board[0] = 1; board[1] = 2; board[2] = 3; board[3] = 4; board[4] = 5; board[0x0A - 4] = 6;
    board[0x0D - 4] = 0x0A;
    add(t, 2, board, {"ASUSTeK COMPUTER INC.", "PRIME B550M-A", "Rev X.0x", "210990123456789", "Default string", "Default string"});
    Bytes daughter = body(0x08);
    daughter[0] = 1; daughter[1] = 2;
    add(t, 2, daughter, {"Acme", "Riser"});
    // Chassis 2.7+: one contained element of 3 bytes, then the SKU index.
    Bytes chassis = body(0x15 + 3 + 1);
    chassis[0] = 1; chassis[1] = 0x80 | 0x09; chassis[2] = 2; chassis[3] = 3; chassis[4] = 0;
    chassis[0x13 - 4] = 1; chassis[0x14 - 4] = 3; chassis[0x15 + 3 - 4] = 4;
    add(t, 3, chassis, {"LENOVO", "None", "PF2ABC12", "LENOVO_MT_20XW"});
    end(t);
    Inventory inv = decode(t);
    assert(inv.boards == 2 && inv.chassis_count == 1);
    const Board& b = inv.board[0];
    assert(!strcmp(b.product.value, "PRIME B550M-A") && b.board_type == 0x0A && !strcmp(BoardTypeName(b.board_type), "Motherboard"));
    assert(b.serial.state == Field::Reported && b.asset.state == Field::Generic && b.location.state == Field::Generic);
    assert(inv.board[1].board_type == 0 && inv.board[1].version.state == Field::NotReported);
    const Chassis& c = inv.chassis[0];
    assert(c.type == 0x09 && c.lock && !strcmp(ChassisTypeName(c.type), "Laptop"));
    assert(c.version.state == Field::Generic && c.asset.state == Field::NotReported);
    assert(c.sku.state == Field::Reported && !strcmp(c.sku.value, "LENOVO_MT_20XW"));
    puts("several boards and chassis: PASS");
}

// Type 17 with every field up to extended speeds (SMBIOS 3.3: 0x5C bytes).
static Bytes memory(uint16_t size, uint8_t form, uint8_t type, uint16_t speed, size_t len = 0x5C) {
    Bytes b = body(len);
    auto at = [&](size_t o) -> uint8_t& { return b[o - 4]; };
    put16(b, 0x08 - 4, 64); put16(b, 0x0A - 4, 64); put16(b, 0x0C - 4, size);
    if (len > 0x0E) at(0x0E) = form;
    at(0x10) = 1; at(0x11) = 2;
    if (len > 0x12) at(0x12) = type;
    if (len > 0x16) put16(b, 0x15 - 4, speed);
    if (len > 0x1A) { at(0x17) = 3; at(0x18) = 4; at(0x19) = 5; at(0x1A) = 6; }
    if (len > 0x21) put16(b, 0x20 - 4, speed);
    return b;
}

static void memory_devices() {
    Bytes t;
    add(t, 17, memory(8192, 0x09, 0x1A, 3200), {"DIMM_A1", "BANK 0", "Kingston", "1234ABCD", "9876543210", "KF432C16BB/8"});
    add(t, 17, memory(0, 0x09, 0x02, 0), {"DIMM_A2", "BANK 1", "Unknown", "Unknown", "Unknown", "Unknown"});
    add(t, 17, memory(0xFFFF, 0x02, 0x02, 0), {"DIMM_B1", "BANK 2"});
    add(t, 17, memory(4096, 0x0B, 0x1E, 4267), {"Controller0-ChannelA", "BANK 0", "Samsung", "00000000", "None", "K4U6E3S4AA-MGCL"});
    add(t, 17, memory(0x8000 | 512, 0x09, 0x07, 0), {"SLOT 1", "BANK"});
    Bytes ext = memory(0x7FFF, 0x0D, 0x22, 0xFFFF);
    put32(ext, 0x1C - 4, 32768); put32(ext, 0x54 - 4, 8000); put32(ext, 0x58 - 4, 6400);
    add(t, 17, ext, {"SODIMM", "BANK", "Micron", "S", "A", "PN"});
    add(t, 17, memory(2048, 0x09, 0x12, 0, 0x15), {"DIMM0", "BANK0"});   // SMBIOS 2.1 length
    end(t);
    Inventory inv = decode(t);
    assert(inv.memory == 7 && !inv.dropped);

    const Memory& dimm = inv.slot[0];
    assert(dimm.slot == Slot::Installed && dimm.size_kib == 8192ull * 1024 && !dimm.soldered);
    assert(!strcmp(MemoryTypeName(dimm.type), "DDR4") && !strcmp(FormFactorName(dimm.form_factor), "DIMM"));
    assert(dimm.speed == 3200 && dimm.speed_state == Field::Reported && dimm.data_width == 64);
    assert(!strcmp(dimm.locator.value, "DIMM_A1") && !strcmp(dimm.part.value, "KF432C16BB/8"));

    const Memory& empty = inv.slot[1];
    assert(empty.slot == Slot::Empty && !strcmp(empty.locator.value, "DIMM_A2"));
    assert(empty.manufacturer.state == Field::NotApplicable && empty.part.state == Field::NotApplicable &&
           empty.serial.state == Field::NotApplicable && empty.speed_state == Field::NotApplicable);

    assert(inv.slot[2].slot == Slot::Unknown && inv.slot[2].form_factor == 0 && inv.slot[2].type == 0);

    const Memory& soldered = inv.slot[3];
    assert(soldered.slot == Slot::Installed && soldered.soldered && !strcmp(MemoryTypeName(soldered.type), "LPDDR4"));
    assert(soldered.serial.state == Field::Generic && soldered.asset.state == Field::Generic);

    assert(inv.slot[4].size_kib == 512 && inv.slot[4].speed_state == Field::NotReported);
    assert(inv.slot[4].manufacturer.state == Field::NotReported);   // index past the string set

    const Memory& big = inv.slot[5];
    assert(big.size_kib == 32768ull * 1024 && big.speed == 8000 && big.configured_speed == 6400);
    assert(!strcmp(MemoryTypeName(big.type), "DDR5") && !strcmp(FormFactorName(big.form_factor), "SODIMM"));

    const Memory& old = inv.slot[6];
    assert(old.slot == Slot::Installed && old.size_kib == 2048ull * 1024 && old.speed_state == Field::NotReported);
    assert(old.manufacturer.state == Field::NotReported && old.part.state == Field::NotReported);

    assert(inv.installed_kib == (8192ull + 4096 + 32768 + 2048) * 1024 + 512);
    puts("installed, empty, unknown, soldered and extended memory devices: PASS");
}

static void capacity() {
    Bytes t;
    for (int i = 0; i < 40; ++i) add(t, 17, memory(1024, 0x09, 0x18, 1600), {"D", "B", "M", "S", "A", "P"});
    for (int i = 0; i < 6; ++i) add(t, 2, body(0x08), {});
    end(t);
    Inventory inv = decode(t);
    assert(inv.memory == kMaxMemory && inv.boards == kMaxBoards && inv.dropped == 8 + 2);
    assert(inv.installed_kib == uint64_t(kMaxMemory) * 1024 * 1024);
    // Decoding again replaces, never accumulates.
    Bytes small; add(small, 17, memory(0, 0x09, 0, 0), {"D", "B"}); end(small);
    inv = decode(small);
    assert(inv.memory == 1 && inv.boards == 0 && !inv.dropped && !inv.installed_kib);
    puts("capacity limits and re-decoding: PASS");
}

int main() {
    system_and_uuid();
    generic_strings();
    boards_and_chassis();
    memory_devices();
    capacity();
    puts("SMBIOS decoding host tests: PASS");
}
