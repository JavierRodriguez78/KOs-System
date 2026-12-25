// Host tests: DNS responses (net/dns_message), WHOIS answers (net/whois)
// and the report of `ipinfo` (net/ipinfo) against recorded answers.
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
#include <net/whois.hpp>
#include <net/rdap.hpp>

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

// ------------------------------------------------------------ WHOIS

// Recorded answers, shortened
static const char kIanaCom[] =
    "% IANA WHOIS server\r\n\r\ndomain:       COM\r\n\r\norganisation: VeriSign Global Registry Services\r\n"
    "refer:        whois.verisign-grs.com\r\n\r\nwhois:        whois.verisign-grs.com\r\nstatus:       ACTIVE\r\n";
static const char kVerisign[] =
    "   Domain Name: EXAMPLE.COM\r\n   Registry Domain ID: 2336799_DOMAIN_COM-VRSN\r\n"
    "   Registrar WHOIS Server: whois.markmonitor.com\r\n   Registrar URL: http://www.markmonitor.com\r\n"
    "   Updated Date: 2024-08-14T07:01:34Z\r\n   Creation Date: 1995-08-14T04:00:00Z\r\n"
    "   Registry Expiry Date: 2025-08-13T04:00:00Z\r\n   Registrar: MarkMonitor Inc.\r\n   Registrar IANA ID: 292\r\n"
    "   Registrar Abuse Contact Email: abusecomplaints@markmonitor.com\r\n"
    "   Domain Status: clientDeleteProhibited https://icann.org/epp#clientDeleteProhibited\r\n"
    "   Name Server: A.IANA-SERVERS.NET\r\n>>> Last update of whois database: 2026-12-23T10:00:00Z <<<\r\n"
    "NOTICE: The expiration date displayed in this record is the date the registrar's sponsorship ... not found ...\r\n";
static const char kMarkMonitor[] =
    "Domain Name: example.com\nRegistrar WHOIS Server: whois.markmonitor.com\nRegistrar: MarkMonitor, Inc.\n"
    "Registrant Organization: Internet Assigned Numbers Authority\nRegistrant Country: US\n"
    "Registrant Email: Select Request Email Form at https://domains.markmonitor.com/whois/example.com\n";
static const char kArin[] =
    "# start\n\nNetRange:       8.0.0.0 - 8.127.255.255\nCIDR:           8.0.0.0/9\nNetName:        LVLT-ORG-8-8\n"
    "NetType:        Direct Allocation\nOrganization:   Level 3 Parent, LLC (LPL-141)\nRegDate:        1992-12-01\n"
    "Updated:        2018-04-23\n\nOrgName:        Level 3 Parent, LLC\nCountry:        US\n"
    "OrgAbuseEmail:  abuse@level3.com\n\n# end\n\n# start\n\nNetRange:       8.8.8.0 - 8.8.8.255\nCIDR:           8.8.8.0/24\n"
    "NetName:        GOGL\nNetType:        Direct Allocation\nOrganization:   Google LLC (GOGL)\nRegDate:        2014-03-14\n"
    "Updated:        2014-03-14\n\nOrgName:        Google LLC\nCountry:        US\nOrgAbuseEmail:  network-abuse@google.com\n\n# end\n";
static const char kArinReferral[] =
    "NetRange:       93.0.0.0 - 93.255.255.255\nNetName:        93-RIPE\nOrganization:   RIPE Network Coordination Centre (RIPE)\n"
    "ReferralServer: whois://whois.ripe.net\nResourceLink:  https://apps.db.ripe.net/\n";
static const char kRipe[] =
    "% This is the RIPE Database query service.\n% Abuse contact for '93.184.216.0 - 93.184.216.255' is 'abuse@edgecast.com'\n\n"
    "inetnum:        93.184.216.0 - 93.184.216.255\nnetname:        EDGECAST-NETBLK-03\ndescr:          NETBLK-03-EU-93-184-216-0-24\n"
    "country:        EU\nstatus:         ASSIGNED PA\ncreated:        2012-06-22T21:48:41Z\nlast-modified:  2012-06-22T21:48:41Z\n";

