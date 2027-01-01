// Host test of the web content root rules (#617): kernel/include/lib/web_root_policy.hpp.
// Build: g++ -std=c++17 -Wall -Wextra -Werror -I kernel/include this file
#include <lib/web_root_policy.hpp>
#include <cstdio>
#include <cstring>

namespace wr = kos::lib::web_root;
static int failures, checks;
#define CHECK(c) do { ++checks; if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static bool comp(const char* s) { return wr::ComponentOk(s, std::strlen(s)); }
static bool rel(const char* s) { return wr::RelativeOk(s, std::strlen(s)); }
static bool leaf(const char* s) { return wr::LeafTypeOk(s, std::strlen(s)); }

static void roots() {
    // a folder inside the caller's own home, or inside /srv
    CHECK(wr::RootAllowed("/home/users/1000/www", 1000));
    CHECK(wr::RootAllowed("/home/users/0/www", 0));
    CHECK(wr::RootAllowed("/home/users/1000/sites/blog", 1000));
    CHECK(wr::RootAllowed("/HOME/Users/1000/www", 1000));     // FAT folds the fixed part
    CHECK(wr::RootAllowed("/srv/site", 1000));
    CHECK(wr::RootAllowed("/srv/site", 0));
    const char* refused[] = {
        "/", "/home", "/home/users", "/home/users/1000",          // the home itself
        "/home/users/1001/www",                                     // another user's home
        "/home/users/01000/www", "/home/users/+1000/www", "/home/users/1000a/www",
        "/home/users/4294968296/www",                               // overflow to 1000
        "/home/examples/www", "/etc", "/etc/users.cfg", "/bin", "/var/log", "/boot",
        "/srv", "/srv/", "/home/users/1000/www/", "//srv/site", "/srv//site",
        "/home/users/1000/./www", "/home/users/1000/../1001/www", "/srv/../etc",
        "/home/users/1000/.config", "/srv/.hidden", "/srv/site.", "/srv/site ",
        "/srv/WWW~1", "/srv/a%2e", "/srv/con", "/srv/a:b", "/srv/a\\b",
        "srv/site", "",
    };
    for (const char* r : refused) {
        if (wr::RootAllowed(r, 1000)) { std::printf("FAIL root allowed: %s\n", r); ++failures; }
        ++checks;
    }
    CHECK(!wr::RootAllowed("/home/users/1000/www", 0));            // root's roots are root's
    CHECK(!wr::RootAllowed("/home/users/4294967295/www", 0xFFFFFFFFu));
    CHECK(!wr::RootAllowed(nullptr, 0));
}

static void components() {
    CHECK(comp("index.html"));
    CHECK(comp("caf\xc3\xa9.html"));
    CHECK(comp("a b.css"));
    CHECK(comp("x~y.html"));
    const char* refused[] = { ".", "..", ".htaccess", ".hidden.html", "a.", "a ", "INDEX~1.HTM",
                              "a~9", "a%2e", "a\\b", "a:b", "a*b", "a?b", "a\"b", "a<b", "a|b",
                              "con", "CON.html", "nul.css", "com1.htm", "lpt9", "a\x01", "\xff\xfe" };
    for (const char* c : refused) {
        if (comp(c)) { std::printf("FAIL component allowed: %s\n", c); ++failures; }
        ++checks;
    }
    CHECK(!wr::ComponentOk("a/b", 3));
    CHECK(!wr::ComponentOk("", 0));
    const char nul[] = { 'a', 0, 'b' };
    CHECK(!wr::ComponentOk(nul, 3));
}

static void relative_paths() {
    CHECK(rel("index.html"));
    CHECK(rel("styles.css"));
    CHECK(rel("sub/index.htm"));
    CHECK(rel("a/b/c/d/e/f/g/h/i/j/k/l/m/n/o/p.html"));           // 16 deep
    CHECK(!rel("a/b/c/d/e/f/g/h/i/j/k/l/m/n/o/p/q.html"));        // 17
    const char* refused[] = {
        "", "/index.html", "index.html/", "a//b.html", "../x.html", "a/../b.html", "./a.html",
        "a/./b.html", ".git/config.html", "a\\b.html", "C:/x.html", "x.php", "x.html.php",
        "notes.txt", "x.HTML5", "x", "x.", ".css", "sub/", "INDEX~1.HTM", "a%2f.html",
        "secret.key", "cert.pem", "x.cgi", "x.shtml", "x.js",
    };
    for (const char* r : refused) {
        if (rel(r)) { std::printf("FAIL relative allowed: %s\n", r); ++failures; }
        ++checks;
    }
    const char nul[] = "a\0b.html";
    CHECK(!wr::RelativeOk(nul, 8));
    CHECK(leaf("x.html") && leaf("X.HTM") && leaf("s.CsS") && leaf("a.b.css"));
    CHECK(!leaf("x.htmlx") && !leaf("x.cs") && !leaf("html") && !leaf(".html") && !leaf("x.ht"));
}

static void matching() {
    // a long-named entry: only its long name, byte for byte
    const wr::Entry lfn{"index.html", "INDEX.HTM", true};
    CHECK(wr::ExactMatch(lfn, "index.html", 10));
    CHECK(!wr::ExactMatch(lfn, "INDEX.HTML", 10));               // other case
    CHECK(!wr::ExactMatch(lfn, "index.htm", 9));                 // its 8.3 alias
    CHECK(!wr::ExactMatch(lfn, "index.htm", 10));
    CHECK(wr::LooseMatch(lfn, "INDEX.HTM", 9));                  // what FAT would take
    CHECK(wr::LooseMatch(lfn, "Index.Html", 10));
    CHECK(!wr::LooseMatch(lfn, "index.css", 9));
    // an 8.3-only entry: that name, case ignored (its only name)
    const wr::Entry sfn{"STYLES.CSS", "STYLES.CSS", false};
    CHECK(wr::ExactMatch(sfn, "styles.css", 10));
    CHECK(wr::ExactMatch(sfn, "STYLES.CSS", 10));
    CHECK(!wr::ExactMatch(sfn, "styles.cs", 9));
    // an alias that hides another type: data.cssx is never data.css
    const wr::Entry other{"data.cssx", "DATA~1.CSS", true};
    CHECK(!wr::ExactMatch(other, "data.css", 8));
    CHECK(!wr::LooseMatch(other, "data.css", 8));
    // attributes
    CHECK(wr::EntryUsable(0x20, false));                          // archive file
    CHECK(wr::EntryUsable(0x01, false));                          // read-only file
    CHECK(wr::EntryUsable(0x10, true));
    CHECK(!wr::EntryUsable(0x10, false));                         // a directory is not a file
    CHECK(!wr::EntryUsable(0x20, true));
    CHECK(!wr::EntryUsable(0x22, false));                         // hidden
    CHECK(!wr::EntryUsable(0x24, false));                         // system
    CHECK(!wr::EntryUsable(0x08, false));                         // volume label
    CHECK(!wr::EntryUsable(0x12, true));                          // hidden directory
}

int main() {
    roots();
    components();
    relative_paths();
    matching();
    std::printf("web root policy: %d checks, %s\n", checks, failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
