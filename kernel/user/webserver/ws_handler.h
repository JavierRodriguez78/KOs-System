/* Handler contract, version WS_HANDLER_API (#628,
 * kernel/docs/webserver-engine.md).
 *
 * A handler produces the body of one kind of resource. The core keeps
 * everything else: parsing and framing, limits, TLS, routing, the response
 * status line and headers, Content-Length, deadlines and cancellation. A
 * handler only says what it will send (ws_response_head) and then streams
 * exactly that many bytes.
 *
 * Handlers are registered in the engine by the service (never loaded from a
 * file: no .so/DLL). Requests reach them only through routes the
 * administrator configured (ws_config.routes). Two kinds:
 *  - static: files from the content root. Gets the read-only root handle and
 *    the file adapter. May never claim a code extension (.php, .cgi, ...).
 *  - dynamic: anything generated, e.g. a future Ring 3 worker broker (#629).
 *    Gets no file adapter, no root, no network and no TLS keys. */
#ifndef KOS_WS_HANDLER_H
#define KOS_WS_HANDLER_H

#include "ws_request.h"

#define WS_HANDLER_API 1u

typedef int32_t ws_handle;          /* >= 0 valid, from an adapter or a handler */
#define WS_NO_HANDLE (-1)

typedef struct ws_fs_ops ws_fs_ops; /* defined in ws_engine.h */

enum ws_handler_kind { WS_HANDLER_STATIC = 1, WS_HANDLER_DYNAMIC = 2 };

enum { WS_HANDLER_EXTS = 8 };       /* extensions one handler can declare */

/* Content types the core knows how to label. */
enum ws_content_type {
    WS_CT_HTML = 1,     /* text/html; charset=utf-8 */
    WS_CT_CSS = 2,      /* text/css; charset=utf-8 */
    WS_CT_TEXT = 3,     /* text/plain; charset=utf-8 (dynamic handlers only) */
    WS_CT_COUNT
};

/* What the handler will send. The core writes status 200, the type, the
 * length and its own security headers. It checks these fields before any
 * byte leaves: an unknown type, a type the handler's kind may not send,
 * non-zero flags or a length over the limit end the exchange with 500. */
typedef struct ws_response_head {
    uint8_t content_type;           /* enum ws_content_type */
    uint8_t flags;                  /* reserved, 0 */
    uint16_t reserved;              /* 0 */
    uint64_t content_length;        /* exact body size */
} ws_response_head;

/* What the engine lends a handler for one call. */
typedef struct ws_handler_env {
    void* platform_ctx;             /* for the fs adapter */
    const ws_fs_ops* fs;            /* static handlers only, else NULL */
    ws_handle root;                 /* static handlers only, else WS_NO_HANDLE */
    uint64_t file_bytes_max;        /* from the configuration */
} ws_handler_env;

/* open: accept the request or refuse it with a result (WS_E_NOT_FOUND 404,
 *   WS_E_FORBIDDEN or WS_E_LIMIT 403, WS_E_AGAIN or WS_E_FULL 503, anything
 *   else 500). On success it gives a job handle and fills *head.
 * read: the next bytes of the body. WS_E_AGAIN when none are ready yet;
 *   *got = 0 with WS_OK at the end. Never more than cap.
 * cancel: stop producing; may be called more than once.
 * close: release the job; called exactly once for every opened job. */
typedef struct ws_handler_ops {
    int32_t (*open)(void* ctx, const ws_handler_env* env, const ws_route_match* match,
                    const ws_request* req, ws_handle* job, ws_response_head* head);
    int32_t (*read)(void* ctx, const ws_handler_env* env, ws_handle job,
                    void* buf, uint32_t cap, uint32_t* got);
    void (*cancel)(void* ctx, const ws_handler_env* env, ws_handle job);
    void (*close)(void* ctx, const ws_handler_env* env, ws_handle job);
} ws_handler_ops;

typedef struct ws_handler {
    uint16_t api;                           /* WS_HANDLER_API */
    uint8_t kind;                           /* enum ws_handler_kind */
    uint8_t ext_count;                      /* 1..WS_HANDLER_EXTS */
    char id[WS_HANDLER_ID_MAX + 1];         /* as named in the configuration */
    char ext[WS_HANDLER_EXTS][WS_EXT_MAX + 1];  /* what routes may send it */
    const ws_handler_ops* ops;
    void* ctx;
} ws_handler;

/* Validity of an extension in configuration form (".html"). */
int ws_extension_valid(const char* ext);

#endif
