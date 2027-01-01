// Read-only web content roots (#617, kernel/docs/webserver-static.md).
//
// The web server role opens a content root once (KOS_SC_OPEN_WEB_ROOT) and
// then files relative to that handle (KOS_SC_OPEN_WEB_FILE). These rules
// decide, without touching the disk, which roots and names are acceptable;
// user_file_io.cpp applies them while it walks the directories itself, one
// component at a time, under the filesystem lock. Pure functions: built on
// the host by tools/tests/web_root_policy_test.cpp.
#pragma once
#include <common/types.hpp>
#include <fs/vfat_name.hpp>

namespace kos::lib::web_root {
using kos::common::uint8_t;
using kos::common::uint32_t;

constexpr uint32_t MaxDepth = 16;          // components below the root
// FAT attributes a served entry may not have: hidden, system, volume label.
constexpr uint8_t RefusedAttributes = 0x02 | 0x04 | 0x08;
constexpr uint8_t DirectoryAttribute = 0x10;

inline uint8_t Lower(uint8_t c) { return (c >= 'A' && c <= 'Z') ? uint8_t(c - 'A' + 'a') : c; }

// One name below a root, as a request may give it: a valid long name
// (UTF-8, VFAT characters), no leading dot (".", "..", hidden files), no
// trailing dot or space (FAT would drop them, making two spellings of one
// name), no 8.3 alias ("~" and a digit), no '%' (a second decoding), no
// device name.
inline bool ComponentOk(const char* part, uint32_t len) {
    if (!part || !len || part[0] == '.') return false;
    if (!kos::fs::vfat::ValidateComponent(part, len) || kos::fs::vfat::Reserved(part, len)) return false;
    for (uint32_t i = 0; i < len; ++i) {
        if (part[i] == '%') return false;
        if (part[i] == '~' && i + 1 < len && part[i + 1] >= '0' && part[i + 1] <= '9') return false;
    }
    return true;
}

// The types served: .html, .htm and .css (the real name's extension, case
// ignored). Everything else, code included, is never opened.
inline bool LeafTypeOk(const char* name, uint32_t len) {
    uint32_t dot = len;
    for (uint32_t i = 0; i < len; ++i) if (name[i] == '.') dot = i;
    if (dot == len || dot == 0) return false;
    const uint32_t n = len - dot - 1;
    char ext[4] = {};
    if (n < 3 || n > 4) return false;
    for (uint32_t i = 0; i < n; ++i) ext[i] = char(Lower(uint8_t(name[dot + 1 + i])));
    const auto is = [&](const char* want) {
        for (uint32_t i = 0; i < 4; ++i) if (ext[i] != want[i]) return false;
        return true;
    };
    return is("html") || is("htm\0") || is("css\0");
}

// A relative path below a root: "a/b/c.html". No leading or trailing '/',
// no empty component, every component acceptable, at most MaxDepth deep,
// and the leaf of a served type.
inline bool RelativeOk(const char* rel, uint32_t len) {
    if (!rel || !len || rel[0] == '/' || rel[len - 1] == '/') return false;
    uint32_t depth = 0, start = 0, leaf = 0;
    for (uint32_t i = 0; i <= len; ++i) {
        if (i < len && rel[i] == 0) return false;
        if (i == len || rel[i] == '/') {
            if (!ComponentOk(rel + start, i - start) || ++depth > MaxDepth) return false;
            leaf = start;
            start = i + 1;
        }
    }
    return LeafTypeOk(rel + leaf, len - leaf);
}

// Where a root may be, for a user: a folder strictly inside the user's own
// home, /home/users/<uid>/<dir>[/...], or inside /srv, /srv/<dir>[/...].
// Never /, the system, another user's home, the home itself or anything
// hidden. `path` is absolute and already normalized: single '/', no "."
// or ".." (the caller checks that the request was written that way).
inline bool RootAllowed(const char* path, uint32_t uid) {
    if (!path || path[0] != '/' || uid == 0xFFFFFFFFu) return false;
    // split into components
    const char* comp[MaxDepth + 4];
    uint32_t clen[MaxDepth + 4];
    uint32_t count = 0;
    for (const char* p = path; *p;) {
        if (*p == '/') {
            if (p[1] == '/' || p[1] == 0) return false;     // "//" or a trailing '/'
            ++p;
            continue;
        }
        const char* start = p;
        while (*p && *p != '/') ++p;
        if (count == MaxDepth + 4) return false;
        comp[count] = start;
        clen[count] = uint32_t(p - start);
        if (!ComponentOk(start, clen[count])) return false;
        ++count;
    }
    const auto is = [&](uint32_t i, const char* lit) {
        uint32_t n = 0;
        while (lit[n]) ++n;
        return clen[i] == n && kos::fs::vfat::Equal(lit, comp[i], clen[i]);
    };
    if (count >= 2 && is(0, "srv")) return true;
    if (count < 4 || !is(0, "home") || !is(1, "users")) return false;
    // the owner's number, written canonically (no sign, no leading zero)
    uint32_t value = 0;
    if (clen[2] == 0 || clen[2] > 10 || (clen[2] > 1 && comp[2][0] == '0')) return false;
    for (uint32_t i = 0; i < clen[2]; ++i) {
        const char c = comp[2][i];
        if (c < '0' || c > '9') return false;
        const uint32_t next = value * 10u + uint32_t(c - '0');
        if (next / 10u != value) return false;
        value = next;
    }
    return value == uid;
}

// A directory entry as the walk sees it, and whether it is the one a
// component names. Entries with a long name match only that name, byte for
// byte: no 8.3 alias and no other letter case reaches them. An entry that
// has only an 8.3 name matches it with case ignored (that is its only
// name). `loose` says whether FAT's own resolver would take the entry for
// this component (long or 8.3 name, case ignored): the walk requires
// exactly one loose match, and that it be the exact one, so the file later
// read by path is the entry checked here.
struct Entry {
    const char* name;           // long name, or the 8.3 name when there is none
    const char* short_name;
    bool has_long_name;
};

inline bool LooseMatch(const Entry& e, const char* part, uint32_t len) {
    return kos::fs::vfat::Equal(e.short_name, part, len) ||
           (e.has_long_name && kos::fs::vfat::Equal(e.name, part, len));
}

inline bool ExactMatch(const Entry& e, const char* part, uint32_t len) {
    if (!e.has_long_name) return kos::fs::vfat::Equal(e.short_name, part, len);
    uint32_t i = 0;
    for (; i < len; ++i) if (e.name[i] != part[i] || !e.name[i]) return false;
    return e.name[i] == 0;
}

// What the entry named by one component must be: not hidden, system or a
// volume label; a directory when more components follow or a root is
// wanted, a regular file at the leaf of a file.
inline bool EntryUsable(uint8_t attr, bool want_directory) {
    if (attr & RefusedAttributes) return false;
    return ((attr & DirectoryAttribute) != 0) == want_directory;
}

}  // namespace kos::lib::web_root
