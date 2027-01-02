/* Connection service of the web server (#618, #619; kernel/docs/webserver-engine.md).
 *
 * Turns a running engine into an HTTP service: accepts connections from the
 * engine's HTTP and HTTPS listeners (taking turns when both are open) into
 * a fixed pool, reads each request with the
 * incremental parser (#616), hands it to the routed handler through an
 * exchange (#628) and streams the response back in pieces. Nothing here
 * blocks: every socket call is the adapter's non-blocking one, and one call
 * of ws_server_poll does a bounded amount of work on every connection, then
 * returns. The caller sleeps when a turn did nothing (ws_server_poll returns
 * 0): a Ring 3 loop that never sleeps starves the kernel's network worker.
 *
 * Bounds, all fixed when the server starts:
 *  - connections: max_connections from the configuration (at most
 *    WS_MAX_CONNECTIONS_MAX), each with its parser, exchange and one
 *    buffer of buffer_bytes from the engine's arena. So memory does not
 *    grow with load or file size: a file is read and sent one buffer at
 *    a time, exactly Content-Length bytes.
 *  - one more "busy" slot answers 503 (Retry-After: 1) while the pool is
 *    full; with that slot taken too, new connections wait in the kernel's
 *    backlog. Never more than max_connections + 1 sockets.
 *  - fairness: at most one new connection per turn, and the turn visits
 *    the connections from a rotating start, each for a few steps only.
 *  - deadlines (monotonic): header_timeout_ms for the request (408), and
 *    while responding send_timeout_ms without any progress (the client
 *    takes no bytes or the handler has none) plus an overall limit of
 *    send_timeout_ms + 1 s per 8 KiB of body (WS_SERVER_MIN_RATE_SHIFT). A response
 *    cut by a deadline or a client that left is closed, never padded.
 *  - ws_server_stop cancels every exchange, closes every socket and the
 *    engine's listeners and files: nothing is left open.
 *
 * HTTPS (#619): a connection from the HTTPS listener gets a TLS session from
 * the engine's TLS adapter and first completes its handshake, within the
 * same header_timeout_ms as the request. A refused or timed-out handshake
 * is closed without any answer (there is no channel to answer on); nothing
 * is ever sent in clear on that connection. After a complete response the
 * server sends close_notify (at most WS_SERVER_CLOSE_MS) before closing.
 *
 * Freestanding, no allocation, no system calls (tools/webserver_build_check.py). */
#ifndef KOS_WS_SERVER_H
#define KOS_WS_SERVER_H

#include "ws_http.h"

enum {
    WS_SERVER_SLOTS = WS_MAX_CONNECTIONS_MAX + 1,   /* the pool and the busy slot */
    WS_SERVER_STEPS = 4,            /* socket or handler steps per connection per turn */
    WS_SERVER_BUSY_MS = 2000,       /* the busy slot waits this long for a request */
    WS_SERVER_MIN_RATE_SHIFT = 13,  /* a client must take at least 2^13 = 8 KiB per second */
    WS_SERVER_CLOSE_MS = 1000       /* TLS: close_notify after a response goes out within this */
};

enum ws_conn_phase {
    WS_C_FREE = 0,
    WS_C_READING = 1,               /* the request, under its deadline */
    WS_C_SENDING = 2,               /* head, then body, one buffer at a time */
    WS_C_HANDSHAKE = 3,             /* TLS: before the request, under the same deadline */
    WS_C_CLOSING = 4                /* TLS: close_notify after a complete response */
};

/* How a connection ended (for the log callback). */
enum ws_conn_end {
    WS_END_DONE = 0,                /* the whole response was sent */
    WS_END_SILENT = 1,              /* the client left without asking anything */
    WS_END_GONE = 2,                /* the client left or reset mid-response */
    WS_END_TIMEOUT = 3,             /* a response deadline passed: cut short */
    WS_END_FAILED = 4,              /* the handler failed after the head: cut short */
    WS_END_STOPPED = 5,             /* the server stopped */
    WS_END_TLS = 6                  /* TLS: no session, handshake refused or timed out; no answer */
};

