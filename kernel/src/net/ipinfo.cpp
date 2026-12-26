// The report of `ipinfo`. See include/net/ipinfo.hpp.
//
// Questions, in order (each one only if the ones before allow it):
//   A of the name (and the CNAME chain), or the address typed
//   PTR of the first address
//   Team Cymru: <d.c.b.a>.origin.asn.cymru.com TXT, then AS<n>.asn.cymru.com TXT
//   SOA of the name (or of the PTR name): the zone, from the answer or the
//   authority section
//   NS of the zone; MX and TXT of the name (the zone's when it has none);
//   CAA of the name and of its parents up to the zone (RFC 8659)
// Then WHOIS (RFC 3912), each server's name resolved with A:
//   the domain (the zone): IANA for the TLD's server, the registry, and the
//   registrar when the registry names one (thin registries: .com, .net)
//   the network of the first address: the RIR Team Cymru named (or IANA),
//   and the server it refers to (ARIN's ReferralServer)
#include <net/ipinfo.hpp>
#include <net/rdap.hpp>
#include <net/dns_message.hpp>
#include <net/whois.hpp>

namespace kos { namespace net { namespace ipinfo {

namespace {

constexpr uint32_t kMessage = 512;

void copy(char* out, uint32_t size, const char* s) {
    uint32_t k = 0;
    while (s && s[k] && k + 1 < size) { out[k] = s[k]; ++k; }
    out[k] = 0;
}

uint32_t length(const char* s) { uint32_t n = 0; while (s[n]) ++n; return n; }

bool parse_ip(const char* s, uint32_t* ip_out) {
    uint32_t ip = 0, part = 0;
    int dots = 0, digits = 0;
    for (; *s; ++s) {
        if (*s >= '0' && *s <= '9') {
            part = part * 10 + (uint32_t)(*s - '0');
            if (part > 255 || ++digits > 3) return false;
        } else if (*s == '.') {
            if (!digits || ++dots > 3) return false;
            ip = (ip << 8) | part; part = 0; digits = 0;
        } else {
            return false;
        }
    }
    if (dots != 3 || !digits) return false;
    *ip_out = (ip << 8) | part;
    return true;
}

bool host_name(const char* name) {
    uint32_t n = 0, label = 0;
    bool letter = false;
    for (; name[n] && n < 253; ++n) {
        const char c = name[n];
        if (c == '.') {
            if (!label || name[n - 1] == '-') return false;
            label = 0;
            continue;
        }
        const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (!(alpha || (c >= '0' && c <= '9') || (c == '-' && label) || (c == '_' && label == 0))) return false;
        letter |= alpha;
        if (++label > 63) return false;
    }
    return !name[n] && n && letter && name[n - 1] != '-';
}

struct Session {
    const Asker& a;
    kos_ipinfo_t& r;
    uint32_t start;
    uint8_t m[kMessage];
    uint32_t len = 0;
    dns::Header h{};

    Session(const Asker& asker, kos_ipinfo_t& report) : a(asker), r(report), start(asker.clock()) {}

