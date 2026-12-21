#pragma once
#include <common/types.hpp>

namespace kos::services::user_home {
using kos::common::uint32_t;
inline constexpr char Directory[] = "/home/users";
inline constexpr char Prefix[] = "/home/users/";
inline constexpr unsigned PathCapacity = 128;

inline char Fold(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}

inline bool IsDirectory(const char* path) {
    for (unsigned i = 0; i < sizeof(Directory); ++i)
        if (Fold(path[i]) != Directory[i]) return false;
    return true;
}

// The on-disk component is a canonical, unsigned decimal UID.
inline const char* UidTail(const char* text, uint32_t& result) {
    if (*text < '0' || *text > '9' || (*text == '0' && text[1] >= '0' && text[1] <= '9'))
        return nullptr;
    uint32_t value = 0;
    do {
        const auto digit = static_cast<uint32_t>(*text++ - '0');
        if (value > (0xffffffffu - digit) / 10u) return nullptr;
        value = value * 10u + digit;
    } while (*text >= '0' && *text <= '9');
    if (*text && *text != '/') return nullptr;
    result = value;
    return text;
}

inline const char* PathTail(const char* path, uint32_t& uid) {
    for (unsigned i = 0; i + 1 < sizeof(Prefix); ++i)
        if (Fold(path[i]) != Prefix[i]) return nullptr;
    return UidTail(path + sizeof(Prefix) - 1, uid);
}

inline bool Compose(char* out, unsigned cap, const char* a, const char* b, const char* c) {
    unsigned used = 0;
    const char* parts[] = {a, b, c};
    for (const char* part : parts)
        for (; *part; ++part) {
            if (used + 1 >= cap) return false;
            out[used++] = *part;
        }
    if (used >= cap) return false;
    out[used] = 0;
    return true;
}

inline bool IsShortcut(const char* path) {
    return path[0] == '~' && (!path[1] || path[1] == '/');
}

inline bool ExpandShortcut(const char* shortcut, uint32_t uid, char* out, unsigned cap) {
    if (!IsShortcut(shortcut)) return false;
    char digits[11]{};
    unsigned at = sizeof(digits) - 1;
    do {
        digits[--at] = static_cast<char>('0' + uid % 10u);
        uid /= 10u;
    } while (uid);
    return Compose(out, cap, Prefix, digits + at, shortcut + 1);
}

inline bool Abbreviate(const char* path, uint32_t actor, char* out, unsigned cap) {
    uint32_t uid = 0;
    const char* tail = PathTail(path, uid);
    return tail && uid == actor && Compose(out, cap, "~", tail, "");
}
}
