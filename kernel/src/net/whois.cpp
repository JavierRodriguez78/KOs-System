// Reading WHOIS answers for ipinfo. See include/net/whois.hpp.
#include <net/whois.hpp>

namespace kos { namespace net { namespace whois {

namespace {

char lower(char c) { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; }

bool same(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b) if (lower(*a) != lower(*b)) return false;
    return !*a && !*b;
}

uint32_t length(const char* s) { uint32_t n = 0; while (s[n]) ++n; return n; }

void copy(char* out, uint32_t size, const char* s) {
    uint32_t k = 0;
    while (s && s[k] && k + 1 < size) { out[k] = s[k]; ++k; }
    out[k] = 0;
}

void append(char* out, uint32_t size, const char* s) {
    uint32_t k = length(out);
    while (*s && k + 1 < size) out[k++] = *s++;
    out[k] = 0;
}

// The value of line [at, end) when its key is `key`; nullptr otherwise
const char* value_of(const char* at, const char* end, const char* key) {
    while (at < end && (*at == ' ' || *at == '\t')) ++at;
    for (; *key; ++key, ++at)
        if (at >= end || lower(*at) != lower(*key)) return nullptr;
    while (at < end && *at == ' ') ++at;            // "Registrar Name  :" (some ccTLDs)
    if (at >= end || *at != ':') return nullptr;
    ++at;
    while (at < end && (*at == ' ' || *at == '\t')) ++at;
    return at;
}

// U+00C0..U+00FF as plain letters ("Núcleo" is shown as "Nucleo")
const char kLatin1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";

// One character of [from, end) as ASCII: UTF-8 (one sequence) or a Latin-1
// byte. Returns how many bytes it took.
uint32_t ascii(const char* from, const char* end, char& out) {
    const unsigned c = (unsigned char)from[0];
    if (c < 0x80) { out = (c >= 32 && c <= 126) ? char(c) : '?'; return 1; }
    uint32_t extra = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 0;
    for (uint32_t i = 1; i <= extra; ++i)
        if (from + i >= end || ((unsigned char)from[i] & 0xC0) != 0x80) extra = 0;
    if (!extra) { out = c >= 0xC0 ? kLatin1[c - 0xC0] : '?'; return 1; }   // Latin-1
    const unsigned point = extra == 1 ? ((c & 0x1F) << 6) | ((unsigned char)from[1] & 0x3F) : 0;
    out = point >= 0xC0 && point <= 0xFF ? kLatin1[point - 0xC0] : '?';
    return 1 + extra;
}

// Copies [from, end) without the line end; false when empty
bool take(const char* from, const char* end, char* out, uint32_t size) {
    uint32_t k = 0;
    while (from < end && *from != '\r' && *from != '\n' && k + 1 < size)
        from += ascii(from, end, out[k++]);
    while (k && (out[k - 1] == ' ' || out[k - 1] == '\t')) --k;
    out[k] = 0;
    return k != 0;
}

// The line holding [at...] ends at the returned position
const char* line_end(const char* at, const char* end) {
    while (at < end && *at != '\n') ++at;
    return at;
}

bool contains(const char* text, uint32_t len, const char* word) {
    const uint32_t n = length(word);
    for (uint32_t i = 0; i + n <= len; ++i) {
        uint32_t k = 0;
        while (k < n && lower(text[i + k]) == word[k]) ++k;
        if (k == n) return true;
    }
    return false;
}

// "2008-02-13T19:19:40Z" is shown as "2008-02-13", and so is LACNIC's "20080213"
void short_date(char* value) {
    if (length(value) > 10 && value[4] == '-' && value[7] == '-' && (value[10] == 'T' || value[10] == ' '))
        value[10] = 0;
    if (length(value) == 8) {
        char digits[8];
        for (uint32_t i = 0; i < 8; ++i) {
            if (value[i] < '0' || value[i] > '9') return;
            digits[i] = value[i];
        }
        uint32_t k = 0;
        for (uint32_t i = 0; i < 8; ++i) {
            if (i == 4 || i == 6) value[k++] = '-';
            value[k++] = digits[i];
        }
        value[k] = 0;
    }
}

// "clientTransferProhibited https://icann.org/epp#..." is shown as its first word
void first_word(char* value) {
    for (uint32_t i = 0; value[i]; ++i)
        if (value[i] == ' ') { value[i] = 0; return; }
}

bool host_name(const char* s) {
    uint32_t n = 0, dots = 0;
    for (; s[n]; ++n) {
        const char c = s[n];
        if (c == '.') { if (!n || s[n - 1] == '.') return false; ++dots; continue; }
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'))
            return false;
    }
    return n && n < 96 && dots && s[n - 1] != '.';
}

// The host of "whois://whois.ripe.net:43", "whois.ripe.net" or
// "whois.ripe.net:43"; false for another scheme (rwhois://, http://)
bool referral_host(const char* value, char* host, uint32_t size) {
    const char* p = value;
    if (contains(value, length(value), "://")) {
        const char scheme[] = "whois://";
        for (uint32_t i = 0; scheme[i]; ++i)
            if (lower(p[i]) != scheme[i]) return false;
        p += sizeof scheme - 1;
    }
    char name[96];
    uint32_t k = 0;
    while (p[k] && p[k] != ':' && p[k] != '/' && k + 1 < sizeof name) { name[k] = lower(p[k]); ++k; }
    name[k] = 0;
    if (!host_name(name)) return false;
    copy(host, size, name);
    return true;
}

template <uint32_t N>
bool find(const char* text, uint32_t len, const char* const (&keys)[N], char* out, uint32_t size) {
    return Find(text, len, keys, N, out, size);
}

// Fills `field` from the first of `keys` found, when it is still empty
template <uint32_t N>
bool fill(const char* text, uint32_t len, const char* const (&keys)[N], char (&field)[KOS_IPINFO_FIELD]) {
    return !field[0] && find(text, len, keys, field, sizeof field);
}

}  // namespace

bool Find(const char* text, uint32_t len, const char* const* keys, uint32_t key_count,
          char* out, uint32_t size) {
    if (!text || !out || !size) return false;
    const char* end = text + len;
    // A value hidden for privacy ("REDACTED FOR PRIVACY") only when no key
    // has a real one
    const char* hidden = nullptr;
    const char* hidden_end = nullptr;
    for (uint32_t k = 0; k < key_count; ++k) {
        for (const char* at = text; at < end;) {
            const char* stop = line_end(at, end);
            const char* value = value_of(at, stop, keys[k]);
            if (value && take(value, stop, out, size)) {
                if (!contains(out, length(out), "redacted")) return true;
                if (!hidden) { hidden = value; hidden_end = stop; }
            }
            at = stop < end ? stop + 1 : end;
        }
    }
    if (hidden) return take(hidden, hidden_end, out, size);
    out[0] = 0;
    return false;
}

bool Referral(const char* text, uint32_t len, bool domain, char* host, uint32_t size) {
    static const char* const kDomain[] = {"Registrar WHOIS Server", "refer", "whois"};
    static const char* const kNetwork[] = {"ReferralServer", "refer", "whois"};
    const char* const* keys = domain ? kDomain : kNetwork;
    char value[128];
    const char* end = text + len;
    for (uint32_t k = 0; k < 3; ++k)
        for (const char* at = text; at < end;) {
            const char* stop = line_end(at, end);
            const char* v = value_of(at, stop, keys[k]);
            if (v && take(v, stop, value, sizeof value) && referral_host(value, host, size)) return true;
            at = stop < end ? stop + 1 : end;
        }
    return false;
}

bool NotFound(const char* text, uint32_t len) {
    static const char* const kPhrases[] = {
        "no match for", "no match!!", "not found", "no entries found", "no data found",
        "no object found", "no matching record", "status: free", "status: available",
    };
    for (const char* phrase : kPhrases)
        if (contains(text, len, phrase)) return true;
    return false;
}

void ReadDomain(const char* text, uint32_t len, kos_ipinfo_whois_t& w) {
    static const char* const kHolder[] = {"Registrant Organization", "Registrant Organisation",
                                          "Registrant Name", "Registrant", "holder"};
    static const char* const kRegistrar[] = {"Registrar", "Sponsoring Registrar", "registrar"};
    static const char* const kCountry[] = {"Registrant Country", "Registrant Country/Economy"};
    static const char* const kCreated[] = {"Creation Date", "Created On", "Registered On",
                                           "Registration Time", "Domain Registration Date", "created"};
    static const char* const kUpdated[] = {"Updated Date", "Last Updated On", "Last Modified",
                                           "last-modified", "changed"};
    static const char* const kExpires[] = {"Registry Expiry Date", "Registrar Registration Expiration Date",
                                           "Expiration Date", "Expiry Date", "Expires On", "paid-till"};
    static const char* const kStatus[] = {"Domain Status", "Status", "state"};
    static const char* const kAbuse[] = {"Registrar Abuse Contact Email"};
    fill(text, len, kHolder, w.holder);
    fill(text, len, kRegistrar, w.registrar);
    fill(text, len, kCountry, w.country);
    if (fill(text, len, kCreated, w.created)) short_date(w.created);
    if (fill(text, len, kUpdated, w.updated)) short_date(w.updated);
    if (fill(text, len, kExpires, w.expires)) short_date(w.expires);
    if (fill(text, len, kStatus, w.status)) first_word(w.status);
    fill(text, len, kAbuse, w.abuse);
}

void ReadNetwork(const char* text, uint32_t len, kos_ipinfo_whois_t& w) {
    static const char* const kName[] = {"NetName", "netname"};
    static const char* const kHolder[] = {"OrgName", "org-name", "owner", "Organization", "descr"};
    static const char* const kRange[] = {"NetRange", "inetnum", "CIDR"};
    static const char* const kCountry[] = {"Country", "country"};
    static const char* const kCreated[] = {"RegDate", "created"};
    static const char* const kUpdated[] = {"Updated", "last-modified", "changed"};
    static const char* const kStatus[] = {"NetType", "status"};
    static const char* const kAbuse[] = {"OrgAbuseEmail", "abuse-mailbox"};
    fill(text, len, kName, w.name);
    fill(text, len, kHolder, w.holder);
    fill(text, len, kRange, w.range);
    fill(text, len, kCountry, w.country);
    if (fill(text, len, kCreated, w.created)) short_date(w.created);
    if (fill(text, len, kUpdated, w.updated)) short_date(w.updated);
    fill(text, len, kStatus, w.status);
    if (fill(text, len, kAbuse, w.abuse)) return;
    if (w.abuse[0]) return;
    // RIPE-like servers: "% Abuse contact for '8.8.8.0 - 8.8.8.255' is 'abuse@example.net'"
    const char* end = text + len;
    for (const char* at = text; at < end;) {
        const char* stop = line_end(at, end);
        if (contains(at, uint32_t(stop - at), "abuse contact for")) {
            const char* close = stop;
            while (close > at && *close != '\'') --close;
            const char* open = close > at ? close - 1 : at;
            while (open > at && *open != '\'') --open;
            if (*open == '\'' && close > open + 1) {
                take(open + 1, close, w.abuse, sizeof w.abuse);
                return;
            }
        }
        at = stop < end ? stop + 1 : end;
    }
}

const char* RegistryServer(const char* registry) {
    if (!registry) return nullptr;
    if (same(registry, "arin")) return "whois.arin.net";
    if (same(registry, "ripencc") || same(registry, "ripe")) return "whois.ripe.net";
    if (same(registry, "apnic")) return "whois.apnic.net";
    if (same(registry, "lacnic")) return "whois.lacnic.net";
    if (same(registry, "afrinic")) return "whois.afrinic.net";
    return nullptr;
}

void NetworkQuery(const char* server, uint32_t ip, char* out, uint32_t size) {
    char address[16];
    uint32_t k = 0;
    for (int shift = 24; shift >= 0; shift -= 8) {
        const uint32_t v = (ip >> shift) & 255u;
        if (v >= 100) address[k++] = char('0' + v / 100u);
        if (v >= 10) address[k++] = char('0' + (v / 10u) % 10u);
        address[k++] = char('0' + v % 10u);
        if (shift) address[k++] = '.';
    }
    address[k] = 0;
    out[0] = 0;
    if (same(server, "whois.arin.net")) append(out, size, "n + ");
    else if (same(server, "whois.ripe.net") || same(server, "whois.apnic.net") || same(server, "whois.afrinic.net"))
        append(out, size, "-r ");
    append(out, size, address);
    append(out, size, "\r\n");
}

void DomainQuery(const char* name, char* out, uint32_t size) {
    out[0] = 0;
    append(out, size, name);
    append(out, size, "\r\n");
}

}}}
