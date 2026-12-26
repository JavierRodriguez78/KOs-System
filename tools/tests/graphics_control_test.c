#include <kos/graphics_control.h>
#define CHECK(x) do { if(!(x))return __LINE__; } while(0)
int main(void) {
    uint32_t color=0;
    CHECK(kos_graphics_color("000000",&color)&&color==0xff000000u);
    CHECK(kos_graphics_color("0xAbCdEf",&color)&&color==0xffabcdefu);
    CHECK(kos_graphics_color("FFFFFF",&color)&&color==0xffffffffu);
    CHECK(!kos_graphics_color("",&color));
    CHECK(!kos_graphics_color("0x",&color));
    CHECK(!kos_graphics_color("12345",&color));
    CHECK(!kos_graphics_color("1234567",&color));
    CHECK(!kos_graphics_color("12345G",&color));
    CHECK(!kos_graphics_color("123456 ",&color));
    CHECK(!kos_graphics_color(0,&color));
    CHECK(!kos_graphics_color("123456",0));
    CHECK(kos_cursor_parse(1,0,0)==KOS_CURSOR_QUERY);
    CHECK(kos_cursor_parse(2,"crosshair",0)==KOS_CURSOR_INVALID);
    CHECK(kos_cursor_parse(3,"crosshair","--confirm")==KOS_CURSOR_CROSSHAIR);
    CHECK(kos_cursor_parse(3,"triangle","--confirm")==KOS_CURSOR_TRIANGLE);
    CHECK(kos_cursor_parse(4,"triangle","--confirm")==KOS_CURSOR_INVALID);
    CHECK(kos_cursor_parse(3,"crosshair","yes")==KOS_CURSOR_INVALID);
    CHECK(kos_cursor_parse(3,"triangle",0)==KOS_CURSOR_INVALID);
    CHECK(kos_cursor_parse(3,"other","--confirm")==KOS_CURSOR_INVALID);
    CHECK(!kos_cursor_mutation(KOS_CURSOR_QUERY)&&!kos_cursor_mutation(255));
    CHECK(kos_cursor_mutation(KOS_CURSOR_CROSSHAIR)&&kos_cursor_mutation(KOS_CURSOR_TRIANGLE));
    return 0;
}
