#ifndef KOS_WEB_DOM_CORPUS_H
#define KOS_WEB_DOM_CORPUS_H

#include "web_dom.h"

/* Identical fixtures for the host and the actual Ring 3 ELF. */
static struct web_dom doc;
static uint8_t input[WEB_DOM_INPUT_MAX + 1u];

static const char sample[] =
    "<!doctype html><html><head><title>KOs &amp; Web</title></head><body>"
    "<H1>Gu\xC3\xAD" "a</H1><p>Un <a HREF='/guide?x=1&amp;y=2' href=ignored onclick=ignored>"
    "enlace</a><img src=/logo.png alt='KOs &#x1F600;' title='Imagen'>"
    "<script src=ignored><img src=ignored></script><style>body{}</style>"
    "<ul><li>Uno<li>Dos<ul><li>Tres</ul><li>Cuatro</ul></body></html>";

static int same(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
static uint16_t child(uint16_t i) { return doc.nodes[i].first_child; }
static uint16_t next(uint16_t i) { return doc.nodes[i].next; }
static uint16_t kind(uint16_t i) { return i ? doc.nodes[i].kind : 0; }
static const char *string(uint16_t offset) { return doc.strings + offset; }
#define parse(literal) web_dom_parse(literal, sizeof(literal) - 1u, &doc)
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
static int corpus(void) {
    CHECK(parse(sample) == WEB_DOM_OK && kind(1) == DOM_ROOT);
    uint16_t head = child(1), body = next(head), title = child(head);
    CHECK(kind(head) == DOM_HEAD && kind(title) == DOM_TITLE);
    CHECK(same(string(doc.nodes[child(title)].text), "KOs & Web"));
    CHECK(kind(body) == DOM_BODY && !next(body));
    uint16_t h1 = child(body), p = next(h1);
    CHECK(kind(h1) == DOM_H1 && same(string(doc.nodes[child(h1)].text), "Gu\xC3\xAD" "a"));
    CHECK(kind(p) == DOM_P && doc.nodes[p].parent == body);
    uint16_t a = next(child(p)), img = next(a), ul = next(p);
    CHECK(kind(a) == DOM_A && same(string(doc.nodes[a].href), "/guide?x=1&y=2"));
    CHECK(kind(child(a)) == DOM_TEXT && same(string(doc.nodes[child(a)].text), "enlace"));
    CHECK(kind(img) == DOM_IMG && same(string(doc.nodes[img].src), "/logo.png"));
    CHECK(same(string(doc.nodes[img].alt), "KOs \xF0\x9F\x98\x80"));
    CHECK(same(string(doc.nodes[img].title), "Imagen") && !next(img) && !child(img));
    CHECK(kind(ul) == DOM_UL);
    uint16_t one = child(ul), two = next(one), four = next(two), sub = next(child(two));
    CHECK(kind(one) == DOM_LI && kind(two) == DOM_LI && kind(four) == DOM_LI);
    CHECK(kind(sub) == DOM_UL && kind(child(sub)) == DOM_LI && !next(four));
    CHECK(same(string(doc.nodes[child(child(sub))].text), "Tres"));
    CHECK(doc.count == 22 && doc.used < 128);

    CHECK(parse("<title>a <b> &amp; c</title><p>d") == WEB_DOM_OK);
    CHECK(kind(child(1)) == DOM_TITLE && kind(child(2)) == DOM_TEXT);
    CHECK(same(string(doc.nodes[child(2)].text), "a <b> & c"));
    CHECK(parse("<p>hi<div><strong>x</DIV></missing><p>a<p>b") == WEB_DOM_OK);
    uint16_t first = child(1), div = next(first), third = next(div), fourth = next(third);
    CHECK(kind(first) == DOM_P && kind(div) == DOM_DIV);
    CHECK(kind(child(div)) == DOM_STRONG && kind(third) == DOM_P && kind(fourth) == DOM_P);
    CHECK(!next(fourth));
    CHECK(parse("<p>clean<script type='x'>looks like <img></scripture>") == WEB_DOM_OK);
    CHECK(doc.count == 3 && same(string(doc.nodes[3].text), "clean"));
    CHECK(parse("<p>ok<!-- unfinished <img src=never>") == WEB_DOM_OK && doc.count == 3);
    CHECK(parse("<p>ok<img alt='unfinished>") == WEB_DOM_OK && doc.count == 3);
    CHECK(parse("<p>ok<!-- ignored -->still text") == WEB_DOM_OK && doc.count == 4);
    CHECK(parse("\xEF\xBB\xBF<p>&bogus; &amp &#65; &#x20AC; &#0; &nbsp;</p>") == WEB_DOM_OK);
    CHECK(same(string(doc.nodes[3].text), "&bogus; &amp A \xE2\x82\xAC \xEF\xBF\xBD \xC2\xA0"));
    CHECK(parse("<a href href=/second>ok</a><img src='http://example.test/a'>") == WEB_DOM_OK);
    CHECK(doc.nodes[2].href != 0 && !*string(doc.nodes[2].href));
    CHECK(same(string(doc.nodes[4].src), "http://example.test/a"));
    CHECK(parse("<imagex/><p\303\261>ignored wrapper</p\303\261>") == WEB_DOM_OK);
    CHECK(doc.count == 2 && kind(2) == DOM_TEXT);
    CHECK(parse("\xc0\x80") == WEB_DOM_INVALID_UTF8 && !doc.count);
    CHECK(parse("ok\0bad") == WEB_DOM_INVALID_UTF8 && !doc.count);
    CHECK(parse("\xed\xa0\x80") == WEB_DOM_INVALID_UTF8 && !doc.used);
    CHECK(web_dom_parse(0, 0, &doc) == WEB_DOM_OK && doc.count == 1);

    for (unsigned i = 0; i < sizeof(input); ++i) input[i] = 'a';
    CHECK(web_dom_parse(input, WEB_DOM_INPUT_MAX + 1, &doc) == WEB_DOM_LIMIT && !doc.count);
    CHECK(web_dom_parse(input, WEB_DOM_TEXT_MAX - 2, &doc) == WEB_DOM_OK && doc.used == WEB_DOM_TEXT_MAX);
    CHECK(web_dom_parse(input, WEB_DOM_TEXT_MAX - 1, &doc) == WEB_DOM_LIMIT && !doc.count);
    for (unsigned i = 0; i < WEB_DOM_DEPTH_MAX + 1; ++i) {
        input[i*3] = '<'; input[i*3+1] = 'a'; input[i*3+2] = '>';
        /* Use span for the real depth check; anchors close previous anchors. */
        const unsigned p = i * 6;
        input[768+p] = '<'; input[769+p] = 's'; input[770+p] = 'p';
        input[771+p] = 'a'; input[772+p] = 'n'; input[773+p] = '>';
    }
    CHECK(web_dom_parse(input, (WEB_DOM_DEPTH_MAX + 1)*3, &doc) == WEB_DOM_OK);
    CHECK(web_dom_parse(input + 768, WEB_DOM_DEPTH_MAX*6, &doc) == WEB_DOM_OK);
    CHECK(web_dom_parse(input + 768, (WEB_DOM_DEPTH_MAX+1)*6, &doc) == WEB_DOM_LIMIT && !doc.count);
    for (unsigned i = 0; i < WEB_DOM_NODE_MAX; ++i) {
        const unsigned p = i * 4;
        input[p] = '<'; input[p+1] = 'b'; input[p+2] = 'r'; input[p+3] = '>';
    }
    CHECK(web_dom_parse(input, (WEB_DOM_NODE_MAX-1)*4, &doc) == WEB_DOM_OK);
    CHECK(web_dom_parse(input, WEB_DOM_NODE_MAX*4, &doc) == WEB_DOM_LIMIT && !doc.used);
    CHECK(parse("<h2>restored</h2>") == WEB_DOM_OK && kind(child(1)) == DOM_H2);
    return 0;
}
#undef CHECK
#endif