    // One question; true when a well-formed response came
    bool ask(const char* name, uint16_t type) {
        if (a.clock() - start >= a.budget_ms) return false;
        uint16_t id = 0;
        ++r.queries;
        len = a.query(a.ctx, name, type, &id, m, sizeof m);
        if (!len || len > sizeof m || !dns::ReadHeader(m, len, id, h)) { len = 0; return false; }
        if (h.truncated) r.have |= KOS_IPINFO_TRUNCATED;
        return true;
    }
    bool ok() const { return len && h.rcode == dns::kRcodeOk; }
};

// ---------------------------------------------------------------- answers

struct AddressScan { Session* s; };
bool on_address(const dns::Record& rec, void* ctx) {
    Session& s = *((AddressScan*)ctx)->s;
    if (rec.section != dns::Section::Answer) return true;
    if (rec.type == dns::kTypeCname) {
        if (dns::ReadTarget(s.m, s.len, rec, s.r.cname, sizeof s.r.cname)) s.r.have |= KOS_IPINFO_HAVE_CNAME;
    } else if (rec.type == dns::kTypeA && s.r.address_count < KOS_IPINFO_ADDRESSES) {
        uint32_t ip;
        if (dns::ReadA(s.m, s.len, rec, ip)) {
            for (uint32_t i = 0; i < s.r.address_count; ++i) if (s.r.addresses[i] == ip) return true;
            s.r.addresses[s.r.address_count++] = ip;
        }
    }
    return true;
}

struct NameScan { Session* s; uint16_t type; char* out; uint32_t size; bool found; };
bool on_name(const dns::Record& rec, void* ctx) {
    NameScan& n = *(NameScan*)ctx;
    if (rec.section != dns::Section::Answer || rec.type != n.type) return true;
    n.found = dns::ReadTarget(n.s->m, n.s->len, rec, n.out, n.size);
    return !n.found;
}

struct ListScan { Session* s; };
bool on_ns(const dns::Record& rec, void* ctx) {
    Session& s = *((ListScan*)ctx)->s;
    if (rec.section == dns::Section::Answer && rec.type == dns::kTypeNs && s.r.server_count < KOS_IPINFO_SERVERS &&
        dns::ReadTarget(s.m, s.len, rec, s.r.servers[s.r.server_count], KOS_IPINFO_NAME))
        ++s.r.server_count;
    return true;
}
bool on_mx(const dns::Record& rec, void* ctx) {
    Session& s = *((ListScan*)ctx)->s;
    if (rec.section != dns::Section::Answer || rec.type != dns::kTypeMx || s.r.mail_count >= KOS_IPINFO_MAIL) return true;
    uint16_t pref;
    char name[KOS_IPINFO_NAME];
    if (!dns::ReadMx(s.m, s.len, rec, pref, name, sizeof name)) return true;
    // Kept in order of preference
    uint32_t at = s.r.mail_count;
    while (at && s.r.mail_preference[at - 1] > pref) {
        s.r.mail_preference[at] = s.r.mail_preference[at - 1];
        copy(s.r.mail[at], KOS_IPINFO_NAME, s.r.mail[at - 1]);
        --at;
    }
    s.r.mail_preference[at] = pref;
    copy(s.r.mail[at], KOS_IPINFO_NAME, name);
    ++s.r.mail_count;
    return true;
}
bool on_txt(const dns::Record& rec, void* ctx) {
    Session& s = *((ListScan*)ctx)->s;
    if (rec.section != dns::Section::Answer || rec.type != dns::kTypeTxt) return true;
    uint32_t used = length(s.r.txt);
    if (dns::AppendTxt(s.m, s.len, rec, s.r.txt, sizeof s.r.txt, &used)) s.r.have |= KOS_IPINFO_HAVE_TXT;
    return true;
}
bool on_caa(const dns::Record& rec, void* ctx) {
    Session& s = *((ListScan*)ctx)->s;
    if (rec.section != dns::Section::Answer || rec.type != dns::kTypeCaa || s.r.caa_count >= KOS_IPINFO_CAA) return true;
    kos_ipinfo_caa_t& c = s.r.caa[s.r.caa_count];
    if (dns::ReadCaa(s.m, s.len, rec, c.flags, c.tag, sizeof c.tag, c.value, sizeof c.value)) ++s.r.caa_count;
    return true;
}

// The first SOA, in the answer or the authority section: its owner is the zone
struct SoaScan { Session* s; bool found; };
bool on_soa(const dns::Record& rec, void* ctx) {
    SoaScan& z = *(SoaScan*)ctx;
    Session& s = *z.s;
    if (rec.type != dns::kTypeSoa || rec.section == dns::Section::Additional) return true;
    dns::Soa soa;
    if (!dns::ReadSoa(s.m, s.len, rec, soa) || !dns::ReadName(s.m, s.len, rec.owner, s.r.zone, sizeof s.r.zone))
        return true;
    dns::ReadName(s.m, s.len, soa.primary, s.r.soa_primary, sizeof s.r.soa_primary);
    dns::ContactEmail(s.m, s.len, soa.contact, s.r.soa_contact, sizeof s.r.soa_contact);
    s.r.soa_serial = soa.serial;
    s.r.soa_refresh = soa.refresh;
    s.r.soa_retry = soa.retry;
    s.r.soa_expire = soa.expire;
    s.r.soa_minimum = soa.minimum;
    z.found = true;
    return false;
}

// "3352 | 80.58.0.0/16 | ES | ripencc | 1998-11-03": field i (0 based) of the first line
void field(const char* t, uint32_t i, char* out, uint32_t size) {
    for (uint32_t f = 0; f < i && *t && *t != '\n'; ++t) if (*t == '|') ++f;
    while (*t == ' ') ++t;
    uint32_t k = 0;
    while (*t && *t != '|' && *t != '\n' && k + 1 < size) out[k++] = *t++;
    while (k && out[k - 1] == ' ') --k;
    out[k] = 0;
}

void origin(Session& s, uint32_t ip) {
    char name[64];
    uint32_t k = 0;
    for (int shift = 0; shift <= 24; shift += 8) {
        uint32_t v = (ip >> shift) & 0xFF;
        char t[3]; int n = 0;
        do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (n) name[k++] = t[--n];
        name[k++] = '.';
    }
    copy(name + k, sizeof name - k, "origin.asn.cymru.com");
    char txt[160] = {};
    if (!s.ask(name, dns::kTypeTxt) || !s.ok()) return;
    struct T { Session* s; char* out; uint32_t used; } t{&s, txt, 0};
    dns::ForEach(s.m, s.len, [](const dns::Record& rec, void* ctx) {
        T& x = *(T*)ctx;
        if (rec.section == dns::Section::Answer && rec.type == dns::kTypeTxt && !x.used)
            dns::AppendTxt(x.s->m, x.s->len, rec, x.out, 160, &x.used);
        return true;
    }, &t);
    if (!txt[0]) return;
    char number[12];
    field(txt, 0, number, sizeof number);
    uint32_t asn = 0;
    for (const char* p = number; *p >= '0' && *p <= '9'; ++p) asn = asn * 10 + (uint32_t)(*p - '0');
    s.r.asn = asn;
    field(txt, 1, s.r.prefix, sizeof s.r.prefix);
    field(txt, 2, s.r.cc, sizeof s.r.cc);
    field(txt, 3, s.r.registry, sizeof s.r.registry);
    field(txt, 4, s.r.allocated, sizeof s.r.allocated);
    if (s.r.cc[0] && s.a.country) copy(s.r.country, sizeof s.r.country, s.a.country(s.r.cc));
    s.r.have |= KOS_IPINFO_HAVE_ORIGIN;
    if (!asn) return;

    // "3352 | ES | ripencc | 1995-05-31 | Telefonica_de_EspaNa - TELEFONICA DE ESPANA S.A.U., ES"
    k = 0;
    name[k++] = 'A'; name[k++] = 'S';
    char digits[12]; int n = 0;
    for (uint32_t v = asn; v; v /= 10) digits[n++] = (char)('0' + v % 10);
    while (n) name[k++] = digits[--n];
    copy(name + k, sizeof name - k, ".asn.cymru.com");
    txt[0] = 0;
    t.used = 0;
    if (!s.ask(name, dns::kTypeTxt) || !s.ok()) return;
    dns::ForEach(s.m, s.len, [](const dns::Record& rec, void* ctx) {
        T& x = *(T*)ctx;
        if (rec.section == dns::Section::Answer && rec.type == dns::kTypeTxt && !x.used)
            dns::AppendTxt(x.s->m, x.s->len, rec, x.out, 160, &x.used);
        return true;
    }, &t);
    char holder[KOS_IPINFO_NAME];
    field(txt, 4, holder, sizeof holder);
    uint32_t end = length(holder);
    if (end > 4 && holder[end - 4] == ',' && holder[end - 3] == ' ') holder[end -= 4] = 0;   // ", ES"
    for (uint32_t i = 0; i < end; ++i) if (holder[i] == '_') holder[i] = ' ';
    if (holder[0]) { copy(s.r.as_name, sizeof s.r.as_name, holder); s.r.have |= KOS_IPINFO_HAVE_AS_NAME; }
}

// The parent of a name ("example.com" for "www.example.com"), or nullptr at the top
const char* parent(const char* name) {
    for (const char* p = name; *p; ++p) if (*p == '.' && p[1]) return p + 1;
    return nullptr;
}

// The first address of `host`, or 0. Not limited by the DNS budget: these
// names belong to the WHOIS and RDAP phases.
uint32_t first_address(Session& s, const char* host) {
    uint16_t id = 0;
    ++s.r.queries;
    s.len = s.a.query(s.a.ctx, host, dns::kTypeA, &id, s.m, sizeof s.m);
    if (!s.len || s.len > sizeof s.m || !dns::ReadHeader(s.m, s.len, id, s.h) || !s.ok()) return 0;
    struct First { Session* s; uint32_t ip; } first{&s, 0};
    dns::ForEach(s.m, s.len, [](const dns::Record& rec, void* ctx) {
        First& f = *(First*)ctx;
        if (rec.section == dns::Section::Answer && rec.type == dns::kTypeA && dns::ReadA(f.s->m, f.s->len, rec, f.ip))
            return false;
        return true;
    }, &first);
    return first.ip;
}

// ------------------------------------------------------------------ WHOIS

constexpr uint32_t kMaxHops = 3;

struct WhoisRun {
    Session& s;
    uint32_t start;
    uint32_t len = 0;        // of the answer in the buffer

