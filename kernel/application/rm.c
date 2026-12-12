// rm: delete files. Files under /bin (the system's programs) are refused.
#include <lib/libc/stdio.h>
#include <lib/libc/stdint.h>
#include <lib/libc/string.h>

int main(void) {
    const int32_t argc = kos_argc();
    if (argc < 2) {
        kos_puts((const int8_t*)"Usage: rm FILE...\n");
        return 1;
    }
    int status = 0;
    for (int32_t i = 1; i < argc; ++i) {
        const int8_t* path = kos_argv(i);
        if (!path || !path[0]) continue;
        const int32_t r = kos_remove(path);
        if (r == 0) continue;
        status = 1;
        if (r == -2)      kos_printf((const int8_t*)"rm: %s: /bin holds the system's programs\n", path);
        else if (r == -3) kos_printf((const int8_t*)"rm: %s: is a directory\n", path);
        else              kos_printf((const int8_t*)"rm: %s: no such file\n", path);
    }
    return status;
}
