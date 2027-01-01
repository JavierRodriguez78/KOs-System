/* The static HTML/CSS handler, the first module of the handler contract
 * (#628). It maps the routed path to a file below the content root through
 * the read-only root handle, labels .html/.htm as HTML and .css as CSS, and
 * streams the file in bounded reads. On KOs the file adapter opens files
 * through the kernel's read-only web root (#617): exact names, served
 * types only, and reads that fail once the file changed
 * (kernel/docs/webserver-static.md). */
#ifndef KOS_WS_STATIC_H
#define KOS_WS_STATIC_H

#include "ws_handler.h"

enum { WS_STATIC_JOBS = 16 };

typedef struct ws_static_job {
    uint8_t used, cancelled;
    ws_handle file;
    uint64_t size, offset;
} ws_static_job;

typedef struct ws_static_state {
    ws_static_job jobs[WS_STATIC_JOBS];
} ws_static_state;

/* Fills the descriptor to register: id "static", kind static, extensions
 * .html .htm .css. state must outlive the engine. */
void ws_static_handler(ws_handler* out, ws_static_state* state);

#endif
