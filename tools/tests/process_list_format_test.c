#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../kernel/user/process_list_format.h"
static char output[4096];
static unsigned used;
static int capture(const char* line, unsigned size) {
    assert(used + size < sizeof(output));
    memcpy(output + used, line, size);
    used += size; output[used] = 0;
    return 1;
}
int main(void) {
    kos_user_monitor_info_t info = {0};
    info.size = sizeof(info); info.count = 2;
    info.rows[0].pid = 0x80000022u; info.rows[0].state = KOS_USER_PROC_RUNNING;
    info.rows[0].cpu = 3; info.rows[0].runtime_ticks = 4294967295u;
    strcpy(info.rows[0].name, "ps");
    info.rows[1].pid = 0x80000023u; info.rows[1].state = KOS_USER_PROC_WAITING;
    strcpy(info.rows[1].name, "peer");
    assert(kos_list_valid(&info, 0x80000022u));
    assert(kos_list_render(&info, 1001, 0, capture));
    assert(strstr(output, "UID 1001 | count 2"));
    assert(strstr(output, "2147483682 1001 3 running 4294967295 ps\n"));
    used = 0;
    assert(kos_list_render(&info, 1001, 1, capture));
    assert(strstr(output, "22 2147483682 1001 3 running 4294967295 ps\n"));
    info.rows[1].pid = info.rows[0].pid;
    assert(!kos_list_valid(&info, info.rows[0].pid));
    info.rows[1].pid = 0x80000023u; info.rows[1].state = 99;
    assert(!kos_list_valid(&info, info.rows[0].pid));
    info.rows[1].state = KOS_USER_PROC_WAITING;
    memset(info.rows[1].name, 'x', sizeof(info.rows[1].name));
    assert(!kos_list_valid(&info, info.rows[0].pid));
    info.rows[1].name[0] = 1; info.rows[1].name[1] = 0;
    assert(!kos_list_valid(&info, info.rows[0].pid));
    strcpy(info.rows[1].name, "peer");
    assert(!kos_list_valid(&info, 0x80000024u));
    info.count = 33;
    assert(!kos_list_valid(&info, info.rows[0].pid));
    puts("Process list ABI/format and malformed snapshot rejection: PASS");
}
