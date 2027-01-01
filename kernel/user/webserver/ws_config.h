/* Web server configuration: the versioned model shared by the engine, the
 * `webserver` command and its window (kernel/docs/webserver-engine.md).
 *
 * One model, two encodings:
 *  - text, the file an administrator edits ("format = kos-webserver 1" first);
 *  - a fixed record of WS_CONFIG_WIRE_SIZE bytes for IPC between the service
 *    and its front ends, written byte by byte in little endian, so i386 and
 *    x86-64 builds produce and accept the same bytes (no struct layout, no
 *    pointers, no host word size in it).
 *
 * Validation is strict and safe by default: nothing listens until asked,
 * loopback unless `expose` says otherwise, ports under 1024 only when allowed,
 * HTTPS only with a certificate name, a content root only inside a user's home
 * or /srv. A rejected configuration never changes the caller's last valid one.
 *
 * No system calls, no allocation, no libc: this file builds freestanding for
 * Ring 3 (i386 and x86-64) and on the host for kernel/tests/webserver. */
#ifndef KOS_WS_CONFIG_H
#define KOS_WS_CONFIG_H

/* A KOs program includes the kernel's lib/libc/stdint.h first (it comes
 * with kos/user_syscall.h), which also gives size_t */
#ifndef LIBC__STDINT_H
#include <stdint.h>
#include <stddef.h>
#endif

#define WS_CONFIG_FORMAT_NAME "kos-webserver"
#define WS_CONFIG_VERSION 1u

enum {
    WS_ROOT_MAX = 127,          /* characters of the content root */
    WS_NAME_MAX = 31,           /* characters of a certificate store name */
    WS_HANDLER_ID_MAX = 15,     /* characters of a handler id */
    WS_CONFIG_HANDLERS = 8,     /* handler ids one configuration can enable */
    WS_CONFIG_TEXT_MAX = 4096,  /* bytes of configuration text accepted */
    WS_CONFIG_LINE_MAX = 255,   /* bytes of one line */
    WS_COMPONENT_MAX = 63,      /* bytes of one path component */
    WS_ROUTES_MAX = 8,          /* routes one configuration can hold */
    WS_ROUTE_PREFIX_MAX = 63,   /* characters of a route prefix */
    WS_ROUTE_EXTS = 4,          /* extensions one route can list */
    WS_EXT_MAX = 9              /* characters of an extension, dot included (".html") */
};

/* Results. Zero is success; every failure is negative and stable, so the
 * service, the command and the window report the same number. */
enum ws_result {
    WS_OK = 0,
    WS_E_INVALID = -1,      /* bad argument or malformed value */
    WS_E_FORMAT = -2,       /* missing or unknown format/version */
    WS_E_KEY = -3,          /* unknown key */
    WS_E_DUPLICATE = -4,    /* key, handler or port given twice */
    WS_E_RANGE = -5,        /* number outside its range */
    WS_E_ROOT = -6,         /* content root outside the allowed places */
    WS_E_ADDRESS = -7,      /* listen address not usable */
    WS_E_EXPOSE = -8,       /* address and exposure disagree */
    WS_E_PORT = -9,         /* port 0, duplicate, or privileged not allowed */
    WS_E_TLS = -10,         /* HTTPS options incomplete or unsupported */
    WS_E_LIMIT = -11,       /* limits exceed the memory budget */
    WS_E_HANDLER = -12,     /* handler list empty, malformed or unknown */
    WS_E_TOO_LONG = -13,    /* text, line or value too long */
    WS_E_STATE = -14,       /* operation not allowed in this state */
    WS_E_ADAPTER = -15,     /* missing or failing platform adapter */
    WS_E_MEMORY = -16,      /* arena smaller than the configuration needs */
    WS_E_VERSION = -17,     /* incompatible contract version */
    WS_E_NOTHING = -18,     /* start with neither HTTP nor HTTPS enabled */
    WS_E_NO_ROOT = -19,     /* start without a content root */
    WS_E_FULL = -20,        /* fixed table full */
    WS_E_AGAIN = -21,       /* adapter: would block, try later */
    WS_E_NOT_FOUND = -22,   /* no such file or route (404) */
    WS_E_FORBIDDEN = -23,   /* type not served or path refused (403) */
    WS_E_METHOD = -24,      /* method not allowed (405) */
    WS_E_CANCELLED = -25,   /* exchange cancelled */
    WS_E_TIMEOUT = -26,     /* deadline passed */
    WS_E_IN_USE = -27,      /* net: that address and port already listen */
    WS_E_DENIED = -28,      /* net: the system refused (role, scope, port or user) */
    WS_E_IO = -29,          /* net: connection failed, reset or lost its interface */
    WS_E_HEADERS = -30      /* request header section over its limits (431) */
};

