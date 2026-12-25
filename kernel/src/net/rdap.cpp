// ipinfo's RDAP servers from IANA's bootstrap (net/rdap.hpp). No kernel
// calls: the host tests (tests/net) use it as it is.
#include <net/rdap.hpp>

namespace kos { namespace net { namespace rdap {
namespace {

struct RdapServer { const char* host; const char* base; };
struct RdapTld { const char* tld; unsigned short server; };
struct RdapBlock { unsigned char first_octet; unsigned short server; };
#include "rdap_bootstrap.inc"

constexpr unsigned kTlds = sizeof kRdapTlds / sizeof kRdapTlds[0];
constexpr unsigned kBlocks = sizeof kRdapBlocks / sizeof kRdapBlocks[0];

char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }

// a < b, comparing `a` (a label, case ignored, ended by `end`) with a TLD
int compare(const char* a, const char* end, const char* tld) {
    for (; a < end && *tld; ++a, ++tld) {
        const char x = lower(*a);
        if (x != *tld) return x < *tld ? -1 : 1;
    }
    if (a < end) return 1;
    return *tld ? -1 : 0;
}

const RdapServer* tld_server(const char* label, const char* end) {
    unsigned lo = 0, hi = kTlds;
    while (lo < hi) {
        const unsigned mid = (lo + hi) / 2;
        const int c = compare(label, end, kRdapTlds[mid].tld);
        if (!c) return &kRdapServers[kRdapTlds[mid].server];
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return nullptr;
}

struct Out {
    char* p;
    char* end;
    bool ok = true;
    void put(const char* s) {
        for (; *s; ++s) {
            if (p + 1 >= end) { ok = false; return; }
            *p++ = *s;
        }
        *p = 0;
    }
};

bool fill(const RdapServer& s, const char* kind, const char* query, uint32_t query_len, kos_ipinfo_rdap_t& out) {
    out = kos_ipinfo_rdap_t{};
    Out host{out.host, out.host + sizeof out.host};
    host.put(s.host);
    Out path{out.path, out.path + sizeof out.path};
    path.put(s.base);
    path.put(kind);
    for (uint32_t i = 0; i < query_len && path.ok; ++i) {
        const char c[2] = {lower(query[i]), 0};
        path.put(c);
    }
    if (!host.ok || !path.ok) { out = kos_ipinfo_rdap_t{}; return false; }
    return true;
}

}  // namespace

bool ForDomain(const char* domain, kos_ipinfo_rdap_t& out) {
    out = kos_ipinfo_rdap_t{};
    if (!domain || !*domain) return false;
    uint32_t n = 0;
    while (domain[n]) ++n;
    if (domain[n - 1] == '.') --n;                // the root's dot
    const char* end = domain + n;
    const char* label = end;
    while (label > domain && label[-1] != '.') --label;
    if (label == domain || label == end) return false;   // a TLD alone is not a domain
    for (const char* c = domain; c < end; ++c)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '.'))
            return false;                         // only what a URL path carries as it is
    const RdapServer* s = tld_server(label, end);
    return s && fill(*s, "domain/", domain, n, out);
}

namespace {

// The bootstrap's server of a RIR
const RdapServer* rir(const char* registry) {
    static constexpr struct { const char* registry; const char* host; } kRirs[] = {
        {"arin", "rdap.arin.net"}, {"ripencc", "rdap.db.ripe.net"}, {"apnic", "rdap.apnic.net"},
        {"lacnic", "rdap.lacnic.net"}, {"afrinic", "rdap.afrinic.net"},
    };
    if (!registry) return nullptr;
    for (const auto& r : kRirs) {
        if (compare(registry, registry + __builtin_strlen(registry), r.registry)) continue;
        for (const auto& s : kRdapServers)
            if (!compare(s.host, s.host + __builtin_strlen(s.host), r.host)) return &s;
    }
    return nullptr;
}

}  // namespace

bool ForAddress(uint32_t ip, const char* registry, kos_ipinfo_rdap_t& out) {
    out = kos_ipinfo_rdap_t{};
    const unsigned first = ip >> 24;
    unsigned lo = 0, hi = kBlocks;
    const RdapServer* s = rir(registry);
    while (!s && lo < hi) {
        const unsigned mid = (lo + hi) / 2;
        if (kRdapBlocks[mid].first_octet == first) { s = &kRdapServers[kRdapBlocks[mid].server]; break; }
        if (kRdapBlocks[mid].first_octet > first) hi = mid; else lo = mid + 1;
    }
    if (!s) return false;
    char text[16];
    uint32_t n = 0;
    for (int shift = 24; shift >= 0; shift -= 8) {
        const uint32_t v = (ip >> shift) & 255u;
        if (v >= 100) text[n++] = char('0' + v / 100u);
        if (v >= 10) text[n++] = char('0' + (v / 10u) % 10u);
        text[n++] = char('0' + v % 10u);
        if (shift) text[n++] = '.';
    }
    return fill(*s, "ip/", text, n, out);
}

}}}
