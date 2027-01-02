/* Response transport between a handler and the connection (#628,
 * kernel/docs/webserver-engine.md).
 *
 * One exchange is one request: route it, open the handler, check what the
 * handler says it will send, then pull exactly that many bytes under the
 * deadline, or cancel. The connection code (#618) writes the status line
 * and headers from ws_exchange.head and the bytes ws_exchange_read gives;
 * the handler never touches the socket. */
#ifndef KOS_WS_EXCHANGE_H
#define KOS_WS_EXCHANGE_H

#include "ws_router.h"

enum ws_exchange_state {
    WS_X_IDLE = 0, WS_X_STREAMING = 1, WS_X_DONE = 2, WS_X_FAILED = 3, WS_X_CANCELLED = 4
};

typedef struct ws_exchange {
    uint8_t state;              /* enum ws_exchange_state */
    uint8_t method;
    uint8_t handler;            /* registry index, valid once routed */
    uint8_t reserved;
    int32_t result;             /* why it failed or was cancelled */
    ws_handle job;
    uint64_t sent;              /* body bytes given so far */
    uint64_t deadline_ms;       /* monotonic; while the handler has no bytes ready:
                                 * send_timeout_ms after it first said so, 0 otherwise */
    ws_response_head head;      /* checked metadata, valid from STREAMING/DONE */
    ws_route_match match;
} ws_exchange;

/* Routes and opens. WS_OK: STREAMING (GET with a body) or DONE (HEAD, or
 * an empty body; the job is already closed). Otherwise FAILED, nothing left
 * open, and the result says why (ws_http_status turns it into a status). */
int32_t ws_exchange_begin(ws_engine* e, const ws_request* req, ws_exchange* x);

/* The next body bytes, at most cap. WS_OK with *got = 0 once the body is
 * complete; WS_E_AGAIN when the handler has none yet. A handler that sends
 * more or fewer bytes than announced, fails, or keeps answering WS_E_AGAIN
 * for longer than send_timeout_ms ends the exchange (FAILED, job cancelled
 * and closed) and its result is returned: the connection must then be
 * closed, never padded. The deadline measures the handler only: time the
 * connection spends waiting for a slow client between reads is the
 * connection's own limit (ws_server.h), so a large file is not cut short. */
int32_t ws_exchange_read(ws_engine* e, ws_exchange* x, void* buf, uint32_t cap, uint32_t* got);

/* Cancels a streaming exchange (client gone, server stopping). Idempotent. */
void ws_exchange_cancel(ws_engine* e, ws_exchange* x);

/* HTTP status for a result: 200, 400, 403, 404, 405, 414, 431, 500, 503. */
uint16_t ws_http_status(int32_t result);

#endif