enum ws_expose { WS_EXPOSE_LOOPBACK = 0, WS_EXPOSE_LAN = 1, WS_EXPOSE_ALL = 2 };

/* Which setting a diagnostic is about. Stable numbers (they travel in IPC). */
enum ws_field {
    WS_F_NONE = 0, WS_F_FORMAT, WS_F_ROOT, WS_F_LISTEN, WS_F_EXPOSE,
    WS_F_HTTP, WS_F_HTTP_PORT, WS_F_HTTPS, WS_F_HTTPS_PORT, WS_F_TLS_MIN,
    WS_F_CERTIFICATE, WS_F_PRIVILEGED, WS_F_MAX_CONNECTIONS, WS_F_BUFFER,
    WS_F_REQUEST_LINE, WS_F_HEADER_BYTES, WS_F_HEADER_COUNT,
    WS_F_HEADER_TIMEOUT, WS_F_SEND_TIMEOUT, WS_F_FILE_BYTES, WS_F_HANDLERS,
    WS_F_ROUTE, WS_F_COUNT
};

/* Limits: [min, default, max]. Conservative defaults for KOs's budget;
 * #618 measures them. */
#define WS_MAX_CONNECTIONS_MIN 1u
#define WS_MAX_CONNECTIONS_DEF 4u
#define WS_MAX_CONNECTIONS_MAX 16u
#define WS_BUFFER_MIN 1024u
#define WS_BUFFER_DEF 4096u
#define WS_BUFFER_MAX 16384u
#define WS_REQUEST_LINE_MIN 64u
#define WS_REQUEST_LINE_DEF 1024u
#define WS_REQUEST_LINE_MAX 8192u
#define WS_HEADER_BYTES_MIN 512u
#define WS_HEADER_BYTES_DEF 4096u
#define WS_HEADER_BYTES_MAX 16384u
#define WS_HEADER_COUNT_MIN 1u
#define WS_HEADER_COUNT_DEF 32u
#define WS_HEADER_COUNT_MAX 64u
#define WS_HEADER_TIMEOUT_MIN 100u
#define WS_HEADER_TIMEOUT_DEF 10000u
#define WS_HEADER_TIMEOUT_MAX 60000u
#define WS_SEND_TIMEOUT_MIN 100u
#define WS_SEND_TIMEOUT_DEF 30000u
#define WS_SEND_TIMEOUT_MAX 300000u
#define WS_FILE_BYTES_MIN 1u
#define WS_FILE_BYTES_DEF (4u * 1024u * 1024u)
#define WS_FILE_BYTES_MAX (64u * 1024u * 1024u)
/* Per-connection buffers (buffer + header bytes) of all connections. */
#define WS_MEMORY_BUDGET (256u * 1024u)

#define WS_HTTP_PORT_DEF 8080u
#define WS_HTTPS_PORT_DEF 8443u
#define WS_LOOPBACK_ADDR 0x7F000001u   /* 127.0.0.1, host order */
#define WS_TLS_13 0x0304u              /* the only minimum accepted */

