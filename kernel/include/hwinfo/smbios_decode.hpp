#pragma once
#include <hwinfo/smbios.hpp>

// Decoding of SMBIOS types 1 (system), 2 (baseboard), 3 (chassis) and 17
// (memory device), #329. Pure: works on the table copy made in #328.
//
// Every field carries its state, so callers can tell a value from a field
// the firmware left out, a placeholder string and a field that does not
// apply (an empty memory slot has no manufacturer). Serial numbers, asset
// tags and UUIDs are decoded here; deciding who may see them is #333.
namespace kos::hwinfo::smbios {

enum class Field : uint8_t {
    Reported,       // a real value
    Generic,        // a placeholder ("To Be Filled By O.E.M.", "Default string"...)
    NotReported,    // absent: string index 0, field beyond this structure's version, or "unknown"
    NotApplicable,  // does not exist for this item (e.g. an empty slot's part number)
};

constexpr uint32_t kText = 64;
struct Text {
    Field state = Field::NotReported;
    char value[kText] = {};
};

struct Uuid {
    Field state = Field::NotReported;  // NotReported: all 00 (absent) or all FF (not set)
    uint8_t bytes[16] = {};            // in RFC 4122 order, ready to print
};

struct System {
    Text manufacturer, product, version, serial, sku, family;
    Uuid uuid;
};
struct Board {
    Text manufacturer, product, version, serial, asset, location;
    uint8_t board_type = 0;            // 0: not reported
};
struct Chassis {
    Text manufacturer, version, serial, asset, sku;
    uint8_t type = 0;                  // bits 6:0 of the type byte; 0: not reported
    bool lock = false;
};

enum class Slot : uint8_t { Installed, Empty, Unknown };
struct Memory {
    Slot slot = Slot::Unknown;
    uint64_t size_kib = 0;             // valid when Installed
    Text locator, bank, manufacturer, serial, asset, part;
    uint8_t form_factor = 0, type = 0; // raw codes, 0: not reported
    uint16_t type_detail = 0;
    uint32_t speed = 0, configured_speed = 0;   // MT/s, 0: not reported
    Field speed_state = Field::NotReported;
    uint16_t data_width = 0;           // bits, 0: not reported
    bool soldered = false;             // chip, row of chips, TSOP or die form factor
};

constexpr uint32_t kMaxBoards = 4, kMaxChassis = 2, kMaxMemory = 32;
struct Inventory {
    uint8_t major = 0, minor = 0;
    bool has_system = false;
    System system;
    uint32_t boards = 0, chassis_count = 0, memory = 0;
    Board board[kMaxBoards];
    Chassis chassis[kMaxChassis];
    Memory slot[kMaxMemory];
    uint32_t dropped = 0;              // items beyond the fixed capacity
    uint64_t installed_kib = 0;
};

// ---- helpers

inline bool IsSpaceOrDot(char c) { return c == ' ' || c == '.' || c == '-' || c == '_' || c == '/'; }
inline char Lower(char c) { return (c >= 'A' && c <= 'Z') ? char(c + 32) : c; }

// Placeholder strings commonly left by board vendors. Compared without case,
// spaces, dots, dashes and slashes, so "To be filled by O.E.M." matches too.
inline bool IsGeneric(const char* s) {
    static const char* const kGeneric[] = {
        "tobefilledbyoem", "defaultstring", "notspecified", "notavailable", "notapplicable",
        "na", "none", "unknown", "oem", "oemchassismanufacturer", "oemchassisversion",
        "chassismanufacturer", "chassisversion", "chassisserialnumber", "systemmanufacturer",
        "systemproductname", "systemversion", "systemserialnumber", "systemsku", "sku",
        "baseboardserialnumber", "boardserialnumber", "serialnumber",
        "0123456789", "1234567890", "123456789", "xxxxxxxx", "invalid", "empty",
        "assettagnum", "notprovided", "type2boardmanufacturer", "type2boardproductname",
        "type2boardversion", "type2boardserialnumber", "assettag", "nonespecified",
    };
    char k[kText];
    uint32_t n = 0;
    bool all_same = true;
    for (const char* p = s; *p && n + 1 < kText; ++p)
        if (!IsSpaceOrDot(*p)) { k[n] = Lower(*p); if (n && k[n] != k[0]) all_same = false; ++n; }
    k[n] = 0;
    if (!n) return true;
    // "00000000", "FFFFFFFF", "????": one repeated character is no value.
    if (n >= 3 && all_same && (k[0] == '0' || k[0] == 'f' || k[0] == '?' || k[0] == 'x')) return true;
    for (const char* g : kGeneric) {
        uint32_t i = 0;
        while (g[i] && g[i] == k[i]) ++i;
        if (!g[i] && !k[i]) return true;
    }
    return false;
}

// The structure's formatted length; fields past it are "not reported".
inline uint8_t Len(const uint8_t* t, uint32_t off) { return t[off + 1]; }

inline Text ReadText(const uint8_t* t, uint32_t len, uint32_t off, uint8_t field) {
    Text x;
    if (field >= Len(t, off)) return x;               // field from a later SMBIOS version
    const uint8_t index = t[off + field];
    if (!index) return x;
    if (!String(t, len, off, index, x.value, sizeof x.value)) { x.value[0] = 0; return x; }
    x.state = IsGeneric(x.value) ? Field::Generic : Field::Reported;
    return x;
}

inline Text NotApplicableText() { Text x; x.state = Field::NotApplicable; return x; }

// SMBIOS 2.6+ stores the first three UUID fields little-endian (as DCE/RFC
// 4122 time_low, time_mid, time_hi on x86); older tables used network order.
inline Uuid ReadUuid(const uint8_t* p, uint8_t major, uint8_t minor) {
    Uuid u;
    bool zero = true, ones = true;
    for (int i = 0; i < 16; ++i) { zero &= p[i] == 0; ones &= p[i] == 0xFF; }
    for (int i = 0; i < 16; ++i) u.bytes[i] = p[i];
    if (major > 2 || (major == 2 && minor >= 6)) {
        const uint8_t order[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
        for (int i = 0; i < 16; ++i) u.bytes[i] = p[order[i]];
    }
    u.state = (zero || ones) ? Field::NotReported : Field::Reported;
    return u;
}

// "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" (37 bytes with NUL).
inline void FormatUuid(const Uuid& u, char* out) {
    const char* hex = "0123456789ABCDEF";
    int n = 0;
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[n++] = '-';
        out[n++] = hex[u.bytes[i] >> 4];
        out[n++] = hex[u.bytes[i] & 15];
    }
    out[n] = 0;
}

inline bool Soldered(uint8_t form_factor) {
    return form_factor == 0x05 || form_factor == 0x0A || form_factor == 0x0B || form_factor == 0x10;
}

// ---- types

inline void DecodeSystem(const uint8_t* t, uint32_t len, uint32_t off, uint8_t major, uint8_t minor, System& s) {
    const uint8_t l = Len(t, off);
    s.manufacturer = ReadText(t, len, off, 0x04);
    s.product = ReadText(t, len, off, 0x05);
    s.version = ReadText(t, len, off, 0x06);
    s.serial = ReadText(t, len, off, 0x07);
    if (l >= 0x18) s.uuid = ReadUuid(t + off + 0x08, major, minor);
    s.sku = ReadText(t, len, off, 0x19);
    s.family = ReadText(t, len, off, 0x1A);
}

inline void DecodeBoard(const uint8_t* t, uint32_t len, uint32_t off, Board& b) {
    b.manufacturer = ReadText(t, len, off, 0x04);
    b.product = ReadText(t, len, off, 0x05);
    b.version = ReadText(t, len, off, 0x06);
    b.serial = ReadText(t, len, off, 0x07);
    b.asset = ReadText(t, len, off, 0x08);
    b.location = ReadText(t, len, off, 0x0A);
    if (Len(t, off) > 0x0D) b.board_type = t[off + 0x0D];
    if (b.board_type == 0x02) b.board_type = 0;       // "Unknown"
}

inline void DecodeChassis(const uint8_t* t, uint32_t len, uint32_t off, Chassis& c) {
    c.manufacturer = ReadText(t, len, off, 0x04);
    if (Len(t, off) > 0x05) {
        c.type = t[off + 0x05] & 0x7F;
        c.lock = (t[off + 0x05] & 0x80) != 0;
        if (c.type == 0x02) c.type = 0;               // "Unknown"
    }
    c.version = ReadText(t, len, off, 0x06);
    c.serial = ReadText(t, len, off, 0x07);
    c.asset = ReadText(t, len, off, 0x08);
    // The SKU string follows the contained elements: 0x15 + count * size.
    const uint8_t l = Len(t, off);
    if (l > 0x14) {
        const uint32_t sku = 0x15u + uint32_t(t[off + 0x13]) * t[off + 0x14];
        if (sku < l) c.sku = ReadText(t, len, off, uint8_t(sku));
    }
}

inline uint16_t Field16(const uint8_t* t, uint32_t off, uint8_t field) {
    return field + 1 < Len(t, off) ? U16(t + off + field) : 0;
}
inline uint32_t Field32(const uint8_t* t, uint32_t off, uint8_t field) {
    return field + 3 < Len(t, off) ? U32(t + off + field) : 0;
}

inline void DecodeMemory(const uint8_t* t, uint32_t len, uint32_t off, Memory& m) {
    const uint8_t l = Len(t, off);
    m.locator = ReadText(t, len, off, 0x10);
    m.bank = ReadText(t, len, off, 0x11);
    const uint16_t size = Field16(t, off, 0x0C);
    if (l < 0x0E || size == 0xFFFF) {
        m.slot = Slot::Unknown;
    } else if (size == 0) {
        m.slot = Slot::Empty;
    } else {
        m.slot = Slot::Installed;
        if (size == 0x7FFF && l >= 0x20) m.size_kib = uint64_t(Field32(t, off, 0x1C) & 0x7FFFFFFFu) * 1024;
        else if (size & 0x8000) m.size_kib = size & 0x7FFF;
        else m.size_kib = uint64_t(size) * 1024;
        if (!m.size_kib) m.slot = Slot::Unknown;
    }
    if (m.slot == Slot::Empty) {
        // Nothing is plugged in: module fields do not exist.
        m.manufacturer = m.serial = m.asset = m.part = NotApplicableText();
        m.speed_state = Field::NotApplicable;
        return;
    }
    m.data_width = Field16(t, off, 0x0A);
    if (m.data_width == 0xFFFF) m.data_width = 0;
    if (l > 0x0E) m.form_factor = t[off + 0x0E];
    if (m.form_factor == 0x02) m.form_factor = 0;     // "Unknown"
    m.soldered = Soldered(m.form_factor);
    if (l > 0x12) m.type = t[off + 0x12];
    if (m.type == 0x02) m.type = 0;
    m.type_detail = Field16(t, off, 0x13);
    m.speed = Field16(t, off, 0x15);
    if (m.speed == 0xFFFF) m.speed = Field32(t, off, 0x54);          // extended speed (3.3)
    m.configured_speed = Field16(t, off, 0x20);
    if (m.configured_speed == 0xFFFF) m.configured_speed = Field32(t, off, 0x58);
    m.speed_state = m.speed ? Field::Reported : Field::NotReported;
    m.manufacturer = ReadText(t, len, off, 0x17);
    m.serial = ReadText(t, len, off, 0x18);
    m.asset = ReadText(t, len, off, 0x19);
    m.part = ReadText(t, len, off, 0x1A);
}

// Decodes a table that WalkTable() accepted (len = Result::length).
inline void Decode(const uint8_t* t, uint32_t len, uint8_t major, uint8_t minor, Inventory& inv) {
    // Reset piece by piece: an Inventory{} temporary would put ~16 KiB on
    // the kernel stack. Items are cleared as they are filled.
    inv.major = major; inv.minor = minor;
    inv.has_system = false; inv.system = System{};
    inv.boards = inv.chassis_count = inv.memory = inv.dropped = 0;
    inv.installed_kib = 0;
    for (uint32_t off = 0; off < len;) {
        const uint32_t size = StructureSize(t, len, off);
        if (!size) break;
        const uint8_t type = t[off];
        if (type == 1 && !inv.has_system) {
            DecodeSystem(t, len, off, major, minor, inv.system);
            inv.has_system = true;
        } else if (type == 2) {
            if (inv.boards < kMaxBoards) { inv.board[inv.boards] = Board{}; DecodeBoard(t, len, off, inv.board[inv.boards++]); }
            else ++inv.dropped;
        } else if (type == 3) {
            if (inv.chassis_count < kMaxChassis) { inv.chassis[inv.chassis_count] = Chassis{}; DecodeChassis(t, len, off, inv.chassis[inv.chassis_count++]); }
            else ++inv.dropped;
        } else if (type == 17) {
            if (inv.memory < kMaxMemory) {
                Memory& m = inv.slot[inv.memory++];
                m = Memory{};
                DecodeMemory(t, len, off, m);
                if (m.slot == Slot::Installed) inv.installed_kib += m.size_kib;
            } else {
                ++inv.dropped;
            }
        } else if (type == 127) {
            break;
        }
        off += size;
    }
}

// ---- names

inline const char* ChassisTypeName(uint8_t t) {
    static const char* const k[] = {
        nullptr, "Other", "Unknown", "Desktop", "Low Profile Desktop", "Pizza Box", "Mini Tower", "Tower",
        "Portable", "Laptop", "Notebook", "Hand Held", "Docking Station", "All in One", "Sub Notebook",
        "Space-saving", "Lunch Box", "Main Server Chassis", "Expansion Chassis", "SubChassis",
        "Bus Expansion Chassis", "Peripheral Chassis", "RAID Chassis", "Rack Mount Chassis",
        "Sealed-case PC", "Multi-system chassis", "Compact PCI", "Advanced TCA", "Blade",
        "Blade Enclosure", "Tablet", "Convertible", "Detachable", "IoT Gateway", "Embedded PC",
        "Mini PC", "Stick PC",
    };
    return t < sizeof k / sizeof k[0] && k[t] ? k[t] : nullptr;
}

inline const char* BoardTypeName(uint8_t t) {
    static const char* const k[] = {
        nullptr, "Other", "Unknown", "Server Blade", "Connectivity Switch", "System Management Module",
        "Processor Module", "I/O Module", "Memory Module", "Daughter board", "Motherboard",
        "Processor/Memory Module", "Processor/IO Module", "Interconnect board",
    };
    return t < sizeof k / sizeof k[0] && k[t] ? k[t] : nullptr;
}

inline const char* MemoryTypeName(uint8_t t) {
    switch (t) {
    case 0x01: return "Other";   case 0x03: return "DRAM";     case 0x04: return "EDRAM";
    case 0x05: return "VRAM";    case 0x06: return "SRAM";     case 0x07: return "RAM";
    case 0x08: return "ROM";     case 0x09: return "Flash";    case 0x0A: return "EEPROM";
    case 0x0B: return "FEPROM";  case 0x0C: return "EPROM";    case 0x0D: return "CDRAM";
    case 0x0E: return "3DRAM";   case 0x0F: return "SDRAM";    case 0x10: return "SGRAM";
    case 0x11: return "RDRAM";   case 0x12: return "DDR";      case 0x13: return "DDR2";
    case 0x14: return "DDR2 FB-DIMM"; case 0x18: return "DDR3"; case 0x19: return "FBD2";
    case 0x1A: return "DDR4";    case 0x1B: return "LPDDR";    case 0x1C: return "LPDDR2";
    case 0x1D: return "LPDDR3";  case 0x1E: return "LPDDR4";   case 0x1F: return "Logical non-volatile";
    case 0x20: return "HBM";     case 0x21: return "HBM2";     case 0x22: return "DDR5";
    case 0x23: return "LPDDR5";  case 0x24: return "HBM3";
    }
    return nullptr;
}

inline const char* FormFactorName(uint8_t f) {
    static const char* const k[] = {
        nullptr, "Other", "Unknown", "SIMM", "SIP", "Chip", "DIP", "ZIP", "Proprietary Card", "DIMM",
        "TSOP", "Row of chips", "RIMM", "SODIMM", "SRIMM", "FB-DIMM", "Die", "CAMM",
    };
    return f < sizeof k / sizeof k[0] && k[f] ? k[f] : nullptr;
}

inline const char* FieldName(Field f) {
    switch (f) {
    case Field::Reported: return "reported";
    case Field::Generic: return "placeholder";
    case Field::NotReported: return "not reported";
    case Field::NotApplicable: return "not applicable";
    }
    return "?";
}

}  // namespace kos::hwinfo::smbios
