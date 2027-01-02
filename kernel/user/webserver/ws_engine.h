/* Web server engine: the core shared by the Ring 3 service, the `webserver`
 * command and its window (kernel/docs/webserver-engine.md).
 *
 * The engine owns configuration, state and the listeners' lifetime. It never
 * calls the system itself: everything outside it (sockets, files, clocks,
 * entropy, TLS credentials, logging, stop requests) comes through the typed
 * adapters of ws_platform, and every resource it holds is an opaque integer
 * handle given by an adapter. So the same engine runs in the Ring 3 service
 * (i386 and x86-64) and in host tests with fake adapters, and it holds no UI.
 *
 * States: it starts STOPPED with the defaults and listens on nothing until
 * ws_engine_start. A start that fails part way closes what it opened and
 * stays STOPPED. HTTPS never starts without a TLS adapter (no silent
 * downgrade to HTTP). Handlers (HTML/CSS "static" first, #628) are
 * registered by id and version; a configuration naming an unregistered or
 * incompatible handler is refused. */
#ifndef KOS_WS_ENGINE_H
#define KOS_WS_ENGINE_H

#include "ws_handler.h"

/* Version of the adapter table below. A platform built for another version
 * is refused by ws_engine_init. */
#define WS_PLATFORM_ABI 2u
enum { WS_HANDLERS_MAX = 8 };

enum ws_state { WS_STATE_STOPPED = 0, WS_STATE_RUNNING = 1 };

enum ws_log_level { WS_LOG_INFO = 0, WS_LOG_WARN = 1, WS_LOG_ERROR = 2 };

/* Sockets (#615). Non-blocking: WS_E_AGAIN when nothing is ready.
 * Addresses are IPv4 in host order. recv sets *got = 0 at end of stream.
 * send may take fewer bytes than given; after WS_E_AGAIN the caller calls
 * again with the same bytes (an adapter may have handed them over already
 * and only be waiting to report how many were taken). */
typedef struct ws_net_ops {
    int32_t (*listen)(void* ctx, uint32_t addr, uint16_t port, uint32_t backlog, ws_handle* out);
    int32_t (*accept)(void* ctx, ws_handle listener, ws_handle* out, uint32_t* peer_addr, uint16_t* peer_port);
    int32_t (*recv)(void* ctx, ws_handle conn, void* buf, uint32_t cap, uint32_t* got);
    int32_t (*send)(void* ctx, ws_handle conn, const void* buf, uint32_t len, uint32_t* sent);
    int32_t (*close)(void* ctx, ws_handle h);
} ws_net_ops;

/* Files (#617). open_root gives a read-only handle of the content root;
 * open resolves a relative path inside that root only (the adapter enforces
 * it with the filesystem, not by string prefix). Sizes and offsets are 64-bit
 * on every architecture. */
typedef struct ws_fs_ops {
    int32_t (*open_root)(void* ctx, const char* path, uint32_t length, ws_handle* out);
    int32_t (*open)(void* ctx, ws_handle root, const char* rel, uint32_t length, ws_handle* out);
    int32_t (*size)(void* ctx, ws_handle file, uint64_t* out);
    int32_t (*read)(void* ctx, ws_handle file, uint64_t offset, void* buf, uint32_t cap, uint32_t* got);
    int32_t (*close)(void* ctx, ws_handle h);
} ws_fs_ops;

/* Monotonic milliseconds for deadlines; UTC seconds for Date headers (#160). */
typedef struct ws_clock_ops {
    uint64_t (*monotonic_ms)(void* ctx);
    int32_t (*utc_seconds)(void* ctx, int64_t* out);
} ws_clock_ops;

/* Entropy (#153) for TLS and identifiers; fails rather than returning weak bytes. */
typedef struct ws_entropy_ops {
    int32_t (*fill)(void* ctx, void* buf, uint32_t length);
} ws_entropy_ops;

/* TLS (#619/#620). Optional: with no TLS adapter HTTPS cannot start.
 *
 * Credentials: a handle to a certificate chain and its key, by name. The
 * adapter loads and checks them; the engine never sees key bytes. A start
 * whose credentials fail (no entropy, malformed, key not matching) stops
 * before any listener opens, so nothing is served in clear instead.
 *
 * Sessions: the server side of TLS 1.3 over a socket accepted from the
 * HTTPS listener. The adapter does the socket I/O itself through the net
 * adapter; all calls are non-blocking (WS_E_AGAIN: call again later).
 *  - session_open: a session for `sock` (WS_E_FULL / WS_E_MEMORY when none
 *    can be set up: the caller closes the socket);
 *  - handshake: WS_OK once TLS 1.3 is negotiated; WS_E_TLS when the client
 *    is refused (another version, malformed, alert), WS_E_IO when it left;
 *  - recv/send: as the net adapter's, in application data; recv gives
 *    *got = 0 at the client's close_notify or end of stream; after
 *    WS_E_AGAIN send is called again with the same bytes;
 *  - shutdown: sends close_notify, WS_OK once it has gone out;
 *  - session_close: frees the session (no close_notify); the caller then
 *    closes the socket. */
