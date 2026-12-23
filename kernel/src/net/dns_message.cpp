// Reading DNS responses. See include/net/dns_message.hpp.
#include <net/dns_message.hpp>

namespace kos { namespace net { namespace dns {

namespace {

uint16_t rd16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
uint32_t rd32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

// Past the name at pos (pointers end it), or 0 if malformed
uint32_t skip_name(const uint8_t* m, uint32_t len, uint32_t pos) {
    for (uint32_t labels = 0; pos < len && labels < 128; ++labels) {
        const uint8_t n = m[pos];
        if (n == 0) return pos + 1;
        if ((n & 0xC0) == 0xC0) return pos + 2 <= len ? pos + 2 : 0;
        if (n & 0xC0) return 0;                     // 0x40, 0x80: not in use
        pos += 1u + n;
    }
    return 0;
}

char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

void put(char* out, uint32_t size, uint32_t& k, char c, bool& cut) {
    if (k + 1 < size) out[k++] = c;
    else cut = true;
}

// Cut text ends with '+'
void finish(char* out, uint32_t size, uint32_t k, bool cut) {
    if (!size) return;
    if (cut && size >= 2) { if (k >= size - 1) k = size - 2; out[k++] = '+'; }
    out[k < size ? k : size - 1] = 0;
}

bool fits(const Record& r, uint32_t len, uint32_t need) {
    return r.data <= len && r.length <= len - r.data && r.length >= need;
}

}  // namespace

bool ReadHeader(const uint8_t* m, uint32_t len, uint16_t id, Header& out) {
    if (!m || len < 12 || rd16(m) != id) return false;
    out.id = id;
    out.flags = rd16(m + 2);
    if (!(out.flags & 0x8000)) return false;        // not a response
    out.rcode = out.flags & 0x000F;
    out.truncated = (out.flags & 0x0200) != 0;
    out.questions = rd16(m + 4);
    out.answers = rd16(m + 6);
    out.authority = rd16(m + 8);
    out.additional = rd16(m + 10);
    uint32_t pos = 12;
    for (uint16_t i = 0; i < out.questions; ++i) {
        pos = skip_name(m, len, pos);
        if (!pos || pos + 4 > len) return false;
        pos += 4;
    }
    return true;
}

bool ForEach(const uint8_t* m, uint32_t len, RecordFn fn, void* ctx) {
    if (!m || len < 12 || !fn) return false;
    const uint16_t qd = rd16(m + 4);
    const uint16_t counts[3] = { rd16(m + 6), rd16(m + 8), rd16(m + 10) };
    uint32_t pos = 12;
    for (uint16_t i = 0; i < qd; ++i) {
        pos = skip_name(m, len, pos);
        if (!pos || pos + 4 > len) return false;
        pos += 4;
    }
    for (uint32_t s = 0; s < 3; ++s) {
        for (uint16_t i = 0; i < counts[s]; ++i) {
            Record r;
            r.section = (Section)s;
            r.owner = pos;
            pos = skip_name(m, len, pos);
            if (!pos || pos + 10 > len) return false;
            r.type = rd16(m + pos);
            r.cls = rd16(m + pos + 2);
            r.ttl = rd32(m + pos + 4);
            r.length = rd16(m + pos + 8);
            r.data = pos + 10;
            if (r.length > len - r.data) return false;
            pos = r.data + r.length;
            if (r.cls == 1 && !fn(r, ctx)) return true;
        }
    }
    return true;
}

bool ReadName(const uint8_t* m, uint32_t len, uint32_t pos, char* out, uint32_t size) {
    if (!m || !out || !size) return false;
    uint32_t k = 0, jumps = 0, total = 0;
    bool cut = false;
    uint32_t lowest = pos;                          // pointers must go backwards
    for (;;) {
        if (pos >= len) return false;
        const uint8_t n = m[pos];
        if (n == 0) break;
        if ((n & 0xC0) == 0xC0) {
            if (pos + 2 > len || ++jumps > 32) return false;
            const uint32_t to = ((uint32_t)(n & 0x3F) << 8) | m[pos + 1];
            if (to >= lowest) return false;
            lowest = pos = to;
            continue;
        }
        if (n & 0xC0) return false;
        if (pos + 1u + n > len) return false;
        total += n + 1u;
        if (total > 255) return false;
        if (k) put(out, size, k, '.', cut);
        for (uint32_t i = 0; i < n; ++i) {
            char c = (char)m[pos + 1 + i];
            if (c < 33 || c > 126) c = '?';         // shown, not trusted
            put(out, size, k, c, cut);
        }
        pos += 1u + n;
    }
    finish(out, size, k, cut);
    return true;
}

bool ReadA(const uint8_t* m, uint32_t len, const Record& r, uint32_t& ip) {
    if (r.type != kTypeA || r.length != 4 || !fits(r, len, 4)) return false;
    ip = rd32(m + r.data);
    return true;
}

bool ReadTarget(const uint8_t* m, uint32_t len, const Record& r, char* out, uint32_t size) {
    if (!fits(r, len, 1)) return false;
    if (skip_name(m, r.data + r.length, r.data) != r.data + r.length) return false;
    return ReadName(m, len, r.data, out, size);
}

bool ReadMx(const uint8_t* m, uint32_t len, const Record& r, uint16_t& preference, char* out, uint32_t size) {
    if (r.type != kTypeMx || !fits(r, len, 3)) return false;
    preference = rd16(m + r.data);
    if (skip_name(m, r.data + r.length, r.data + 2) != r.data + r.length) return false;
    return ReadName(m, len, r.data + 2, out, size);
}

bool ReadSoa(const uint8_t* m, uint32_t len, const Record& r, Soa& out) {
    if (r.type != kTypeSoa || !fits(r, len, 22)) return false;
    const uint32_t end = r.data + r.length;
    out.primary = r.data;
    out.contact = skip_name(m, end, out.primary);
    if (!out.contact) return false;
    const uint32_t numbers = skip_name(m, end, out.contact);
    if (!numbers || numbers + 20 != end) return false;
    out.serial = rd32(m + numbers);
    out.refresh = rd32(m + numbers + 4);
    out.retry = rd32(m + numbers + 8);
    out.expire = rd32(m + numbers + 12);
    out.minimum = rd32(m + numbers + 16);
    return true;
}

bool ContactEmail(const uint8_t* m, uint32_t len, uint32_t contact, char* out, uint32_t size) {
    char name[256];
    if (!ReadName(m, len, contact, name, sizeof name)) return false;
    // The first label is the user part; "\." inside it is a dot
    uint32_t k = 0;
    bool cut = false, at = false;
    for (uint32_t i = 0; name[i]; ++i) {
        if (!at && name[i] == '\\' && name[i + 1] == '.') { put(out, size, k, '.', cut); ++i; continue; }
        if (!at && name[i] == '.') { put(out, size, k, '@', cut); at = true; continue; }
        put(out, size, k, name[i], cut);
    }
    finish(out, size, k, cut);
    return true;
}

bool AppendTxt(const uint8_t* m, uint32_t len, const Record& r, char* out, uint32_t size, uint32_t* used) {
    if (r.type != kTypeTxt || !fits(r, len, 1) || !out || !size || !used) return false;
    uint32_t k = *used < size ? *used : size - 1;
    bool cut = false;
    if (k) put(out, size, k, '\n', cut);
    const uint32_t end = r.data + r.length;
    for (uint32_t pos = r.data; pos < end;) {
        const uint32_t n = m[pos++];
        if (n > end - pos) return false;
        for (uint32_t i = 0; i < n; ++i) {
            char c = (char)m[pos + i];
            if (c < 32 || c > 126) c = '?';
            put(out, size, k, c, cut);
        }
        pos += n;
    }
    out[k] = 0;
    *used = k;
    return true;
}

bool ReadCaa(const uint8_t* m, uint32_t len, const Record& r, uint8_t& flags, char* tag, uint32_t tag_size,
             char* value, uint32_t value_size) {
    if (r.type != kTypeCaa || !fits(r, len, 2) || !tag_size || !value_size) return false;
    flags = m[r.data];
    const uint32_t n = m[r.data + 1];
    if (n == 0 || n > 15 || 2 + n > r.length) return false;
    uint32_t k = 0;
    bool cut = false;
    for (uint32_t i = 0; i < n; ++i) {
        const char c = (char)m[r.data + 2 + i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!ok) return false;
        put(tag, tag_size, k, lower(c), cut);
    }
    finish(tag, tag_size, k, cut);
    k = 0;
    cut = false;
    for (uint32_t i = 2 + n; i < r.length; ++i) {
        char c = (char)m[r.data + i];
        if (c < 32 || c > 126) c = '?';
        put(value, value_size, k, c, cut);
    }
    finish(value, value_size, k, cut);
    return true;
}

void ReverseName(uint32_t ip, char* out) {
    uint32_t k = 0;
    for (int shift = 0; shift <= 24; shift += 8) {
        uint32_t v = (ip >> shift) & 0xFF;
        char t[3];
        int n = 0;
        do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (n) out[k++] = t[--n];
        out[k++] = '.';
    }
    const char* s = "in-addr.arpa";
    while (*s) out[k++] = *s++;
    out[k] = 0;
}

bool SameName(const char* a, const char* b) {
    if (!a || !b) return false;
    for (; *a && *b; ++a, ++b)
        if (lower(*a) != lower(*b)) return false;
    if (*a == '.' && !a[1]) ++a;
    if (*b == '.' && !b[1]) ++b;
    return !*a && !*b;
}

}}}
