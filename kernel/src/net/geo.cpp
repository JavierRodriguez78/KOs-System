// Country-level location of IPv4 addresses for the route map.
// Public addresses are looked up with a DNS TXT query to Team Cymru's
// IP-to-ASN service (<d.c.b.a>.origin.asn.cymru.com), whose answer reads
// "3352 | 80.58.0.0/16 | ES | ripencc | 1998-11-03". The country's position
// comes from the Natural Earth table generated into ui/world_map_data.cpp.
//
// "Home" (this machine, and the private hops in front of it) is found by
// asking o-o.myaddr.l.google.com for TXT: it answers with the resolver's
// public address and, when the resolver forwards it, the client's subnet
// ("edns0-client-subnet 203.0.113.0/24"), which is then located the same way.

#include <net/netstack.hpp>
#include <ui/world_map_data.hpp>

namespace kos {
namespace net {
namespace stack {

namespace {

bool is_private(uint32_t ip) {
    const uint32_t a = ip >> 24, b = (ip >> 16) & 0xFF;
    return a == 10 || a == 127 || a == 0 ||
           (a == 172 && (b & 0xF0) == 16) ||
           (a == 192 && b == 168) ||
           (a == 169 && b == 254) ||
           (a == 100 && (b & 0xC0) == 64) ||   // carrier-grade NAT
           a >= 224;                           // multicast / reserved
}

struct CacheEntry { uint32_t ip; kos_geo_t geo; bool used; };
CacheEntry g_cache[32];
uint32_t g_cache_next = 0;

char* put_uint(char* p, uint32_t v) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n) *p++ = t[--n];
    return p;
}

void set_country(kos_geo_t* g, char c0, char c1) {
    g->cc[0] = (c0 >= 'a' && c0 <= 'z') ? (char)(c0 - 32) : c0;
    g->cc[1] = (c1 >= 'a' && c1 <= 'z') ? (char)(c1 - 32) : c1;
    g->cc[2] = 0;
    using namespace kos::ui::worldmap;
    for (uint32_t i = 0; i < kCountryCount; ++i) {
        if (kCountries[i].code[0] == g->cc[0] && kCountries[i].code[1] == g->cc[1]) {
            g->lat = kCountries[i].lat;
            g->lon = kCountries[i].lon;
            g->kind = KOS_GEO_PUBLIC;
            g->located = 1;
            return;
        }
    }
}

// "3352 | 80.58.0.0/16 | ES | ripencc | 1998-11-03" (first ASN if several)
void parse_cymru(const char* t, kos_geo_t* g) {
    uint32_t asn = 0;
    while (*t >= '0' && *t <= '9') asn = asn * 10u + (uint32_t)(*t++ - '0');
    g->asn = asn;
    for (int field = 0; *t && field < 2; ++t) if (*t == '|') ++field;  // skip to field 3
    while (*t == ' ') ++t;
    if (t[0] && t[1] && t[0] != ' ' && t[1] != ' ' && t[0] != '|') set_country(g, t[0], t[1]);
}

} // namespace

namespace {

void clear(kos_geo_t* g) {
    for (uint32_t i = 0; i < sizeof(*g); ++i) ((uint8_t*)g)[i] = 0;
}

// Country of a public address (cached).
kos_geo_t lookup_public(uint32_t ip, uint32_t timeout_ms = 2000) {
    for (uint32_t i = 0; i < 32; ++i)
        if (g_cache[i].used && g_cache[i].ip == ip) return g_cache[i].geo;
    kos_geo_t g;
    clear(&g);
    char name[48];
    char* p = name;
    for (int shift = 0; shift <= 24; shift += 8) { p = put_uint(p, (ip >> shift) & 0xFF); *p++ = '.'; }
    const char* suffix = "origin.asn.cymru.com";
    while (*suffix) *p++ = *suffix++;
    *p = 0;
    char txt[160];
    if (ResolveTxt(name, txt, sizeof(txt), timeout_ms)) parse_cymru(txt, &g);
    if (g.kind != KOS_GEO_UNKNOWN || g.asn) {              // cache answers, not failures
        CacheEntry& e = g_cache[g_cache_next];
        g_cache_next = (g_cache_next + 1) % 32;
        e.ip = ip; e.geo = g; e.used = true;
    }
    return g;
}

// Parse a dotted quad at t (stops at '/', space, newline or end).
bool parse_ip_prefix(const char* t, uint32_t* ip) {
    char buf[16]; uint32_t n = 0;
    while (*t && *t != '/' && *t != ' ' && *t != '\n' && n + 1 < sizeof(buf)) buf[n++] = *t++;
    buf[n] = 0;
    return ParseIp(buf, ip);
}

kos_geo_t g_home;
bool g_home_known = false;

const kos_geo_t& home() {
    if (g_home_known) return g_home;
    clear(&g_home);
    // Best: this network's exact public address.
    uint32_t ip = 0;
    if (!PublicAddress(&ip)) {
        // Otherwise the resolver's view: client subnet (ECS) or the resolver itself.
        char txt[160];
        if (!ResolveTxt("o-o.myaddr.l.google.com", txt, sizeof(txt), 2000)) return g_home; // retry later
        uint32_t resolver = 0, client = 0;
        const char* ecs = "edns0-client-subnet ";
        for (const char* line = txt; *line;) {
            const char* a = line; const char* b = ecs;
            while (*b && *a == *b) { ++a; ++b; }
            if (*b == 0) (void)parse_ip_prefix(a, &client);
            else if (!resolver) (void)parse_ip_prefix(line, &resolver);
            while (*line && *line != '\n') ++line;
            if (*line) ++line;
        }
        ip = client ? client : resolver;
    }
    if (ip && !is_private(ip)) g_home = lookup_public(ip);
    g_home_known = true;
    return g_home;
}

} // namespace

bool PublicAddress(uint32_t* ip_out) {
    static uint32_t cached = 0;
    static uint64_t cached_at = 0;
    if (!ip_out) return false;
    if (cached && NowUs() - cached_at < 600ull * 1000000ull) { *ip_out = cached; return true; }
    // ns1.google.com, ns2.google.com: authoritative for o-o.myaddr.l.google.com,
    // so the address they see is ours (not a resolver's).
    const uint32_t servers[2] = {0xD8EF200Au /* 216.239.32.10 */, 0xD8EF220Au /* 216.239.34.10 */};
    for (uint32_t i = 0; i < 2; ++i) {
        char txt[64];
        uint32_t ip = 0;
        if (ResolveTxtVia(servers[i], "o-o.myaddr.l.google.com", txt, sizeof(txt), 1500) &&
            parse_ip_prefix(txt, &ip) && ip && !is_private(ip)) {
            cached = ip; cached_at = NowUs();
            *ip_out = ip;
            return true;
        }
    }
    return false;
}

// "3352 | ES | ripencc | 1995-05-31 | Telefonica_de_EspaNa - TELEFONICA DE ESPANA S.A.U., ES"
// -> "TELEFONICA DE ESPANA S.A.U." (the organisation after " - " when present).
bool AsName(uint32_t asn, char* out, uint32_t out_size) {
    if (!out || out_size == 0) return false;
    out[0] = 0;
    if (!asn) return false;
    char name[32];
    char* p = name;
    *p++ = 'A'; *p++ = 'S';
    p = put_uint(p, asn);
    const char* suffix = ".asn.cymru.com";
    while (*suffix) *p++ = *suffix++;
    *p = 0;
    char txt[200];
    if (!ResolveTxt(name, txt, sizeof(txt), 2000)) return false;
    const char* t = txt;
    for (int field = 0; *t && *t != '\n' && field < 4; ++t) if (*t == '|') ++field;
    while (*t == ' ') ++t;
    const char* end = t;
    while (*end && *end != '\n') ++end;
    // Drop the trailing ", CC"
    if (end - t > 4 && end[-4] == ',' && end[-3] == ' ') end -= 4;
    // Prefer the organisation after " - "
    for (const char* q = t; q + 3 <= end; ++q)
        if (q[0] == ' ' && q[1] == '-' && q[2] == ' ') { t = q + 3; break; }
    uint32_t k = 0;
    for (; t < end && k + 1 < out_size; ++t) out[k++] = (*t == '_') ? ' ' : *t;
    while (k && out[k - 1] == ' ') --k;
    out[k] = 0;
    return k > 0;
}

void GeoLookupHop(uint32_t ip, kos_geo_t& out) {
    clear(&out);
    if (!ip) return;
    if (is_private(ip)) { out.kind = KOS_GEO_PRIVATE; return; }
    out = lookup_public(ip, 600);
}

int32_t GeoLookup(uint32_t ip, kos_geo_t* out) {
    kos_geo_t g;
    if (ip == 0) {
        g = home();
    } else if (is_private(ip)) {
        const kos_geo_t& h = home();
        clear(&g);
        g.kind = KOS_GEO_PRIVATE;
        if (h.located) { g.lat = h.lat; g.lon = h.lon; g.located = 1; }
    } else {
        g = lookup_public(ip);
    }
    if (out) *out = g;
    return g.kind;
}

} // namespace stack
} // namespace net
} // namespace kos
