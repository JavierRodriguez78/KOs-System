#include <ui/kcc_tree.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace kos::ui;
using namespace kos::ui::kcc_tree;

int main() {
    constexpr char manifest[] =
        "format=1\nname=Faro\nentry=faro.c\noutput=faro.elf\nrun.cwd=.\n"
        "tree.dir=faro-src\ntree.dir=FARO-SRC\nasset=faro-art.bmp\nasset=notes.txt\n";
    kcc_project::Manifest p{};
    assert(!kcc_project::Parse("/home/examples/faro.kcc", manifest, sizeof(manifest)-1, p).error);
    Tree tree;
    int rows[kMaxNodes];
    tree.Reset(p);
    assert(tree.Visible(rows) == 6);
    assert(tree.Get(rows[1]).kind == Kind::Text && tree.Get(rows[2]).kind == Kind::Text);
    assert(tree.Get(rows[4]).kind == Kind::Asset && tree.Get(rows[5]).kind == Kind::Text);
    int src = rows[3];
    assert(!tree.Get(src).expanded && !tree.Get(src).listed);
    const int game = tree.AppendEntry(src, "GAME", true, 0);
    const int hdr = tree.AppendEntry(src, "types.h", false, 22);
    const int tex = tree.AppendEntry(src, "tex.bmp", false, 123);
    assert(tree.Get(hdr).kind == Kind::Text && tree.Get(hdr).size_known);
    assert(tree.Get(tex).kind == Kind::Asset && tree.Get(tex).size == 123);
    assert(tree.AppendEntry(src, "TYPES.H", false, 99) == hdr);
    assert(tree.Visible(rows) == 6);
    tree.Get(src).expanded = true;
    assert(tree.Visible(rows) == 9 && rows[4] == game && rows[5] == hdr);
    const int sim = tree.AppendEntry(game, "SIM.C", false, 4);
    assert(sim >= 0 && EqualPath(tree.Get(sim).path, "/HOME/EXAMPLES/faro-src/game/sim.c"));
    tree.Get(game).expanded = true;
    assert(tree.Visible(rows) == 10 && rows[5] == sim);
    tree.Get(kRoot).expanded = false;
    assert(tree.Visible(rows) == 1 && rows[0] == kRoot);
    tree.Get(kRoot).expanded = true;
    assert(tree.Visible(rows) == 10);
    assert(tree.AppendEntry(src, "..", true, 0) == kNone);
    assert(tree.AppendEntry(src, "../hi.c", false, 1) == kNone);
    const int accent = tree.AppendEntry(src, "Archivo de edici\u00f3n.H", false, 2);
    assert(accent != kNone);
    assert(EqualPath(tree.Get(accent).path, "/HOME/EXAMPLES/faro-src/archivo de EDICI\u00d3N.h"));
    assert(tree.Limited());

    tree.Reset(p);
    int depth = src;
    for (int i = 1; i < kMaxDepth; ++i) {
        depth = tree.AppendEntry(depth, "D", true, 0);
        assert(depth >= 0);
    }
    assert(tree.Get(depth).depth == kMaxDepth);
    assert(tree.AppendEntry(depth, "N.C", false, 0) == kNone);
    tree.Reset(p);
    assert(!tree.Limited());
    tree.Get(src).expanded = true;
    for (int i = 0; i < kMaxNodes - 6; ++i) {
        char name[13]; std::snprintf(name, sizeof(name), "%03d.C", i);
        assert(tree.AppendEntry(src, name, false, 0) != kNone);
    }
    assert(tree.Visible(rows) == kMaxNodes);
    assert(tree.AppendEntry(src, "EXTRA.C", false, 0) == kNone);
    assert(tree.Limited());
    std::puts("KCC project tree tests passed");
}
