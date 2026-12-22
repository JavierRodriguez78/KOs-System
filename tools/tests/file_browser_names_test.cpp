#include <ui/file_browser_names.hpp>
#include <cassert>
#include <string>

namespace names = kos::ui::file_browser_names;
static std::u32string Label(const char* s, unsigned width) {
    std::u32string out;
    names::DrawLabel(s,width,[&](unsigned col, unsigned c) {
        assert(col==out.size());
        out.push_back(c);
    });
    return out;
}

int main() {
    assert(Label("edici\u00f3n",7) == U"edici\u00f3n");
    assert(Label("edici\u00f3n",6) == U"edi...");
    assert(Label("ab\U0001f600xyz",12) == U"ab...");
    assert(Label("a\U0001f600b",10) == U"a...");
    assert(Label("a\U0001f600b",11) == U"a\\u{1F600}b");
    assert(Label("test", 0).empty());
    assert(Label("abc", 2) == U"..");
    assert(Label("x\xffy", 20) == U"x\\u{FFFD}y");

    char path[1024] = "unchanged";
    assert(!names::Join("/abc","long",path,8));
    assert(names::Equal(path,"unchanged"));
    assert(names::Join("/","edici\u00f3n",path,sizeof(path)));
    assert(names::Equal(path,"/edici\u00f3n"));
    char leaf[names::vfat::MaxNameBytes+1], escaped[2041];
    unsigned n = names::EscapeName("Pieza \u00f1 \U0001f600.txt",escaped,sizeof(escaped));
    assert(n == names::Length("Pieza \\u{F1} \\u{1F600}.txt"));
    assert(names::DecodeName(escaped, leaf) && names::Equal(leaf,"Pieza \u00f1 \U0001f600.txt"));
    assert(names::DecodeName("Texto \\u{e9}.txt",leaf) && names::Equal(leaf,"Texto \u00e9.txt"));
    assert(!names::DecodeName("otro\\u{2f}file",leaf));
    assert(!names::DecodeName("\\u{D800}",leaf));
    assert(!names::DecodeName("CON",leaf));
    assert(!names::DecodeName("..",leaf));
    assert(!names::DecodeName("incompleto\\u{",leaf));
    assert(!names::DecodeName("final ",leaf));
    std::string full(255, 'A');
    assert(names::DecodeName(full.c_str(),leaf));
    full += 'A';
    assert(!names::DecodeName(full.c_str(),leaf));
    // /bin programs run by command name, never by their ELF (any case)
    char command[32] = "unchanged";
    assert(names::BinCommand("/bin","gfxdemo.elf",command,sizeof(command)) && names::Equal(command,"gfxdemo"));
    assert(names::BinCommand("/BIN/","PROCESS_.ELF",command,sizeof(command)) && names::Equal(command,"process_"));
    assert(names::BinCommand("/bin","hardware_info_app.elf",command,sizeof(command)));
    assert(!names::BinCommand("/home","gfxdemo.elf",command,sizeof(command)));
    assert(!names::BinCommand("/bin/x","gfxdemo.elf",command,sizeof(command)));
    assert(!names::BinCommand("/binary","gfxdemo.elf",command,sizeof(command)));
    assert(!names::BinCommand("/bin","gfxdemo.uelf",command,sizeof(command)));
    assert(!names::BinCommand("/bin",".elf",command,sizeof(command)));
    assert(!names::BinCommand("/bin","a b.elf",command,sizeof(command)));
    assert(!names::BinCommand("/bin","x;rm.elf",command,sizeof(command)));
    assert(!names::BinCommand("/bin","gfxdemo.elf",command,7));
}
