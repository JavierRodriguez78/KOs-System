#ifndef KOS_MAC_CLI_H
#define KOS_MAC_CLI_H

#include <kos/mac.h>

#define KOS_MAC_USAGE "Usage: mac [random|restore]\n"
#define KOS_MAC_INVALID 3u

static inline int mac_cli_equal(const int8_t* a, const char* b) {
    if (!a) return 0;
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static inline uint32_t mac_cli_action(int32_t argc, const int8_t* arg) {
    if (argc == 1) return KOS_MAC_SHOW;
    if (argc == 2 && mac_cli_equal(arg, "random")) return KOS_MAC_RANDOM;
    if (argc == 2 && mac_cli_equal(arg, "restore")) return KOS_MAC_RESTORE;
    return KOS_MAC_INVALID;
}

#endif
