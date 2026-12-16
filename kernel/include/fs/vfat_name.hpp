#ifndef KOS_FS_VFAT_NAME_HPP
#define KOS_FS_VFAT_NAME_HPP
#include <common/types.hpp>

namespace kos::fs::vfat {
using namespace kos::common;

inline constexpr unsigned MaxUnits = 255;
inline constexpr unsigned MaxNameBytes = 3 * MaxUnits;
inline constexpr unsigned MaxPathBytes = 1023;
inline constexpr unsigned SlotCount = 20;
inline constexpr unsigned UnitOffsets[] = {1,3,5,7,9,14,16,18,20,22,24,28,30};

inline uint8_t Checksum(const uint8_t* alias) {
    uint8_t sum = 0;
    for (unsigned i = 0; i < 11; ++i)
        sum = static_cast<uint8_t>((sum >> 1) + ((sum & 1) << 7) + alias[i]);
    return sum;
}

inline bool Allowed(uint32_t c) {
    switch (c) {
        case '"': case '*': case '/': case ':': case '<': case '>':
        case '?': case '\\': case '|': case 0x7f: case 0xfffe: case 0xffff: return false;
        default: return c >= 32;
    }
}

inline unsigned Utf8Size(uint32_t c) {
    return c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
}

inline bool ReadUtf8(const int8_t*& p, const int8_t* end, uint32_t& c) {
    if (p == end) return false;
    auto first = static_cast<uint8_t>(*p++);
    if (first < 0x80) { c = first; return true; }
    unsigned n = first >= 0xc2 && first <= 0xdf ? 2 :
                 first >= 0xe0 && first <= 0xef ? 3 :
                 first >= 0xf0 && first <= 0xf4 ? 4 : 0;
    if (!n || end - p < static_cast<int>(n - 1)) return false;
    c = first & (0x7fu >> n);
    for (unsigned i = 1; i < n; ++i) {
        auto b = static_cast<uint8_t>(*p++);
        if ((b & 0xc0) != 0x80) return false;
        c = (c << 6) | (b & 0x3f);
    }
    return Utf8Size(c) == n && c <= 0x10ffff && !(c >= 0xd800 && c <= 0xdfff);
}

inline uint32_t Fold(uint32_t c) {
    return ((c >= 'a' && c <= 'z') || (c >= 0xe0 && c <= 0xf6) ||
            (c >= 0xf8 && c <= 0xfe)) ? c - 32 : c == 0xff ? 0x178 : c;
}

inline bool Equal(const int8_t* name, const int8_t* part, unsigned len) {
    const auto* end = part + len;
    const auto* nameEnd = name;
    while (*nameEnd) ++nameEnd;
    while (part != end && name != nameEnd) {
        uint32_t a, b;
        if (!ReadUtf8(name, nameEnd, a) || !ReadUtf8(part, end, b) || Fold(a) != Fold(b)) return false;
    }
    return name == nameEnd && part == end;
}

inline bool ValidateComponent(const int8_t* p, unsigned len) {
    if (!len || len > MaxNameBytes || p[len-1] == ' ' || p[len-1] == '.') return false;
    const auto* end = p + len;
    unsigned units = 0;
    while (p != end) {
        uint32_t c;
        if (!ReadUtf8(p, end, c) || !Allowed(c)) return false;
        units += c > 0xffff ? 2 : 1;
        if (units > MaxUnits) return false;
    }
    return true;
}

inline bool Encode(const int8_t* name, unsigned len, uint16_t (&out)[MaxUnits], unsigned& n) {
    if (!ValidateComponent(name,len)) return false;
    const auto* end = name+len;
    n = 0;
    while (name != end) {
        uint32_t c;
        if (!ReadUtf8(name,end,c)) return false;
        if (c <= 0xffff) out[n++] = static_cast<uint16_t>(c);
        else {
            c -= 0x10000;
            out[n++] = 0xd800 | (c >> 10);
            out[n++] = 0xdc00 | (c & 0x3ff);
        }
    }
    return true;
}

inline bool Reserved(const int8_t* name, unsigned len) {
    unsigned base = 0;
    while (base < len && name[base] != '.') ++base;
    while (base && name[base-1] == ' ') --base;
    if (Equal("CON",name,base) || Equal("AUX",name,base) ||
        Equal("PRN",name,base) || Equal("NUL",name,base) ||
        Equal("CONIN$",name,base) || Equal("CONOUT$",name,base)) return true;
    if (base < 4 || !(Equal("COM",name,3) || Equal("LPT",name,3))) return false;
    if (base == 4) return name[3] >= '0' && name[3] <= '9';
    if (base != 5) return false;
    const auto* p = name+3;
    uint32_t c;
    return ReadUtf8(p,name+base,c) && (c == 0xb9 || c == 0xb2 || c == 0xb3);
}

inline bool AliasChar(uint32_t c) {
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return true;
    switch (c) {
        case '$': case '%': case 0x27: case '-': case '_': case '@': case '~':
        case 0x60: case '!': case '(': case ')': case '{': case '}':
        case '^': case '#': case '&': return true;
        default: return false;
    }
}

inline void FormatAlias(const uint8_t (&alias)[11], int8_t (&out)[13]) {
    unsigned k = 0;
    for (unsigned j = 0; j < 8 && alias[j] != ' '; ++j) out[k++] = static_cast<int8_t>(alias[j]);
    if (alias[8] != ' ') {
        out[k++] = '.';
        for (unsigned j = 8; j < 11 && alias[j] != ' '; ++j) out[k++] = static_cast<int8_t>(alias[j]);
    }
    out[k] = 0;
}

// taken() compares each candidate against both the long and short names in
// the same directory. Bound alias probing even if all candidates are occupied.
template<typename Taken>
bool MakeAlias(const int8_t* name, unsigned length, Taken taken, uint8_t (&alias)[11], bool& needsLfn) {
    if (!ValidateComponent(name,length) || Reserved(name,length)) return false;
    unsigned split = length;
    for (unsigned i = 1; i < length; ++i) if (name[i] == '.') split = i;
    const unsigned extLen = split == length ? 0 : length-split-1;
    needsLfn = true;
    for (auto& c:alias) c = ' ';
    if (split <= 8 && extLen <= 3) {
        bool simple = true;
        bool sameCase = true;
        for (unsigned j = 0; j < length; ++j) {
            if (j == split) continue;
            uint32_t c = static_cast<uint8_t>(name[j]);
            uint32_t folded = Fold(c);
            if (!AliasChar(folded)) { simple = false; break; }
            alias[j < split ? j : 8 + j - split - 1] = static_cast<uint8_t>(folded);
            if (folded != c) sameCase = false;
        }
        if (simple) {
            int8_t pretty[13]; FormatAlias(alias,pretty);
            if (!taken(pretty)) { needsLfn = !sameCase; return true; }
        }
    }
    uint8_t base[8], extension[3]{' ',' ',' '};
    auto collect = [](const int8_t* p, const int8_t* end, uint8_t* out, unsigned cap) {
        unsigned n = 0;
        while (p != end && n < cap) {
            uint32_t c;
            if (!ReadUtf8(p,end,c)) break;
            if (c == ' ' || c == '.') continue;
            c = Fold(c);
            out[n++] = AliasChar(c) ? static_cast<uint8_t>(c) : '_';
        }
        return n;
    };
    unsigned n = collect(name,name+split,base,sizeof(base));
    if (!n) base[n++] = '_';
    if (extLen) collect(name+split+1,name+length,extension,sizeof(extension));
    for (unsigned seq=1; seq<=9999; ++seq) {
        uint8_t reverse[4];
        unsigned d = 0;
        for (unsigned v=seq;v;v/=10) reverse[d++] = '0'+v%10;
        unsigned head = 7-d;
        if (head > n) head = n;
        for (unsigned j=0;j<8;++j) alias[j] = j<head ? base[j] : ' ';
        alias[head] = '~';
        for (unsigned j=0;j<d;++j) alias[head+1+j] = reverse[d-j-1];
        for (unsigned j=0;j<3;++j) alias[8+j] = extension[j];
        int8_t pretty[13]; FormatAlias(alias,pretty);
        if (!taken(pretty)) return true;
    }
    return false;
}

enum class NameAvailability { Free, Occupied, Unreadable };
enum class NamePlanStatus { Ready, Invalid, Exists, Unreadable, NoAlias };
struct NamePlan {
    uint8_t alias[11]{};
    bool needsLfn = false;
};

// Plan only; no slots or clusters are reserved. Keep the filesystem lock
// from this check through insertion when a caller publishes the entry.
template<typename Probe>
NamePlanStatus PlanNewName(const int8_t* name, unsigned length, Probe probe, NamePlan& out) {
    out = {};
    if (!name || !ValidateComponent(name,length) || Reserved(name,length)) return NamePlanStatus::Invalid;
    switch (probe(name,length)) {
        case NameAvailability::Occupied: return NamePlanStatus::Exists;
        case NameAvailability::Unreadable: return NamePlanStatus::Unreadable;
        case NameAvailability::Free: break;
    }
    NamePlan draft;
    bool failed = false;
    const auto taken = [&](const int8_t* pretty) {
        // The requested spelling was already checked against both names.
        if (Equal(pretty,name,length)) return false;
        unsigned n = 0;
        while (pretty[n]) ++n;
        const auto status = probe(pretty,n);
        // Stop MakeAlias on an I/O error but do not publish its result.
        if (status == NameAvailability::Unreadable) failed = true;
        return status == NameAvailability::Occupied;
    };
    const bool made = MakeAlias(name,length,taken,draft.alias,draft.needsLfn);
    if (failed) return NamePlanStatus::Unreadable;
    if (!made) return NamePlanStatus::NoAlias;
    out = draft;
    return NamePlanStatus::Ready;
}

// One streaming decoder per directory traversal. Reset on a gap or after the alias.
struct LongName {
    uint16_t units[SlotCount * 13];
    unsigned next = 0, total = 0;
    uint8_t checksum = 0;

