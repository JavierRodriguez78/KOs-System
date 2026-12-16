#include <lib/command_line.hpp>

using namespace kos::lib::command_line;
static bool equal(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
int main() {
    char words[Capacity];
    const char* args[MaxArgs];
    const char* raw = "";
    if (Parse(" \t", words, args) != 0) return 1;
    if (Parse(R"(  mv "edici\u{f3}n 1.txt" 'Mi directorio'/PLAIN.TXT)", words, args, &raw) != 3 ||
        !equal(args[0], "mv") || !equal(args[1], "edición 1.txt") ||
        !equal(args[2], "Mi directorio/PLAIN.TXT") || *raw != '"') return 2;
    if (Parse(R"(cat "a'b.txt" a\ b.txt "\u{1f600}.txt" "")", words, args) != 5 ||
        !equal(args[1], "a'b.txt") || !equal(args[2], "a b.txt") ||
        !equal(args[3], "😀.txt") || args[4][0]) return 3;
    if (Parse("rm 'file", words, args) != InvalidQuote ||
        Parse(R"(cat "\u{d800}")", words, args) != InvalidUnicodeEscape ||
        Parse(R"(cat "\u{0}")", words, args) != InvalidUnicodeEscape) return 4;
    if (Parse("x a b c d e f g h i j k l m n o", words, args) != MaxArgs ||
        Parse("x a b c d e f g h i j k l m n o p", words, args) != TooMany) return 5;
    char limit[Capacity+1];
    for (unsigned i=0; i<Capacity; ++i) limit[i] = 'x';
    limit[Capacity] = 0;
    if (Parse(limit, words, args) != TooLong) return 6;
    limit[Capacity-1] = 0;
    if (Parse(limit, words, args) != 1 || !equal(args[0], limit)) return 7;
    if (Parse(R"(kcc "a'b c" \u{f3})", words, args, nullptr, Syntax::LegacyRun) != 3 ||
        !equal(args[1], "a'b c") || !equal(args[2], R"(\u{f3})")) return 8;
    return 0;
}
