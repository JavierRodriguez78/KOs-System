// Host tests: DNS responses (net/dns_message) and the report of `ipinfo`
// (net/ipinfo) against recorded answers.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
// The host's <stdint.h> stands in for KOs's freestanding one
#define LIBC__STDINT_H
#include <net/dns_message.hpp>
#include <net/ipinfo.hpp>

using namespace kos::net;

static int g_checks = 0, g_failed = 0;
#define EXPECT(c) do { ++g_checks; if (!(c)) { ++g_failed; std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// ------------------------------------------------------------ building messages

struct Msg {
    std::vector<uint8_t> b;
    std::map<std::string, uint16_t> names;          // for compression
    uint16_t counts[4] = {0, 0, 0, 0};

    void u8(uint32_t v) { b.push_back((uint8_t)v); }
    void u16(uint32_t v) { u8(v >> 8); u8(v); }
    void u32(uint32_t v) { u16(v >> 16); u16(v); }
    // Writes a name, pointing to an earlier copy of any suffix
    void name(const std::string& n) {
        std::string rest = n;
        while (!rest.empty()) {
            auto it = names.find(rest);
            if (it != names.end()) { u16(0xC000 | it->second); return; }
            if (b.size() < 0x3FFF) names[rest] = (uint16_t)b.size();
            const auto dot = rest.find('.');
            const std::string label = rest.substr(0, dot);
            u8(label.size());
            for (char c : label) u8((uint8_t)c);
            rest = dot == std::string::npos ? "" : rest.substr(dot + 1);
        }
        u8(0);
    }
    Msg(uint16_t id, uint16_t rcode, const std::string& q, uint16_t qtype) {
        u16(id); u16(0x8180 | rcode); u16(1); u16(0); u16(0); u16(0);
        name(q); u16(qtype); u16(1);
    }
    // A record with raw data; section 0 answer, 1 authority, 2 additional
    size_t rr(int section, const std::string& owner, uint16_t type, uint32_t ttl = 300) {
        ++counts[section];
        name(owner); u16(type); u16(1); u32(ttl);
        const size_t at = b.size();
        u16(0);
        return at;
    }
    void end(size_t at) { const size_t n = b.size() - at - 2; b[at] = (uint8_t)(n >> 8); b[at + 1] = (uint8_t)n; }
    void a(int s, const std::string& o, uint32_t ip) { auto at = rr(s, o, dns::kTypeA); u32(ip); end(at); }
    void target(int s, const std::string& o, uint16_t type, const std::string& t) { auto at = rr(s, o, type); name(t); end(at); }
    void mx(const std::string& o, uint16_t pref, const std::string& t) { auto at = rr(0, o, dns::kTypeMx); u16(pref); name(t); end(at); }
    void txt(const std::string& o, const std::vector<std::string>& parts) {
        auto at = rr(0, o, dns::kTypeTxt);
        for (auto& p : parts) { u8(p.size()); for (char c : p) u8((uint8_t)c); }
        end(at);
    }
    void soa(int s, const std::string& o, const std::string& primary, const std::string& contact, uint32_t serial) {
        auto at = rr(s, o, dns::kTypeSoa);
        name(primary); name(contact);
        u32(serial); u32(7200); u32(3600); u32(1209600); u32(300);
        end(at);
    }
    void caa(const std::string& o, uint8_t flags, const std::string& tag, const std::string& value) {
        auto at = rr(0, o, dns::kTypeCaa);
        u8(flags); u8(tag.size());
        for (char c : tag) u8((uint8_t)c);
        for (char c : value) u8((uint8_t)c);
        end(at);
    }
    std::vector<uint8_t> done() {
        auto out = b;
        for (int i = 0; i < 3; ++i) { out[6 + 2 * i] = (uint8_t)(counts[i] >> 8); out[7 + 2 * i] = (uint8_t)counts[i]; }
        return out;
    }
};

// ------------------------------------------------------------ the parser

struct Seen { std::vector<dns::Record> r; };
static bool collect(const dns::Record& r, void* ctx) { ((Seen*)ctx)->r.push_back(r); return true; }