    void Reset() { total = next = 0; }
    void Add(const uint8_t* e) {
        const unsigned ordinal = e[0] & 0x1f;
        const bool last = (e[0] & 0x40) != 0;
        if ((e[0] & 0xa0) || !ordinal || ordinal > SlotCount ||
            e[11] != 0x0f || e[12] || e[26] || e[27]) { Reset(); return; }
        if (last) { total = next = ordinal; checksum = e[13]; }
        if (!total || next != ordinal || checksum != e[13]) { Reset(); return; }
        for (unsigned j = 0; j < 13; ++j) {
            unsigned off = UnitOffsets[j];
            units[(ordinal - 1) * 13 + j] = e[off] | (uint16_t(e[off+1]) << 8);
        }
        --next;
    }
    bool Decode(const uint8_t* alias, int8_t (&out)[MaxNameBytes+1]) const {
        if (!total || next || (alias[11] & 0x08) || Checksum(alias) != checksum) return false;
        const unsigned slots = total * 13;
        unsigned n = 0;
        while (n < slots && units[n]) ++n;
        if (!n || n > MaxUnits || n <= slots-13) return false;
        for (unsigned i = n + 1; i < slots; ++i) if (units[i] != 0xffff) return false;
        if (units[n-1] == ' ' || units[n-1] == '.') return false;
        unsigned pos = 0;
        for (unsigned i = 0; i < n; ++i) {
            uint32_t c = units[i];
            if (c >= 0xd800 && c <= 0xdbff) {
                if (++i == n || units[i] < 0xdc00 || units[i] > 0xdfff) return false;
                c = 0x10000 + ((c - 0xd800) << 10) + (units[i] - 0xdc00);
            } else if (c >= 0xdc00 && c <= 0xdfff) return false;
            if (!Allowed(c)) return false;
            const auto bytes = Utf8Size(c);
            if (bytes == 1) out[pos++] = static_cast<int8_t>(c);
            else {
                out[pos++] = static_cast<int8_t>((0xffu << (8 - bytes)) | (c >> ((bytes - 1) * 6)));
                for (unsigned j = bytes - 1; j > 0; --j)
                    out[pos++] = static_cast<int8_t>(0x80 | ((c >> ((j - 1) * 6)) & 0x3f));
            }
        }
        out[pos] = 0;
        return true;
    }
};
}
#endif
