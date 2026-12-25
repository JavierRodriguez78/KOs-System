/* Host tests: RDAP answers and their HTTP framing (user/rdap_json.c, #444) */
#include <stdio.h>
#include <string.h>
#include "rdap_json.h"

static int checks, failed;
#define EXPECT(c) do { ++checks; if (!(c)) { ++failed; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static const char domain[] =
    "{\"objectClassName\":\"domain\",\"handle\":\"2336799_DOMAIN_COM-VRSN\",\"ldhName\":\"EXAMPLE.COM\","
    "\"status\":[\"client delete prohibited\",\"client transfer prohibited\"],"
    "\"events\":[{\"eventAction\":\"registration\",\"eventDate\":\"1995-08-14T04:00:00Z\"},"
    "{\"eventAction\":\"expiration\",\"eventDate\":\"2026-08-13T04:00:00Z\"},"
    "{\"eventAction\":\"last changed\",\"eventDate\":\"2026-01-16T18:26:50Z\"}],"
    "\"entities\":[{\"objectClassName\":\"entity\",\"roles\":[\"registrar\"],\"vcardArray\":[\"vcard\","
    "[[\"version\",{},\"text\",\"4.0\"],[\"fn\",{},\"text\",\"RESERVED-Internet Assigned Numbers Authority\"]]],"
    "\"entities\":[{\"roles\":[\"abuse\"],\"vcardArray\":[\"vcard\",[[\"version\",{},\"text\",\"4.0\"],"
    "[\"fn\",{},\"text\",\"\"],[\"email\",{},\"text\",\"abuse@iana.org\"]]]}]}],"
    "\"nameservers\":[{\"objectClassName\":\"nameserver\",\"ldhName\":\"A.IANA-SERVERS.NET\"},"
    "{\"objectClassName\":\"nameserver\",\"ldhName\":\"B.IANA-SERVERS.NET\"}],"
    "\"secureDNS\":{\"delegationSigned\":true},\"notices\":[{\"title\":\"Terms\",\"description\":[\"x\"]}]}";

static const char network[] =
    "{\"objectClassName\":\"ip network\",\"handle\":\"NET-8-8-8-0-2\",\"startAddress\":\"8.8.8.0\","
    "\"endAddress\":\"8.8.8.255\",\"ipVersion\":\"v4\",\"name\":\"GOGL\",\"type\":\"DIRECT ALLOCATION\","
    "\"country\":\"US\",\"cidr0_cidrs\":[{\"v4prefix\":\"8.8.8.0\",\"length\":24}],"
    "\"entities\":[{\"handle\":\"GOGL\",\"roles\":[\"registrant\"],\"vcardArray\":[\"vcard\",[[\"version\",{},"
    "\"text\",\"4.0\"],[\"fn\",{},\"text\",\"Google LLC\"],[\"kind\",{},\"text\",\"org\"]]],"
    "\"entities\":[{\"roles\":[\"abuse\"],\"vcardArray\":[\"vcard\",[[\"version\",{},\"text\",\"4.0\"],"
    "[\"email\",{},\"text\",\"network-abuse@google.com\"]]]}]}],"
    "\"events\":[{\"eventAction\":\"registration\",\"eventDate\":\"2023-12-28T17:24:33-05:00\"}],"
    "\"port43\":\"whois.arin.net\",\"status\":[\"active\"],\"rdapConformance\":[\"rdap_level_0\",\"cidr0\"]}";

