#ifndef KOS_USER_TCP_INVENTORY_H
#define KOS_USER_TCP_INVENTORY_H
#include <lib/libc/stdint.h>
/* Experimental, read-only view. No handles, owners, PCBs or payloads. */
#define KOS_SC_TEST_TCP_INVENTORY 59
#define KOS_TCP_INVENTORY_CAPACITY 4u
#define KOS_TCP_LISTENING 1u
#define KOS_TCP_ESTABLISHED 2u
#define KOS_TCP_CLOSE_WAIT 3u
typedef struct kos_user_tcp_row {
    uint32_t state;
    uint32_t local_ipv4, remote_ipv4; /* host-order IPv4 */
    uint16_t local_port, remote_port;
    uint32_t receive_bytes, send_bytes;
} kos_user_tcp_row_t;
typedef struct kos_user_tcp_inventory {
    uint32_t size, count;
    kos_user_tcp_row_t rows[KOS_TCP_INVENTORY_CAPACITY];
} kos_user_tcp_inventory_t;
#ifdef __cplusplus
static_assert(sizeof(kos_user_tcp_inventory_t) == 104, "TCP inventory ABI");
#else
_Static_assert(sizeof(kos_user_tcp_inventory_t) == 104, "TCP inventory ABI");
#endif
#endif
