#ifndef KOS_MAC_H
#define KOS_MAC_H

#include <lib/libc/stdint.h>

#define KOS_MAC_SHOW         0u
#define KOS_MAC_RANDOM       1u
#define KOS_MAC_RESTORE      2u
#define KOS_MAC_UNAVAILABLE (-1)

#ifdef __cplusplus
extern "C" {
#endif

/* Run one of the MAC operations, reporting to the caller's terminal.
 * Returns 0 on success, 1 for an operational error, 2 for invalid input.
 * Changes require root, checked in the kernel; there is no arbitrary MAC input. */
int32_t kos_mac_command(uint32_t action);

#ifdef __cplusplus
}
#endif

#endif
