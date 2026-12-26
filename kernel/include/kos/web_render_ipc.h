#ifndef KOS_WEB_RENDER_IPC_H
#define KOS_WEB_RENDER_IPC_H
/* KOs Browser and its isolated renderer (#171, phase 2): the channel
 * between them (kernel/docs/browser-renderer-ipc.md).
 *
 * The browser keeps the window, the address bar, history and the network.
 * For each document it asks the kernel for a fresh renderer process
 * (KOS_SC_WEB_IPC_OPEN), which has no files, network, window or console.
 * Both sides exchange copied messages (at most KOS_WEB_IPC_SLOTS in flight
 * each way, KOS_WEB_IPC_PAYLOAD bytes each) and the renderer hands over one
 * pending frame of the page. The kernel checks sizes, directions and the
 * document's generation; it never reads HTML or pixels. */
#include <kos/user_syscall.h>

#define KOS_SC_WEB_IPC_OPEN   102  /* browser: a new renderer; returns its generation */
#define KOS_SC_WEB_IPC_SEND   103  /* either side: ebx message, ecx bytes */
#define KOS_SC_WEB_IPC_RECV   104  /* either side: ebx buffer, ecx capacity; returns bytes */
#define KOS_SC_WEB_IPC_FRAME  105  /* renderer: put pixels; browser: take them */

#define KOS_WEB_IPC_VERSION   1u
#define KOS_WEB_IPC_PAYLOAD   16384u
#define KOS_WEB_IPC_SLOTS     2u
#define KOS_WEB_FRAME_MAX_W   1280u
#define KOS_WEB_FRAME_MAX_H   800u
#define KOS_WEB_DOC_MAX       262144u  /* document bytes the browser sends */

typedef struct kos_web_ipc_header {
    uint32_t version;     /* KOS_WEB_IPC_VERSION */
    uint32_t type;        /* KOS_WEB_MSG_* */
    uint32_t generation;  /* set by the kernel on delivery, never trusted from the sender */
    uint32_t length;      /* payload bytes after the header */
} kos_web_ipc_header_t;
#define KOS_WEB_IPC_MESSAGE (sizeof(kos_web_ipc_header_t) + KOS_WEB_IPC_PAYLOAD)

/* Browser -> renderer */
#define KOS_WEB_MSG_LOAD      1u   /* kos_web_load_t */
#define KOS_WEB_MSG_DATA      2u   /* document bytes */
#define KOS_WEB_MSG_END       3u   /* no payload: build the page */
#define KOS_WEB_MSG_VIEW      4u   /* kos_web_view_t */
#define KOS_WEB_MSG_INPUT     5u   /* kos_web_input_t */
/* Renderer -> browser */
#define KOS_WEB_MSG_STATE     16u  /* kos_web_state_t */
#define KOS_WEB_MSG_NAVIGATE  17u  /* the href of an activated link, as text */

#define KOS_WEB_DOC_BUILTIN   1u   /* a kos:/ page the renderer carries */
#define KOS_WEB_DOC_HTML      2u
#define KOS_WEB_DOC_TEXT      3u   /* text/plain: shown preformatted */
#define KOS_WEB_CHARSET_UTF8  0u
#define KOS_WEB_CHARSET_LATIN1 1u
#define KOS_WEB_URL_MAX       1232u

typedef struct kos_web_load {
    uint32_t kind, charset, total, cut;  /* cut: the browser dropped bytes past KOS_WEB_DOC_MAX */
    uint64_t utc_ms;                     /* the time for the page's Date, 0 when unknown (#162) */
    char url[KOS_WEB_URL_MAX];           /* NUL-terminated; kos:/ path for built-in pages */
} kos_web_load_t;

typedef struct kos_web_view {
    int32_t width, height;   /* the page's viewport, in pixels */
    uint32_t focused;        /* the browser's focus is on the page: draw the focused link */
    uint32_t reserved;
} kos_web_view_t;

