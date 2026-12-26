/* Host test of ipinfo's screen layout (kernel/user/ipinfo_view.c) */
#include <stdio.h>
#include <string.h>
#include "ipinfo_view.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static ipinfo_line lines[256];
static ipinfo_layout_info info;
static unsigned count;

static int is(const char* s, unsigned n, const char* want) { return n == strlen(want) && !memcmp(s, want, n); }
static const ipinfo_line* find(unsigned kind, const char* text) {
    for (unsigned i = 0; i < count; ++i)
        if (lines[i].kind == kind && is(lines[i].text, lines[i].text_length, text)) return &lines[i];
    return 0;
}
/* the first screen line of a wrapped text */
static const ipinfo_line* starting(unsigned kind, const char* text) {
    for (unsigned i = 0; i < count; ++i)
        if (lines[i].kind == kind && lines[i].text_length <= strlen(text) &&
            !memcmp(lines[i].text, text, lines[i].text_length) && lines[i].first) return &lines[i];
    return 0;
}
static const ipinfo_line* field(const char* label) {
    for (unsigned i = 0; i < count; ++i)
        if (lines[i].kind == IPINFO_LINE_FIELD && is(lines[i].label, lines[i].label_length, label)) return &lines[i];
    return 0;
}

static const char report[] =
    "ipinfo: www.example.org\n"
    "  Canonical:  www.example.org-v2.edgesuite.net\n"
    "  Addresses:  93.184.215.14, 93.184.215.15\n"
    "  Reverse:    none\n"
    "Network of 93.184.215.14 (Team Cymru)\n"
    "  AS:         AS15133  EDGECAST - Edgecast Inc.\n"
    "  Country:    US (United States of America)\n"
    "              where the block is registered, not where the server is\n"
    "Zone example.org (SOA)\n"
    "  Primary NS: ns.icann.org\n"
    "NS:         a.iana-servers.net\n"
    "  NS:         a.iana-servers.net\n"
    "              b.iana-servers.net\n"
    "  Mail (MX) of the zone:\n"
    "    0 . (null MX: accepts no mail)\n"
    "  Certificates (CAA): no restriction published: any CA may issue\n"
    "Domain (RDAP rdap.publicinterestregistry.org): connection failed; WHOIS instead:\n"
    "Domain (WHOIS whois.pir.org)\n"
    "  Holder:     Internet Assigned Numbers Authority\n"
    "TLS certificate of www.example.org (93.184.215.14:443, TLSv1.3, TLS_AES_256_GCM_SHA384)\n"
    "  Verdict:    NOT VALID: expired\n"
    "  Valid:      2024-01-30 to 2025-03-01 (expired 300 days ago)\n"
    "  Names:      www.example.org, example.org\n"
    "              www.example.org is among them\n"
    "  Chain:\n"
    "    0 CN=www.example.org  (this host)\n"
    "      expired\n"
    "    1 CN=DigiCert Global G2 TLS RSA SHA256 2020 CA1, O=DigiCert Inc, C=US\n"
    "TLS time not verified: certificate dates were checked against the RTC,\n"
    "  as KOs was booted without a trusted UTC reference (utc_reference=)\n"
    "14 DNS questions, 812 ms; WHOIS 230 ms\n";