    const char* text() const { return (const char*)s.a.whois_buffer; }

    uint32_t resolve(const char* host) { return first_address(s, host); }

    // Asks `host`; true with the answer (NUL-terminated) in the buffer
    bool ask(const char* host, const char* query, kos_ipinfo_whois_t& w) {
        len = 0;
        const uint32_t spent = s.a.clock() - start;
        if (w.hops >= kMaxHops || spent + 500 >= s.a.whois_budget_ms) {
            if (!w.hops) w.error = KOS_SC_E_TIMEOUT;
            return false;
        }
        const uint32_t ip = resolve(host);
        if (!ip) { w.error = KOS_SC_E_NOT_FOUND; return false; }
        ++w.hops;
        uint32_t timeout = s.a.whois_budget_ms - spent;
        if (timeout > 8000) timeout = 8000;
        const int32_t n = s.a.whois(s.a.ctx, ip, query, s.a.whois_buffer, s.a.whois_capacity - 1, timeout);
        if (n <= 0) { w.error = n ? n : KOS_SC_E_IO; return false; }
        len = (uint32_t)n < s.a.whois_capacity ? (uint32_t)n : s.a.whois_capacity - 1;
        s.a.whois_buffer[len] = 0;
        w.error = 0;
        return true;
    }

    // "whois.verisign-grs.com, whois.markmonitor.com"
    static void note_server(kos_ipinfo_whois_t& w, const char* host) {
        uint32_t k = length(w.server);
        if (k && k + 3 < sizeof w.server) { w.server[k++] = ','; w.server[k++] = ' '; }
        copy(w.server + k, sizeof w.server - k, host);
    }