static void parse(void) {
    rdap_result r;
    EXPECT(rdap_parse(domain, sizeof domain - 1, &r) == RDAP_OK);
    EXPECT(!strcmp(r.kind, "domain") && !strcmp(r.name, "example.com") && !strcmp(r.handle, "2336799_DOMAIN_COM-VRSN"));
    EXPECT(!strcmp(r.status, "client delete prohibited, client transfer prohibited"));
    EXPECT(!strcmp(r.created, "1995-08-14") && !strcmp(r.expires, "2026-08-13") && !strcmp(r.updated, "2026-01-16"));
    EXPECT(!strcmp(r.registrar, "RESERVED-Internet Assigned Numbers Authority") && !strcmp(r.abuse, "abuse@iana.org"));
    EXPECT(!strcmp(r.nameservers, "a.iana-servers.net, b.iana-servers.net") && !r.holder[0]);

    EXPECT(rdap_parse(network, sizeof network - 1, &r) == RDAP_OK);
    EXPECT(!strcmp(r.kind, "ip network") && !strcmp(r.name, "GOGL") && !strcmp(r.range, "8.8.8.0/24"));
    EXPECT(!strcmp(r.holder, "Google LLC") && !strcmp(r.abuse, "network-abuse@google.com") && !strcmp(r.country, "US"));
    EXPECT(!strcmp(r.type, "DIRECT ALLOCATION") && !strcmp(r.created, "2023-12-28") && !strcmp(r.status, "active"));

    /* Escapes, cut values */
    static const char esc[] = "{\"objectClassName\":\"ip network\",\"name\":\"Telef\\u00f3nica \\ud83d\\ude00\\n\\\"x\\\"\","
                              "\"startAddress\":\"1.0.0.0\",\"endAddress\":\"1.0.0.255\"}";
    EXPECT(rdap_parse(esc, sizeof esc - 1, &r) == RDAP_OK);
    EXPECT(!strcmp(r.name, "Telef\xC3\xB3nica \xF0\x9F\x98\x80 \"x\"") && !strcmp(r.range, "1.0.0.0 - 1.0.0.255"));
    static char longname[400];
    strcpy(longname, "{\"objectClassName\":\"domain\",\"ldhName\":\"");
    for (int i = 0; i < 100; ++i) strcat(longname, "a");
    strcat(longname, ".com\"}");
    EXPECT(rdap_parse(longname, strlen(longname), &r) == RDAP_OK && strlen(r.name) == RDAP_FIELD - 1 &&
           r.name[RDAP_FIELD - 2] == '+');

    /* Errors */
    static const char nf[] = "{\"errorCode\":404,\"title\":\"Not Found\"}";
    EXPECT(rdap_parse(nf, sizeof nf - 1, &r) == RDAP_OK && r.not_found);
    const char *bad[] = {"", "{", "{\"a\":}", "{\"a\":1,}", "[1,2", "{\"a\" 1}", "{\"a\":tru}", "{\"a\":\"\\x\"}",
                         "{\"a\":\"\x01\"}", "{} {}", "{1:2}", "{\"a\":\"\\u12\"}", "]"};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) EXPECT(rdap_parse(bad[i], strlen(bad[i]), &r) == RDAP_E_SYNTAX);
    EXPECT(rdap_parse("[1]", 3, &r) == RDAP_E_SHAPE && rdap_parse("{\"a\":1}", 7, &r) == RDAP_E_SHAPE);
    static char deep[128];
    for (int i = 0; i < 40; ++i) deep[i] = '[';
    EXPECT(rdap_parse(deep, 40, &r) == RDAP_E_LIMIT);
    static char many[8 * RDAP_TOKENS];
    size_t n = 0;
    many[n++] = '[';
    for (int i = 0; i < RDAP_TOKENS; ++i) { many[n++] = '1'; many[n++] = ','; }
    many[n - 1] = ']';
    EXPECT(rdap_parse(many, n, &r) == RDAP_E_LIMIT);
    /* Every prefix of a good answer: an error, never a crash or a read past it */
    for (size_t cut = 0; cut + 1 < sizeof network - 1; ++cut) EXPECT(rdap_parse(network, cut, &r) != RDAP_OK);
}

static void http(void) {
    char req[256];
    EXPECT(rdap_http_request(req, sizeof req, "rdap.arin.net", "/registry/ip/8.8.8.8") > 0 &&
           !strncmp(req, "GET /registry/ip/8.8.8.8 HTTP/1.1\r\nHost: rdap.arin.net\r\nAccept: application/rdap+json\r\n", 85));
    EXPECT(!rdap_http_request(req, 40, "rdap.arin.net", "/registry/ip/8.8.8.8"));

    unsigned status;
    char *body, loc[64];
    size_t len;
    char plain[] = "HTTP/1.1 200 OK\r\nContent-Type: application/rdap+json\r\nContent-Length: 2\r\n\r\n{}";
    EXPECT(!rdap_http_response(plain, strlen(plain), &status, &body, &len, loc, sizeof loc) && status == 200 &&
           len == 2 && !memcmp(body, "{}", 2));
    char chunked[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\n{\"a\"\r\n3;x=y\r\n:1}\r\n0\r\n\r\n";
    EXPECT(!rdap_http_response(chunked, strlen(chunked), &status, &body, &len, loc, sizeof loc) && len == 7 &&
           !memcmp(body, "{\"a\":1}", 7));
    char moved[] = "HTTP/1.1 301 Moved\r\nlocation: https://rdap.ripe.net/ip/8.8.8.8\r\nContent-Length: 0\r\n\r\n";
    EXPECT(!rdap_http_response(moved, strlen(moved), &status, &body, &len, loc, sizeof loc) && status == 301 &&
           !strcmp(loc, "https://rdap.ripe.net/ip/8.8.8.8"));
    char shortb[] = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n{}";
    EXPECT(rdap_http_response(shortb, strlen(shortb), &status, &body, &len, loc, sizeof loc) == -1);
    char badchunk[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nff\r\nabc";
    EXPECT(rdap_http_response(badchunk, strlen(badchunk), &status, &body, &len, loc, sizeof loc) == -1);
    char gzip[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip\r\n\r\nxx";
    EXPECT(rdap_http_response(gzip, strlen(gzip), &status, &body, &len, loc, sizeof loc) == -1);
    char junk[] = "SSH-2.0-x\r\n";
    EXPECT(rdap_http_response(junk, strlen(junk), &status, &body, &len, loc, sizeof loc) == -1);

    EXPECT(rdap_unix_seconds(1970, 1, 1, 0, 0, 0) == 0 && rdap_unix_seconds(2026, 12, 25, 12, 0, 0) == 1798200000ull);
    EXPECT(rdap_unix_seconds(2000, 3, 1, 0, 0, 0) == 951868800ull && !rdap_unix_seconds(1969, 1, 1, 0, 0, 0));
}

int main(void) {
    parse();
    http();
    printf("rdap json and http: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
