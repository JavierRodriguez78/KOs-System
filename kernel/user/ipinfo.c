/* ipinfo HOST|IP (kernel/docs/networking.md#ipinfo): its own protected
   executable, /bin/ipinfo.uelf, since it links the bundled TLS for RDAP
   (#444, kernel/docs/ipinfo-tls.md). The launcher asks DNS and WHOIS,
   chooses the RDAP servers and hands this process the report of its launch;
   this process asks only those servers, over TLS 1.3.
   The report shows in its own window on the graphical desktop, in a kcurses
   panel in a text console, or as plain lines (--text, captured output):
   ipinfo_screen.h. */
#include <stdint.h>
#include <stddef.h>
/* The compiler's stdint.h already defined these types (built as Mbed TLS is) */
#define LIBC__STDINT_H
#pragma GCC diagnostic ignored "-Wunused-function"   /* diagnostic_io.h's other helpers */
#include "diagnostic_io.h"
#include <kos/user_ipinfo.h>
#include "ipinfo_rdap.h"
#include "ipinfo_screen.h"

/* The report, as text: printed as it grows (plain), or kept for the window
   and the panel to lay out (ipinfo_view.h), then printed after the panel */
static char ipinfo_text[32 * 1024];
static uint32_t ipinfo_text_length;
static int ipinfo_plain = 1, ipinfo_cut;

/* Straight to the console, in pieces the system call takes */
static int ipinfo_console(const char* text) { return emit(text); }

static int ipinfo_out(const char* text) {
    for (const char* t = text; *t; ++t) {
        if (ipinfo_text_length + 1 < sizeof ipinfo_text) ipinfo_text[ipinfo_text_length++] = *t;
        else ipinfo_cut = 1;
    }
    ipinfo_text[ipinfo_text_length] = 0;
    return ipinfo_plain ? emit(text) : 1;
}

static int ipinfo_out_size(uint32_t size) {
    char text[11];
    char* pos = text + sizeof(text) - 1;
    *pos = 0;
    do { *--pos = (char)('0' + size % 10u); size /= 10u; } while (size);
    return ipinfo_out(pos);
}

/* What ipinfo is doing, shown while it waits for an answer */
static void ipinfo_progress(const char* doing, const char* host) {
    char status[120];
    uint32_t n = 0;
    for (const char* t = doing; *t && n + 4 < sizeof status; ++t) status[n++] = *t;
    for (const char* t = host; t && *t && n + 4 < sizeof status; ++t) status[n++] = *t;
    status[n++] = '.'; status[n++] = '.'; status[n++] = '.'; status[n] = 0;
    ipinfo_screen_show(ipinfo_text, ipinfo_text_length, status);
}

/* Every line below goes to the report */
#define emit ipinfo_out
#define emit_size ipinfo_out_size

/* ipinfo HOST|IP: the report the launcher made with DNS questions and
   WHOIS (kernel/docs/networking.md#ipinfo). This process asks nothing itself. */
static kos_ipinfo_t ipinfo_report;

static int ipinfo_ip(uint32_t address) {
    char text[16]; uint32_t n = 0;
    for (int shift = 24; shift >= 0; shift -= 8) {
        const uint32_t v = (address >> shift) & 255u;
        if (v >= 100) text[n++] = (char)('0' + v / 100u);
        if (v >= 10) text[n++] = (char)('0' + (v / 10u) % 10u);
        text[n++] = (char)('0' + v % 10u);
        if (shift) text[n++] = '.';
    }
    text[n] = 0;
    return emit(text);
}

static int ipinfo_line(const char* label, const char* value) {
    return emit("  ") && emit(label) && emit(value) && emit("\n");
}

static int ipinfo_seconds(const char* label, uint32_t value) {
    return emit(label) && emit_size(value) && emit(" s");
}

static const char* ipinfo_whois_error(int32_t error) {
    switch (error) {
    case KOS_SC_E_TIMEOUT: return "no answer in time";
    case KOS_SC_E_NOT_FOUND: return "the server's name did not resolve";
    case KOS_SC_E_CONNREFUSED: return "connection refused";
    case KOS_SC_E_ACCESS: return "not a public server";
    case KOS_SC_E_CAPACITY: return "busy: another ipinfo is asking";
    case KOS_SC_E_UNAVAILABLE: return "TCP unavailable (no route or no interface)";
    default: return "connection failed";
    }
}

