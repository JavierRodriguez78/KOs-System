/* Router: picks the handler for a request from the administrator's routes
 * (#628, kernel/docs/webserver-engine.md). It is separate from the parser
 * (#616), the handlers and the response transport (ws_exchange.h). */
#ifndef KOS_WS_ROUTER_H
#define KOS_WS_ROUTER_H

#include "ws_engine.h"

/* The route for req->path, or:
 *  WS_E_FORBIDDEN (403): the path is not canonical (empty, "." or ".."
 *    segments, hidden names, backslash, '%', ':', control bytes, a segment
 *    ending in '.' or ' ', an 8.3 alias like "INDEX~1.HTM"), has no
 *    extension, or no route under its prefixes lists its extension. So a
 *    .php file without an active PHP route is refused, never sent;
 *  WS_E_NOT_FOUND (404): no route prefix covers the path;
 *  WS_E_TOO_LONG (414): the path plus "index.html" does not fit.
 * A path ending in '/' means its "index.html". The longest prefix wins. */
int32_t ws_route_request(const ws_engine* e, const ws_request* req, ws_route_match* m);

#endif
