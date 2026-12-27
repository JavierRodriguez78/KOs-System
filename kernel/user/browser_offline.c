/* Ring 3 browser chrome: built-in kos:/ pages, and read-only web pages
   (#171) fetched by browser_net.c: https:// verified with TLS 1.3 and
   Mozilla's roots, http:// only when typed, marked not secure. No files,
   no cookies, nothing sent; images only on kos:/ pages. Pages are parsed,
   drawn and scripted by an isolated renderer process, one per document
   (webrender.c, kos/web_render_ipc.h): this process, which holds the
   network, never reads HTML, CSS or scripts. It fetches what a page's
   scripts ask for only from the page's own origin (#172). */
#include "gfx_demo_runtime.h"
#include "web_url.h"
#include "browser_net.h"
#include <kos/user_media.h>
#include <kos/web_render_ipc.h>

extern const uint8_t font[96][8] __asm__("_ZN3kos3gfx13kFont8x8BasicE");

/* The window opens maximized: its client area, W x H, comes from the
   desktop (KOS_GFX_EVENT_RESIZE), at most the largest the API allows.
   SMALL_* is the window of desktops without maximized windows. */
enum { MAX_W = KOS_GFX_MAX_WIDTH, MAX_H = KOS_GFX_MAX_HEIGHT,
       SMALL_W = KOS_USER_GFX_WIDTH, SMALL_H = KOS_USER_GFX_HEIGHT,
       VIEW_Y = 83, HISTORY = 16, OUTBOX = 16,
       ADDRESS = 0, BACK, FORWARD, RELOAD, STOP, GO, PAGE };   /* PAGE: a link of the page */
enum { INK = 0xe9f0fd, ACCENT = 0x7cead9, MUTED = 0x96a8c0, ERROR = 0xffae9f };
enum Load { IDLE, NEW, REFRESH, MOVE };
enum Badge { BADGE_NONE, BADGE_SECURE, BADGE_UNVERIFIED, BADGE_INSECURE };

/* The renderer carries these pages; the browser only knows their names */
static const char *const builtin[] = {"kos:/home", "kos:/guide", "kos:/about", "kos:/media", "kos:/javascript",
                                      "kos:/javascript-dom", "kos:/javascript-loop", "kos:/javascript-memory",
                                      "kos:/javascript-error"};

static uint32_t frame[MAX_W * MAX_H];
static int W = SMALL_W, H = SMALL_H;
#define VIEW_H (H - 106)          /* the page, between the toolbar and the status line */
#define COLUMNS(x) ((W - (x)) / 8) /* characters that fit from x to the right edge */
static char history[HISTORY][WEB_URL_INPUT_MAX + 1];
static struct {
    char address[WEB_URL_INPUT_MAX + 1], request[WEB_URL_INPUT_MAX + 1];
    char url[WEB_URL_INPUT_MAX + 1], title[96], status[160];
    size_t cursor, offset;
    int index, count, focus, active, narrow, move_to;
    int web, network;              /* the page came from the web; a fetch is running */
    enum Load load;
    enum Badge badge;
    uint32_t started, stepped;
    int error;
    unsigned hops;
    struct web_url first;          /* the navigation's first URL, for redirects */
} ui;

static void set_status(const char *s, int error) {
    size_t n = 0;
    for (; s[n] && n + 1 < sizeof ui.status; ++n) ui.status[n] = s[n];
    ui.status[n] = 0;
    ui.error = error;
}
static void rect(int x, int y, int w, int h, uint32_t color) {
    for (int j = y; j < y + h && j < H; ++j)
        for (int i = x; i < x + w && i < W; ++i)
            frame[j * W + i] = color;
}
static void text(int x, int y, const char *s, int max, uint32_t color) {
    for (int i = 0; i < max && s[i]; ++i) {
        const unsigned c = (unsigned char)s[i];
        const uint8_t *g = font[c >= 32 && c < 128 ? c - 32 : '?' - 32];
        for (int r = 0; r < 8; ++r)
            for (int b = 0; b < 8; ++b)
                if (g[r] & (1u << b)) rect(x + i * 8 + b, y + r, 1, 1, color);
    }
}
static void set_addr(const char *s) {
    size_t n = strlen(s);
    if (n > WEB_URL_INPUT_MAX) n = WEB_URL_INPUT_MAX;
    memcpy(ui.address, s, n);
    ui.address[n] = 0;
    ui.cursor = n; ui.offset = 0;
}
static void copy(char *out, size_t size, const char *s) {
    size_t n = 0;
    for (; s[n] && n + 1 < size; ++n) out[n] = s[n];
    out[n] = 0;
}

/* ------------------------------------------------------------ the renderer */

struct view { int x, y, w, h; };
static struct view viewport(void) {
    const int wide = W - 46 < (int)KOS_WEB_FRAME_MAX_W ? W - 46 : (int)KOS_WEB_FRAME_MAX_W;
    return (struct view){10, VIEW_Y, ui.narrow ? 184 : wide, VIEW_H};
}

/* The page as the renderer last drew it, and the state that frame shows */
static uint32_t page[KOS_WEB_FRAME_MAX_W * KOS_WEB_FRAME_MAX_H];
static kos_web_frame_info_t page_info;
static unsigned char body[KOS_WEB_DOC_MAX];   /* the document being sent */
static uint32_t body_len, body_sent;
static union { kos_web_ipc_header_t h; unsigned char bytes[KOS_WEB_IPC_MESSAGE]; } msg;
struct Out {
    uint32_t type, length;
    unsigned char payload[sizeof(kos_web_reply_t) > sizeof(kos_web_load_t) ? sizeof(kos_web_reply_t)
                                                                          : sizeof(kos_web_load_t)];
};
static struct Out outbox[OUTBOX];
static struct {
    int open, shown, has_frame;   /* a renderer exists; its first state arrived; a frame to show */
    unsigned head, count;         /* the outbox */
    int w, h, focused;            /* the last view sent */
    uint32_t seq, tab_seq;        /* inputs sent; the last TAB */
    int tab_back;
    uint32_t until;               /* poll it often until then (ms) */
    kos_web_state_t state;
    uint32_t script_result;       /* the scripts' result the status line shows */
    uint32_t scripts, scripts_skipped;   /* ... and their counts */
    char commit[160];             /* the status line once the page shows */
    char host[96];                /* the title of a page without one */
} rd;

