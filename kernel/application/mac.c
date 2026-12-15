#include <lib/libc/stdio.h>
#include <net/mac_cli.h>

int main(void) {
    const uint32_t action = mac_cli_action(kos_argc(), kos_argv(1));
    if (action == KOS_MAC_INVALID) {
        kos_puts((const int8_t*)KOS_MAC_USAGE);
        return 2;
    }
    const int32_t result = kos_mac_command(action);
    if (result == KOS_MAC_UNAVAILABLE) {
        kos_puts((const int8_t*)"mac: this executable needs a newer KOs kernel.\n");
        return 1;
    }
    return result;
}