struct FakeWhois {
    std::map<std::pair<uint32_t, std::string>, std::string> answers;    // (server, query) -> answer
    std::vector<std::string> asked;
    int32_t fail = 0;
};
static FakeWhois* g_whois = nullptr;
static int32_t fake_whois(void*, uint32_t server, const char* query, uint8_t* out, uint32_t cap, uint32_t timeout) {
    FakeWhois& w = *g_whois;
    w.asked.push_back(std::to_string(server) + " " + query);
    EXPECT(timeout >= 100 && timeout <= 8000);
    g_now += 300;
    if (w.fail) return w.fail;
    auto it = w.answers.find({server, query});
    if (it == w.answers.end()) return KOS_SC_E_TIMEOUT;
    const uint32_t n = (uint32_t)it->second.size() < cap ? (uint32_t)it->second.size() : cap;
    std::memcpy(out, it->second.data(), n);
    return (int32_t)n;
}

static void Whois() {
    // Lines, keys and values
    char v[64];
    const char* host_keys[] = {"Missing", "registrar"};
    EXPECT(whois::Find(kVerisign, sizeof kVerisign - 1, host_keys, 2, v, sizeof v) && !std::strcmp(v, "MarkMonitor Inc."));
    const char* tabbed = "  \tCountry :\t ES \r\nNext: x";
    const char* country_key[] = {"country"};
    EXPECT(whois::Find(tabbed, (uint32_t)std::strlen(tabbed), country_key, 1, v, sizeof v) && !std::strcmp(v, "ES"));
    const char* empty = "Registrant:\nRegistrant: Someone\n";
    const char* registrant[] = {"Registrant"};
    EXPECT(whois::Find(empty, (uint32_t)std::strlen(empty), registrant, 1, v, sizeof v) && !std::strcmp(v, "Someone"));
    const char* accents = "owner: Telef\xc3\xb3nica\n";
    const char* owner[] = {"owner"};
    EXPECT(whois::Find(accents, (uint32_t)std::strlen(accents), owner, 1, v, sizeof v) && !std::strcmp(v, "Telefonica"));
    const char* redacted = "Registrant Name: REDACTED FOR PRIVACY\nRegistrant Organization: Example Ltd\n";
    const char* holder[] = {"Registrant Name", "Registrant Organization"};
    EXPECT(whois::Find(redacted, (uint32_t)std::strlen(redacted), holder, 2, v, sizeof v) && !std::strcmp(v, "Example Ltd"));
    EXPECT(whois::Find(redacted, 38, holder, 2, v, sizeof v) && !std::strcmp(v, "REDACTED FOR PRIVACY"));   // nothing else
    char tiny[5];
    EXPECT(whois::Find(kVerisign, sizeof kVerisign - 1, host_keys, 2, tiny, sizeof tiny) && !std::strcmp(tiny, "Mark"));

    // Referrals: names only, whois:// only
    char host[96];
    EXPECT(whois::Referral(kIanaCom, sizeof kIanaCom - 1, true, host, sizeof host) && !std::strcmp(host, "whois.verisign-grs.com"));
    EXPECT(whois::Referral(kVerisign, sizeof kVerisign - 1, true, host, sizeof host) && !std::strcmp(host, "whois.markmonitor.com"));
    EXPECT(whois::Referral(kArinReferral, sizeof kArinReferral - 1, false, host, sizeof host) && !std::strcmp(host, "whois.ripe.net"));
    const char* rwhois = "ReferralServer: rwhois://rwhois.example.net:4321\n";
    EXPECT(!whois::Referral(rwhois, (uint32_t)std::strlen(rwhois), false, host, sizeof host));
    const char* bogus = "refer: not a host!\nwhois: http://x.example\n";
    EXPECT(!whois::Referral(bogus, (uint32_t)std::strlen(bogus), true, host, sizeof host));
    const char* port = "ReferralServer: whois://WHOIS.APNIC.NET:43\n";
    EXPECT(whois::Referral(port, (uint32_t)std::strlen(port), false, host, sizeof host) && !std::strcmp(host, "whois.apnic.net"));

    // Fields
    kos_ipinfo_whois_t d{};
    whois::ReadDomain(kVerisign, sizeof kVerisign - 1, d);
    EXPECT(!std::strcmp(d.registrar, "MarkMonitor Inc.") && !std::strcmp(d.created, "1995-08-14") &&
           !std::strcmp(d.updated, "2024-08-14") && !std::strcmp(d.expires, "2025-08-13") &&
           !std::strcmp(d.status, "clientDeleteProhibited") && !std::strcmp(d.abuse, "abusecomplaints@markmonitor.com") &&
           !d.holder[0]);
    kos_ipinfo_whois_t n{};
    whois::ReadNetwork(kRipe, sizeof kRipe - 1, n);
    EXPECT(!std::strcmp(n.range, "93.184.216.0 - 93.184.216.255") && !std::strcmp(n.name, "EDGECAST-NETBLK-03") &&
           !std::strcmp(n.holder, "NETBLK-03-EU-93-184-216-0-24") && !std::strcmp(n.country, "EU") &&
           !std::strcmp(n.created, "2012-06-22") && !std::strcmp(n.status, "ASSIGNED PA") &&
           !std::strcmp(n.abuse, "abuse@edgecast.com"));
    // LACNIC: Latin letters and its dates
    const char kLacnic[] = "owner:       N\xc3\xba" "cleo de Inf. - S\xe3" "o Paulo \xe2\x82\xac\ncreated:     20011016\nchanged:     20130307\n";
    kos_ipinfo_whois_t l{};
    whois::ReadNetwork(kLacnic, sizeof kLacnic - 1, l);
    EXPECT(!std::strcmp(l.holder, "Nucleo de Inf. - Sao Paulo ?") && !std::strcmp(l.created, "2001-10-16") &&
           !std::strcmp(l.updated, "2013-03-07"));
    EXPECT(whois::NotFound("No match for \"NOPE.COM\".\r\n", 24) && !whois::NotFound(kIanaCom, sizeof kIanaCom - 1));

    // Questions
    char q[48];
    whois::NetworkQuery("whois.arin.net", 0x08080808, q, sizeof q);
    EXPECT(!std::strcmp(q, "n + 8.8.8.8\r\n"));
    whois::NetworkQuery("whois.ripe.net", 0x5DB8D822, q, sizeof q);
    EXPECT(!std::strcmp(q, "-r 93.184.216.34\r\n"));
    whois::NetworkQuery("whois.lacnic.net", 0xC8000001, q, sizeof q);
    EXPECT(!std::strcmp(q, "200.0.0.1\r\n"));
    EXPECT(!std::strcmp(whois::RegistryServer("ripencc"), "whois.ripe.net") && !whois::RegistryServer("other"));

    // The whole report: DNS as in Report(), then the domain and the network
    Fake f;
    {
        Msg m(0, 0, "www.example.com", dns::kTypeA);
        m.a(0, "www.example.com", 0x5DB8D822);
        f.add("www.example.com", dns::kTypeA, m);
    }
    { Msg m(0, 0, "34.216.184.93.origin.asn.cymru.com", dns::kTypeTxt); m.txt("34.216.184.93.origin.asn.cymru.com", {"15133 | 93.184.216.0/24 | EU | ripencc | 2008-06-02"}); f.add("34.216.184.93.origin.asn.cymru.com", dns::kTypeTxt, m); }
    { Msg m(0, 0, "www.example.com", dns::kTypeSoa); m.soa(1, "example.com", "ns.icann.org", "noc.dns.icann.org", 1); f.add("www.example.com", dns::kTypeSoa, m); }
    const std::pair<const char*, uint32_t> servers[] = {
        {"whois.iana.org", 0xC000201E}, {"whois.verisign-grs.com", 0xC0051E1E}, {"whois.markmonitor.com", 0x40585A0A},
        {"whois.ripe.net", 0xC1004321}, {"whois.arin.net", 0xC7D4002E},
    };
    for (const auto& sv : servers) { Msg m(0, 0, sv.first, dns::kTypeA); m.a(0, sv.first, sv.second); f.add(sv.first, dns::kTypeA, m); }
    FakeWhois w;
    g_whois = &w;
    w.answers[{0xC000201E, "com\r\n"}] = kIanaCom;
    w.answers[{0xC0051E1E, "example.com\r\n"}] = kVerisign;
    w.answers[{0x40585A0A, "example.com\r\n"}] = kMarkMonitor;
    w.answers[{0xC1004321, "-r 93.184.216.34\r\n"}] = kRipe;
    static uint8_t buffer[4096];
    ipinfo::Asker a{fake_query, &f, clock_ms, country, 10000, fake_whois, buffer, sizeof buffer, 15000};
    kos_ipinfo_t r;
    ipinfo::Collect("www.example.com", a, r);
    const kos_ipinfo_whois_t& wd = r.whois_domain;
    EXPECT((r.have & KOS_IPINFO_HAVE_WHOIS_DOMAIN) && wd.hops == 3 && !wd.error && !wd.not_found);
    EXPECT(!std::strcmp(wd.server, "whois.verisign-grs.com, whois.markmonitor.com"));
    EXPECT(!std::strcmp(wd.holder, "Internet Assigned Numbers Authority") && !std::strcmp(wd.country, "US") &&
           !std::strcmp(wd.registrar, "MarkMonitor Inc.") && !std::strcmp(wd.expires, "2025-08-13"));
    const kos_ipinfo_whois_t& wn = r.whois_network;
    EXPECT((r.have & KOS_IPINFO_HAVE_WHOIS_NETWORK) && wn.hops == 1 && !std::strcmp(wn.server, "whois.ripe.net") &&
           !std::strcmp(wn.name, "EDGECAST-NETBLK-03") && !std::strcmp(wn.abuse, "abuse@edgecast.com"));
    EXPECT(w.asked.size() == 4 && r.whois_ms == 4 * (300 + 20));   // 4 servers: a name and an exchange each

    // An address ARIN hands to RIPE: the referral's details are shown
    w.asked.clear();
    { Msg m(0, 0, "34.216.184.93.origin.asn.cymru.com", dns::kTypeTxt); m.txt("34.216.184.93.origin.asn.cymru.com", {"15133 | 93.184.216.0/24 | EU | arin | 2008-06-02"}); f.add("34.216.184.93.origin.asn.cymru.com", dns::kTypeTxt, m); }
    w.answers[{0xC7D4002E, "n + 93.184.216.34\r\n"}] = kArinReferral;
    ipinfo::Collect("93.184.216.34", a, r);
    EXPECT((r.have & KOS_IPINFO_HAVE_WHOIS_NETWORK) && r.whois_network.hops == 2 &&
           !std::strcmp(r.whois_network.server, "whois.arin.net, whois.ripe.net") &&
           !std::strcmp(r.whois_network.range, "93.184.216.0 - 93.184.216.255"));
    EXPECT(!(r.have & KOS_IPINFO_HAVE_WHOIS_DOMAIN) && w.asked.size() == 2);   // an address: no domain

    // ARIN's widest network first: the last one is shown
    { Msg m(0, 0, "8.8.8.8.origin.asn.cymru.com", dns::kTypeTxt); m.txt("8.8.8.8.origin.asn.cymru.com", {"15169 | 8.8.8.0/24 | US | arin | 2023-12-28"}); f.add("8.8.8.8.origin.asn.cymru.com", dns::kTypeTxt, m); }
    w.answers[{0xC7D4002E, "n + 8.8.8.8\r\n"}] = kArin;
    ipinfo::Collect("8.8.8.8", a, r);
    EXPECT(!std::strcmp(r.whois_network.range, "8.8.8.0 - 8.8.8.255") && !std::strcmp(r.whois_network.holder, "Google LLC") &&
           !std::strcmp(r.whois_network.abuse, "network-abuse@google.com") && !std::strcmp(r.whois_network.created, "2014-03-14"));

    // No TCP (no entropy, no route): the error is kept, DNS still answered
    w.fail = KOS_SC_E_UNAVAILABLE;
    ipinfo::Collect("www.example.com", a, r);
    EXPECT(!(r.have & (KOS_IPINFO_HAVE_WHOIS_DOMAIN | KOS_IPINFO_HAVE_WHOIS_NETWORK)) && (r.have & KOS_IPINFO_HAVE_ADDRESS));
    EXPECT(r.whois_domain.error == KOS_SC_E_UNAVAILABLE && r.whois_network.error == KOS_SC_E_UNAVAILABLE);
    w.fail = 0;

    // The budget: no exchange starts after it
    ipinfo::Asker quick{fake_query, &f, clock_ms, country, 10000, fake_whois, buffer, sizeof buffer, 700};
    w.asked.clear();
    ipinfo::Collect("www.example.com", quick, r);
    EXPECT(w.asked.size() == 1 && r.whois_network.error == KOS_SC_E_TIMEOUT);

    // Without a WHOIS transport, nothing is asked; private addresses never
    w.asked.clear();
    ipinfo::Asker dns_only{fake_query, &f, clock_ms, country, 10000};
    ipinfo::Collect("www.example.com", dns_only, r);
    ipinfo::Collect("10.0.0.1", a, r);
    EXPECT(w.asked.empty() && !r.whois_ms);
    g_whois = nullptr;
}