/* The page's own requests (#172): a script's src or a fetch(), one on the
   network at a time and only while no document loads */
enum { FETCH_QUEUE = KOS_WEB_FETCHES + 4 };
static struct {
    struct { uint32_t id; char url[KOS_WEB_URL_MAX]; } queue[FETCH_QUEUE];
    unsigned head, count;
    int active;                   /* one is on the network */
    int streaming;                /* a body is going to the renderer, from fetch_body */
    uint32_t id, body_id, sent, total;   /* on the network; the body streaming */
    unsigned hops;
    struct web_url document;      /* the page's address: the origin it keeps */
} sub;
static unsigned char fetch_body[KOS_WEB_FETCH_MAX];   /* its own copy: a new document reuses the network's buffer */

static int32_t ipc(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static void expect(void) { rd.until = kos_uptime_ms() + 600; }
static int queue(uint32_t type, const void *payload, uint32_t length) {
    if (rd.count == OUTBOX || length > sizeof outbox[0].payload) return 0;
    struct Out *o = &outbox[(rd.head + rd.count++) % OUTBOX];
    o->type = type;
    o->length = length;
    if (length) memcpy(o->payload, payload, length);
    expect();
    return 1;
}
static void input(uint32_t kind, int a, int b) {
    const kos_web_input_t e = {++rd.seq, kind, a, b};
    if (rd.open && rd.shown) queue(KOS_WEB_MSG_INPUT, &e, sizeof e);
}
static int page_scroll(void) { return rd.shown && rd.has_frame ? rd.state.scroll : 0; }
static int max_scroll(void) { return rd.shown && rd.has_frame ? rd.state.max_scroll : 0; }

/* A new view (size, or the focus on the page) goes to the renderer */
static void sync_view(void) {
    const struct view port = viewport();
    const int focused = ui.active && ui.focus == PAGE;
    if (!rd.open || (port.w == rd.w && port.h == rd.h && focused == rd.focused)) return;
    const kos_web_view_t v = {port.w, port.h, (uint32_t)focused, 0};
    if (queue(KOS_WEB_MSG_VIEW, &v, sizeof v)) { rd.w = port.w; rd.h = port.h; rd.focused = focused; }
}

static void fetch_reset(void);

/* A fresh renderer for a document: its kind and url, and for web pages the
   bytes in body. The page shown stays until the new one has drawn. */
static void open_document(uint32_t kind, uint32_t charset, const char *url, int cut, const char *status) {
    fetch_reset();                                  /* the old page's requests end with it */
    const int32_t generation = ipc(KOS_SC_WEB_IPC_OPEN, 0, 0, 0);
    rd.open = generation > 0;
    rd.shown = 0;
    rd.head = rd.count = 0;
    rd.w = rd.h = rd.focused = -1;
    body_sent = 0;
    copy(rd.commit, sizeof rd.commit, status);
    if (!rd.open) {
        rd.has_frame = 0;
        set_status(generation == KOS_SC_E_CAPACITY ? "Too many browsers open: close one"
                                                   : "The page's renderer could not start", 1);
        return;
    }
    static kos_web_load_t load;
    memset(&load, 0, sizeof load);
    load.kind = kind;
    load.charset = charset;
    load.total = body_len;
    load.cut = (uint32_t)cut;
    load.utc_ms = browser_utc_ms();
    copy(load.url, sizeof load.url, url);
    queue(KOS_WEB_MSG_LOAD, &load, sizeof load);
    sync_view();
    if (body_len) queue(KOS_WEB_MSG_DATA, 0, 0);       /* streamed from body */
    queue(KOS_WEB_MSG_END, 0, 0);
}

/* Send what the outbox holds, as far as the channel takes it */
static void flush(void) {
    while (rd.open && rd.count) {
        struct Out *o = &outbox[rd.head];
        uint32_t n = o->length;
        msg.h = (kos_web_ipc_header_t){KOS_WEB_IPC_VERSION, o->type, 0, 0};
        if (o->type == KOS_WEB_MSG_DATA) {
            n = body_len - body_sent < KOS_WEB_IPC_PAYLOAD ? body_len - body_sent : KOS_WEB_IPC_PAYLOAD;
            memcpy(msg.bytes + sizeof msg.h, body + body_sent, n);
        } else if (o->type == KOS_WEB_MSG_BODY) {      /* a page's response */
            const uint32_t room = KOS_WEB_IPC_PAYLOAD - (uint32_t)sizeof sub.id;
            n = sub.total - sub.sent < room ? sub.total - sub.sent : room;
            memcpy(msg.bytes + sizeof msg.h, &sub.body_id, sizeof sub.body_id);
            memcpy(msg.bytes + sizeof msg.h + sizeof sub.id, fetch_body + sub.sent, n);
            n += (uint32_t)sizeof sub.id;
        } else if (n) memcpy(msg.bytes + sizeof msg.h, o->payload, n);
        msg.h.length = n;
        const int32_t e = ipc(KOS_SC_WEB_IPC_SEND, (uint32_t)(uintptr_t)&msg, (uint32_t)sizeof msg.h + n, 0);
        if (e == KOS_SC_E_AGAIN) return;
        if (e != KOS_SC_OK) return;                       /* receive() reports a renderer that ended */
        if (o->type == KOS_WEB_MSG_DATA && (body_sent += n) < body_len) continue;
        if (o->type == KOS_WEB_MSG_BODY && (sub.sent += n - (uint32_t)sizeof sub.id) < sub.total) continue;
        if (o->type == KOS_WEB_MSG_BODY) sub.streaming = 0;
        rd.head = (rd.head + 1) % OUTBOX;
        --rd.count;
    }
}

static void begin(const char *s, enum Load kind, int typed);

/* ------------------------------------------------------ the page's requests */

static void answer_fetch(uint32_t id, uint32_t result, const char *error) {
    static kos_web_reply_t reply;
    memset(&reply, 0, sizeof reply);
    reply.id = id;
    reply.result = result;
    if (error) copy(reply.error, sizeof reply.error, error);
    queue(KOS_WEB_MSG_REPLY, &reply, sizeof reply);
}

/* A new document: its renderer starts with none */
static void fetch_reset(void) {
    if (sub.active) browser_net_cancel();
    memset(&sub, 0, sizeof sub);
}

/* The user stopped, or leaves the page: what it asked for ends, cancelled */
static void fetch_cancel_all(void) {
    if (sub.active) { browser_net_cancel(); answer_fetch(sub.id, KOS_WEB_REPLY_CANCELLED, 0); }
    sub.active = 0;
    while (sub.count) {
        if (sub.queue[sub.head].id) answer_fetch(sub.queue[sub.head].id, KOS_WEB_REPLY_CANCELLED, 0);
        sub.head = (sub.head + 1) % FETCH_QUEUE;
        --sub.count;
    }
}

/* The renderer asks (FETCH) or no longer wants one (CANCEL) */
static void fetch_asked(const kos_web_fetch_t *f) {
    if (!f->id) return;
    if (sub.count == FETCH_QUEUE) { answer_fetch(f->id, KOS_WEB_REPLY_BUSY, 0); return; }
    const unsigned i = (sub.head + sub.count++) % FETCH_QUEUE;
    sub.queue[i].id = f->id;
    copy(sub.queue[i].url, sizeof sub.queue[i].url, f->url);
}
static void fetch_cancelled(uint32_t id) {
    if (sub.active && sub.id == id) {
        browser_net_cancel();
        sub.active = 0;
        answer_fetch(id, KOS_WEB_REPLY_CANCELLED, 0);
        return;
    }
    for (unsigned k = 0; k < sub.count; ++k) {
        const unsigned i = (sub.head + k) % FETCH_QUEUE;
        if (sub.queue[i].id != id) continue;
        sub.queue[i].id = 0;                /* skipped when its turn comes */
        answer_fetch(id, KOS_WEB_REPLY_CANCELLED, 0);
        return;
    }
}

/* The next request: resolved against the page's address, and only of its
   origin (web_url's resource policy: same scheme, host and port) */
static void fetch_next(void) {
    while (sub.count && !sub.active && !sub.streaming && rd.count + 2 <= OUTBOX) {
        const unsigned i = sub.head;
        sub.head = (sub.head + 1) % FETCH_QUEUE;
        --sub.count;
        const uint32_t id = sub.queue[i].id;
        if (!id) continue;
        struct web_url to;
        if (!ui.web || web_url_parse(ui.url, strlen(ui.url), 0, &sub.document) != WEB_URL_OK) {
            answer_fetch(id, KOS_WEB_REPLY_BLOCKED, "built-in pages fetch nothing");
            continue;
        }
        const char *u = sub.queue[i].url;
        const enum web_url_result parsed = web_url_parse(u, strlen(u), &sub.document, &to);
        if (parsed != WEB_URL_OK) {
            answer_fetch(id, parsed == WEB_URL_UNSUPPORTED ? KOS_WEB_REPLY_BLOCKED : KOS_WEB_REPLY_FAILED,
                         parsed == WEB_URL_UNSUPPORTED ? "not a web address" : "invalid address");
            continue;
        }
        if (web_url_check(WEB_URL_RESOURCE, &sub.document, 0, &to, 0) != WEB_URL_OK) {
            answer_fetch(id, KOS_WEB_REPLY_BLOCKED, "another origin");
            continue;
        }
        if (browser_net_begin(&to) == BROWSER_NET_FAILED) {
            answer_fetch(id, KOS_WEB_REPLY_FAILED, browser_net_page()->error);
            continue;
        }
        sub.active = 1;
        sub.id = id;
        sub.hops = 0;
    }
}

/* The request on the network finished: a redirect of the same origin is
   followed, anything else answered */
static void fetch_done(void) {
    const struct browser_net_page *p = browser_net_page();
    if (p->status >= 300 && p->status < 400 && p->status != 304 && p->location[0]) {
        struct web_url next;
        if (browser_net_resource_redirect(&sub.document, sub.hops, &next)) {
            sub.active = 0;
            answer_fetch(sub.id, sub.hops >= WEB_URL_MAX_REDIRECTS ? KOS_WEB_REPLY_FAILED : KOS_WEB_REPLY_BLOCKED,
                         sub.hops >= WEB_URL_MAX_REDIRECTS ? "too many redirects" : "a redirect left the origin");
            return;
        }
        ++sub.hops;
        if (browser_net_begin(&next) == BROWSER_NET_FAILED) {
            sub.active = 0;
            answer_fetch(sub.id, KOS_WEB_REPLY_FAILED, browser_net_page()->error);
        }
        return;
    }
    sub.active = 0;
    if (p->length > KOS_WEB_FETCH_MAX) { answer_fetch(sub.id, KOS_WEB_REPLY_TOO_LARGE, 0); return; }
    static kos_web_reply_t reply;
    memset(&reply, 0, sizeof reply);
    reply.id = sub.id;
    reply.result = KOS_WEB_REPLY_OK;
    reply.status = p->status;
    reply.total = (uint32_t)p->length;
    const char *cs = p->charset;
    reply.charset = !strcmp(cs, "iso-8859-1") || !strcmp(cs, "windows-1252") || !strcmp(cs, "latin1") ||
                    !strcmp(cs, "us-ascii") ? KOS_WEB_CHARSET_LATIN1 : KOS_WEB_CHARSET_UTF8;
    reply.redirected = sub.hops > 0;
    copy(reply.mime, sizeof reply.mime, p->mime);
    browser_url_text(browser_net_url(), reply.url, sizeof reply.url);
    queue(KOS_WEB_MSG_REPLY, &reply, sizeof reply);
    if (reply.total) {
        memcpy(fetch_body, p->body, reply.total);
        sub.streaming = 1;
        sub.body_id = sub.id;
        sub.sent = 0;
        sub.total = reply.total;
        queue(KOS_WEB_MSG_BODY, 0, 0);       /* streamed from fetch_body */
    }
}

/* The status line of a page that shows: how it loaded, then its scripts */
static void page_status(void) {
    const kos_web_state_t *st = &rd.state;
    char line[sizeof ui.status];
    rd.script_result = st->script_result;
    rd.scripts = st->scripts;
    rd.scripts_skipped = st->scripts_skipped;
    switch (st->script_result) {
    case KOS_WEB_SCRIPT_THROWN:
        snprintf(line, sizeof line, "Script error: %s", st->script_message);
        set_status(line, 1);
        return;
    case KOS_WEB_SCRIPT_TIME:
        set_status("Scripts stopped: they ran past the page's 2 seconds", 1);
        return;
    case KOS_WEB_SCRIPT_MEMORY:
        set_status("Scripts stopped: they used up the page's memory", 1);
        return;
    case KOS_WEB_SCRIPT_BROKEN:
        snprintf(line, sizeof line, "Scripts did not run: %s", st->script_message);
        set_status(line, 1);
        return;
    }
    char scripts[64] = "";
    const uint32_t n = st->scripts, skipped = st->scripts_skipped;
    if (st->script_result == KOS_WEB_SCRIPT_PENDING)
        snprintf(scripts, sizeof scripts, " | running %u script%s", n, n == 1 ? "" : "s");
    else if (n && skipped)
        snprintf(scripts, sizeof scripts, " | %u script%s ran, %u not run", n, n == 1 ? "" : "s", skipped);
    else if (n)
        snprintf(scripts, sizeof scripts, " | %u script%s ran", n, n == 1 ? "" : "s");
    else if (skipped)               /* web pages, external and module scripts (#172) */
        snprintf(scripts, sizeof scripts, " | %u script%s not run", skipped, skipped == 1 ? "" : "s");
    snprintf(line, sizeof line, "%s%s%s", rd.commit, st->cut ? " | page cut short" : "", scripts);
    set_status(line, 0);
}

/* What the renderer says: states (with their frames) and activated links.
   1 when the window needs painting. */
static int receive(void) {
    static union {
        kos_web_ipc_header_t h;
        unsigned char bytes[sizeof(kos_web_ipc_header_t) + KOS_WEB_URL_MAX + sizeof(kos_web_state_t)];
    } in;
    int dirty = 0;
    while (rd.open) {
        const int32_t got = ipc(KOS_SC_WEB_IPC_RECV, (uint32_t)(uintptr_t)&in, sizeof in, 0);
        if (got == KOS_SC_E_AGAIN) break;
        if (got < (int32_t)sizeof in.h) {
            rd.open = 0; rd.has_frame = 0;
            set_status("The page stopped: its renderer ended (F5 reloads it)", 1);
            return 1;
        }
        const unsigned char *p = in.bytes + sizeof in.h;
        if (in.h.type == KOS_WEB_MSG_NAVIGATE && in.h.length < KOS_WEB_URL_MAX) {
            char href[KOS_WEB_URL_MAX];
            memcpy(href, p, in.h.length);
            href[in.h.length] = 0;
            ui.focus = PAGE;
            begin(href, NEW, 0);
            dirty = 1;
            continue;
        }
        if (in.h.type == KOS_WEB_MSG_FETCH && in.h.length == sizeof(kos_web_fetch_t)) {
            static kos_web_fetch_t f;
            memcpy(&f, p, sizeof f);
            f.url[sizeof f.url - 1] = 0;
            fetch_asked(&f);
            continue;
        }
        if (in.h.type == KOS_WEB_MSG_CANCEL && in.h.length == sizeof(uint32_t)) {
            uint32_t id;
            memcpy(&id, p, sizeof id);
            fetch_cancelled(id);
            continue;
        }
        if (in.h.type != KOS_WEB_MSG_STATE || in.h.length != sizeof rd.state) continue;
        memcpy(&rd.state, p, sizeof rd.state);
        rd.state.title[sizeof rd.state.title - 1] = 0;
        if (ipc(KOS_SC_WEB_IPC_FRAME, (uint32_t)(uintptr_t)page, sizeof page, (uint32_t)(uintptr_t)&page_info) == KOS_SC_OK)
            rd.has_frame = 1;
        if (!rd.shown) {                  /* the document's first drawing */
            rd.shown = 1;
            copy(ui.title, sizeof ui.title, rd.state.title[0] ? rd.state.title : rd.host);
            const uint32_t s = rd.state.status;
            if (s == KOS_WEB_STATE_DOC_BUDGET) set_status("Page exceeds document budget", 1);
            else if (s == KOS_WEB_STATE_LAYOUT_BUDGET) set_status("Page exceeds layout budget", 1);
            else if (s == KOS_WEB_STATE_NOT_FOUND) set_status("Page not available | Try kos:/home", 1);
            else page_status();
        } else if (rd.state.status == KOS_WEB_STATE_LAYOUT_BUDGET) set_status("Page exceeds layout budget", 1);
        else if (rd.state.status == KOS_WEB_STATE_OK &&
                 (rd.state.script_result != rd.script_result || rd.state.scripts != rd.scripts ||
                  rd.state.scripts_skipped != rd.scripts_skipped)) page_status();
        /* A TAB past the page's links: the focus goes back to the toolbar */
        if (ui.focus == PAGE && rd.state.left_page && rd.state.input_seq == rd.tab_seq)
            ui.focus = rd.tab_back ? GO : ADDRESS;
        dirty = 1;
    }
    return dirty;
}

/* --------------------------------------------------------------- documents */

static void show_builtin(const char *url, const char *status) {
    ui.web = 0;
    ui.badge = BADGE_NONE;
    copy(ui.url, sizeof ui.url, url);
    copy(rd.host, sizeof rd.host, url);
    set_addr(url);
    ui.focus = GO;
    body_len = 0;
    open_document(KOS_WEB_DOC_BUILTIN, KOS_WEB_CHARSET_UTF8, url, 0, status);
}
static int find_builtin(const char *url) {
    for (unsigned i = 0; i < sizeof(builtin) / sizeof(*builtin); ++i)
        if (!strcmp(url, builtin[i])) return (int)i;
    return -1;
}

static void push_history(const char *url) {
    if (ui.count && !strcmp(history[ui.index], url)) return;   /* a reload, or the same page */
    if (ui.count) {
        if (ui.index == HISTORY - 1) {
            for (int j = 1; j < HISTORY; ++j) memcpy(history[j - 1], history[j], sizeof history[j]);
            --ui.index;
        }
        ++ui.index;
    }
    copy(history[ui.index], sizeof history[ui.index], url);
    ui.count = ui.index + 1;
}

static void secure_status(const struct browser_net_page *p, const struct web_url *u, char *s, size_t size) {
    const char *state = p->secure ? (p->time_unverified ? "Secure, time not verified" : "Secure")
                                  : "Not secure";
    ui.badge = !p->secure ? BADGE_INSECURE : p->time_unverified ? BADGE_UNVERIFIED : BADGE_SECURE;
    if (p->status != 200)
        snprintf(s, size, "%s | %s | HTTP %u", state, u->host, p->status);
    else
        snprintf(s, size, "%s | %s%s%s", state, u->host, p->secure ? " | " : "", p->secure ? p->tls : "");
}

/* A fetched page: handed to a new renderer, or a redirect followed */
static void fetched(void) {
    const struct browser_net_page *p = browser_net_page();
    struct web_url here;
    const enum Load load = ui.load;
    if (web_url_parse(ui.request, strlen(ui.request), 0, &here) != WEB_URL_OK) {
        ui.load = IDLE; set_status("Invalid or unsupported address", 1); return;
    }
    if (p->status >= 300 && p->status < 400 && p->status != 304 && p->location[0]) {
        struct web_url next;
        const int e = browser_net_redirect(&ui.first, ui.hops, &next);
        if (e) {
            ui.load = IDLE;
            ui.network = 0;
            set_status(ui.hops >= WEB_URL_MAX_REDIRECTS ? "Too many redirects"
                       : "Redirect blocked (it leaves HTTPS, or is not a web address)", 1);
            return;
        }
        ++ui.hops;
        browser_url_text(&next, ui.request, sizeof ui.request);
        if (browser_net_begin(&next) == BROWSER_NET_FAILED) {
            ui.load = IDLE; ui.network = 0; set_status(browser_net_page()->error, 1);
        }
        return;
    }
    ui.load = IDLE;
    ui.network = 0;
    const char *mime = p->mime;
    const int html = !mime[0] || !strcmp(mime, "text/html") || !strcmp(mime, "application/xhtml+xml");
    if (!html && strcmp(mime, "text/plain")) {
        char s[sizeof ui.status];
        snprintf(s, sizeof s, "Cannot show %s content", mime);
        set_status(s, 1);
        return;
    }
    /* Its own copy: the next fetch reuses the network's buffer */
    const int cut = p->length > sizeof body;
    body_len = cut ? (uint32_t)sizeof body : (uint32_t)p->length;
    memcpy(body, p->body, body_len);
    const char *cs = p->charset;
    const int latin1 = !strcmp(cs, "iso-8859-1") || !strcmp(cs, "windows-1252") ||
                       !strcmp(cs, "latin1") || !strcmp(cs, "us-ascii");
    char status[sizeof ui.status];
    secure_status(p, &here, status, sizeof status);
    ui.web = 1;
    copy(ui.url, sizeof ui.url, ui.request);
    copy(rd.host, sizeof rd.host, here.host);
    set_status("Drawing the page...", 0);
    open_document(html ? KOS_WEB_DOC_HTML : KOS_WEB_DOC_TEXT,
                  latin1 ? KOS_WEB_CHARSET_LATIN1 : KOS_WEB_CHARSET_UTF8, ui.url, cut, status);
    if (load == MOVE) ui.index = ui.move_to;
    else push_history(ui.url);
    set_addr(ui.url);
    ui.focus = GO;
}

static void cancel(void) {
    if (ui.load == IDLE) return;
    if (ui.network) browser_net_cancel();
    ui.load = IDLE;
    ui.network = 0;
    set_addr(ui.url);
    set_status("Stopped", 0);
}

static int starts(const char *s, const char *prefix) {
    for (; *prefix; ++s, ++prefix) {
        const char c = *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s;
        if (c != *prefix) return 0;
    }
    return 1;
}

/* Start loading s: typed (an address the user entered, or history), or a
   link of the current page */
static void begin(const char *s, enum Load kind, int typed) {
    struct web_url from, to;
    char input_url[WEB_URL_INPUT_MAX + 1];
    if (ui.load != IDLE) cancel();
    while (*s == ' ') ++s;
    if (strlen(s) > WEB_URL_INPUT_MAX - 8) { set_status("Address exceeds URL budget", 1); return; }
    if (typed && *s && !starts(s, "kos:") && !starts(s, "http://") && !starts(s, "https://") && !strstr(s, "://"))
        snprintf(input_url, sizeof input_url, "https://%s", s);
    else
        copy(input_url, sizeof input_url, s);
    enum web_url_result r;
    if (typed) {
        r = web_url_parse(input_url, strlen(input_url), 0, &to);
        if (r == WEB_URL_OK) r = web_url_check(WEB_URL_USER_NAVIGATION, 0, 0, &to, 0);
    } else {
        r = web_url_parse(ui.url, strlen(ui.url), 0, &from);
        if (r == WEB_URL_OK) r = web_url_parse(input_url, strlen(input_url), &from, &to);
        if (r == WEB_URL_OK) r = web_url_check(WEB_URL_LINK, &from, 0, &to, 0);
        if (r == WEB_URL_BLOCKED) {
            set_status(from.scheme == WEB_URL_HTTPS ? "Blocked: the link leaves HTTPS (type it to open it)"
                                                    : "Blocked: built-in pages link only to built-in pages", 1);
            return;
        }
    }
    if (r != WEB_URL_OK) { set_status("Invalid or unsupported address", 1); return; }
    if (to.scheme == WEB_URL_KOS) {
        /* Built-in pages: a short pause, so a Stop can be tested */
        if (to.has_fragment) { set_status("Page not available | Try kos:/home", 1); return; }
        copy(ui.request, sizeof ui.request, to.path);
        ui.load = kind;
        ui.network = 0;
        ui.started = kos_uptime_ms();
        set_status("Loading local page...", 0);
        return;
    }
    if (ui.web && !typed && to.has_fragment) {      /* a place in this page */
        struct web_url here;
        if (web_url_parse(ui.url, strlen(ui.url), 0, &here) == WEB_URL_OK && !strcmp(here.host, to.host) &&
            here.port == to.port && here.scheme == to.scheme && !strcmp(here.path, to.path) &&
            here.has_query == to.has_query && !strcmp(here.query, to.query)) {
            input(KOS_WEB_INPUT_SCROLL_TO, 0, 0);
            return;
        }
    }
    if (!browser_url_text(&to, ui.request, sizeof ui.request)) { set_status("Address exceeds URL budget", 1); return; }
    fetch_cancel_all();                             /* leaving the page: its requests end */
    ui.first = to;
    ui.hops = 0;
    ui.load = kind;
    ui.started = kos_uptime_ms();
    if (browser_net_begin(&to) == BROWSER_NET_FAILED) {
        ui.load = IDLE;
        set_status(browser_net_page()->error, 1);
        return;
    }
    ui.network = 1;
    char st[sizeof ui.status];
    snprintf(st, sizeof st, "Resolving %s...", to.host);
    set_status(st, 0);
}

static void finish_builtin(void) {
    const enum Load load = ui.load;
    ui.load = IDLE;
    char url[WEB_URL_INPUT_MAX + 1];
    snprintf(url, sizeof url, "kos:%s", ui.request);
    if (find_builtin(url) < 0) { set_status("Page not available | Try kos:/home", 1); return; }
    const int target = ui.move_to;
    set_status("Loading local page...", 0);
    show_builtin(url, load == REFRESH ? "Reloaded | kos:/ page" : "Ready | kos:/ page");
    if (load == MOVE) ui.index = target;
    else push_history(url);
}

static void seek(int step) {
    if (ui.load != IDLE) cancel();
    const int next = ui.index + step;
    if (next < 0 || next >= ui.count) return;
    ui.move_to = next;
    if (find_builtin(history[next]) >= 0) {          /* built-in: at once */
        show_builtin(history[next], "Ready | kos:/ page");
        ui.index = next;
        return;
    }
    begin(history[next], MOVE, 1);
}

static void reload(void) { begin(ui.url, REFRESH, 1); }

static const char *const labels[] = {"Back", "Next", "Reload", "Stop", "Go"};
static void paint(void) {
    rect(0, 0, W, H, 0x121c2c);
    rect(0, 0, W, 2, ui.active ? 0x37bfae : 0x435169);
    rect(10, 9, W - 20, 24, ui.focus == ADDRESS && ui.active ? 0x315070 : 0x243650);
    if (ui.cursor < ui.offset) ui.offset = ui.cursor;
    const size_t visible = (size_t)COLUMNS(18 + 10);
    if (ui.cursor - ui.offset >= visible) ui.offset = ui.cursor - (visible - 1);
    text(18, 17, ui.address + ui.offset, (int)visible, INK);
    if (ui.focus == ADDRESS && ui.active)
        rect(18 + (int)(ui.cursor - ui.offset) * 8, 26, 7, 1, ACCENT);
    for (int i = BACK; i <= GO; ++i) {
        int x = 10 + (i - BACK) * 60;
        const int disabled = (i == BACK && ui.index == 0) ||
            (i == FORWARD && ui.index + 1 == ui.count) || (i == STOP && ui.load == IDLE);
        rect(x, 38, 56, 21, i == ui.focus && ui.active ? 0x375979 : 0x23364f);
        text(x + 6, 45, labels[i - BACK], 7, disabled ? MUTED : INK);
    }

    rect(0, 64, W, H - 87, 0x192740);
    text(12, 68, ui.title, COLUMNS(12 + 12), ACCENT);
    /* The renderer's latest frame, if drawn for this width (after F6 the
       old one would show the old layout, cut) */
    const struct view port = viewport();
    if (rd.has_frame && (int)page_info.width == port.w) {
        const int w = port.w;
        const int h = (int)page_info.height < port.h ? (int)page_info.height : port.h;
        for (int j = 0; j < h && port.y + j < H; ++j)
            memcpy(frame + (port.y + j) * W + port.x, page + j * (int)page_info.width, (size_t)w * 4u);
    }
    const int top = max_scroll();
    if (top) {
        rect(W - 30, VIEW_Y, 22, 23, 0x375979);
        rect(W - 30, VIEW_Y + VIEW_H - 23, 22, 23, 0x375979);
        text(W - 23, VIEW_Y + 7, "^", 1, INK);
        text(W - 23, VIEW_Y + VIEW_H - 15, "v", 1, INK);
        rect(W - 21, VIEW_Y + 29 + page_scroll() * (VIEW_H - 82) / top, 4, 24, ACCENT);
    }
    /* Not secure and unverified time stand out from the rest of the line */
    const int warn = ui.load == IDLE && !ui.error && (ui.badge == BADGE_INSECURE || ui.badge == BADGE_UNVERIFIED);
    text(12, H - 15, ui.status, COLUMNS(12 + 12), ui.error || warn ? ERROR : MUTED);
}
static void activate(int f) {
    if (f == ADDRESS || f == GO) begin(ui.address, NEW, 1);
    else if (f == BACK) seek(-1);
    else if (f == FORWARD) seek(1);
    else if (f == RELOAD) reload();
    else if (f == STOP) cancel();
    else if (f == PAGE) input(KOS_WEB_INPUT_ACTIVATE, 0, 0);
}
/* Tab walks the toolbar, then the page's links (the renderer's), then wraps */
static void tab(int back) {
    const int enter = (!back && ui.focus == GO) || (back && ui.focus == ADDRESS);
    if (ui.focus == PAGE || enter) {
        if (!rd.open || !rd.shown) { ui.focus = back ? GO : ADDRESS; return; }
        ui.focus = PAGE;
        input(KOS_WEB_INPUT_TAB, back, enter);
        rd.tab_seq = rd.seq;
        rd.tab_back = back;
        return;
    }
    ui.focus += back ? -1 : 1;
}

static void mouse(int x, int y) {
    const struct view port = viewport();
    if (x >= 10 && x < W - 8 && y >= 9 && y < 33) {
        ui.focus = ADDRESS;
        const size_t n = strlen(ui.address);
        const size_t at = ui.offset + (x > 18 ? (size_t)(x - 18) / 8 : 0);
        ui.cursor = at < n ? at : n;
    } else if (x >= 10 && x < 310 && (x - 10) % 60 < 56 && y >= 38 && y < 59) {
        ui.focus = BACK + (x - 10) / 60;
        activate(ui.focus);
    } else if (y >= VIEW_Y && y < VIEW_Y + VIEW_H) {
        if (x >= W - 30 && x < W - 8 && max_scroll()) {
            if (y < VIEW_Y + 23) input(KOS_WEB_INPUT_SCROLL_BY, -22, 0);
            if (y >= VIEW_Y + VIEW_H - 23) input(KOS_WEB_INPUT_SCROLL_BY, 22, 0);
        } else if (x >= port.x && x < port.x + port.w) {
            if (rd.open && rd.shown) ui.focus = PAGE;              /* its keys go to the page */
            input(KOS_WEB_INPUT_CLICK, x - port.x, y - port.y);   /* a link answers with its address */
        }
    }
}

static void key(const kos_gfx_event_t *e) {
    const unsigned k = e->key, mods = e->modifiers;
    if ((mods & KOS_GFX_MOD_CTRL) && k == 'l') { set_addr(""); ui.focus = ADDRESS; }
    else if ((mods & KOS_GFX_MOD_ALT) && k == KOS_GFX_KEY_LEFT) seek(-1);
    else if ((mods & KOS_GFX_MOD_ALT) && k == KOS_GFX_KEY_RIGHT) seek(1);
    else if (k == KOS_GFX_KEY_ESCAPE) {
        if (ui.load != IDLE) cancel();
        else if (sub.active || sub.count) { fetch_cancel_all(); set_status("Stopped the page's requests", 0); }
        else { set_addr(ui.url); ui.focus = GO; }
    }
    else if (k == KOS_GFX_KEY_F1 + 4) activate(RELOAD);
    else if (k == KOS_GFX_KEY_F1 + 5) ui.narrow = !ui.narrow;   /* the new width reflows the page */
    else if (k == KOS_GFX_KEY_TAB) tab((mods & KOS_GFX_MOD_SHIFT) != 0);
    /* The page's own keys (#167): its scripts and fields see them first; the
       renderer follows the focused link and scrolls when nothing took them */
    else if (ui.focus == PAGE && rd.open && rd.shown && !(mods & (KOS_GFX_MOD_CTRL | KOS_GFX_MOD_ALT)) &&
             k != KOS_GFX_KEY_PAGEUP && k != KOS_GFX_KEY_PAGEDOWN && k != KOS_GFX_KEY_SHIFT &&
             k != KOS_GFX_KEY_CTRL && k != KOS_GFX_KEY_ALT && !(k >= KOS_GFX_KEY_F1 && k <= KOS_GFX_KEY_F12))
        input(KOS_WEB_INPUT_KEY, (int32_t)k, (int32_t)((e->text & 0xffffu) | (mods & 0xffu) << 16));
    else if (k == KOS_GFX_KEY_ENTER || (k == KOS_GFX_KEY_SPACE && ui.focus != ADDRESS))
        activate(ui.focus);
    else if (k == KOS_GFX_KEY_PAGEUP) input(KOS_WEB_INPUT_SCROLL_BY, -(VIEW_H - 20), 0);
    else if (k == KOS_GFX_KEY_PAGEDOWN) input(KOS_WEB_INPUT_SCROLL_BY, VIEW_H - 20, 0);
    else if (ui.focus == ADDRESS && !(mods & (KOS_GFX_MOD_CTRL | KOS_GFX_MOD_ALT))) {
        size_t n = strlen(ui.address), c = ui.cursor;
        if (k == KOS_GFX_KEY_LEFT && c) --ui.cursor;
        else if (k == KOS_GFX_KEY_RIGHT && c < n) ++ui.cursor;
        else if (k == KOS_GFX_KEY_HOME) ui.cursor = 0;
        else if (k == KOS_GFX_KEY_END) ui.cursor = n;
        else if ((k == KOS_GFX_KEY_BACKSPACE && c) || (k == KOS_GFX_KEY_DELETE && c < n)) {
            if (k == KOS_GFX_KEY_BACKSPACE) c = --ui.cursor;
            for (size_t i = c; i < n; ++i) ui.address[i] = ui.address[i + 1];
        } else if (e->text >= 33 && e->text < 127 && n < WEB_URL_INPUT_MAX) {
            for (size_t i = n + 1; i > c; --i) ui.address[i] = ui.address[i - 1];
            ui.address[ui.cursor++] = (char)e->text;
        }
    } else if (k == KOS_GFX_KEY_UP) input(KOS_WEB_INPUT_SCROLL_BY, -20, 0);
    else if (k == KOS_GFX_KEY_DOWN) input(KOS_WEB_INPUT_SCROLL_BY, 20, 0);
    else if (k == KOS_GFX_KEY_HOME) input(KOS_WEB_INPUT_SCROLL_TO, 0, 0);
    else if (k == KOS_GFX_KEY_END) input(KOS_WEB_INPUT_SCROLL_END, 0, 0);
}

/* The fetch's progress, on the status line */
static void progress(void) {
    const struct browser_net_page *p = browser_net_page();
    struct web_url u;
    char s[sizeof ui.status];
    if (web_url_parse(ui.request, strlen(ui.request), 0, &u) != WEB_URL_OK) return;
    snprintf(s, sizeof s, "%s %s...", p->phase ? p->phase : "Loading", u.host);
    set_status(s, 0);
}

int kos_demo_main(void) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3) return 1;
    if (kos_argc() == 2 && (!strcmp(kos_argv(1), "--help") || !strcmp(kos_argv(1), "-h"))) {
        kos_printf("KOs Browser: Ring 3 (CPL3)\n");
        kos_printf("Usage: browser (built-in kos:/ pages, and read-only web pages over HTTPS)\n");
        return 0;
    }
    kos_gfx_window_desc_t desc = {sizeof(desc), KOS_GFX_ABI_VERSION, MAX_W, MAX_H,
                                    KOS_GFX_FORMAT_XRGB8888, KOS_GFX_WINDOW_MAXIMIZED, "KOs Browser"};
    kos_gfx_window_t window;
    int32_t opened = kos_gfx_open(&desc, &window);
    if (opened == KOS_GFX_OK) {
        /* The desktop's first event is the size it chose */
        kos_gfx_event_t e;
        if (kos_gfx_next_event(window, &e, 2000) != 1 || e.type != KOS_GFX_EVENT_RESIZE ||
            KOS_GFX_RESIZE_W(e) < SMALL_W || KOS_GFX_RESIZE_W(e) > MAX_W ||   /* never below */
            KOS_GFX_RESIZE_H(e) < SMALL_H || KOS_GFX_RESIZE_H(e) > MAX_H) {   /* the layout's size */
            kos_gfx_close(window);
            opened = KOS_GFX_E_UNSUPPORTED;
        } else {
            W = (int)KOS_GFX_RESIZE_W(e);
            H = (int)KOS_GFX_RESIZE_H(e);
        }
    }
    if (opened == KOS_GFX_E_UNSUPPORTED) {          /* an older desktop: the small window */
        desc.width = SMALL_W; desc.height = SMALL_H; desc.flags = 0;
        opened = kos_gfx_open(&desc, &window);
    }
    if (opened != KOS_GFX_OK) {
        kos_printf("browser: graphical desktop required\n");
        return 1;
    }
    show_builtin(builtin[0], "Ready | kos:/ page");
    push_history(builtin[0]);
    int dirty = 1, failure = 0;
    for (;;) {
        /* The renderer: what changed goes out, what it drew comes in */
        sync_view();
        flush();
        dirty |= receive();
        if (dirty) {
            paint();
            const kos_gfx_surface_t surface = {sizeof(surface), KOS_GFX_FORMAT_XRGB8888, (uint32_t)W, (uint32_t)H,
                                               (uint32_t)W * 4u, (uint32_t)(W * H) * 4u, frame};
            if (kos_gfx_present(window, &surface) < 0) { failure = 1; break; }
            dirty = 0;
        }
        const int waiting = rd.open && (rd.count || (int32_t)(rd.until - kos_uptime_ms()) > 0);
        kos_gfx_event_t e;
        const int r = kos_gfx_next_event(window, &e, ui.network || sub.active ? 1 : waiting ? 5 : ui.load == IDLE ? 200 : 20);
        if (r < 0) { failure = 1; break; }
        if (r > 0) {
            if (e.type == KOS_GFX_EVENT_CLOSE) break;
            if (e.type == KOS_GFX_EVENT_KEY_DOWN) { key(&e); dirty = 1; }
            if (e.type == KOS_GFX_EVENT_FOCUS_IN || e.type == KOS_GFX_EVENT_FOCUS_OUT) {
                ui.active = e.type == KOS_GFX_EVENT_FOCUS_IN; dirty = 1;
            }
            if (e.type == KOS_GFX_EVENT_MOUSE_WHEEL)       /* three lines a notch */
                input(KOS_WEB_INPUT_SCROLL_BY, -KOS_GFX_WHEEL(e) * 3 * 22, 0);
            if (e.type == KOS_GFX_EVENT_MOUSE_DOWN && KOS_GFX_MOUSE_BUTTON(e) == KOS_GFX_BUTTON_LEFT) {
                mouse(KOS_GFX_MOUSE_X(e), KOS_GFX_MOUSE_Y(e)); dirty = 1;
            }
        }
        if (ui.load != IDLE && ui.network) {
            /* The network's share: input already queued (a Stop) comes
               first, but a stream of events cannot starve the fetch */
            if (r == 0 || kos_uptime_ms() - ui.stepped >= 50) {
                ui.stepped = kos_uptime_ms();
                const char *before = browser_net_page()->phase;
                const int step = browser_net_step(15);
                if (step == BROWSER_NET_DONE) { fetched(); dirty = 1; }
                else if (step == BROWSER_NET_FAILED) {
                    ui.load = IDLE; ui.network = 0;
                    set_status(browser_net_page()->error, 1);
                    dirty = 1;
                } else if (browser_net_page()->phase != before) { progress(); dirty = 1; }
            }
            continue;
        }
        /* The page's own requests (#172), while no document loads */
        if (ui.load == IDLE) {
            fetch_next();
            if (sub.active && (r == 0 || kos_uptime_ms() - ui.stepped >= 50)) {
                ui.stepped = kos_uptime_ms();
                const int step = browser_net_step(15);
                if (step == BROWSER_NET_DONE) fetch_done();
                else if (step == BROWSER_NET_FAILED) {
                    sub.active = 0;
                    answer_fetch(sub.id, KOS_WEB_REPLY_FAILED, browser_net_page()->error);
                }
            }
        }
        /* Built-in pages: input already queued (a Stop) comes first; a
           stream of events cannot hold a load back for more than a second. */
        const uint32_t loading = kos_uptime_ms() - ui.started;
        if (ui.load != IDLE && ((r == 0 && loading >= 180) || loading >= 1000)) { finish_builtin(); dirty = 1; }
    }
    browser_net_cancel();
    kos_gfx_close(window);
    return failure;
}
