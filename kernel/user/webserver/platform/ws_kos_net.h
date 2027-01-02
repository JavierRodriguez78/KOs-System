/* KOs socket adapter of the web server engine (#615): ws_net_ops over the
 * provisional Ring 3 TCP calls (kos/user_tcp.h) of the web server role.
 *
 * Kept out of the engine's own directory on purpose: the engine makes no
 * system calls (tools/webserver_build_check.py); this adapter is the
 * platform side. The calls come through ws_kos_sys, so the host test
 * (kernel/tests/webserver/test_ws_kos_net.c) drives the same code against
 * a fake kernel.
 *
 * The kernel queues every operation on a handle and answers it through
 * POLL, one operation at a time per handle. The adapter turns that into the
 * engine's non-blocking calls: accept, recv and send leave one operation in
 * flight and return WS_E_AGAIN until it answers (#618: a send hands up to
 * KOS_USER_TCP_MAX_BYTES to the kernel, which copies them, and the call
 * after the answer reports how many it took, so the caller passes the same
 * bytes again after WS_E_AGAIN); listen and close wait a bounded time for
 * their answer (the TCP worker serves each within one 10 ms round).
 * Handles given to the engine are small table indexes, never the kernel's
 * handles. */
#ifndef KOS_WS_KOS_NET_H
#define KOS_WS_KOS_NET_H

/* The kernel ABI first: its stdint.h then stands for the engine's */
#include <kos/user_tcp.h>
#include "../ws_engine.h"

typedef struct ws_kos_sys {
    int32_t (*listen)(uint32_t address, uint32_t port);
    int32_t (*connect)(uint32_t address, uint32_t port, uint32_t ms);
    int32_t (*accept)(uint32_t listener, uint32_t ms);
    int32_t (*read)(uint32_t stream, uint32_t ms, uint32_t count);
    int32_t (*write)(uint32_t stream, const void* bytes, uint32_t count);
    int32_t (*poll)(uint32_t handle, kos_user_tcp_result_t* out);
    int32_t (*close)(uint32_t handle);
    int32_t (*cancel)(uint32_t handle);
    void (*sleep_ms)(uint32_t ms);
} ws_kos_sys;

enum {
    WS_KOS_HANDLES = 8,
    WS_KOS_WAIT_MS = 2000,          /* listen, send, connect and close answers */
    WS_KOS_CONNECT_MS = 1500,       /* the kernel's connect deadline, within the wait */
    WS_KOS_ACCEPT_MS = 5000,        /* one accept in flight; renewed on timeout */
    WS_KOS_STEP_MS = 10
};

enum ws_kos_kind { WS_KOS_FREE = 0, WS_KOS_LISTENER = 1, WS_KOS_STREAM = 2 };
enum ws_kos_flight { WS_KOS_IDLE = 0, WS_KOS_READING = 1, WS_KOS_ACCEPTING = 2, WS_KOS_WRITING = 3 };

typedef struct ws_kos_conn {
    int32_t kernel;                 /* the kernel's handle, > 0 while used */
    uint8_t kind, flight, eof;
    uint16_t have, offset;          /* bytes read ahead and not yet given */
    uint16_t writing;               /* bytes of the queued write */
    uint8_t buf[KOS_USER_TCP_MAX_BYTES];
} ws_kos_conn;

typedef struct ws_kos_net {
    const ws_kos_sys* sys;
    ws_kos_conn conns[WS_KOS_HANDLES];
    kos_user_tcp_result_t reply;
} ws_kos_net;

void ws_kos_net_init(ws_kos_net* net, const ws_kos_sys* sys);
/* The engine's socket table; its ctx is the ws_kos_net. */
extern const ws_net_ops ws_kos_net_ops;
/* A loopback client stream to the role's own listener (a health check).
 * The kernel allows only 127.0.0.1 and that listener's port. */
int32_t ws_kos_connect(ws_kos_net* net, uint32_t address, uint16_t port, ws_handle* out);
/* KOS_SC_E_* to WS_E_*; zero and positive values stay as they are. */
int32_t ws_kos_error(int32_t status);

#endif