// RDAP (#444): the server and the query, from IANA's bootstrap; the launcher
// resolves it and the applet may reach nothing else
static void Rdap() {
    kos_ipinfo_rdap_t q;
    EXPECT(rdap::ForDomain("Example.COM", q) && !std::strcmp(q.host, "rdap.verisign.com") &&
           !std::strcmp(q.path, "/com/v1/domain/example.com"));
    EXPECT(rdap::ForDomain("example.org.", q) && !std::strcmp(q.host, "rdap.publicinterestregistry.org") &&
           !std::strcmp(q.path, "/rdap/domain/example.org"));
    EXPECT(rdap::ForDomain("bbc.co.uk", q) && !std::strcmp(q.host, "rdap.nominet.uk") &&
           !std::strcmp(q.path, "/uk/domain/bbc.co.uk"));
    EXPECT(!rdap::ForDomain("example.es", q) && !q.host[0]);          // .es has no RDAP: WHOIS
    EXPECT(!rdap::ForDomain("com", q) && !rdap::ForDomain("", q) && !rdap::ForDomain("a b.com", q));
    EXPECT(!rdap::ForDomain("exa%2fmple.com", q));                      // only what a path carries
    EXPECT(rdap::ForAddress(0x08080808, "arin", q) && !std::strcmp(q.host, "rdap.arin.net") &&
           !std::strcmp(q.path, "/registry/ip/8.8.8.8"));
    EXPECT(rdap::ForAddress(0x5DB8D822, "ripencc", q) && !std::strcmp(q.host, "rdap.db.ripe.net") &&
           !std::strcmp(q.path, "/ip/93.184.216.34"));
    // The prefix's RIR wins over the /8's (ARIN's 8/8 address held by... RIPE)
    EXPECT(rdap::ForAddress(0x08080808, "ripencc", q) && !std::strcmp(q.host, "rdap.db.ripe.net"));
    EXPECT(rdap::ForAddress(0xC8000001, nullptr, q) && !std::strcmp(q.host, "rdap.lacnic.net") &&
           !std::strcmp(q.path, "/rdap/ip/200.0.0.1"));
    EXPECT(rdap::ForAddress(0x01020304, "unknown", q) && !std::strcmp(q.host, "rdap.apnic.net"));

    // The plan inside the report
    Fake f;
    { Msg m(0, 0, "www.example.com", dns::kTypeA); m.a(0, "www.example.com", 0x5DB8D822); f.add("www.example.com", dns::kTypeA, m); }
    { Msg m(0, 0, "34.216.184.93.origin.asn.cymru.com", dns::kTypeTxt); m.txt("34.216.184.93.origin.asn.cymru.com", {"15133 | 93.184.216.0/24 | EU | ripencc | 2008-06-02"}); f.add("34.216.184.93.origin.asn.cymru.com", dns::kTypeTxt, m); }
    { Msg m(0, 0, "www.example.com", dns::kTypeSoa); m.soa(1, "example.com", "ns.icann.org", "noc.dns.icann.org", 1); f.add("www.example.com", dns::kTypeSoa, m); }
    { Msg m(0, 0, "rdap.verisign.com", dns::kTypeA); m.a(0, "rdap.verisign.com", 0x48A1C8E1); f.add("rdap.verisign.com", dns::kTypeA, m); }
    { Msg m(0, 0, "rdap.db.ripe.net", dns::kTypeA); m.a(0, "rdap.db.ripe.net", 0x0A000001); f.add("rdap.db.ripe.net", dns::kTypeA, m); }
    ipinfo::Asker a{fake_query, &f, clock_ms, country, 10000};
    a.rdap = true;
    kos_ipinfo_t r;
    ipinfo::Collect("www.example.com", a, r);
    EXPECT(r.rdap_domain.server == 0x48A1C8E1 && !std::strcmp(r.rdap_domain.path, "/com/v1/domain/example.com"));
    // A server that resolves to a private address is refused
    EXPECT(!r.rdap_network.server && r.rdap_network.error == KOS_SC_E_NOT_FOUND &&
           !std::strcmp(r.rdap_network.path, "/ip/93.184.216.34"));
    a.rdap = false;
    ipinfo::Collect("www.example.com", a, r);
    EXPECT(!r.rdap_domain.host[0] && !r.rdap_network.host[0]);
    a.rdap = true;
    ipinfo::Collect("10.1.2.3", a, r);
    EXPECT(!r.rdap_domain.host[0] && !r.rdap_network.host[0]);          // private: nothing to ask
}

int main() {
    Parser();
    Report();
    Whois();
    Rdap();
    std::printf("dns message, whois and ipinfo: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
