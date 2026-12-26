#ifndef KOS_WEB_RENDERER_H
#define KOS_WEB_RENDERER_H
#include <kos/user_syscall.h>
#include <kos/web_render_ipc.h>

/* Versioned copy-only laboratory response. No pointers, handles, HTML or
 * terminal commands cross this boundary. IDs are assigned by the broker. */
#define KOS_WEB_RENDER_VERSION 1u
#define KOS_WEB_RENDER_REPLY_BYTES 28u
#define KOS_WEB_RENDER_OK 0u
#define KOS_WEB_RENDER_INVALID 1u
typedef struct kos_web_render_reply {
    uint32_t version, document, origin, status, nodes, text_bytes, styled_nodes;
} kos_web_render_reply_t;

#ifdef __cplusplus
static_assert(sizeof(kos_web_render_reply_t) == KOS_WEB_RENDER_REPLY_BYTES);
#else
_Static_assert(sizeof(kos_web_render_reply_t) == KOS_WEB_RENDER_REPLY_BYTES, "renderer reply layout");
#endif

static inline int kos_web_render_reply_valid(const kos_web_render_reply_t* r,
                                             uint32_t document, uint32_t origin) {
    if (!r || !document || !origin || r->version != KOS_WEB_RENDER_VERSION ||
        r->document != document || r->origin != origin) return 0;
    if (r->status == KOS_WEB_RENDER_INVALID)
        return !r->nodes && !r->text_bytes && !r->styled_nodes;
    return r->status == KOS_WEB_RENDER_OK && r->nodes >= 1u && r->nodes <= 192u &&
           r->text_bytes >= 1u && r->text_bytes <= 8192u && r->styled_nodes == r->nodes;
}

/* Default deny, including unknown/future opcodes. Only the typed reply,
 * process-local progression and ABI discovery remain available. */
static inline int kos_web_renderer_allows(uint32_t op) {
    switch (op) {
    case KOS_SC_GET_ABI_INFO: case KOS_SC_YIELD: case KOS_SC_EXIT:
    case KOS_SC_SLEEP_TICKS: case KOS_SC_UPTIME: case KOS_SC_WEB_RENDER_REPLY:
    /* KOs Browser's renderer (#171): its channel only (kos/web_render_ipc.h) */
    case KOS_SC_WEB_IPC_SEND: case KOS_SC_WEB_IPC_RECV: case KOS_SC_WEB_IPC_FRAME:
        return 1;
    default: return 0;
    }
}
#endif
