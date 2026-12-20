#include "web_url.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct web_url parse(const char *s, const struct web_url *base) {
    struct web_url u;
    enum web_url_result r = web_url_parse(s, strlen(s), base, &u);
    if (r != WEB_URL_OK) fprintf(stderr, "parse %s: %d\n", s, r);
    assert(r == WEB_URL_OK);
    return u;
}

static void rejected(const char *s, const struct web_url *base, enum web_url_result why) {
    struct web_url u;
    unsigned char before[sizeof(u)];
    memset(&u, 42, sizeof(u));
    memcpy(before, &u, sizeof(u));
    assert(web_url_parse(s, strlen(s), base, &u) == why);
    assert(!memcmp(before, &u, sizeof(u)));
}

int main(void) {
    struct web_url https = parse("HTTPS://ExaMple.COM.:00443/a/b?q=%2f#old", NULL);
    assert(https.scheme == WEB_URL_HTTPS && https.port == 443);
    assert(!strcmp(https.host, "example.com") && !strcmp(https.path, "/a/b"));
    assert(https.has_query && !strcmp(https.query, "q=%2F"));
    assert(https.has_fragment && !strcmp(https.fragment, "old"));
    const struct { const char *input, *path, *query, *fragment; } cases[] = {
        { "",         "/a/b", "q=%2F", NULL },
        { "#",        "/a/b", "q=%2F", "" },
        { "#new",     "/a/b", "q=%2F", "new" },
        { "?",        "/a/b", "", NULL },
        { "?a/?b#x",  "/a/b", "a/?b", "x" },
        { "c",        "/a/c", NULL, NULL },
        { "../c#d",   "/c", NULL, "d" },
        { "/a/..",    "/", NULL, NULL },
        { "/a/.",     "/a/", NULL, NULL },
        { "../../../../x", "/x", NULL, NULL },
        { "/a/b/.././c/",  "/a/c/", NULL, NULL },
        { "/x%20y",   "/x%20y", NULL, NULL }
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        struct web_url u = parse(cases[i].input, &https);
        assert(!strcmp(u.path, cases[i].path));
        assert(u.has_query == (cases[i].query != NULL));
        assert(!strcmp(u.query, cases[i].query ? cases[i].query : ""));
        assert(u.has_fragment == (cases[i].fragment != NULL));
        assert(!strcmp(u.fragment, cases[i].fragment ? cases[i].fragment : ""));
        assert(web_url_same_origin(&https, &u));
    }
    struct web_url other = parse("//Other.Example:8443/path", &https);
    assert(other.scheme == WEB_URL_HTTPS && other.port == 8443 && !strcmp(other.host, "other.example"));
    struct web_url http = parse("http://example.com", NULL);
    assert(http.port == 80 && !strcmp(http.path, "/"));
    struct web_url alt = parse("https://example.com:8443", NULL);
    assert(!web_url_same_origin(&https, &http) && !web_url_same_origin(&https, &alt));
    assert(!web_url_same_origin(&https, &other));
    struct web_url same = parse("https://example.com:443/elsewhere", NULL);
    assert(web_url_same_origin(&https, &same));
    assert(web_url_parse("docs", 4, &same, &same) == WEB_URL_OK && !strcmp(same.path, "/docs"));
    struct web_url ip = parse("http://127.0.0.1:8080/", NULL);
    assert(!strcmp(ip.host, "127.0.0.1") && ip.port == 8080);
    struct web_url local = parse("kos:/guide/start", NULL);
    struct web_url help = parse("help#intro", &local);
    assert(!strcmp(help.path, "/guide/help") && !strcmp(help.fragment, "intro"));
    assert(!web_url_same_origin(&local, &local));
    const char *invalid[] = {
        "http://", "https:site.example", "http:///host", "http://u:p@host",
        "http://host@other", "http://example..com", "http://host..",
        "http://-host", "http://example.com-", "http://ex%61mple.com",
        "http://host:0", "http://host:65536", "http://host:65537",
        "http://host:", "http://host:+80", "http://host:80:90",
        "http://256.0.0.1", "http://0177.0.0.1", "http://127.1",
        "http://2130706433", "http://0x7f000001", "http://1.2.3.0x3",
        "http://[::1]", "http://host\\@other/", "http://host/a//b",
        "http://host/a b", "http://host/%2e%2E", "http://host/a%2fb",
        "http://host/a%5cb", "http://host/%252e", "http://host/%3f",
        "http://host/%23", "http://host/?x=%0A", "http://host/#%00",
        "http://host/%", "http://host/%GG", "http://host/?%7f", "kos:guide",
        "kos:/my%20file"
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        rejected(invalid[i], NULL, WEB_URL_INVALID);
    const char *unsupported[] = {
        "file:///home/users/0/note", "javascript:void(0)", "data:text/html,test",
        "ftp://example.com/", "https://xn--caf-dma.example/", "https://caf\xc3\xa9.example/"
    };
    for (size_t i = 0; i < sizeof(unsupported) / sizeof(*unsupported); ++i)
        rejected(unsupported[i], &https, WEB_URL_UNSUPPORTED);
    rejected("kos://home/users/0/", NULL, WEB_URL_BLOCKED);
    rejected("kos:/../home/users/0/", NULL, WEB_URL_BLOCKED);
    rejected("kos:/guide?x", NULL, WEB_URL_BLOCKED);
    rejected("//example.com", &local, WEB_URL_BLOCKED);
    rejected("relative", NULL, WEB_URL_INVALID);

    char buf[WEB_URL_INPUT_MAX + 2];
    memset(buf, 'a', sizeof(buf));
    buf[sizeof(buf) - 1] = 0;
    rejected(buf, &https, WEB_URL_TOO_LONG);
    buf[0] = '/'; buf[WEB_URL_PATH_CAP - 1] = 0;
    assert(strlen(parse(buf, &https).path) == WEB_URL_PATH_CAP - 1);
    buf[WEB_URL_PATH_CAP - 1] = 'a'; buf[WEB_URL_PATH_CAP] = 0;
    rejected(buf, &https, WEB_URL_TOO_LONG);
    buf[0] = '?'; buf[WEB_URL_QUERY_CAP] = 0;
    assert(strlen(parse(buf, &https).query) == WEB_URL_QUERY_CAP - 1);
    buf[WEB_URL_QUERY_CAP] = 'a'; buf[WEB_URL_QUERY_CAP + 1] = 0;
    rejected(buf, &https, WEB_URL_TOO_LONG);
    buf[0] = '#'; buf[WEB_URL_FRAGMENT_CAP + 1] = 0;
    rejected(buf, &https, WEB_URL_TOO_LONG);
    const char raw[] = {'/', 'a', '\0', 'b'};
    assert(web_url_parse(raw, sizeof(raw), &https, &same) == WEB_URL_INVALID);

    assert(web_url_check(WEB_URL_USER_NAVIGATION, NULL, NULL, &local, 0) == WEB_URL_OK);
    assert(web_url_check(WEB_URL_USER_NAVIGATION, NULL, NULL, &https, 0) == WEB_URL_OK);
    assert(web_url_check(WEB_URL_LINK, &local, NULL, &help, 0) == WEB_URL_OK);
    assert(web_url_check(WEB_URL_LINK, &https, NULL, &local, 0) == WEB_URL_BLOCKED);
    assert(web_url_check(WEB_URL_LINK, &local, NULL, &https, 0) == WEB_URL_BLOCKED);
    assert(web_url_check(WEB_URL_LINK, &https, NULL, &http, 0) == WEB_URL_BLOCKED);
    assert(web_url_check(WEB_URL_LINK, &https, NULL, &other, 0) == WEB_URL_OK);
    assert(web_url_check(WEB_URL_RESOURCE, &https, NULL, &same, 0) == WEB_URL_OK);
    assert(web_url_check(WEB_URL_RESOURCE, &https, NULL, &alt, 0) == WEB_URL_BLOCKED);
    assert(web_url_check(WEB_URL_RESOURCE, &https, NULL, &http, 0) == WEB_URL_BLOCKED);
    assert(web_url_check(WEB_URL_RESOURCE, &local, NULL, &help, 0) == WEB_URL_BLOCKED);
    assert(web_url_check(WEB_URL_NAV_REDIRECT, &http, &http, &https, 0) == WEB_URL_OK);
    assert(web_url_check(WEB_URL_NAV_REDIRECT, &http, &https, &http, 1) == WEB_URL_BLOCKED);
    assert(web_url_check(WEB_URL_NAV_REDIRECT, &https, &https, &local, 0) == WEB_URL_BLOCKED);
    assert(web_url_check(WEB_URL_NAV_REDIRECT, &https, &https, &other, 4) == WEB_URL_OK);
    assert(web_url_check(WEB_URL_NAV_REDIRECT, &https, &other, &https, 5) == WEB_URL_REDIRECT_LIMIT);
    assert(web_url_check(WEB_URL_RESOURCE_REDIRECT, &https, &same, &https, 1) == WEB_URL_OK);
    assert(web_url_check(WEB_URL_RESOURCE_REDIRECT, &https, &other, &https, 1) == WEB_URL_BLOCKED);
    assert(web_url_check(WEB_URL_RESOURCE_REDIRECT, &https, &same, &other, 1) == WEB_URL_BLOCKED);
    puts("Web URL and navigation policy: PASS");
    return 0;
}