typedef struct ws_tls_ops {
    int32_t (*open_credentials)(void* ctx, const char* name, uint32_t length, ws_handle* out);
    int32_t (*close)(void* ctx, ws_handle h);
    int32_t (*session_open)(void* ctx, ws_handle credentials, ws_handle sock, ws_handle* out);
    int32_t (*handshake)(void* ctx, ws_handle session);
    int32_t (*recv)(void* ctx, ws_handle session, void* buf, uint32_t cap, uint32_t* got);
    int32_t (*send)(void* ctx, ws_handle session, const void* buf, uint32_t len, uint32_t* sent);
    int32_t (*shutdown)(void* ctx, ws_handle session);
    int32_t (*session_close)(void* ctx, ws_handle session);
} ws_tls_ops;

/* Events. Messages are fixed engine text, never client data. Optional. */
typedef struct ws_log_ops {
    void (*event)(void* ctx, uint8_t level, int32_t code, const char* message);
} ws_log_ops;

typedef struct ws_platform {
    uint32_t abi;                   /* WS_PLATFORM_ABI */
    void* ctx;                      /* given back to every adapter call */
    const ws_net_ops* net;          /* required */
    const ws_fs_ops* fs;            /* required */
    const ws_clock_ops* clock;      /* required */
    const ws_entropy_ops* entropy;  /* required */
    const ws_tls_ops* tls;          /* optional: HTTPS needs it */
    const ws_log_ops* log;          /* optional */
    int (*stop_requested)(void* ctx);   /* optional: process asked to stop */
    void* arena;                    /* per-connection buffers, caller owned */
    uint32_t arena_size;
} ws_platform;

typedef struct ws_engine {
    uint8_t state;                  /* enum ws_state */
    uint8_t last_field;             /* enum ws_field of last_error */
    int32_t last_error;             /* last failure, WS_OK after a clean start */
    uint32_t generation;            /* accepted configurations so far */
    ws_config config;               /* the last valid configuration */
    ws_platform platform;
    ws_handle root, credentials, http_listener, https_listener;
    uint32_t handler_count;
    ws_handler handlers[WS_HANDLERS_MAX];   /* registered by the service (ws_handler.h) */
    uint8_t route_handler[WS_ROUTES_MAX];   /* registry index of each configured route */
    uint64_t started_ms;
    uint32_t starts, failed_starts, stops;
    uint32_t connections;           /* open connections (#618) */
} ws_engine;

/* Status for the command and the window; fixed IPC record like the config. */
typedef struct ws_status {
    uint8_t state;
    uint8_t last_field;
    int32_t last_error;
    uint32_t generation;
    uint32_t listen_addr;
    uint8_t expose;
    uint8_t http_listening, https_listening;
    uint16_t http_port, https_port;
    uint32_t connections;
    uint64_t uptime_ms;
    uint32_t starts, failed_starts, stops;
} ws_status;

#define WS_STATUS_WIRE_SIZE 56u

/* Checks the platform (version, required adapters) and starts STOPPED with
 * the default configuration. */
int32_t ws_engine_init(ws_engine* e, const ws_platform* platform);

/* Registers a handler while STOPPED: WS_E_VERSION for another API,
 * WS_E_DUPLICATE for an id already there, WS_E_FULL past WS_HANDLERS_MAX,
 * WS_E_HANDLER for a bad id, kind, extension list or missing operation, and
 * for a static handler that claims a code extension. */
int32_t ws_engine_register_handler(ws_engine* e, const ws_handler* handler);

/* The resources one handler may use (ws_handler.h). */
void ws_engine_handler_env(const ws_engine* e, uint8_t handler, ws_handler_env* env);

/* Replaces the configuration while STOPPED (WS_E_STATE while running; live
 * reload is #621). Invalid, naming unregistered handlers, or routing an
 * extension its handler did not declare: refused, the last valid
 * configuration stays. */
int32_t ws_engine_set_config(ws_engine* e, const ws_config* c, ws_diag* diag);
int32_t ws_engine_load_text(ws_engine* e, const char* text, size_t length, ws_diag* diag);

/* Opens the root, credentials and enabled listeners. All or nothing. */
int32_t ws_engine_start(ws_engine* e);

/* Opens the configured certificate again while RUNNING with HTTPS (#620:
 * the store's record was replaced). On success new connections use the new
 * credentials and the old handle is closed (the adapter keeps them for the
 * sessions still using them). On failure nothing changes: the old
 * credentials stay in use and the failure is returned. WS_E_STATE when the
 * engine is not running HTTPS. */
int32_t ws_engine_reload_credentials(ws_engine* e);

/* Closes every listener and handle and returns to STOPPED. Stopping a
 * stopped engine is WS_OK. Returns the first close failure, if any, but
 * always ends STOPPED with nothing held. */
int32_t ws_engine_stop(ws_engine* e);

/* One turn of the service loop: honours stop requests (connections: #618).
 * Returns the state after the turn. */
uint8_t ws_engine_poll(ws_engine* e);

void ws_engine_status(const ws_engine* e, ws_status* out);
void ws_status_encode(const ws_status* s, uint8_t out[WS_STATUS_WIRE_SIZE]);
int32_t ws_status_decode(const uint8_t* in, size_t length, ws_status* out);

#endif