    void domain(const char* name) {
        kos_ipinfo_whois_t& w = s.r.whois_domain;
        const char* tld = name;
        for (const char* p = name; *p; ++p) if (*p == '.' && p[1]) tld = p + 1;
        char query[KOS_IPINFO_NAME + 4];
        whois::DomainQuery(tld, query, sizeof query);
        char host[KOS_IPINFO_NAME];
        if (!ask("whois.iana.org", query, w)) return;
        if (!whois::Referral(text(), len, true, host, sizeof host)) {
            copy(w.server, sizeof w.server, "whois.iana.org");
            w.not_found = 1;                      // the TLD has no WHOIS server
            return;
        }
        whois::DomainQuery(name, query, sizeof query);
        if (!ask(host, query, w)) return;
        note_server(w, host);
        whois::ReadDomain(text(), len, w);
        if (!w.registrar[0] && !w.created[0] && whois::NotFound(text(), len)) { w.not_found = 1; return; }
        s.r.have |= KOS_IPINFO_HAVE_WHOIS_DOMAIN;
        // A thin registry names the registrar's server, which has the registrant
        char registrar[KOS_IPINFO_NAME];
        if (whois::Referral(text(), len, true, registrar, sizeof registrar) && !dns::SameName(registrar, host) &&
            !dns::SameName(registrar, "whois.iana.org") && ask(registrar, query, w)) {
            note_server(w, registrar);
            // The registrar's details come first: clear what the registry said
            // about the registrant and fill again
            w.holder[0] = 0;
            w.country[0] = 0;
            kos_ipinfo_whois_t mine{};
            whois::ReadDomain(text(), len, mine);
            if (mine.holder[0]) copy(w.holder, sizeof w.holder, mine.holder);
            if (mine.country[0]) copy(w.country, sizeof w.country, mine.country);
            whois::ReadDomain(text(), len, w);
        }
        w.error = 0;                              // the registry's answer stands
    }