/* One WHOIS section: what came, or why nothing did */
static void ipinfo_whois(const char* title, const kos_ipinfo_whois_t* w, int have) {
    emit(title);
    if (!have) {
        if (w->not_found) emit(": no record\n");
        else if (w->error) { emit(": "); emit(ipinfo_whois_error(w->error)); emit("\n"); }
        else emit(": no answer\n");
        if (w->server[0]) ipinfo_line("Server:     ", w->server);
        return;
    }
    emit(" (WHOIS "); emit(w->server); emit(")\n");
    if (w->holder[0]) ipinfo_line("Holder:     ", w->holder);
    if (w->name[0]) ipinfo_line("Name:       ", w->name);
    if (w->range[0]) ipinfo_line("Range:      ", w->range);
    if (w->registrar[0]) ipinfo_line("Registrar:  ", w->registrar);
    if (w->country[0]) ipinfo_line("Country:    ", w->country);
    if (w->created[0]) ipinfo_line("Created:    ", w->created);
    if (w->updated[0]) ipinfo_line("Updated:    ", w->updated);
    if (w->expires[0]) ipinfo_line("Expires:    ", w->expires);
    if (w->status[0]) ipinfo_line("Status:     ", w->status);
    if (w->abuse[0]) ipinfo_line("Abuse:      ", w->abuse);
}

static int ipinfo_rdap_unverified;   /* an answer's certificates were checked against the RTC */

static void ipinfo_rdap_line(const char* label, const char* value) {
    if (value[0]) ipinfo_line(label, value);
}

/* One RDAP answer; 0 when it gave nothing, so WHOIS is shown instead */
static int ipinfo_rdap(const char* title, const kos_ipinfo_rdap_t* q, int usable) {
    static ipinfo_rdap_answer a;
    if (!usable || !q->host[0] || ipinfo_screen_cancelled()) return 0;
    ipinfo_progress("Asking RDAP ", q->host);
    ipinfo_rdap_ask(q, &a);
    emit(title); emit(" (RDAP "); emit(q->host); emit(")");
    if (!a.ok) { emit(": "); emit(a.error); emit("; WHOIS instead:\n"); return 0; }
    const rdap_result* r = &a.result;
    if (r->not_found) { emit(": no record\n"); return 1; }
    emit("\n");
    ipinfo_rdap_line("Name:       ", r->name);
    ipinfo_rdap_line("Handle:     ", r->handle);
    ipinfo_rdap_line("Holder:     ", r->holder);
    ipinfo_rdap_line("Range:      ", r->range);
    ipinfo_rdap_line("Type:       ", r->type);
    ipinfo_rdap_line("Registrar:  ", r->registrar);
    ipinfo_rdap_line("Country:    ", r->country);
    ipinfo_rdap_line("Created:    ", r->created);
    ipinfo_rdap_line("Updated:    ", r->updated);
    ipinfo_rdap_line("Expires:    ", r->expires);
    ipinfo_rdap_line("Status:     ", r->status);
    ipinfo_rdap_line("NS:         ", r->nameservers);
    ipinfo_rdap_line("Abuse:      ", r->abuse);
    ipinfo_rdap_unverified |= a.unverified_time;
    return 1;
}

/* The certificate the target presents on port 443 (#445): what it says and
   whether it verifies, a handshake only */
