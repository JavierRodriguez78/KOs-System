#include <kos/sleep_command.h>
#include <assert.h>
#include <stdio.h>
int main(void) {
    uint32_t ms = 123;
    assert(kos_sleep_parse_ms("0", &ms) && ms == 0 && kos_sleep_ticks(ms)==0);
    assert(kos_sleep_parse_ms("1", &ms) && ms == 1 && kos_sleep_ticks(ms)==2);
    assert(kos_sleep_parse_ms("10", &ms) && ms == 10 && kos_sleep_ticks(ms)==2);
    assert(kos_sleep_parse_ms("11", &ms) && ms == 11 && kos_sleep_ticks(ms)==3);
    assert(kos_sleep_parse_ms("0001250", &ms) && ms == 1250 && kos_sleep_ticks(ms)==126);
    assert(kos_sleep_parse_ms("60000", &ms) && ms == 60000 && kos_sleep_ticks(ms)==6001);
    const char* bad[] = {"", "-1", "+1", "1x", "1 ", " 1", "60001", "4294967296",
                         "99999999999", "00000000000", "1.5", "1s"};
    for (unsigned i=0; i<sizeof(bad)/sizeof(*bad); ++i) {
        ms=123; assert(!kos_sleep_parse_ms(bad[i], &ms) && ms==123);
    }
    assert(!kos_sleep_parse_ms(NULL,&ms) && !kos_sleep_parse_ms("1",NULL));
    puts("Sleep decimal parser, bound and tick rounding: PASS");
}