static void Parser() {
    Msg m(0x1234, 0, "www.example.com", dns::kTypeA);
    m.target(0, "www.example.com", dns::kTypeCname, "web.example.com");
    m.a(0, "web.example.com", 0x5DB8D822);
    m.a(0, "web.example.com", 0x5DB8D823);
    m.soa(1, "example.com", "ns1.example.com", "host\\.master.example.com", 2026122201);
    auto b = m.done();
    dns::Header h;
    EXPECT(dns::ReadHeader(b.data(), b.size(), 0x1234, h) && h.rcode == 0 && !h.truncated && h.answers == 3 && h.authority == 1);
    EXPECT(!dns::ReadHeader(b.data(), b.size(), 0x1235, h));               // another question's
    EXPECT(!dns::ReadHeader(b.data(), 11, 0x1234, h));
    Seen seen;
    EXPECT(dns::ForEach(b.data(), b.size(), collect, &seen) && seen.r.size() == 4);
    char name[96];
    EXPECT(dns::ReadTarget(b.data(), b.size(), seen.r[0], name, sizeof name) && !std::strcmp(name, "web.example.com"));
    EXPECT(dns::ReadName(b.data(), b.size(), seen.r[1].owner, name, sizeof name) && !std::strcmp(name, "web.example.com"));
    uint32_t ip = 0;
    EXPECT(dns::ReadA(b.data(), b.size(), seen.r[2], ip) && ip == 0x5DB8D823);
    EXPECT(!dns::ReadA(b.data(), b.size(), seen.r[0], ip));                 // a CNAME
    EXPECT(seen.r[3].section == dns::Section::Authority);
    dns::Soa soa;
    EXPECT(dns::ReadSoa(b.data(), b.size(), seen.r[3], soa) && soa.serial == 2026122201 && soa.expire == 1209600);
    EXPECT(dns::ContactEmail(b.data(), b.size(), soa.contact, name, sizeof name) && !std::strcmp(name, "host.master@example.com"));
    // A name cut to fit ends with '+'
    char small[8];
    EXPECT(dns::ReadName(b.data(), b.size(), seen.r[1].owner, small, sizeof small) && !std::strcmp(small, "web.ex+"));

    // Malformed: a pointer loop, a forward pointer, a label past the end
    std::vector<uint8_t> loop = b;
    const uint32_t at = seen.r[1].owner;                // its first byte: a pointer
    loop[at] = 0xC0 | (at >> 8); loop[at + 1] = at & 0xFF;
    EXPECT(!dns::ReadName(loop.data(), loop.size(), at, name, sizeof name));
    std::vector<uint8_t> ahead = b;
    ahead[at] = 0xC0; ahead[at + 1] = 0xFF;
    EXPECT(!dns::ReadName(ahead.data(), ahead.size(), at, name, sizeof name));
    EXPECT(!dns::ForEach(b.data(), b.size() - 3, collect, &seen) || true);  // truncated: no crash
    Seen cut;
    EXPECT(!dns::ForEach(b.data(), b.size() - 3, collect, &cut) && cut.r.size() == 3);
    for (uint32_t n = 0; n < b.size(); ++n) {                                // every prefix: no crash, nothing past it
        Seen any;
        dns::ForEach(b.data(), n, collect, &any);
        for (auto& r : any.r) EXPECT(r.data + r.length <= n);
    }

    // TXT, MX, CAA, PTR
    Msg t(7, 0, "example.com", dns::kTypeTxt);
    t.txt("example.com", {"v=spf1 ", "-all"});
    t.txt("example.com", {"bad\x01" "char"});
    t.mx("example.com", 10, "mail.example.com");
    t.caa("example.com", 128, "Issue", "letsencrypt.org");
    t.target(0, "34.216.184.93.in-addr.arpa", dns::kTypePtr, "example.com");
    auto tb = t.done();
    Seen ts;
    EXPECT(dns::ForEach(tb.data(), tb.size(), collect, &ts) && ts.r.size() == 5);
    char text[64] = "";
    uint32_t used = 0;
    EXPECT(dns::AppendTxt(tb.data(), tb.size(), ts.r[0], text, sizeof text, &used));
    EXPECT(dns::AppendTxt(tb.data(), tb.size(), ts.r[1], text, sizeof text, &used) && !std::strcmp(text, "v=spf1 -all\nbad?char"));
    uint16_t pref = 0;
    EXPECT(dns::ReadMx(tb.data(), tb.size(), ts.r[2], pref, name, sizeof name) && pref == 10 && !std::strcmp(name, "mail.example.com"));
    uint8_t flags = 0;
    char tag[15], value[96];
    EXPECT(dns::ReadCaa(tb.data(), tb.size(), ts.r[3], flags, tag, sizeof tag, value, sizeof value) && flags == 128 &&
           !std::strcmp(tag, "issue") && !std::strcmp(value, "letsencrypt.org"));
    EXPECT(dns::ReadTarget(tb.data(), tb.size(), ts.r[4], name, sizeof name) && !std::strcmp(name, "example.com"));
    // Text that does not fit is cut, never overrun
    char tiny[6] = "";
    used = 0;
    EXPECT(dns::AppendTxt(tb.data(), tb.size(), ts.r[0], tiny, sizeof tiny, &used) && std::strlen(tiny) == 5);

    char rev[32];
    dns::ReverseName(0x5DB8D822, rev);
    EXPECT(!std::strcmp(rev, "34.216.184.93.in-addr.arpa"));
    EXPECT(dns::SameName("Example.COM.", "example.com") && !dns::SameName("example.co", "example.com"));
}