typedef struct ws_conn {
    uint8_t phase;                  /* enum ws_conn_phase */
    uint8_t busy;                   /* 1: the busy slot, answers 503 */
    uint8_t secure;                 /* 1: from the HTTPS listener, through `session` */
    uint16_t status;                /* the status sent, once SENDING */
    int32_t result;                 /* the parser's or the exchange's result */
    ws_handle sock;
    ws_handle session;              /* the TLS session, WS_NO_HANDLE for HTTP */
    uint32_t number;                /* connections accepted before this one + 1 */
    uint64_t opened_ms;
    uint64_t read_deadline_ms;
    uint64_t progress_ms;           /* last byte taken by the client or given by the handler */
    uint64_t send_deadline_ms;      /* the overall response limit */
    uint64_t body;                  /* body bytes taken by the client */
    uint8_t* buf;                   /* buffer_bytes from the arena (the busy slot: its own) */
    uint32_t cap, len, off;         /* bytes waiting in buf: [off, len) */
    uint32_t head_left;             /* of those, head bytes not yet sent */
    ws_http_parser parser;
    ws_exchange x;
} ws_conn;

/* Aggregate counters, never reset while the server exists. */
typedef struct ws_server_stats {
    uint32_t accepted;              /* connections taken from the listener */
    uint32_t responses;             /* responses whose head was sent */
    uint32_t status_2xx, status_4xx, status_5xx;
    uint32_t busy;                  /* 503 answered by the busy slot */
    uint32_t timeouts;              /* 408 and responses cut by a deadline */
    uint32_t gone;                  /* clients that left mid-response or silently */
    uint32_t failed;                /* handler failures after the head */
    uint32_t open, peak;            /* sockets open now, most at once */
    uint32_t tls_handshakes;        /* TLS 1.3 handshakes completed */
    uint32_t tls_refused;           /* HTTPS connections ended before a request: WS_END_TLS */
    uint64_t body_bytes;            /* body bytes the clients took */
} ws_server_stats;

/* One finished connection, for the service's log. */
typedef struct ws_conn_result {
    uint32_t number;
    uint16_t status;                /* 0: no response */
    int32_t result;                 /* why: the parser's or the exchange's result */
    uint8_t end;                    /* enum ws_conn_end */
    uint8_t busy;
    uint8_t secure;
    uint64_t body;
    uint64_t elapsed_ms;
} ws_conn_result;

typedef void (*ws_conn_done_fn)(void* ctx, const ws_conn_result* r);

typedef struct ws_server {
    ws_engine* engine;
    uint32_t slots;                 /* pool size: max_connections */
    uint32_t next;                  /* where the next turn starts */
    uint8_t running;
    uint8_t accept_failed;          /* a listener failed: no more accepts */
    uint8_t accept_turn;            /* both listeners open: whose turn (1: HTTPS) */
    uint32_t accept_limit;          /* 0: none; else no accept once this many (the caller sets it) */
    int32_t listener_error;
    ws_conn_done_fn done;
    void* done_ctx;
    ws_server_stats stats;
    ws_request request;             /* scratch: one request is routed at a time */
    uint8_t busy_buf[WS_HTTP_ERROR_MAX];
    ws_conn conns[WS_SERVER_SLOTS];
} ws_server;

/* Starts serving on an engine that is RUNNING with an HTTP or HTTPS
 * listener (HTTPS: with its credentials and TLS adapter). done, optional,
 * hears about every finished connection. WS_E_STATE when the engine is not
 * running or has no listener; WS_E_MEMORY when its arena is smaller than
 * the pool needs. */
int32_t ws_server_start(ws_server* s, ws_engine* e, ws_conn_done_fn done, void* done_ctx);

/* One turn: honours the engine's stop request, accepts at most one
 * connection (none once accept_limit connections were accepted), advances
 * every connection a few steps. Returns how many steps
 * made progress: 0 means nothing was ready, and the caller should sleep a
 * little before the next turn. After a stop request (or with the server
 * stopped) it returns 0 and ws_server_running is 0. */
uint32_t ws_server_poll(ws_server* s);

int ws_server_running(const ws_server* s);

/* Ends every connection (exchanges cancelled, sockets closed) and stops
 * the engine (listeners, root, credentials). Idempotent. */
void ws_server_stop(ws_server* s);

#endif