/* A route sends requests under `prefix` whose extension is listed to one
 * enabled handler (#628). Text form: "route = /prefix handler .ext,.ext".
 * The longest matching prefix that lists the extension wins; any other
 * extension is refused (403), so source files are never sent as content. */
typedef struct ws_route {
    char prefix[WS_ROUTE_PREFIX_MAX + 1];      /* "/" or canonical "/a/b" */
    char handler[WS_HANDLER_ID_MAX + 1];       /* one of ws_config.handlers */
    uint8_t ext_count;
    char ext[WS_ROUTE_EXTS][WS_EXT_MAX + 1];   /* ".html": dot, 1-8 of a-z 0-9 */
} ws_route;

typedef struct ws_config {
    uint32_t version;                  /* WS_CONFIG_VERSION */
    char root[WS_ROOT_MAX + 1];        /* "" = not set */
    uint32_t listen_addr;              /* IPv4, host order */
    uint8_t expose;                    /* enum ws_expose */
    uint8_t http_enabled;
    uint8_t https_enabled;
    uint8_t privileged_ports;          /* 1: ports < 1024 allowed */
    uint16_t http_port;
    uint16_t https_port;
    uint16_t tls_min;                  /* WS_TLS_13 */
    char certificate[WS_NAME_MAX + 1]; /* certificate store name (#620), "" = none */
    uint32_t max_connections;
    uint32_t buffer_bytes;
    uint32_t request_line_max;
    uint32_t header_bytes_max;
    uint32_t header_count_max;
    uint32_t header_timeout_ms;
    uint32_t send_timeout_ms;
    uint32_t file_bytes_max;
    uint8_t handler_count;
    char handlers[WS_CONFIG_HANDLERS][WS_HANDLER_ID_MAX + 1];
    uint8_t route_count;
    ws_route routes[WS_ROUTES_MAX];
} ws_config;

/* Where a rejection comes from: the result, the setting, and for text the
 * line (1-based, 0 when not from text). */
typedef struct ws_diag {
    int32_t code;
    uint16_t line;
    uint8_t field;
} ws_diag;

/* Defaults: STOPPED-safe. No root, HTTP and HTTPS off, 127.0.0.1,
 * ports 8080/8443, TLS 1.3, handler "static" (HTML/CSS) on the single
 * route "/ static .html,.htm,.css". */
void ws_config_defaults(ws_config* c);

/* Checks every rule. Returns WS_OK or the first failure (diag may be NULL). */
int32_t ws_config_validate(const ws_config* c, ws_diag* diag);

/* Parses configuration text into *out. Keys not given keep their defaults.
 * On any failure *out is left unchanged. */
int32_t ws_config_parse(const char* text, size_t length, ws_config* out, ws_diag* diag);

/* Writes the canonical text of a valid configuration (every key, fixed
 * order) with a terminating NUL. Returns the length, or a negative result
 * (WS_E_TOO_LONG when cap is too small, or the validation failure). */
int32_t ws_config_format(const ws_config* c, char* out, size_t cap);

/* Fixed IPC record: magic "KWSC", u16 version, u16 size, then the fields. */
#define WS_CONFIG_WIRE_SIZE 1316u
int32_t ws_config_encode(const ws_config* c, uint8_t out[WS_CONFIG_WIRE_SIZE]);
/* Decodes and validates; on failure *out is left unchanged. */
int32_t ws_config_decode(const uint8_t* in, size_t length, ws_config* out, ws_diag* diag);

/* Bytes of per-connection buffers a configuration needs. */
uint32_t ws_config_memory(const ws_config* c);

const char* ws_result_name(int32_t code);
const char* ws_field_name(uint8_t field);

/* The extensions of server-side code. A handler of kind static may never
 * claim them (ws_engine_register_handler), so a file of this kind is either
 * run by a dynamic handler the administrator routed to, or refused. */
int ws_is_code_extension(const char* ext);

#endif
