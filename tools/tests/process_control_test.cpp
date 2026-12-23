#include <kos/process_control.h>
#include <process/task_id.hpp>
#include <cassert>
#include <cstdio>
int main() {
    assert(kos_control_parse_pid("2a") == 0x8000002au);
    assert(kos_control_parse_pid("0X2A") == 0x8000002au);
    assert(kos_control_parse_pid("8000002a") == 0x8000002au);
    assert(kos_control_parse_pid("2147483690") == 0x8000002au);
    assert(kos_control_parse_pid("4294967295") == 0xffffffffu);
    const char* bad[] = {"", "0", "80000000", "2147483648", "0x", "0x100000000",
        "4294967296", "11111111111", "123456789", "1234567890", "2az", "-2a", "+2a",
        " 2a", "2a ", "0xg", "0x00000000"};
    for (const char* x : bad) assert(!kos_control_parse_pid(x));
    uint32_t next = 1;
    assert(kos::process::AllocateFreshTaskId(next) == 1 && next == 2);
    next = 0x7fffffffu;
    assert(kos::process::AllocateFreshTaskId(next) == 0x7fffffffu);
    assert(next == 0x80000000u && !kos::process::AllocateFreshTaskId(next));
    assert(next == 0x80000000u && !kos::process::AllocateFreshTaskId(next));
    std::puts("Process target parser and non-recycled task IDs: PASS");
}
