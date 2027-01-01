/* The static HTML/CSS handler, the first module of the handler contract
 * (#628). It maps the routed path to a file below the content root through
 * the read-only root handle, labels .html/.htm as HTML and .css as CSS, and
 * streams the file in bounded reads. #617 hardens it (decoding, UTF-8,
 * concurrent changes and the full set of refused paths). */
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