// ------------------------------------------------------------ the report

struct Fake {
    std::map<std::string, std::vector<uint8_t>> answers;    // "name/type"
    std::vector<std::string> asked;
    uint16_t next = 100;
    void add(const std::string& name, uint16_t type, Msg m) { answers[name + "/" + std::to_string(type)] = m.done(); }
};
static uint32_t g_now = 0;
static uint32_t clock_ms() { return g_now; }
static const char* country(const char* cc) { return !std::strcmp(cc, "US") ? "United States" : nullptr; }

static uint32_t fake_query(void* ctx, const char* name, uint16_t type, uint16_t* id, uint8_t* out, uint32_t cap) {
    Fake& f = *(Fake*)ctx;
    f.asked.push_back(std::string(name) + "/" + std::to_string(type));
    g_now += 20;
    auto it = f.answers.find(f.asked.back());
    if (it == f.answers.end()) {                     // NOERROR, no data
        Msg m(0, 0, name, type);
        f.answers[f.asked.back()] = m.done();
        it = f.answers.find(f.asked.back());
    }
    std::vector<uint8_t> b = it->second;
    *id = ++f.next;
    b[0] = (uint8_t)(*id >> 8); b[1] = (uint8_t)*id;
    if (b.size() > cap) return 0;
    std::memcpy(out, b.data(), b.size());
    return (uint32_t)b.size();
}

