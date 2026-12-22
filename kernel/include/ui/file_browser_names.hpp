#ifndef KOS_UI_FILE_BROWSER_NAMES_HPP
#define KOS_UI_FILE_BROWSER_NAMES_HPP

#include <fs/vfat_name.hpp>

namespace kos::ui::file_browser_names {
namespace vfat = kos::fs::vfat;
using namespace kos::common;

inline unsigned Length(const char* s) {
    unsigned n = 0;
    while (s[n]) ++n;
    return n;
}

inline bool Equal(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

inline bool Join(const char* dir, const char* leaf, char* out, unsigned capacity) {
    const unsigned dn = Length(dir), ln = Length(leaf);
    const unsigned slash = dn && dir[dn - 1] != '/' ? 1u : 0u;
    if (!dn || !ln || dn + slash + ln >= capacity) return false;
    unsigned n = 0;
    for (; n < dn; ++n) out[n] = dir[n];
    if (slash) out[n++] = '/';
    for (unsigned i = 0; i <= ln; ++i) out[n + i] = leaf[i];
    return true;
}

// "/bin/NAME.elf" (any case) to the command NAME in lower case: what to
// type in a terminal to run it. Ring 0 ELFs are never loaded from the File
// Browser; the caller still checks that NAME is a program KOs bundles.
inline bool BinCommand(const char* dir, const char* leaf, char* out, unsigned capacity) {
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
    const char bin[] = "/bin";
    unsigned d = 0;
    for (; bin[d]; ++d) if (lower(dir[d]) != bin[d]) return false;
    if (dir[d] && !(dir[d] == '/' && !dir[d + 1])) return false;
    const unsigned n = Length(leaf);
    if (n < 5 || n - 4 >= capacity) return false;
    const char ext[] = ".elf";
    for (unsigned i = 0; i < 4; ++i) if (lower(leaf[n - 4 + i]) != ext[i]) return false;
    for (unsigned i = 0; i < n - 4; ++i) {
        const char c = lower(leaf[i]);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
        out[i] = c;
    }
    out[n - 4] = 0;
    return true;
}

inline unsigned Escape(uint32_t cp, char* out) {
    const char hex[] = "0123456789ABCDEF";
    char reverse[6];
    unsigned n = 0;
    do { reverse[n++] = hex[cp & 15u]; cp >>= 4; } while (cp);
    out[0] = '\\'; out[1] = 'u'; out[2] = '{';
    for (unsigned i = 0; i < n; ++i) out[3+i] = reverse[n-1-i];
    out[3+n] = '}';
    return 4+n;
}

inline uint32_t Next(const int8_t*& p, const int8_t* end) {
    const auto* start = p;
    uint32_t cp = 0;
    if (vfat::ReadUtf8(p, end, cp)) return cp;
    p = start + 1;
    return 0xfffd;
}

inline unsigned EscapeName(const char* name, char* out, unsigned cap) {
    const auto* p = reinterpret_cast<const int8_t*>(name);
    const auto* end = p + Length(name);
    unsigned used = 0;
    while (p != end) {
        const auto cp = Next(p, end);
        char token[10];
        const unsigned n = cp >= 32 && cp <= 126 && cp != '\\'
            ? (token[0] = static_cast<char>(cp), 1u) : Escape(cp, token);
        if (used + n >= cap) break;
        for (unsigned i = 0; i < n; ++i) out[used++] = token[i];
    }
    out[used] = 0;
    return used;
}

inline int Hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

inline bool DecodeName(const char* input, char (&out)[vfat::MaxNameBytes + 1]) {
    const char* p = input;
    unsigned n = 0;
    while (*p) {
        uint32_t cp = static_cast<uint8_t>(*p++);
        if (cp == '\\') {
            if (*p != 'u' || p[1] != '{') return false;
            p += 2;
            unsigned digits = 0;
            cp = 0;
            while (Hex(*p) >= 0) {
                if (++digits > 6) return false;
                cp = (cp << 4) | static_cast<unsigned>(Hex(*p++));
            }
            if (*p != '}' || !digits) return false;
            ++p;
        } else if (cp >= 0x80) {
            return false; // keyboard input is ASCII; non-ASCII uses \u{HEX}
        }
        if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff) || !vfat::Allowed(cp)) return false;
        const unsigned width = vfat::Utf8Size(cp);
        if (n + width > vfat::MaxNameBytes) return false;
        const unsigned prefix[] = {0, 0, 0xc0, 0xe0, 0xf0};
        out[n++] = static_cast<char>(prefix[width] | (cp >> (6u * (width - 1u))));
        for (unsigned i = width - 1; i > 0; --i)
            out[n++] = static_cast<char>(0x80 | ((cp >> (6u * (i - 1u))) & 63u));
    }
    out[n] = 0;
    const auto* name = reinterpret_cast<const int8_t*>(out);
    return vfat::ValidateComponent(name, n) && !vfat::Reserved(name, n);
}

// Latin characters supported by the Explorer's small bitmap renderer.
struct Accent { char base; uint8_t mark; };
inline Accent LatinAccent(uint32_t cp) {
    switch (cp) {
        case 0x00c1: return {'A',1}; case 0x00e1: return {'a',1};
        case 0x00c9: return {'E',1}; case 0x00e9: return {'e',1};
        case 0x00cd: return {'I',1}; case 0x00ed: return {'i',1};
        case 0x00d3: return {'O',1}; case 0x00f3: return {'o',1};
        case 0x00da: return {'U',1}; case 0x00fa: return {'u',1};
        case 0x00d1: return {'N',2}; case 0x00f1: return {'n',2};
        case 0x00dc: return {'U',3}; case 0x00fc: return {'u',3};
        default: return {0,0};
    }
}

inline unsigned CellWidth(uint32_t cp) {
    if ((cp >= 32 && cp <= 126) || LatinAccent(cp).base) return 1;
    char fallback[10];
    return Escape(cp, fallback);
}

template<class Draw>
inline void DrawLabel(const char* label, unsigned width, Draw draw) {
    const auto* begin = reinterpret_cast<const int8_t*>(label);
    const auto* end = begin + Length(label);
    unsigned cells = 0;
    auto* p = begin;
    while (p != end && cells <= width) cells += CellWidth(Next(p, end));
    const bool cut = cells > width;
    const unsigned dots = cut ? (width < 3 ? width : 3) : 0;
    const unsigned limit = width - dots;
    unsigned col = 0;
    for (p = begin; p != end && col < limit;) {
        const auto cp = Next(p, end);
        const auto w = CellWidth(cp);
        if (w > limit - col) break; // never split a codepoint or an escape
        if (w == 1) draw(col++, cp);
        else {
            char fallback[10];
            Escape(cp, fallback);
            for (unsigned i=0; i<w; ++i) draw(col++, fallback[i]);
        }
    }
    for (unsigned i=0; i<dots; ++i) draw(col++, '.');
}
} // namespace kos::ui::file_browser_names
#endif
