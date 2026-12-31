/* logs' window and kcurses panel: see logs_screen.h */
#pragma GCC diagnostic ignored "-Wunused-function"   /* diagnostic_io.h's other helpers */
#include "diagnostic_io.h"
#include <kos/user_media.h>
#include <kos/kcurses.h>
#include <lib/libc/keys.h>
#include "logs_screen.h"

/* ---- What is shown, whatever shows it ---------------------------------- */

static enum logs_screen_mode mode;
static int quit;
static logs_book* book;
static uint32_t* selection;
static uint32_t selection_capacity, selected;   /* entries that pass the filters */
static logs_filter filter;
static int summary;              /* the summary of types instead of the list */
static int editing;              /* typing the text to find */
static int old_file;             /* showing /var/log/system.old */
static logs_reload_fn reload;
static uint32_t cursor;          /* the entry chosen, within the selection */
static uint32_t offset;          /* the first one shown */
static uint32_t shift;           /* columns of the messages scrolled away to the left */
static unsigned rows;            /* list rows the view has */
static unsigned summary_cursor;  /* 0: every type, 1..: a type */
static char notice[64];          /* a reload that failed, for a while */

static uint32_t text_length(const char* s) { return length(s); }

static void copy(char* out, uint32_t cap, const char* s) {
    uint32_t n = 0;
    while (s && s[n] && n + 1 < cap) { out[n] = s[n]; ++n; }
    out[n] = 0;
}

static uint32_t append(char* out, uint32_t at, uint32_t cap, const char* s) {
    while (s && *s && at + 1 < cap) out[at++] = *s++;
    out[at] = 0;
    return at;
}