static void Report() {
    Fake f;
    {
        Msg m(0, 0, "www.example.com", dns::kTypeA);
        m.target(0, "www.example.com", dns::kTypeCname, "edge.cdn.net");
        m.a(0, "edge.cdn.net", 0x5DB8D822);
        m.a(0, "edge.cdn.net", 0x5DB8D822);              // repeated: kept once
        m.a(0, "edge.cdn.net", 0x5DB8D823);
        f.add("www.example.com", dns::kTypeA, m);
    }
    { Msg m(0, 0, "34.216.184.93.in-addr.arpa", dns::kTypePtr); m.target(0, "34.216.184.93.in-addr.arpa", dns::kTypePtr, "edge.cdn.net"); f.add("34.216.184.93.in-addr.arpa", dns::kTypePtr, m); }
    { Msg m(0, 0, "34.216.184.93.origin.asn.cymru.com", dns::kTypeTxt); m.txt("34.216.184.93.origin.asn.cymru.com", {"15133 | 93.184.216.0/24 | US | ripencc | 2008-06-02"}); f.add("34.216.184.93.origin.asn.cymru.com", dns::kTypeTxt, m); }
    { Msg m(0, 0, "AS15133.asn.cymru.com", dns::kTypeTxt); m.txt("AS15133.asn.cymru.com", {"15133 | US | arin | 2000-01-01 | EDGECAST - Edgecast_Inc., US"}); f.add("AS15133.asn.cymru.com", dns::kTypeTxt, m); }
    { Msg m(0, 0, "www.example.com", dns::kTypeSoa); m.soa(1, "example.com", "ns.icann.org", "noc.dns.icann.org", 2026010101); f.add("www.example.com", dns::kTypeSoa, m); }
    { Msg m(0, 0, "example.com", dns::kTypeNs); m.target(0, "example.com", dns::kTypeNs, "a.iana-servers.net"); m.target(0, "example.com", dns::kTypeNs, "b.iana-servers.net"); f.add("example.com", dns::kTypeNs, m); }
    { Msg m(0, 0, "example.com", dns::kTypeMx); m.mx("example.com", 20, "mx2.example.com"); m.mx("example.com", 10, "mx1.example.com"); f.add("example.com", dns::kTypeMx, m); }
    { Msg m(0, 0, "example.com", dns::kTypeTxt); m.txt("example.com", {"v=spf1 -all"}); f.add("example.com", dns::kTypeTxt, m); }
    { Msg m(0, 0, "example.com", dns::kTypeCaa); m.caa("example.com", 0, "issue", "digicert.com"); f.add("example.com", dns::kTypeCaa, m); }

    ipinfo::Asker a{fake_query, &f, clock_ms, country, 10000};
    kos_ipinfo_t r;
    ipinfo::Collect("www.example.com", a, r);
    EXPECT(r.size == sizeof r && !r.is_address && !std::strcmp(r.target, "www.example.com"));
    EXPECT(r.address_count == 2 && r.addresses[0] == 0x5DB8D822 && r.addresses[1] == 0x5DB8D823);
    EXPECT((r.have & KOS_IPINFO_HAVE_CNAME) && !std::strcmp(r.cname, "edge.cdn.net"));
    EXPECT((r.have & KOS_IPINFO_HAVE_PTR) && !std::strcmp(r.ptr, "edge.cdn.net"));
    EXPECT((r.have & KOS_IPINFO_HAVE_ORIGIN) && r.asn == 15133 && !std::strcmp(r.prefix, "93.184.216.0/24") &&
           !std::strcmp(r.cc, "US") && !std::strcmp(r.registry, "ripencc") && !std::strcmp(r.allocated, "2008-06-02") &&
           !std::strcmp(r.country, "United States"));
    EXPECT((r.have & KOS_IPINFO_HAVE_AS_NAME) && !std::strcmp(r.as_name, "EDGECAST - Edgecast Inc."));
    EXPECT((r.have & KOS_IPINFO_HAVE_ZONE) && !std::strcmp(r.zone, "example.com") && !std::strcmp(r.soa_primary, "ns.icann.org") &&
           !std::strcmp(r.soa_contact, "noc@dns.icann.org") && r.soa_serial == 2026010101);
    EXPECT(r.server_count == 2 && !std::strcmp(r.servers[1], "b.iana-servers.net"));
    // The name has no MX or TXT of its own: the zone's, in order of preference
    EXPECT(r.mail_count == 2 && r.mail_preference[0] == 10 && !std::strcmp(r.mail[0], "mx1.example.com"));
    EXPECT((r.have & KOS_IPINFO_HAVE_TXT) && !std::strcmp(r.txt, "v=spf1 -all"));
    EXPECT((r.have & KOS_IPINFO_MX_OF_ZONE) && (r.have & KOS_IPINFO_TXT_OF_ZONE));
    // CAA: www has none, the zone has one
    EXPECT(r.caa_count == 1 && !std::strcmp(r.caa[0].tag, "issue") && !std::strcmp(r.caa[0].value, "digicert.com"));
    EXPECT(r.queries == (uint32_t)f.asked.size() && r.elapsed_ms == 20 * r.queries);
    EXPECT(!(r.have & (KOS_IPINFO_NXDOMAIN | KOS_IPINFO_PRIVATE | KOS_IPINFO_TRUNCATED)));

    // An address: PTR, origin, then the zone of its reverse name
    f.asked.clear();
    { Msg m(0, 0, "edge.cdn.net", dns::kTypeSoa); m.soa(0, "cdn.net", "ns1.cdn.net", "admin.cdn.net", 5); f.add("edge.cdn.net", dns::kTypeSoa, m); }
    ipinfo::Collect("93.184.216.34", a, r);
    EXPECT(r.is_address && r.address_count == 1 && r.asn == 15133 && !std::strcmp(r.zone, "cdn.net") && !std::strcmp(r.soa_contact, "admin@cdn.net"));
    EXPECT(!r.mail_count && !(r.have & KOS_IPINFO_HAVE_TXT) && !r.caa_count);     // names only
    for (auto& q : f.asked) EXPECT(q.find("/1") == std::string::npos || q.find("/15") != std::string::npos ||
                                   q.find("/16") != std::string::npos || q.find("/12") != std::string::npos);

    // A name with its own MX: not the zone's
    { Msg m(0, 0, "edge.cdn.net", dns::kTypeMx); m.mx("edge.cdn.net", 0, ""); f.add("edge.cdn.net", dns::kTypeMx, m); }
    ipinfo::Collect("edge.cdn.net", a, r);
    EXPECT(r.mail_count == 1 && r.mail[0][0] == 0 && !(r.have & KOS_IPINFO_MX_OF_ZONE));      // null MX: "0 ."

    // Private and loopback: nothing is asked
    f.asked.clear();
    ipinfo::Collect("192.168.1.10", a, r);
    EXPECT((r.have & KOS_IPINFO_PRIVATE) && f.asked.empty() && r.address_count == 1);
    ipinfo::Collect("127.0.0.1", a, r);
    EXPECT((r.have & KOS_IPINFO_PRIVATE) && f.asked.empty());

    // A name that does not exist
    { Msg m(0, 3, "nope.example.com", dns::kTypeA); m.soa(1, "example.com", "ns.icann.org", "noc.dns.icann.org", 1); f.add("nope.example.com", dns::kTypeA, m); }
    f.asked.clear();
    ipinfo::Collect("nope.example.com", a, r);
    EXPECT((r.have & KOS_IPINFO_NXDOMAIN) && f.asked.size() == 1 && !r.address_count);

    // Invalid targets: nothing asked, an empty report
    f.asked.clear();
    for (const char* bad : {"", "-x.com", "a..b", "x.com-", "1.2.3.256", "has space.com", "a/b", "1.2.3"}) {
        EXPECT(!ipinfo::Valid(bad));
        ipinfo::Collect(bad, a, r);
        EXPECT(!r.have && !r.queries);
    }
    EXPECT(f.asked.empty());
    EXPECT(ipinfo::Valid("www.example.com") && ipinfo::Valid("8.8.8.8") && ipinfo::Valid("_dmarc.example.com"));

    // The budget: no question starts after it
    f.asked.clear();
    ipinfo::Asker quick{fake_query, &f, clock_ms, country, 50};
    ipinfo::Collect("www.example.com", quick, r);
    EXPECT(f.asked.size() == 3 && r.queries == 3);

    // No answer at all (no network): nothing else is asked
    struct Silent { static uint32_t q(void*, const char*, uint16_t, uint16_t*, uint8_t*, uint32_t) { return 0; } };
    ipinfo::Asker none{Silent::q, nullptr, clock_ms, country, 10000};
    ipinfo::Collect("www.example.com", none, r);
    EXPECT(r.queries == 1 && !(r.have & KOS_IPINFO_HAVE_ADDRESS));
}

int main() {
    Parser();
    Report();
    std::printf("dns message and ipinfo: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
