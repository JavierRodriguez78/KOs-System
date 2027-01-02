/* HTTP/1.1 server side, read only (#616, kernel/docs/webserver-engine.md).
 *
 * The parser reads one request per connection (RFC 9110, RFC 9112) and
 * fills a ws_request for the router; the writer builds the status line and
 * headers, and the fixed error responses. It is separate from the
 * browser's HTTP client and shares no code with it.
 *
 * What is accepted, strictly:
 *  - GET and HEAD. Any other valid method is 405 (with Allow: GET, HEAD).
 *  - origin-form targets only: "/path" or "/path?query". No absolute-form
 *    (proxies), no "*", no fragment. The path is percent-decoded once.
 *    A decoded '/', NUL or control byte is refused, so a path has exactly
 *    one meaning. The query stays encoded.
 *  - HTTP/1.0 and HTTP/1.x. Exactly one valid Host header, also for 1.0.
 *  - CRLF line endings only. No obsolete line folding, no space before
 *    ':'. Values are visible ASCII, UTF-8 bytes, spaces and tabs: a bare
 *    CR or LF inside a line is an error, never a new header.
 *  - No request body: Transfer-Encoding is refused, and Content-Length is
 *    accepted only once and only as 0. So the end of the header section
 *    is the end of the request. Bytes after it (pipelining) are not read:
 *    the response is sent with Connection: close and the connection ends.
 *    Upgrade, Expect and Connection options are ignored.
 *
 * Errors are decided at the first offending byte, so the outcome does not
 * depend on how the bytes were split into packets. Every error closes the
 * connection. The writer never puts client text in a response.
 *
 * Freestanding, no allocation, no system calls: builds for i386 and x86-64
 * Ring 3 and on the host (kernel/tests/webserver/test_ws_http.c). */
#ifndef KOS_WS_HTTP_H
#define KOS_WS_HTTP_H

#include "ws_exchange.h"

enum {
    WS_HTTP_METHOD_MAX = 16,    /* characters of a method token */
    WS_HTTP_HOST_MAX = 255,     /* characters of the Host value */
    WS_HTTP_DATE_LEN = 29,      /* "Sun, 06 Nov 1994 08:49:37 GMT" */
    WS_HTTP_HEAD_MAX = 512,     /* a buffer this big holds any response head */
    WS_HTTP_ERROR_MAX = 640     /* ... and any error response, body included */
};

/* The limits of one request, from the configuration. */
typedef struct ws_http_limits {
    uint32_t request_line_max;  /* bytes of the request line, CRLF excluded */
    uint32_t header_bytes_max;  /* bytes after the request line, final CRLF included */
    uint32_t header_count_max;  /* header lines */
} ws_http_limits;

void ws_http_limits_from(const ws_config* c, ws_http_limits* out);

enum ws_http_phase { WS_HP_READING = 0, WS_HP_DONE = 1, WS_HP_FAILED = 2 };

typedef struct ws_http_parser {
    ws_http_limits limits;
    uint8_t phase;              /* enum ws_http_phase */
    uint8_t secure;             /* 1: the connection is TLS */
    uint8_t method;             /* enum ws_method, 0 while unknown or unsupported */
    uint8_t version_minor;      /* HTTP/1.x */
    int32_t result;             /* WS_OK or the failure, once not READING */
    /* measured while reading */
    uint32_t consumed;          /* bytes taken from the connection */
    uint32_t line_bytes;        /* of the request line */
    uint32_t header_bytes;      /* of the header section */
    uint32_t header_count;
    /* the request so far */
    uint16_t path_length, query_length, host_length;
    uint8_t has_query;
    char path[WS_PATH_MAX + 1];         /* decoded */
    char query[WS_QUERY_MAX + 1];       /* raw */
    char host[WS_HTTP_HOST_MAX + 1];    /* as sent, trailing whitespace removed */
    /* internal */
    uint8_t state, lead_seen, pct, pct_high;
    uint8_t method_length, version_length, name_kind, host_count;
    uint8_t length_count, length_digits, length_nonzero, length_bad, length_trailing;
    uint16_t name_length;
    char method_text[WS_HTTP_METHOD_MAX + 1];
    char version[9];
    char name[18];              /* lowercase start of the header name */
} ws_http_parser;

/* Ready for a new request. */
void ws_http_begin(ws_http_parser* p, const ws_http_limits* limits, uint8_t secure);

/* Reads bytes from the connection. Returns:
 *  WS_E_AGAIN  all taken (*used = length), the request is not complete yet;
 *  WS_OK       the request is complete. *used counts its bytes; the rest
 *              is not read (see pipelining above);
 *  < 0         it failed: answer ws_http_request_status(result) and close.
 * Once the parser has finished, it returns the same result, *used = 0. */
int32_t ws_http_feed(ws_http_parser* p, const void* data, uint32_t length, uint32_t* used);

/* The client closed its side. WS_E_CANCELLED if it sent nothing (no
 * response), WS_E_INVALID for a partial request (400). */
int32_t ws_http_end_of_input(ws_http_parser* p);

/* The header deadline passed (header_timeout_ms): WS_E_TIMEOUT (408). */
int32_t ws_http_expire(ws_http_parser* p);

/* The normalized request once ws_http_feed returned WS_OK. WS_E_TOO_LONG
 * (414) past WS_PARAMS_MAX query parameters, WS_E_STATE before the end. */
int32_t ws_http_request(const ws_http_parser* p, ws_request* out);

/* Status for a parser result: 400, 405, 408, 414, 431; 0 = close silently. */
uint16_t ws_http_request_status(int32_t result);

/* "OK", "Not Found", ... for the statuses this server sends; NULL otherwise. */
const char* ws_http_reason(uint16_t status);

/* IMF-fixdate of a UTC time (seconds since 1970, 0 .. year 9999), NUL
 * terminated. WS_E_RANGE outside that span. */
int32_t ws_http_format_date(int64_t utc, char out[WS_HTTP_DATE_LEN + 1]);

/* A 200 head: type (enum ws_content_type), exact length, Connection: close
 * and the security headers; Date when has_date. Returns its length, or
 * WS_E_TOO_LONG when cap is too small, WS_E_INVALID for a bad type. Used
 * for GET and HEAD alike: a HEAD response has the same head and no body. */
int32_t ws_http_write_head(uint8_t content_type, uint64_t content_length,
                           int has_date, int64_t utc, char* out, size_t cap);

/* A complete error response: head plus a fixed text/plain body such as
 * "404 Not Found\n" (no body for HEAD; same Content-Length). 405 carries
 * Allow: GET, HEAD; 503 carries Retry-After: 1. WS_E_INVALID for a status this server does not send. */
int32_t ws_http_write_error(uint16_t status, uint8_t method,
                            int has_date, int64_t utc, char* out, size_t cap);

/* The response to an exchange just begun (ws_exchange_begin): its 200 head
 * when it succeeded, otherwise the error response for its result. */
int32_t ws_http_exchange_head(const ws_exchange* x, int has_date, int64_t utc,
                              char* out, size_t cap);

#endif