static uint32_t append_number(char* out, uint32_t at, uint32_t cap, uint32_t v) {
    char d[11];
    unsigned k = 0;
    do { d[k++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (k && at + 1 < cap) out[at++] = d[--k];
    out[at] = 0;
    return at;
}

/* Where `needle` starts in text[0..n), case ignored; -1 when it is not there */
static int32_t found_at(const char* text, uint32_t n, const char* needle) {
    uint32_t w = text_length(needle);
    if (!w || w > n) return -1;
    for (uint32_t i = 0; i + w <= n; ++i) {
        uint32_t k = 0;
        for (; k < w; ++k) {
            char a = text[i + k], b = needle[k];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b) break;
        }
        if (k == w) return (int32_t)i;
    }
    return -1;
}

static void keep_visible(void) {
    if (!rows) rows = 1;
    if (cursor >= selected) cursor = selected ? selected - 1 : 0;
    if (cursor < offset) offset = cursor;
    if (cursor >= offset + rows) offset = cursor + 1 - rows;
    const uint32_t last = selected > rows ? selected - rows : 0;
    if (offset > last) offset = last;
}

/* The filters changed: choose again, staying on the same entry if it passes */
static void refilter(void) {
    const uint32_t was = cursor < selected ? selection[cursor] : 0xFFFFFFFFu;
    selected = logs_select(book, &filter, selection, selection_capacity);
    cursor = selected ? selected - 1 : 0;
    if (was != 0xFFFFFFFFu)
        for (uint32_t i = 0; i < selected; ++i)
            if (selection[i] >= was) { cursor = i; break; }
    keep_visible();
}

static const logs_entry* chosen(void) {
    return cursor < selected ? &book->entries[selection[cursor]] : 0;
}

static const char* level_label(void) {
    return filter.min_level == LOGS_ERROR ? "Errors" : filter.min_level == LOGS_WARN ? "Warn+" : "All";
}

static const char* type_label(void) {
    return filter.type < 0 ? "All" : logs_type_name((unsigned)filter.type);
}

/* "all", or "2 2026-12-31 11:51:27" */
static void boot_label(char* out, uint32_t cap) {
    out[0] = 0;
    if (!filter.boot) { copy(out, cap, book->boots ? "all" : "-"); return; }
    uint32_t n = append_number(out, 0, cap, filter.boot);
    if (filter.boot <= LOGS_MAX_BOOTS && book->boot_date[filter.boot - 1]) {
        n = append(out, n, cap, " ");
        for (uint32_t i = 0; i < book->boot_date_length[filter.boot - 1] && n + 1 < cap; ++i)
            out[n++] = book->boot_date[filter.boot - 1][i];
        out[n] = 0;
    }
}

static const char* file_label(void) { return old_file ? "/var/log/system.old" : "/var/log/system.log"; }

/* "12-34 of 80" */
static void position(char* out, uint32_t cap) {
    uint32_t n = 0;
    out[0] = 0;
    if (summary || !selected) {
        n = append_number(out, n, cap, selected);
        append(out, n, cap, selected == 1 ? " entry" : " entries");
        return;
    }
    n = append_number(out, n, cap, cursor + 1);
    n = append(out, n, cap, " of ");
    n = append_number(out, n, cap, selected);
    if (selected != book->count) {
        n = append(out, n, cap, " (");
        n = append_number(out, n, cap, book->count);
        append(out, n, cap, " in all)");
    }
}

/* ---- Actions ------------------------------------------------------------- */

enum action {
    ACT_NONE, ACT_QUIT, ACT_UP, ACT_DOWN, ACT_PAGE_UP, ACT_PAGE_DOWN, ACT_HOME, ACT_END,
    ACT_LEFT, ACT_RIGHT, ACT_VIEW, ACT_LEVEL, ACT_LEVEL_SET, ACT_TYPE, ACT_BOOT, ACT_FIND,
    ACT_RELOAD, ACT_OLD, ACT_CLEAR, ACT_ENTER, ACT_ESCAPE, ACT_CHAR, ACT_BACKSPACE,
    ACT_ROW, ACT_SUMMARY_ROW, ACT_LIST, ACT_SUMMARY,
};

static void do_reload(int old) {
    const int32_t status = reload ? reload(old) : KOS_SC_E_UNSUPPORTED;
    notice[0] = 0;
    if (status < 0) {
        uint32_t n = append(notice, 0, sizeof notice, old ? "system.old: " : "system.log: ");
        append(notice, n, sizeof notice, status == KOS_SC_E_NOT_FOUND ? "not found" :
                                         status == KOS_SC_E_ACCESS ? "access denied" : "could not read");
        return;
    }
    old_file = old;
    if (filter.boot > book->boots) filter.boot = 0;
    cursor = 0xFFFFFFFFu;   /* at the newest */
    refilter();
}

/* Moves the cursor by `by` entries (pages: +-1000, ends: +-100000) */
static void move(int32_t by) {
    if (summary) {
        int32_t v = (int32_t)summary_cursor;
        if (by == -100000) v = 0;
        else if (by == 100000) v = LOGS_TYPES;
        else if (by == 1000 || by == -1000) v += by > 0 ? 5 : -5;
        else v += by;
        summary_cursor = v < 0 ? 0u : v > LOGS_TYPES ? (unsigned)LOGS_TYPES : (unsigned)v;
        return;
    }
    if (!selected) return;
    const int32_t page = rows > 1 ? (int32_t)rows - 1 : 1;
    if (by == 1000 || by == -1000) by = by > 0 ? page : -page;
    if (by < 0) cursor = (uint32_t)-by > cursor ? 0 : cursor - (uint32_t)-by;
    else cursor = cursor + (uint32_t)by >= selected ? selected - 1 : cursor + (uint32_t)by;
    keep_visible();
}

/* Applies one action; `value` is the character, the row or the level */
static void act(enum action a, uint32_t value) {
    if (editing) {
        uint32_t n = text_length(filter.search);
        if (a == ACT_CHAR && value >= 32 && value < 127 && n < LOGS_SEARCH_MAX) {
            filter.search[n] = (char)value; filter.search[n + 1] = 0; refilter(); return;
        }
        if (a == ACT_BACKSPACE) { if (n) { filter.search[n - 1] = 0; refilter(); } return; }
        if (a == ACT_ENTER) { editing = 0; return; }
        if (a == ACT_ESCAPE) { editing = 0; filter.search[0] = 0; refilter(); return; }
        if (a == ACT_CHAR) return;   /* other keys work while typing */
    }
    switch (a) {
    case ACT_QUIT: case ACT_ESCAPE: quit = 1; break;
    case ACT_UP: move(-1); break;
    case ACT_DOWN: move(1); break;
    case ACT_PAGE_UP: move(-1000); break;
    case ACT_PAGE_DOWN: move(1000); break;
    case ACT_HOME: move(-100000); break;
    case ACT_END: move(100000); break;
    case ACT_LEFT: shift = shift >= 8 ? shift - 8 : 0; break;
    case ACT_RIGHT: if (shift < 4000) shift += 8; break;
    case ACT_VIEW: summary = !summary; break;
    case ACT_LIST: summary = 0; break;
    case ACT_SUMMARY: summary = 1; break;
    case ACT_LEVEL:
        filter.min_level = filter.min_level == LOGS_INFO ? LOGS_WARN : filter.min_level == LOGS_WARN ? LOGS_ERROR : LOGS_INFO;
        refilter(); break;
    case ACT_LEVEL_SET: filter.min_level = (uint8_t)value; refilter(); break;
    case ACT_TYPE:
        filter.type = filter.type + 1 >= LOGS_TYPES ? -1 : (int8_t)(filter.type + 1);
        summary_cursor = (unsigned)(filter.type + 1);
        refilter(); break;
    case ACT_BOOT:
        /* all -> the last boot -> the one before ... -> the first -> all */
        filter.boot = !filter.boot ? book->boots : (uint16_t)(filter.boot - 1);
        refilter(); break;
    case ACT_FIND: editing = 1; summary = 0; break;
    case ACT_RELOAD: do_reload(old_file); break;
    case ACT_OLD: do_reload(!old_file); break;
    case ACT_CLEAR: { const uint16_t boot = filter.boot; logs_filter_clear(&filter); filter.boot = boot; summary_cursor = 0; refilter(); break; }
    case ACT_ENTER:
        if (summary) { filter.type = (int8_t)((int)summary_cursor - 1); summary = 0; refilter(); }
        break;
    case ACT_ROW:
        if (value < selected) { cursor = value; keep_visible(); }
        break;
    case ACT_SUMMARY_ROW:
        if (value <= LOGS_TYPES) { summary_cursor = value; filter.type = (int8_t)((int)value - 1); summary = 0; refilter(); }
        break;
    default: break;
    }
}

/* The keys typed in a console or a window, as actions */
static void key(uint32_t k) {
    if (k == 3) { quit = 1; return; }                       /* Ctrl+C */
    if (editing) {
        if (k == '\n' || k == '\r') act(ACT_ENTER, 0);
        else if (k == 27) act(ACT_ESCAPE, 0);
        else if (k == '\b' || k == 127) act(ACT_BACKSPACE, 0);
        else if (k >= 32 && k < 127) act(ACT_CHAR, k);
        return;
    }
    switch (k) {
    case 'q': case 'Q': act(ACT_QUIT, 0); break;
    case 27: act(ACT_ESCAPE, 0); break;
    case '/': case 'f': case 'F': act(ACT_FIND, 0); break;
    case 'l': case 'L': act(ACT_LEVEL, 0); break;
    case 'e': case 'E': act(ACT_LEVEL_SET, filter.min_level == LOGS_ERROR ? LOGS_INFO : LOGS_ERROR); break;
    case 'w': case 'W': act(ACT_LEVEL_SET, filter.min_level == LOGS_WARN ? LOGS_INFO : LOGS_WARN); break;
    case 't': case 'T': act(ACT_TYPE, 0); break;
    case 'b': case 'B': act(ACT_BOOT, 0); break;
    case 'r': case 'R': act(ACT_RELOAD, 0); break;
    case 'o': case 'O': act(ACT_OLD, 0); break;
    case 'c': case 'C': act(ACT_CLEAR, 0); break;
    case 's': case 'S': case '\t': act(ACT_VIEW, 0); break;
    case '\n': case '\r': act(ACT_ENTER, 0); break;
    case ' ': act(ACT_PAGE_DOWN, 0); break;
    default: break;
    }
}

/* ---- The kcurses panel (a text console) ------------------------------- */

static kos_kcurses_t panel;

static uint8_t panel_level(uint8_t level) {
    return level == LOGS_ERROR ? 0x0c : level == LOGS_WARN ? 0x0e : 0x07;
}

static unsigned panel_span(unsigned x, unsigned y, const char* s, uint32_t n, uint8_t attr) {
    for (uint32_t i = 0; i < n; ++i) kcurses_put(&panel, x + i, y, s[i], attr);
    return x + n;
}

/* A message from column `from`, in `width` cells, with the text found marked */
static void panel_message(unsigned x, unsigned y, unsigned width, const logs_entry* e, uint32_t from, uint8_t attr, uint8_t mark) {
    const int32_t at = filter.search[0] ? found_at(e->text, e->text_length, filter.search) : -1;
    const uint32_t w = text_length(filter.search);
    for (unsigned i = 0; i < width && from + i < e->text_length; ++i) {
        const uint32_t c = from + i;
        const int hit = at >= 0 && c >= (uint32_t)at && c < (uint32_t)at + w;
        kcurses_put(&panel, x + i, y, e->text[c], hit ? mark : attr);
    }
}

static void panel_summary(unsigned cols, unsigned top) {
    uint32_t counts[LOGS_TYPES][LOGS_LEVELS];
    logs_count(book, filter.boot, counts);
    kcurses_text(&panel, 2, top, "Type", 0x0b);
    kcurses_text(&panel, 16, top, " Errors", 0x0c);
    kcurses_text(&panel, 25, top, "  Warns", 0x0e);
    kcurses_text(&panel, 34, top, "   Info", 0x07);
    kcurses_text(&panel, 43, top, "  Total", 0x0f);
    uint32_t total[LOGS_LEVELS] = {0, 0, 0}, max = 1;
    for (unsigned t = 0; t < LOGS_TYPES; ++t) {
        uint32_t sum = 0;
        for (unsigned l = 0; l < LOGS_LEVELS; ++l) { total[l] += counts[t][l]; sum += counts[t][l]; }
        if (sum > max) max = sum;
    }
    for (unsigned r = 0; r <= LOGS_TYPES && top + 1 + r < rows + 3; ++r) {
        const unsigned y = top + 1 + r;
        const uint32_t* c = r ? counts[r - 1] : total;
        const int on = r == summary_cursor;
        const uint8_t base = on ? 0x1f : 0x07;
        if (on) kcurses_fill(&panel, y, 0x1f);
        kcurses_text(&panel, 2, y, r ? logs_type_name(r - 1) : "All types", on ? 0x1f : (r ? 0x0f : 0x0b));
        char num[12];
        for (unsigned l = 0; l < LOGS_LEVELS; ++l) {
            const uint32_t v = c[LOGS_ERROR - l];
            uint32_t n = append_number(num, 0, sizeof num, v);
            kcurses_text(&panel, 16 + 9 * l + 7 - n, y, num, on ? 0x1f : (v ? panel_level((uint8_t)(LOGS_ERROR - l)) : 0x08));
        }
        const uint32_t sum = c[0] + c[1] + c[2];
        uint32_t n = append_number(num, 0, sizeof num, sum);
        kcurses_text(&panel, 43 + 7 - n, y, num, base);
        /* A bar: errors, warnings, then the rest */
        if (r && cols > 56) {
            const unsigned room = cols - 54;
            unsigned at = 52;
            for (unsigned l = LOGS_LEVELS; l-- > 0;) {
                const unsigned cells = (unsigned)((c[l] * room + max - 1) / max);
                const uint8_t color = l == LOGS_ERROR ? 0x44 : l == LOGS_WARN ? 0x66 : 0x88;
                for (unsigned i = 0; i < cells && at < cols - 1; ++i) kcurses_put(&panel, at++, y, ' ', color);
            }
        }
    }
}

static void panel_draw(void) {
    kos_top_panel_info_t q;
    if (kcurses_query(&q) != KOS_SC_OK) return;
    const unsigned cols = q.cols < KOS_TOP_COLS ? q.cols : KOS_TOP_COLS;
    const unsigned height = q.rows < KOS_TOP_ROWS ? q.rows : KOS_TOP_ROWS;
    rows = height > 8 ? height - 7 : 1;
    keep_visible();
    kcurses_begin(&panel, cols, height, 0x07);
    char text[96];
    /* Title: the file and how many entries */
    kcurses_fill(&panel, 0, 0x1f);
    unsigned x = kcurses_text(&panel, 1, 0, "KOs logs", 0x1e);
    x = kcurses_text(&panel, x, 0, " | ", 0x17);
    kcurses_text(&panel, x, 0, file_label(), 0x1f);
    position(text, sizeof text);
    kcurses_text(&panel, cols - 1 - text_length(text), 0, text, 0x1f);
    /* Filters */
    kcurses_fill(&panel, 1, 0x70);
    x = kcurses_text(&panel, 1, 1, "Level ", 0x70);
    x = kcurses_text(&panel, x, 1, level_label(), 0x74);
    x = kcurses_text(&panel, x, 1, "  Type ", 0x70);
    x = kcurses_text(&panel, x, 1, type_label(), 0x71);
    x = kcurses_text(&panel, x, 1, "  Boot ", 0x70);
    boot_label(text, sizeof text);
    x = kcurses_text(&panel, x, 1, text, 0x71);
    x = kcurses_text(&panel, x, 1, "  Find ", 0x70);
    x = kcurses_text(&panel, x, 1, filter.search[0] || editing ? filter.search : "-", editing ? 0x1e : 0x71);
    if (editing) kcurses_put(&panel, x, 1, '_', 0x1e);
    kcurses_text(&panel, cols - 9, 1, summary ? " Summary" : "    List", 0x70);
    if (summary) {
        panel_summary(cols, 2);
    } else {
        kcurses_text(&panel, 1, 2, "      TIME LEVEL TYPE     MESSAGE", 0x08);
        for (unsigned i = 0; i < rows && offset + i < selected; ++i) {
            const logs_entry* e = &book->entries[selection[offset + i]];
            const unsigned y = 3 + i;
            const int on = offset + i == cursor;
            const uint8_t bg = on ? 0x10 : 0x00;
            if (on) kcurses_fill(&panel, y, 0x1f);
            if (e->boot_mark) {
                x = kcurses_text(&panel, 1, y, "=== boot ", (uint8_t)(bg | 0x0b));
                x = kcurses_number(&panel, x, y, e->boot, (uint8_t)(bg | 0x0b));
                x = kcurses_text(&panel, x, y, " ", (uint8_t)(bg | 0x0b));
                if (e->boot && e->boot <= LOGS_MAX_BOOTS)
                    x = panel_span(x, y, book->boot_date[e->boot - 1], book->boot_date_length[e->boot - 1], (uint8_t)(bg | 0x0b));
                kcurses_text(&panel, x, y, " ===", (uint8_t)(bg | 0x0b));
                continue;
            }
            if (e->has_time) {
                const uint32_t n = logs_format_time(e->ms, text);
                kcurses_text(&panel, 1 + (n < 10 ? 10 - n : 0), y, text, (uint8_t)(bg | 0x08));
            }
            kcurses_text(&panel, 12, y, logs_level_name(e->level), (uint8_t)(bg | panel_level(e->level)));
            kcurses_text(&panel, 18, y, logs_type_name(e->type), (uint8_t)(bg | 0x03));
            panel_message(27, y, cols > 28 ? cols - 28 : 0, e, shift, (uint8_t)(bg | (on ? 0x0f : 0x07)), 0x60);
        }
        if (!selected) kcurses_text(&panel, 2, 4, book->count ? "No entry passes these filters (C clears them)" : "The log is empty", 0x08);
    }
    /* The entry chosen, in full (two lines) */
    const unsigned dy = height - 4;
    kcurses_fill(&panel, dy, 0x08);
    const logs_entry* e = chosen();
    if (notice[0]) {
        kcurses_text(&panel, 1, dy, notice, 0x0c);
    } else if (e && !summary) {
        uint32_t n = append(text, 0, sizeof text, "boot ");
        n = append_number(text, n, sizeof text, e->boot);
        if (e->has_time) { n = append(text, n, sizeof text, "  "); n += logs_format_time(e->ms, text + n); n = append(text, n, sizeof text, " s"); }
        n = append(text, n, sizeof text, "  ");
        n = append(text, n, sizeof text, logs_level_name(e->level));
        n = append(text, n, sizeof text, "  ");
        append(text, n, sizeof text, logs_type_name(e->type));
        kcurses_text(&panel, 1, dy, text, (uint8_t)(0x00 | panel_level(e->level)));
        const unsigned width = cols - 2;
        panel_message(1, dy + 1, width, e, 0, 0x0f, 0x60);
        panel_message(1, dy + 2, width, e, width, 0x0f, 0x60);
    } else if (summary) {
        kcurses_text(&panel, 1, dy, "Enter shows the type chosen; Tab goes back to the list", 0x08);
    }
    /* Keys */
    kcurses_fill(&panel, height - 1, 0x70);
    kcurses_text(&panel, 1, height - 1, editing ? "Type to find | Enter keeps it | Esc clears it" :
                 "/ find  L level  T type  B boot  Tab summary  O old  R reload  C clear  Q quit", 0x70);
    (void)kcurses_present(&panel);
}

/* Keys waiting in the console; 1 when the view must be drawn again */
static int panel_keys(void) {
    int redraw = 0;
    for (unsigned i = 0; i < 16 && !quit; ++i) {
        const int32_t k = kcurses_key();
        if (k < 0) break;
        redraw = 1;
        notice[0] = 0;
        if (k == (uint8_t)KOS_KEY_UP) act(ACT_UP, 0);
        else if (k == (uint8_t)KOS_KEY_DOWN) act(ACT_DOWN, 0);
        else if (k == (uint8_t)KOS_KEY_PAGEUP) act(ACT_PAGE_UP, 0);
        else if (k == (uint8_t)KOS_KEY_PAGEDOWN) act(ACT_PAGE_DOWN, 0);
        else if (k == (uint8_t)KOS_KEY_HOME) act(ACT_HOME, 0);
        else if (k == (uint8_t)KOS_KEY_END) act(ACT_END, 0);
        else if (k == (uint8_t)KOS_KEY_LEFT) act(ACT_LEFT, 0);
        else if (k == (uint8_t)KOS_KEY_RIGHT) act(ACT_RIGHT, 0);
        else key((uint32_t)k);
    }
    return redraw;
}

/* ---- The window (graphical desktop) ----------------------------------- */

extern const uint8_t logs_font[96][8] __asm__("_ZN3kos3gfx13kFont8x8BasicE");
enum { WIN_W = 1200, WIN_H = 760, LINE_H = 16, HEADER_H = 48, TOOL_H = 34, HEAD_H = 18,
       DETAIL_H = 66, FOOTER_H = 22, MARGIN = 14 };
static uint32_t pixels[WIN_W * WIN_H];
static uint32_t window, width, height;

enum {
    C_PAGE = 0x0b1118, C_BAR = 0x15263a, C_TOOL = 0x101a26, C_CHIP = 0x1b2a3c, C_CHIP_ON = 0x2563eb,
    C_ROW = 0x0f1720, C_ROW_ALT = 0x121c27, C_ROW_ON = 0x1e3a5f, C_TITLE = 0x7dd3fc, C_INK = 0xdbe4ee,
    C_WHITE = 0xf8fafc, C_MUTED = 0x8aa0b8, C_DIM = 0x5b6b7e, C_TYPE = 0x67e8f9, C_ERROR = 0xf87171,
    C_WARN = 0xfacc15, C_INFO = 0x94a3b8, C_BOOT = 0x38bdf8, C_MARK = 0x854d0e, C_TRACK = 0x1b2633,
    C_THUMB = 0x46607a, C_FIELD = 0x0b1320, C_FIELD_ON = 0x0f2742,
};

/* Places a click can land: the chips and the rows */
typedef struct { uint16_t x, y, w, h; uint8_t action; uint16_t value; } hit;
static hit hits[64];
static unsigned hit_count;

static void add_hit(unsigned x, unsigned y, unsigned w, unsigned h, enum action a, unsigned value) {
    if (hit_count < sizeof hits / sizeof hits[0])
        hits[hit_count++] = (hit){(uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h, (uint8_t)a, (uint16_t)value};
}

static void rect(unsigned x, unsigned y, unsigned w, unsigned h, uint32_t color) {
    for (unsigned ry = y; ry < y + h && ry < height; ++ry)
        for (unsigned rx = x; rx < x + w && rx < width; ++rx) pixels[ry * width + rx] = color;
}

/* Text from the 8x8 font, up to `limit` pixels across; at a scale */
static unsigned text_at(unsigned x, unsigned y, const char* s, uint32_t n, uint32_t color, unsigned scale, unsigned limit) {
    for (uint32_t i = 0; i < n && s[i]; ++i, x += 8 * scale) {
        if (x + 8 * scale > limit || x + 8 * scale > width) break;
        unsigned c = (unsigned char)s[i];
        if (c < 32 || c > 126) c = '?';
        const uint8_t* g = logs_font[c - 32];
        for (unsigned r = 0; r < 8; ++r)
            for (unsigned b = 0; b < 8; ++b)
                if (g[r] & (1u << b)) rect(x + b * scale, y + r * scale, scale, scale, color);
    }
    return x;
}

static unsigned text(unsigned x, unsigned y, const char* s, uint32_t color) {
    return text_at(x, y, s, text_length(s), color, 1, width);
}

static uint32_t window_level(uint8_t level) {
    return level == LOGS_ERROR ? C_ERROR : level == LOGS_WARN ? C_WARN : C_INFO;
}

/* A button with a label; returns where the next one goes */
static unsigned chip(unsigned x, unsigned y, const char* label, int on, enum action a, unsigned value) {
    const unsigned w = 8 * text_length(label) + 16;
    rect(x, y, w, 20, on ? C_CHIP_ON : C_CHIP);
    text(x + 8, y + 6, label, on ? C_WHITE : C_INK);
    add_hit(x, y, w, 20, a, value);
    return x + w + 4;
}

/* A message from character `from`, between x and limit, with the text found marked */
static void window_message(unsigned x, unsigned y, const logs_entry* e, uint32_t from, uint32_t color, unsigned limit) {
    if (from >= e->text_length) return;
    const int32_t at = filter.search[0] ? found_at(e->text, e->text_length, filter.search) : -1;
    if (at >= 0) {
        const uint32_t w = text_length(filter.search);
        const uint32_t a = (uint32_t)at < from ? from : (uint32_t)at, b = (uint32_t)at + w;
        if (b > from && a < e->text_length) {
            unsigned mx = x + 8 * (a - from);
            unsigned mw = 8 * (b - a);
            if (mx < limit) rect(mx, y - 3, mx + mw > limit ? limit - mx : mw, 14, C_MARK);
        }
    }
    text_at(x, y, e->text + from, e->text_length - from, color, 1, limit);
}

static void window_summary(unsigned top, unsigned bottom) {
    uint32_t counts[LOGS_TYPES][LOGS_LEVELS];
    logs_count(book, filter.boot, counts);
    const unsigned x0 = MARGIN + 8, row_h = 26;
    text(x0, top + 6, "TYPE", C_MUTED);
    text(x0 + 140, top + 6, "ERRORS", C_ERROR);
    text(x0 + 220, top + 6, " WARNS", C_WARN);
    text(x0 + 300, top + 6, "  INFO", C_INFO);
    text(x0 + 380, top + 6, " TOTAL", C_WHITE);
    uint32_t total[LOGS_LEVELS] = {0, 0, 0}, max = 1;
    for (unsigned t = 0; t < LOGS_TYPES; ++t) {
        uint32_t sum = 0;
        for (unsigned l = 0; l < LOGS_LEVELS; ++l) { total[l] += counts[t][l]; sum += counts[t][l]; }
        if (sum > max) max = sum;
    }
    const unsigned bar_x = x0 + 480, bar_w = width > bar_x + MARGIN + 20 ? width - bar_x - MARGIN - 20 : 0;
    char num[12];
    for (unsigned r = 0; r <= LOGS_TYPES; ++r) {
        const unsigned y = top + 22 + r * row_h;
        if (y + row_h > bottom) break;
        const uint32_t* c = r ? counts[r - 1] : total;
        const int on = r == summary_cursor;
        rect(MARGIN, y, width - 2 * MARGIN, row_h - 2, on ? C_ROW_ON : (r & 1 ? C_ROW_ALT : C_ROW));
        add_hit(MARGIN, y, width - 2 * MARGIN, row_h - 2, ACT_SUMMARY_ROW, r);
        text(x0, y + 8, r ? logs_type_name(r - 1) : "All types", r ? C_WHITE : C_TITLE);
        for (unsigned l = 0; l < LOGS_LEVELS; ++l) {
            const uint32_t v = c[LOGS_ERROR - l];
            const uint32_t n = append_number(num, 0, sizeof num, v);
            text(x0 + 140 + 80 * l + 8 * (6 - n), y + 8, num, v ? window_level((uint8_t)(LOGS_ERROR - l)) : C_DIM);
        }
        const uint32_t n = append_number(num, 0, sizeof num, c[0] + c[1] + c[2]);
        text(x0 + 380 + 8 * (6 - n), y + 8, num, C_WHITE);
        if (r && bar_w) {
            unsigned at = bar_x;
            for (unsigned l = LOGS_LEVELS; l-- > 0;) {
                const unsigned w = (unsigned)((c[l] * bar_w + max - 1) / max);
                rect(at, y + 6, w, 12, l == LOGS_ERROR ? C_ERROR : l == LOGS_WARN ? C_WARN : 0x3b82f6);
                at += w;
            }
        }
    }
}

static void window_draw(void) {
    hit_count = 0;
    const unsigned list_y = HEADER_H + TOOL_H + HEAD_H;
    const unsigned detail_y = height - FOOTER_H - DETAIL_H;
    rows = detail_y > list_y + LINE_H ? (detail_y - list_y) / LINE_H : 1;
    keep_visible();
    rect(0, 0, width, height, C_PAGE);
    char line[160];
    /* Header: the title, the file and the counts of the boot shown */
    rect(0, 0, width, HEADER_H, C_BAR);
    text_at(MARGIN, 8, "System logs", 11, C_TITLE, 2, width);
    uint32_t n = append(line, 0, sizeof line, file_label());
    n = append(line, n, sizeof line, "   ");
    position(line + n, sizeof line - n);
    text(MARGIN, 30, line, C_MUTED);
    {
        uint32_t counts[LOGS_TYPES][LOGS_LEVELS], level[LOGS_LEVELS] = {0, 0, 0};
        logs_count(book, filter.boot, counts);
        for (unsigned t = 0; t < LOGS_TYPES; ++t)
            for (unsigned l = 0; l < LOGS_LEVELS; ++l) level[l] += counts[t][l];
        unsigned x = width > 380 ? width - 380 : 0;
        for (unsigned l = LOGS_LEVELS; l-- > 0;) {
            n = append_number(line, 0, sizeof line, level[l]);
            n = append(line, n, sizeof line, l == LOGS_ERROR ? (level[l] == 1 ? " error" : " errors") :
                                             l == LOGS_WARN ? (level[l] == 1 ? " warning" : " warnings") : " info");
            rect(x, 12, 10, 10, window_level((uint8_t)l));
            x = text(x + 16, 13, line, C_INK) + 18;
        }
    }
    /* Toolbar: the view, the filters, finding, the file */
    rect(0, HEADER_H, width, TOOL_H, C_TOOL);
    const unsigned ty = HEADER_H + 7;
    unsigned x = chip(MARGIN, ty, "List", !summary, ACT_LIST, 0);
    x = chip(x, ty, "Summary", summary, ACT_SUMMARY, 0) + 12;
    x = text(x, ty + 6, "Level", C_MUTED) + 6;
    x = chip(x, ty, "All", filter.min_level == LOGS_INFO, ACT_LEVEL_SET, LOGS_INFO);
    x = chip(x, ty, "Warn+", filter.min_level == LOGS_WARN, ACT_LEVEL_SET, LOGS_WARN);
    x = chip(x, ty, "Errors", filter.min_level == LOGS_ERROR, ACT_LEVEL_SET, LOGS_ERROR) + 12;
    x = text(x, ty + 6, "Type", C_MUTED) + 6;
    n = append(line, 0, sizeof line, type_label());
    append(line, n, sizeof line, " >");
    x = chip(x, ty, line, filter.type >= 0, ACT_TYPE, 0) + 12;
    x = text(x, ty + 6, "Boot", C_MUTED) + 6;
    boot_label(line, sizeof line);
    n = text_length(line);
    append(line, n, sizeof line, " >");
    x = chip(x, ty, line, filter.boot != 0, ACT_BOOT, 0) + 12;
    /* The text to find: a field; a click starts typing */
    const unsigned fw = 200;
    if (x + fw + 180 < width) {
        rect(x, ty, fw, 20, editing ? C_FIELD_ON : C_FIELD);
        rect(x, ty + 19, fw, 1, editing ? C_TITLE : C_DIM);
        add_hit(x, ty, fw, 20, ACT_FIND, 0);
        if (filter.search[0] || editing) {
            const unsigned end = text_at(x + 8, ty + 6, filter.search, text_length(filter.search), C_WHITE, 1, x + fw - 12);
            if (editing) rect(end + 1, ty + 4, 2, 12, C_TITLE);
        } else {
            text(x + 8, ty + 6, "/ find text", C_DIM);
        }
        x += fw + 8;
    }
    x = chip(x, ty, "Clear", 0, ACT_CLEAR, 0);
    x = chip(x, ty, "Reload", 0, ACT_RELOAD, 0);
    chip(x, ty, old_file ? "system.old" : "system.log", old_file, ACT_OLD, 0);

    if (summary) {
        window_summary(HEADER_H + TOOL_H, detail_y);
    } else {
        /* Column headings, then the entries */
        const unsigned c_time = MARGIN + 8, c_level = c_time + 96, c_type = c_level + 56, c_text = c_type + 88;
        const unsigned limit = width - MARGIN - 12;
        text(c_time + 32, HEADER_H + TOOL_H + 5, "TIME", C_DIM);
        text(c_level, HEADER_H + TOOL_H + 5, "LEVEL", C_DIM);
        text(c_type, HEADER_H + TOOL_H + 5, "TYPE", C_DIM);
        text(c_text, HEADER_H + TOOL_H + 5, "MESSAGE", C_DIM);
        for (unsigned i = 0; i < rows && offset + i < selected; ++i) {
            const logs_entry* e = &book->entries[selection[offset + i]];
            const unsigned y = list_y + i * LINE_H, ty2 = y + 4;
            const int on = offset + i == cursor;
            rect(MARGIN, y, width - 2 * MARGIN - 10, LINE_H, on ? C_ROW_ON : ((offset + i) & 1 ? C_ROW_ALT : C_ROW));
            add_hit(MARGIN, y, width - 2 * MARGIN - 10, LINE_H, ACT_ROW, offset + i);
            if (e->boot_mark) {
                rect(MARGIN, y, 3, LINE_H, C_BOOT);
                n = append(line, 0, sizeof line, "Boot ");
                n = append_number(line, n, sizeof line, e->boot);
                if (e->boot && e->boot <= LOGS_MAX_BOOTS) {
                    n = append(line, n, sizeof line, "   ");
                    for (uint32_t k = 0; k < book->boot_date_length[e->boot - 1] && n + 1 < sizeof line; ++k)
                        line[n++] = book->boot_date[e->boot - 1][k];
                    line[n] = 0;
                    append(line, n, sizeof line, " (RTC)");
                }
                text(c_time, ty2, line, C_BOOT);
                continue;
            }
            if (e->level != LOGS_INFO) rect(MARGIN, y, 3, LINE_H, window_level(e->level));
            if (e->has_time) {
                n = logs_format_time(e->ms, line);
                text(c_time + 8 * (n < 10 ? 10 - n : 0), ty2, line, C_MUTED);
            }
            text(c_level, ty2, logs_level_name(e->level), window_level(e->level));
            text(c_type, ty2, logs_type_name(e->type), C_TYPE);
            window_message(c_text, ty2, e, shift, on ? C_WHITE : C_INK, limit);
        }
        if (!selected)
            text(c_text, list_y + 10, book->count ? "No entry passes these filters (C clears them)" : "The log is empty", C_MUTED);
        /* Scroll bar */
        if (selected > rows) {
            const unsigned track_x = width - MARGIN - 6, track_h = rows * LINE_H;
            rect(track_x, list_y, 6, track_h, C_TRACK);
            unsigned thumb = track_h * rows / selected;
            if (thumb < 16) thumb = 16;
            const unsigned top = (unsigned)(((track_h - thumb) * offset) / (selected - rows));
            rect(track_x, list_y + top, 6, thumb, C_THUMB);
        }
    }
    /* The entry chosen, in full */
    rect(0, detail_y, width, DETAIL_H, C_TOOL);
    rect(0, detail_y, width, 1, C_CHIP);
    const logs_entry* e = chosen();
    if (notice[0]) {
        text(MARGIN, detail_y + 10, notice, C_ERROR);
    } else if (summary) {
        text(MARGIN, detail_y + 10, "Click a type, or choose it with Up/Down and Enter, to list its entries", C_MUTED);
    } else if (e) {
        n = append(line, 0, sizeof line, "Boot ");
        n = append_number(line, n, sizeof line, e->boot);
        if (e->has_time) { n = append(line, n, sizeof line, "   "); n += logs_format_time(e->ms, line + n); n = append(line, n, sizeof line, " s after boot"); }
        n = append(line, n, sizeof line, "   ");
        n = append(line, n, sizeof line, logs_level_name(e->level));
        n = append(line, n, sizeof line, "   ");
        append(line, n, sizeof line, logs_type_name(e->type));
        rect(MARGIN, detail_y + 9, 10, 10, window_level(e->level));
        text(MARGIN + 16, detail_y + 10, line, C_MUTED);
        const unsigned per = (width - 2 * MARGIN) / 8;
        for (unsigned k = 0; k < 3; ++k)
            window_message(MARGIN, detail_y + 26 + 12 * k, e, k * per, C_WHITE, width - MARGIN);
    }
    /* Footer: the keys */
    rect(0, height - FOOTER_H, width, FOOTER_H, C_BAR);
    text(MARGIN, height - FOOTER_H + 7, editing ? "Type to find   Enter keeps it   Esc clears it" :
         "/ find   L level   T type   B boot   Tab summary   O system.old   R reload   C clear   Left/Right scroll   Q or Esc closes",
         C_MUTED);
    const kos_gfx_surface_t surface = {sizeof(surface), KOS_GFX_FORMAT_XRGB8888, width, height,
                                       width * 4, width * height * 4, pixels};
    /* The desktop creates the window in its own time: call() retries E_AGAIN */
    if (call(KOS_SC_GFX_PRESENT, window, (uint32_t)&surface, sizeof(surface)) < 0) quit = 1;
}

static void window_click(int32_t px, int32_t py) {
    for (unsigned i = 0; i < hit_count; ++i) {
        const hit* h = &hits[i];
        if (px >= h->x && py >= h->y && px < h->x + h->w && py < h->y + h->h) {
            if (editing && h->action != ACT_FIND) editing = 0;
            act((enum action)h->action, h->value);
            return;
        }
    }
    editing = 0;
}

/* Events waiting for the window; 1 when it must be drawn again */
static int window_events(int ready) {
    int redraw = 0;
    for (unsigned i = 0; i < 32 && !quit; ++i) {
        kos_gfx_event_t ev;
        const int32_t r = kos_user_gfx_event(window, &ev);
        if (r == KOS_SC_E_AGAIN || r == 0) break;
        if (r < 0 || ev.type == KOS_GFX_EVENT_CLOSE) { quit = 1; return 0; }
        if (ev.type == KOS_GFX_EVENT_RESIZE) {
            const uint32_t w = KOS_GFX_RESIZE_W(ev), h = KOS_GFX_RESIZE_H(ev);
            if (w >= 480 && h >= 300 && w <= WIN_W && h <= WIN_H) { width = w; height = h; redraw = 1; }
        } else if (!ready) {
            // Before the book, selection and hit rectangles exist, only
            // resize and close/cancel are meaningful.
            if (ev.type == KOS_GFX_EVENT_KEY_DOWN &&
                (ev.key == KOS_GFX_KEY_ESCAPE ||
                 (ev.key == 'c' && (ev.modifiers & KOS_GFX_MOD_CTRL)) ||
                 ev.text == 'q' || ev.text == 'Q')) { quit = 1; return 0; }
        } else if (ev.type == KOS_GFX_EVENT_MOUSE_WHEEL) {
            for (int k = 0; k < 3; ++k) act(KOS_GFX_WHEEL(ev) > 0 ? ACT_UP : ACT_DOWN, 0);
            redraw = 1;
        } else if (ev.type == KOS_GFX_EVENT_MOUSE_DOWN && (KOS_GFX_MOUSE_BUTTON(ev) & KOS_GFX_BUTTON_LEFT)) {
            notice[0] = 0;
            window_click(KOS_GFX_MOUSE_X(ev), KOS_GFX_MOUSE_Y(ev));
            redraw = 1;
        } else if (ev.type == KOS_GFX_EVENT_KEY_DOWN) {
            notice[0] = 0;
            redraw = 1;
            if (ev.key == 'c' && (ev.modifiers & KOS_GFX_MOD_CTRL)) { quit = 1; return 0; }
            switch (ev.key) {
            case KOS_GFX_KEY_UP: act(ACT_UP, 0); break;
            case KOS_GFX_KEY_DOWN: act(ACT_DOWN, 0); break;
            case KOS_GFX_KEY_PAGEUP: act(ACT_PAGE_UP, 0); break;
            case KOS_GFX_KEY_PAGEDOWN: act(ACT_PAGE_DOWN, 0); break;
            case KOS_GFX_KEY_HOME: act(ACT_HOME, 0); break;
            case KOS_GFX_KEY_END: act(ACT_END, 0); break;
            case KOS_GFX_KEY_LEFT: act(ACT_LEFT, 0); break;
            case KOS_GFX_KEY_RIGHT: act(ACT_RIGHT, 0); break;
            case KOS_GFX_KEY_ESCAPE: key(27); break;
            case KOS_GFX_KEY_BACKSPACE: key('\b'); break;
            case KOS_GFX_KEY_TAB: key('\t'); break;
            /* Enter launched the command and may still repeat here: it only
               keeps the text typed or picks a type in the summary */
            case KOS_GFX_KEY_ENTER: if (!(ev.flags & KOS_GFX_EVF_REPEAT)) key('\n'); break;
            default: if (ev.text >= 32 && ev.text < 127) key(ev.text); break;
            }
        }
    }
    return redraw;
}

/* ---- Choosing, running --------------------------------------------------- */

enum logs_screen_mode logs_screen_open(void) {
    mode = LOGS_SCREEN_PLAIN;
    quit = 0;
    width = height = 0;
    const int32_t features = kos_user_media_features();
    if (features >= 0 && (features & KOS_USER_MEDIA_GFX)) {
        const kos_gfx_window_desc_t desc = {sizeof(desc), KOS_GFX_ABI_VERSION, WIN_W, WIN_H,
                                            KOS_GFX_FORMAT_XRGB8888, KOS_GFX_WINDOW_MAXIMIZED, "KOs logs"};
        const int32_t h = kos_user_gfx_open(&desc);
        if (h <= 0) return mode;
        window = (uint32_t)h;
        /* A maximized window's size comes as its first event */
        for (unsigned i = 0; i < 200 && !width && !quit; ++i) {
            (void)window_events(0);
            if (!width && !quit && !ping_sleep(1)) break;
        }
        // A close during startup is not a request for plain-text output.
        if (quit) return mode = LOGS_SCREEN_WINDOW;
        if (!width) { (void)kos_user_gfx_close(window); window = 0; return mode; }
        return mode = LOGS_SCREEN_WINDOW;
    }
    kos_top_panel_info_t q;
    if (kcurses_query(&q) == KOS_SC_OK && q.rows >= 12 && q.cols >= 60) mode = LOGS_SCREEN_PANEL;
    return mode;
}

void logs_screen_run(logs_book* b, uint32_t* sel, uint32_t capacity,
                     const logs_filter* initial, int old, logs_reload_fn fn) {
    if (mode == LOGS_SCREEN_PLAIN || quit) return;
    book = b;
    selection = sel;
    selection_capacity = capacity;
    filter = *initial;
    old_file = old;
    reload = fn;
    rows = 20;
    cursor = 0xFFFFFFFFu;
    selected = 0;
    refilter();
    summary_cursor = (unsigned)(filter.type + 1);
    if (mode == LOGS_SCREEN_WINDOW) window_draw(); else panel_draw();
    while (!quit) {
        const int redraw = mode == LOGS_SCREEN_WINDOW ? window_events(1) : panel_keys();
        if (quit) break;
        if (redraw) { if (mode == LOGS_SCREEN_WINDOW) window_draw(); else panel_draw(); }
        if (!ping_sleep(1)) break;
    }
}

void logs_screen_close(void) {
    if (mode == LOGS_SCREEN_WINDOW && window) (void)kos_user_gfx_close(window);
    window = 0;
}
