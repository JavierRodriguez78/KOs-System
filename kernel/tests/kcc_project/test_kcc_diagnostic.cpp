#include <ui/kcc_diagnostic.hpp>

#include <cassert>
#include <cstdio>
#include <cstring>

using namespace kos::ui::kcc_diagnostic;

int main() {
    Diagnostic d{};
    static constexpr const char* root = "/home/faro";
    auto parse = [&](const char* line, const char* caret = "", const char* project = "/home/faro",
                     const char* standalone = nullptr) {
        return Parse(line, std::strlen(line), caret, std::strlen(caret),
                     root, project, standalone, 7, d);
    };
    assert(parse("src/./game/../SIM.C:16: error: unknown identifier", "  \t  ^"));
    assert(std::strcmp(d.path, "/home/faro/src/SIM.C") == 0 && d.navigable);
    assert(d.line == 15 && d.col == 6 && d.row == 7 && d.end_row == 9 && d.severity == Severity::Error);
    assert(parse("/HOME/FARO/game.h:12: warning: test", "  ^\r"));
    assert(d.navigable && d.col == 0 && d.end_row == 9 && d.severity == Severity::Warning);
    assert(parse("/home/faro/src/../../private.h:1: error: outside"));
    assert(!d.navigable && std::strcmp(d.path, "/home/private.h") == 0);
    assert(parse("/home/faro2/sim.c:1: error: sibling") && !d.navigable);
    assert(parse("../../../secret.h:1: error: invalid") && !d.path[0] && !d.navigable);
    assert(parse("src\\sim.c:1: error: invalid") && !d.navigable);
    assert(parse("src/missing.h:2: note: valid path", "  explanation ^") && d.navigable);
    assert(d.severity == Severity::Note && d.end_row == d.row);
    assert(parse("hola.c:2: error: standalone", "    ^", nullptr, "/home/faro/HOLA.C"));
    assert(d.navigable && d.col == 2);
    assert(parse("other.h:2: error: standalone", "", nullptr, "/home/faro/HOLA.C") && !d.navigable);
    assert(parse("src/sim.c:2147483647: error: max") && d.line == 2147483646);
    assert(!parse("src/sim.c:2147483648: error: overflow"));
    assert(!parse("src/sim.c:0: error: invalid line"));
    assert(!parse("src/sim.c:11: unrelated output"));
    assert(!parse("kcc: source corrupted"));
    std::puts("KCC diagnostic tests passed");
}