static void ipinfo_cert(const kos_ipinfo_t* r, uint32_t address) {
    static ipinfo_cert_answer a;
    if (ipinfo_screen_cancelled()) return;
    ipinfo_progress("Checking the TLS certificate of ", r->target);
    ipinfo_cert_inspect(address, r->target, &a);
    emit("TLS certificate of "); emit(r->target); emit(" (");
    if (r->is_address) { emit("port 443"); }
    else { ipinfo_ip(address); emit(":443"); }
    if (!a.ok) { emit("): "); emit(a.error); emit("\n"); return; }
    emit(", "); emit(a.version); emit(", "); emit(a.suite); emit(")\n");
    const cert_report* c = &a.report;
    char why[200];
    cert_flags_text(a.flags, why, sizeof why);
    emit("  Verdict:    ");
    emit(cert_verdict(a.flags, a.no_time, a.unverified_time));
    if (a.flags) emit(why);
    emit("\n");
    if (a.distrust_after[0]) {
        emit("  Root:       Mozilla trusts it only for certificates issued up to ");
        emit(a.distrust_after); emit("\n");
    }
    if (!c->count) return;
    const cert_entry* leaf = &c->chain[0];
    ipinfo_line("Subject:    ", leaf->subject);
    ipinfo_line("Issuer:     ", leaf->issuer);
    ipinfo_line("Serial:     ", leaf->serial);
    emit("  Valid:      "); emit(leaf->from); emit(" to "); emit(leaf->to);
    if (a.now && leaf->to_s && !a.no_time) {
        const long days = cert_days_left(a.now, leaf->to_s);
        emit(" (");
        if (days >= 0) { emit_size((uint32_t)days); emit(days == 1 ? " day left)" : " days left)"); }
        else { emit("expired "); emit_size((uint32_t)-days); emit(" days ago)"); }
    }
    emit("\n");
    if (a.no_time)
        emit("              dates not checked: no trusted UTC and no plausible RTC\n");
    emit("  Names:      "); emit(c->san_count ? c->san : "none (no subjectAltName)"); emit("\n");
    emit("              "); emit(r->target);
    emit(leaf->flags & MBEDTLS_X509_BADCERT_CN_MISMATCH ? " is NOT among them\n" : " is among them\n");
    if (r->is_address)
        emit("              an address, no name: asked without SNI, so the host may\n"
             "              present its default certificate\n");
    ipinfo_line("Key:        ", leaf->key);
    emit("  Chain:\n");
    for (unsigned i = 0; i < c->count; ++i) {
        const cert_entry* e = &c->chain[i];
        emit("    "); emit_size(i); emit(" ");
        emit(e->subject[0] ? e->subject : "(missing)");
        emit(i == 0 ? "  (this host)" : e->bundled_root ? "  (bundled root)" : e->self_signed ? "  (self-signed)" : "");
        emit("\n");
        const uint32_t own = e->flags & ~(uint32_t)MBEDTLS_X509_BADCERT_CN_MISMATCH;
        if (own) {
            char reasons[200];
            cert_flags_text(own, reasons, sizeof reasons);
            emit("      "); emit(reasons); emit("\n");
        }
    }
    if (c->dropped) { emit("    ... "); emit_size(c->dropped); emit(" more\n"); }
    ipinfo_rdap_unverified |= a.unverified_time;
}

static int ipinfo_report_lines(const kos_ipinfo_t* r);

static int ipinfo_command(int argc, char** argv) {
    static const char usage[] =
        "Usage: ipinfo [--text] HOST|IPv4\n"
        "Where a name or an address is hosted and who holds it, from DNS:\n"
        "addresses, reverse name, AS, prefix, country, registry, zone (SOA),\n"
        "name servers, mail, TXT and the CAs allowed to issue certificates (CAA);\n"
        "then who registered the domain and the network: RDAP over TLS 1.3,\n"
        "or WHOIS where there is no RDAP or it did not answer; and the TLS\n"
        "certificate the host presents on port 443, and whether it is valid.\n"
        "On the graphical desktop the report opens in its own window; in a text\n"
        "console, in a panel (Up/Down, PgUp/PgDn scroll, Q exits). --text prints\n"
        "plain lines.\n";
    if (argc == 2 && (eq(argv[1], "-h") || eq(argv[1], "--help"))) return emit(usage) ? 0 : 1;
    const int text_only = argc == 3 && eq(argv[1], "--text");
    if (argc != 2 && !text_only) { emit(usage); return 2; }
    kos_ipinfo_t* r = &ipinfo_report;
    const int32_t status = kos_user_ipinfo(r);
    if (status == KOS_SC_E_ACCESS) {
        emit("ipinfo: not a valid host name or IPv4 address\n");
        emit(usage);
        return 2;
    }
    if (status != KOS_SC_OK || r->size != sizeof(*r)) { emit("ipinfo: no report (Ring 3)\n"); return 1; }
    const enum ipinfo_screen_mode screen = ipinfo_screen_open(text_only);
    if (screen == IPINFO_SCREEN_WINDOW)
        ipinfo_console("ipinfo: the report opens in its own window (Q or Esc closes it)\n");
    ipinfo_plain = screen == IPINFO_SCREEN_PLAIN;
    const int result = ipinfo_report_lines(r);
    if (screen != IPINFO_SCREEN_PLAIN) {
        ipinfo_screen_wait(ipinfo_text, ipinfo_text_length);
        ipinfo_screen_close();
        /* The panel gives the console back: the report stays in it */
        if (screen == IPINFO_SCREEN_PANEL) {
            ipinfo_console(ipinfo_text);
            if (ipinfo_cut) ipinfo_console("ipinfo: (the report was cut short)\n");
        }
    }
    return result;
}