    void network(uint32_t ip) {
        kos_ipinfo_whois_t& w = s.r.whois_network;
        const char* server = whois::RegistryServer(s.r.registry);
        char host[KOS_IPINFO_NAME];
        copy(host, sizeof host, server ? server : "whois.iana.org");
        char query[48];
        for (;;) {
            whois::NetworkQuery(host, ip, query, sizeof query);
            if (!ask(host, query, w)) return;
            char next[KOS_IPINFO_NAME];
            const bool refers = whois::Referral(text(), len, false, next, sizeof next) && !dns::SameName(next, host);
            if (dns::SameName(host, "whois.iana.org")) {     // IANA only says which RIR
                if (!refers) { w.not_found = 1; return; }
                copy(host, sizeof host, next);
                continue;
            }
            // A referral (ARIN for a block another RIR manages) is more precise
            kos_ipinfo_whois_t here{};
            // ARIN may list several networks, the widest first, each between
            // "# start" and "# end": the last one holds the address closest
            uint32_t from = 0;
            for (uint32_t i = 0; i + 7 <= len; ++i)
                if (text()[i] == '#' && text()[i + 1] == ' ' && text()[i + 2] == 's' && text()[i + 3] == 't' &&
                    text()[i + 4] == 'a' && text()[i + 5] == 'r' && text()[i + 6] == 't') from = i;
            whois::ReadNetwork(text() + from, len - from, here);
            if (from && !here.abuse[0]) whois::ReadNetwork(text(), len, here);   // the abuse contact may be elsewhere
            if (here.range[0] || here.name[0] || here.holder[0]) {
                const kos_ipinfo_whois_t before = w;
                w = here;
                w.hops = before.hops;
                copy(w.server, sizeof w.server, before.server);
                note_server(w, host);
                s.r.have |= KOS_IPINFO_HAVE_WHOIS_NETWORK;
            } else if (!(s.r.have & KOS_IPINFO_HAVE_WHOIS_NETWORK) && whois::NotFound(text(), len)) {
                w.not_found = 1;
            }
            if (!refers) return;
            copy(host, sizeof host, next);
        }
    }
};

// ------------------------------------------------------------------- RDAP

// The servers the applet may ask (#444): chosen from IANA's bootstrap and
// resolved here. A server that resolves to a private address is refused.
void plan_rdap(Session& s, uint32_t ip) {
    kos_ipinfo_t& r = s.r;
    auto resolve = [&](kos_ipinfo_rdap_t& q) {
        if (!q.host[0]) return;
        q.server = first_address(s, q.host);
        if (!q.server || IsPrivate(q.server)) { q.server = 0; q.error = KOS_SC_E_NOT_FOUND; }
    };
    if (!r.is_address && !(r.have & KOS_IPINFO_NXDOMAIN) &&
        rdap::ForDomain((r.have & KOS_IPINFO_HAVE_ZONE) ? r.zone : r.target, r.rdap_domain))
        resolve(r.rdap_domain);
    if (ip && !IsPrivate(ip) && rdap::ForAddress(ip, r.registry[0] ? r.registry : nullptr, r.rdap_network)) resolve(r.rdap_network);
}

void collect_whois(Session& s, uint32_t ip) {
    const Asker& a = s.a;
    if (!a.whois || !a.whois_buffer || a.whois_capacity < 1024 || !a.whois_budget_ms) return;
    WhoisRun run{s, a.clock()};
    kos_ipinfo_t& r = s.r;
    if (!r.is_address && !(r.have & KOS_IPINFO_NXDOMAIN))
        run.domain((r.have & KOS_IPINFO_HAVE_ZONE) ? r.zone : r.target);
    if (ip && !IsPrivate(ip)) run.network(ip);
    r.whois_ms = a.clock() - run.start;
}

}  // namespace

bool IsPrivate(uint32_t ip) {
    const uint32_t a = ip >> 24, b = (ip >> 16) & 0xFF;
    return a == 10 || a == 127 || a == 0 || (a == 172 && (b & 0xF0) == 16) || (a == 192 && b == 168) ||
           (a == 169 && b == 254) || (a == 100 && (b & 0xC0) == 64) || a >= 224;
}

bool Valid(const char* target) {
    uint32_t ip;
    return target && *target && (parse_ip(target, &ip) || host_name(target));
}

void Collect(const char* target, const Asker& asker, kos_ipinfo_t& r) {
    for (uint32_t i = 0; i < sizeof r; ++i) ((uint8_t*)&r)[i] = 0;
    r.size = sizeof r;
    copy(r.target, sizeof r.target, target);
    if (!Valid(target)) return;
    Session s(asker, r);
    uint32_t ip = 0;
    if (parse_ip(target, &ip)) {
        r.is_address = 1;
        r.addresses[0] = ip;
        r.address_count = 1;
        r.have |= KOS_IPINFO_HAVE_ADDRESS;
        if (IsPrivate(ip)) { r.have |= KOS_IPINFO_PRIVATE; return; }
    } else {
        if (!s.ask(target, dns::kTypeA)) { r.elapsed_ms = asker.clock() - s.start; return; }   // no answer
        if (s.h.rcode == dns::kRcodeNxDomain) { r.have |= KOS_IPINFO_NXDOMAIN; r.elapsed_ms = asker.clock() - s.start; return; }
        AddressScan scan{&s};
        if (s.ok()) dns::ForEach(s.m, s.len, on_address, &scan);
        if (r.address_count) r.have |= KOS_IPINFO_HAVE_ADDRESS;
        ip = r.address_count ? r.addresses[0] : 0;
    }

    if (ip && !IsPrivate(ip)) {
        char reverse[32];
        dns::ReverseName(ip, reverse);
        NameScan n{&s, dns::kTypePtr, r.ptr, sizeof r.ptr, false};
        if (s.ask(reverse, dns::kTypePtr) && s.ok()) dns::ForEach(s.m, s.len, on_name, &n);
        if (n.found) r.have |= KOS_IPINFO_HAVE_PTR;
        origin(s, ip);
    } else if (ip) {
        r.have |= KOS_IPINFO_PRIVATE;
    }

    // The zone: of the name, or of the address's reverse name
    const char* name = r.is_address ? (r.have & KOS_IPINFO_HAVE_PTR ? r.ptr : nullptr) : target;
    if (!name) {
        r.elapsed_ms = asker.clock() - s.start;
        if (asker.rdap) plan_rdap(s, ip);
        collect_whois(s, ip);
        return;
    }
    SoaScan z{&s, false};
    if (s.ask(name, dns::kTypeSoa) && (s.ok() || s.h.rcode == dns::kRcodeNxDomain)) dns::ForEach(s.m, s.len, on_soa, &z);
    if (z.found) r.have |= KOS_IPINFO_HAVE_ZONE;
    ListScan l{&s};
    if (z.found && s.ask(r.zone, dns::kTypeNs) && s.ok()) dns::ForEach(s.m, s.len, on_ns, &l);
    if (r.server_count) r.have |= KOS_IPINFO_HAVE_NS;

    if (!r.is_address) {
        const bool zone_differs = z.found && !dns::SameName(r.zone, target);
        if (s.ask(target, dns::kTypeMx) && s.ok()) dns::ForEach(s.m, s.len, on_mx, &l);
        if (!r.mail_count && zone_differs && s.ask(r.zone, dns::kTypeMx) && s.ok()) {
            dns::ForEach(s.m, s.len, on_mx, &l);
            if (r.mail_count) r.have |= KOS_IPINFO_MX_OF_ZONE;
        }
        if (r.mail_count) r.have |= KOS_IPINFO_HAVE_MX;
        if (s.ask(target, dns::kTypeTxt) && s.ok()) dns::ForEach(s.m, s.len, on_txt, &l);
        if (!(r.have & KOS_IPINFO_HAVE_TXT) && zone_differs && s.ask(r.zone, dns::kTypeTxt) && s.ok()) {
            dns::ForEach(s.m, s.len, on_txt, &l);
            if (r.have & KOS_IPINFO_HAVE_TXT) r.have |= KOS_IPINFO_TXT_OF_ZONE;
        }
        // CAA: the closest name that has any, climbing to the zone
        for (const char* at = target; at && !r.caa_count; at = parent(at)) {
            if (s.ask(at, dns::kTypeCaa) && s.ok()) dns::ForEach(s.m, s.len, on_caa, &l);
            if (!z.found || dns::SameName(at, r.zone)) break;
        }
        if (r.caa_count) r.have |= KOS_IPINFO_HAVE_CAA;
    }
    r.elapsed_ms = asker.clock() - s.start;
    if (asker.rdap) plan_rdap(s, ip);
    collect_whois(s, ip);
}

}}}
