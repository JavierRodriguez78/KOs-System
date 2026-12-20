#include <kos/kcurses.h>
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
int main(void) {
    kos_kcurses_t s;
    kcurses_begin(&s, 3, 2, 0x07);
    CHECK(s.width == 3 && s.height == 2 && s.cells[0] == 0x0720);
    CHECK(kcurses_text(&s, 1, 0, "abcd", 0x2f) == 3);
    CHECK(s.cells[1] == 0x2f61 && s.cells[2] == 0x2f62 && s.cells[3] == 0x0720);
    kcurses_put(&s, 0, 1, '\n', 0x70);
    CHECK(s.cells[KOS_TOP_COLS] == 0x703f);
    kcurses_fill(&s, 1, 0x3f);
    CHECK(s.cells[KOS_TOP_COLS] == 0x3f20 && s.cells[KOS_TOP_COLS + 2] == 0x3f20);
    CHECK(s.cells[KOS_TOP_COLS + 3] == 0x0720);
    kcurses_begin(&s, 900, 900, 0);
    CHECK(s.width == KOS_TOP_COLS && s.height == KOS_TOP_ROWS);
    CHECK(kcurses_number(&s, 0, 0, 4294967295u, 7) == 10);
    CHECK((s.cells[0] & 255u) == '4' && (s.cells[9] & 255u) == '5');
    CHECK(kcurses_text(&s, 0xffffffffu, 0xffffffffu, "outside", 7) == 0xffffffffu);
    return 0;
}