int main(void) {
    count = ipinfo_layout(report, sizeof report - 1, 60, lines, 256, &info);
    CHECK(is(info.target, info.target_length, "www.example.org"));
    CHECK(is(info.footer, info.footer_length, "14 DNS questions, 812 ms; WHOIS 230 ms"));
    CHECK(!info.truncated);
    /* The name's own section, before any heading */
    CHECK(lines[0].kind == IPINFO_LINE_HEAD && is(lines[0].text, lines[0].text_length, "www.example.org") &&
          is(lines[0].label, lines[0].label_length, "DNS"));
    CHECK(field("Addresses") && is(field("Addresses")->text, field("Addresses")->text_length, "93.184.215.14, 93.184.215.15"));
    /* Headings: title and source, blank line between sections */
    const ipinfo_line* net = find(IPINFO_LINE_HEAD, "Network of 93.184.215.14");
    CHECK(net && is(net->label, net->label_length, "Team Cymru") && net[-1].kind == IPINFO_LINE_BLANK);
    CHECK(find(IPINFO_LINE_HEAD, "Zone example.org"));
    /* A field's next line, explanation or data */
    const ipinfo_line* where = starting(IPINFO_LINE_MORE, "where the block is registered, not where the server is");
    CHECK(where && where->tone == IPINFO_TONE_MUTED);
    const ipinfo_line* ns2 = find(IPINFO_LINE_MORE, "b.iana-servers.net");
    CHECK(ns2 && ns2->tone == IPINFO_TONE_NORMAL);
    /* Lists, list items and sentences with a long label */
    CHECK(find(IPINFO_LINE_LIST, "Mail (MX) of the zone"));
    const ipinfo_line* mx = find(IPINFO_LINE_TEXT, "0 . (null MX: accepts no mail)");
    CHECK(mx && mx->level == 1);
    CHECK(starting(IPINFO_LINE_TEXT, "Certificates (CAA): no restriction published: any CA may issue"));
    /* "Heading (source): note": the RDAP failure is a warning, then WHOIS */
    const ipinfo_line* rdap = find(IPINFO_LINE_HEAD, "Domain");
    CHECK(rdap && is(rdap->label, rdap->label_length, "RDAP rdap.publicinterestregistry.org"));
    CHECK(rdap && rdap[1].kind == IPINFO_LINE_TEXT && rdap[1].tone == IPINFO_TONE_WARN &&
          is(rdap[1].text, rdap[1].text_length, "connection failed; WHOIS instead:"));
    /* The certificate's verdict and names, coloured */
    CHECK(field("Verdict") && field("Verdict")->tone == IPINFO_TONE_BAD);
    CHECK(field("Valid") && field("Valid")->tone == IPINFO_TONE_BAD);
    const ipinfo_line* among = find(IPINFO_LINE_MORE, "www.example.org is among them");
    CHECK(among && among->tone == IPINFO_TONE_GOOD);
    const ipinfo_line* reason = find(IPINFO_LINE_TEXT, "expired");
    CHECK(reason && reason->level == 2 && reason->tone == IPINFO_TONE_BAD);
    /* A long value wraps at a space, in the value column (60 - 13 columns) */
    const ipinfo_line* ca = 0;
    for (unsigned i = 0; i < count; ++i)
        if (lines[i].kind == IPINFO_LINE_TEXT && lines[i].level == 1 && lines[i].text[0] == '1') ca = &lines[i];
    CHECK(ca && ca->text_length <= 56 && ca[1].kind == IPINFO_LINE_TEXT && !ca[1].first && ca[1].text[0] != ' ');
    const ipinfo_line* tls = find(IPINFO_LINE_HEAD, "TLS time not verified");
    CHECK(tls && tls[1].tone == IPINFO_TONE_WARN);
    /* The certificate's connection is too long to share its heading's line: it goes under it */
    const ipinfo_line* cert = find(IPINFO_LINE_HEAD, "TLS certificate of www.example.org");
    CHECK(cert && !cert->label_length && cert[1].kind == IPINFO_LINE_TEXT && cert[1].tone == IPINFO_TONE_MUTED &&
          is(cert[1].text, cert[1].text_length, "93.184.215.14:443, TLSv1.3, TLS_AES_256_GCM_SHA384"));
    /* Every line fits its width */
    for (unsigned i = 0; i < count; ++i) {
        const unsigned indent = lines[i].kind == IPINFO_LINE_TEXT ? 2u * lines[i].level :
                                lines[i].kind == IPINFO_LINE_HEAD || lines[i].kind == IPINFO_LINE_LIST ? 0u :
                                IPINFO_LABEL_COLUMNS + 1u;
        CHECK(indent + lines[i].text_length <= 60);
        if (lines[i].kind == IPINFO_LINE_HEAD) CHECK(lines[i].text_length + lines[i].label_length + 3 <= 60);
    }
    /* Errors: the name does not exist */
    static const char missing[] = "ipinfo: nope.invalid\nipinfo: the name does not exist (NXDOMAIN)\n";
    count = ipinfo_layout(missing, sizeof missing - 1, 80, lines, 256, &info);
    CHECK(count == 2 && lines[0].kind == IPINFO_LINE_HEAD && lines[1].tone == IPINFO_TONE_BAD &&
          is(lines[1].text, lines[1].text_length, "the name does not exist (NXDOMAIN)"));
    /* A report longer than the lines given: cut, and said */
    count = ipinfo_layout(report, sizeof report - 1, 30, lines, 10, &info);
    CHECK(count == 10 && info.truncated);
    /* A partial report (still asking): no footer yet */
    count = ipinfo_layout(report, 200, 80, lines, 256, &info);
    CHECK(count > 3 && !info.footer);
    if (!failures) printf("ipinfo view layout: PASS\n");
    return failures != 0;
}