#define KOS_WEB_INPUT_SCROLL_TO 1u  /* a */
#define KOS_WEB_INPUT_SCROLL_BY 2u  /* a */
#define KOS_WEB_INPUT_SCROLL_END 3u
#define KOS_WEB_INPUT_TAB       4u  /* a: 1 backwards; b: 1 entering the page from the toolbar */
#define KOS_WEB_INPUT_CLICK     5u  /* a, b: viewport coordinates */
#define KOS_WEB_INPUT_ACTIVATE  6u  /* the focused link */
#define KOS_WEB_INPUT_FOCUS_TOP 7u  /* the focus leaves the page */
typedef struct kos_web_input {
    uint32_t seq, kind;
    int32_t a, b;
} kos_web_input_t;

#define KOS_WEB_STATE_OK            0u
#define KOS_WEB_STATE_DOC_BUDGET    1u  /* the document did not fit */
#define KOS_WEB_STATE_LAYOUT_BUDGET 2u
#define KOS_WEB_STATE_NOT_FOUND     3u  /* no such built-in page */
#define KOS_WEB_STATE_LOADING       4u  /* not built yet */
typedef struct kos_web_state {
    uint32_t status, cut;       /* cut: shown without its end */
    uint32_t input_seq;         /* the last input handled */
    uint32_t focus;             /* focused link (1-based), 0 none */
    uint32_t left_page;         /* the last TAB went past the page's links */
    int32_t scroll, max_scroll;
    uint32_t frame_seq;         /* the frame that shows this state */
    char title[96];
    /* The page's scripts (#162, kernel/docs/browser-js.md) */
    uint32_t scripts;           /* inline classic scripts to run (built-in pages only, for now) */
    uint32_t scripts_ran;       /* ... that ran to their end */
    uint32_t scripts_skipped;   /* not run: a web page's, external (src=) and module scripts */
    uint32_t script_result;     /* KOS_WEB_SCRIPT_* */
    char script_message[128];   /* why the first one that did not run to its end stopped */
} kos_web_state_t;
#define KOS_WEB_SCRIPT_NONE     0u  /* no scripts, or all ran */
#define KOS_WEB_SCRIPT_PENDING  1u  /* not run yet */
#define KOS_WEB_SCRIPT_THROWN   2u  /* one threw: the others still ran */
#define KOS_WEB_SCRIPT_TIME     3u  /* stopped at the page's time limit */
#define KOS_WEB_SCRIPT_MEMORY   4u  /* stopped at the page's memory limit */
#define KOS_WEB_SCRIPT_BROKEN   5u  /* the engine did not start */

/* The frame a browser takes (KOS_SC_WEB_IPC_FRAME: ebx pixels, ecx their
   capacity in bytes, edx this) */
typedef struct kos_web_frame_info {
    uint32_t width, height, seq, generation;
} kos_web_frame_info_t;

/* The kernel's checks of a message (also host-tested) */
static inline int kos_web_ipc_valid(const kos_web_ipc_header_t *h, uint32_t bytes, int from_renderer) {
    if (!h || bytes < sizeof(*h) || bytes > KOS_WEB_IPC_MESSAGE || h->version != KOS_WEB_IPC_VERSION ||
        h->length > KOS_WEB_IPC_PAYLOAD || h->length != bytes - sizeof(*h)) return 0;
    if (from_renderer)
        return (h->type == KOS_WEB_MSG_STATE && h->length == sizeof(kos_web_state_t)) ||
               (h->type == KOS_WEB_MSG_NAVIGATE && h->length >= 1u && h->length < KOS_WEB_URL_MAX);
    switch (h->type) {
    case KOS_WEB_MSG_LOAD: return h->length == sizeof(kos_web_load_t);
    case KOS_WEB_MSG_DATA: return h->length >= 1u;
    case KOS_WEB_MSG_END: return h->length == 0u;
    case KOS_WEB_MSG_VIEW: return h->length == sizeof(kos_web_view_t);
    case KOS_WEB_MSG_INPUT: return h->length == sizeof(kos_web_input_t);
    default: return 0;
    }
}
static inline int kos_web_frame_size_valid(uint32_t w, uint32_t h) {
    return w >= 1u && h >= 1u && w <= KOS_WEB_FRAME_MAX_W && h <= KOS_WEB_FRAME_MAX_H;
}
#endif