/* The report itself, from the launcher's answers and this process's own
   RDAP and certificate questions */
static int ipinfo_report_lines(const kos_ipinfo_t* r) {
    if (!emit("ipinfo: ") || !emit(r->target) || !emit("\n")) return 1;
    ipinfo_screen_show(ipinfo_text, ipinfo_text_length, "Reading DNS answers...");
    if (r->have & KOS_IPINFO_NO_NETWORK) {
        emit("ipinfo: network unavailable (no interface or DNS server)\n");
        if (!(r->have & KOS_IPINFO_PRIVATE)) return 1;
    }
    if (r->have & KOS_IPINFO_NXDOMAIN) { emit("ipinfo: the name does not exist (NXDOMAIN)\n"); return 1; }

    /* The name and its addresses */
    if (r->have & KOS_IPINFO_HAVE_CNAME) ipinfo_line("Canonical:  ", r->cname);
    if (r->address_count) {
        emit(r->is_address ? "  Address:    " : "  Addresses:  ");
        for (uint32_t i = 0; i < r->address_count; ++i) {
            if (i) emit(", ");
            ipinfo_ip(r->addresses[i]);
        }
        emit("\n");
    } else if (!r->is_address) {
        emit("  Addresses:  none (no A record answered)\n");
    }
    if (r->have & KOS_IPINFO_PRIVATE) {
        emit("  A private, loopback or reserved address: not on the public Internet,\n"
             "  so it has no public owner to show.\n");
        return 0;
    }
    if (r->have & KOS_IPINFO_HAVE_PTR) {
        emit("  Reverse:    "); emit(r->ptr);
        if (r->address_count > 1) { emit(" ("); ipinfo_ip(r->addresses[0]); emit(")"); }
        emit("\n");
    } else if (r->address_count) {
        emit("  Reverse:    none\n");
    }

    /* Who holds the address */
    if (r->have & KOS_IPINFO_HAVE_ORIGIN) {
        emit("Network of "); ipinfo_ip(r->addresses[0]); emit(" (Team Cymru)\n");
        emit("  AS:         AS"); emit_size(r->asn);
        if (r->have & KOS_IPINFO_HAVE_AS_NAME) { emit("  "); emit(r->as_name); }
        emit("\n");
        if (r->prefix[0]) ipinfo_line("Prefix:     ", r->prefix);
        if (r->cc[0]) {
            emit("  Country:    "); emit(r->cc);
            if (r->country[0]) { emit(" ("); emit(r->country); emit(")"); }
            emit("\n              where the block is registered, not where the server is\n");
        }
        if (r->registry[0]) {
            emit("  Registry:   "); emit(r->registry);
            if (r->allocated[0]) { emit(", allocated "); emit(r->allocated); }
            emit("\n");
        }
    } else if (r->address_count) {
        emit("Network:      no AS data answered\n");
    }

    /* The zone that holds the name */
    if (r->have & KOS_IPINFO_HAVE_ZONE) {
        emit("Zone "); emit(r->zone); emit(" (SOA)\n");
        ipinfo_line("Primary NS: ", r->soa_primary);
        ipinfo_line("Contact:    ", r->soa_contact);
        emit("  Serial:     "); emit_size(r->soa_serial); emit("\n");
        emit("  Timers:    ");
        ipinfo_seconds(" refresh ", r->soa_refresh); ipinfo_seconds(", retry ", r->soa_retry);
        ipinfo_seconds(", expire ", r->soa_expire); ipinfo_seconds(", min ", r->soa_minimum);
        emit("\n");
    }
    for (uint32_t i = 0; i < r->server_count; ++i) ipinfo_line(i ? "            " : "NS:         ", r->servers[i]);
    if (r->mail_count) emit(r->have & KOS_IPINFO_MX_OF_ZONE ? "  Mail (MX) of the zone:\n" : "  Mail (MX):\n");
    for (uint32_t i = 0; i < r->mail_count; ++i) {
        emit("    "); emit_size(r->mail_preference[i]); emit(" ");
        /* RFC 7505: "0 ." says the domain accepts no mail */
        emit(r->mail[i][0] ? r->mail[i] : ". (null MX: accepts no mail)"); emit("\n");
    }
    if (r->have & KOS_IPINFO_HAVE_TXT) {
        emit(r->have & KOS_IPINFO_TXT_OF_ZONE ? "  TXT of the zone:\n" : "  TXT:\n");
        const char* t = r->txt;
        while (*t) {
            char line[KOS_SC_MAX_WRITE];
            uint32_t n = 0;
            while (*t && *t != '\n' && n + 1 < sizeof(line)) line[n++] = *t++;
            line[n] = 0;
            if (*t == '\n') ++t;
            emit("    "); emit(line); emit("\n");
        }
    }
    if (r->caa_count) {
        emit("  Certificates may be issued by (CAA):\n");
        for (uint32_t i = 0; i < r->caa_count; ++i) {
            emit("    "); emit(r->caa[i].tag); emit(" "); emit(r->caa[i].value[0] ? r->caa[i].value : "(none)");
            if (r->caa[i].flags & 128) emit("  (critical)");
            emit("\n");
        }
    } else if (!r->is_address && (r->have & KOS_IPINFO_HAVE_ZONE)) {
        emit("  Certificates (CAA): no restriction published: any CA may issue\n");
    }
    if (r->have & KOS_IPINFO_TRUNCATED) emit("  (an answer did not fit in 512 bytes: some records are missing)\n");

    /* Who registered them (WHOIS, port 43) */
    if (r->have & KOS_IPINFO_WHOIS_OFF) {
        emit("Registration (WHOIS): not available in this build\n");
    } else if (r->have & KOS_IPINFO_WHOIS_NO_ENTROPY) {
        emit("Registration (WHOIS): TCP needs a trusted entropy source; boot with\n"
             "  entropy=rdseed (or entropy=rdseed-vm in a trusted VM)\n");
    } else if (!(r->have & KOS_IPINFO_NO_NETWORK)) {
        /* RDAP first (the servers the launcher chose), WHOIS where it gives nothing */
        const int tls_granted = !(r->have & KOS_IPINFO_RDAP_OFF);
        const char* tls_why = tls_granted ? ipinfo_rdap_start() : "not available in this build";
        int rdap = !tls_why && (r->rdap_domain.host[0] || r->rdap_network.host[0]);
        if (tls_why && tls_granted && (r->rdap_domain.host[0] || r->rdap_network.host[0])) {
            emit("RDAP: "); emit(tls_why); emit("; WHOIS instead:\n");
        }
        if (!r->is_address && !ipinfo_rdap("Domain", &r->rdap_domain, rdap))
            ipinfo_whois("Domain", &r->whois_domain, (r->have & KOS_IPINFO_HAVE_WHOIS_DOMAIN) != 0);
        if (r->address_count) {
            char title[32] = "Network of ";
            uint32_t n = length(title);
            const uint32_t ip = r->addresses[0];
            for (int shift = 24; shift >= 0; shift -= 8) {
                const uint32_t v = (ip >> shift) & 255u;
                if (v >= 100) title[n++] = (char)('0' + v / 100u);
                if (v >= 10) title[n++] = (char)('0' + (v / 10u) % 10u);
                title[n++] = (char)('0' + v % 10u);
                if (shift) title[n++] = '.';
            }
            title[n] = 0;
            if (!ipinfo_rdap(title, &r->rdap_network, rdap)) {
                emit(title);
                ipinfo_whois("", &r->whois_network, (r->have & KOS_IPINFO_HAVE_WHOIS_NETWORK) != 0);
            }
        }
        /* The target's own certificate (#445) */
        if (r->address_count) {
            if (tls_why) { emit("TLS certificate: "); emit(tls_why); emit("\n"); }
            else ipinfo_cert(r, r->addresses[0]);
        }
        ipinfo_rdap_stop();
        if (ipinfo_rdap_unverified)
            emit("TLS time not verified: certificate dates were checked against the RTC,\n"
                 "  as KOs was booted without a trusted UTC reference (utc_reference=)\n");
    }
    emit_size(r->queries); emit(" DNS questions, "); emit_size(r->elapsed_ms); emit(" ms");
    if (r->whois_ms) { emit("; WHOIS "); emit_size(r->whois_ms); emit(" ms"); }
    emit("\n");
    return r->address_count || (r->have & KOS_IPINFO_HAVE_ZONE) ? 0 : 1;
}


int main(int argc, char** argv) {
    return ipinfo_command(argc, argv);
}
