#ifndef KOS_KCURSES_H
#define KOS_KCURSES_H

#include <kos/user_syscall.h>
#include <kos/user_process_monitor.h>

/* A user-owned surface. Presenting it still requires a trusted foreground
   console grant; there are no VGA, global keyboard or kernel pointers here. */
typedef struct kos_kcurses {
    uint16_t cells[KOS_TOP_ROWS * KOS_TOP_COLS];
    unsigned width, height;
} kos_kcurses_t;

static inline void kcurses_begin(kos_kcurses_t* s, unsigned width, unsigned height, uint8_t attr) {
    s->width = width < KOS_TOP_COLS ? width : KOS_TOP_COLS;
    s->height = height < KOS_TOP_ROWS ? height : KOS_TOP_ROWS;
    const uint16_t blank = (uint16_t)(((uint16_t)attr << 8) | ' ');
    for (unsigned i = 0; i < KOS_TOP_ROWS * KOS_TOP_COLS; ++i) s->cells[i] = blank;
}

static inline void kcurses_put(kos_kcurses_t* s, unsigned x, unsigned y, char ch, uint8_t attr) {
    const unsigned c = (uint8_t)ch;
    if (x < s->width && x < KOS_TOP_COLS && y < s->height && y < KOS_TOP_ROWS)
        s->cells[y * KOS_TOP_COLS + x] = (uint16_t)(((uint16_t)attr << 8) |
                                                   (c >= 32 && c <= 126 ? c : '?'));
}

static inline unsigned kcurses_text(kos_kcurses_t* s, unsigned x, unsigned y,
                                    const char* text, uint8_t attr) {
    if (y >= s->height || y >= KOS_TOP_ROWS) return x;
    while (x < s->width && x < KOS_TOP_COLS && *text) kcurses_put(s, x++, y, *text++, attr);
    return x;
}

static inline void kcurses_fill(kos_kcurses_t* s, unsigned y, uint8_t attr) {
    if (y < s->height && y < KOS_TOP_ROWS)
        for (unsigned x = 0; x < s->width && x < KOS_TOP_COLS; ++x) kcurses_put(s, x, y, ' ', attr);
}

static inline unsigned kcurses_number(kos_kcurses_t* s, unsigned x, unsigned y,
                                      uint32_t value, uint8_t attr) {
    char text[11];
    unsigned i = sizeof(text) - 1;
    text[i] = 0;
    do { text[--i] = (char)('0' + value % 10u); value /= 10u; } while (value);
    return kcurses_text(s, x, y, text + i, attr);
}

#if defined(__i386__) && !defined(__kcc__)
static inline int32_t kcurses_query(kos_top_panel_info_t* info) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TOP_PANEL),
                             (uint32_t)info, sizeof(*info), KOS_TOP_QUERY);
}

static inline int32_t kcurses_present(const kos_kcurses_t* s) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TOP_PANEL),
                             (uint32_t)s->cells, sizeof(s->cells), KOS_TOP_PRESENT);
}

static inline int32_t kcurses_key(void) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_READ),
                             KOS_SC_STDIN, 0, 0);
}
#endif
#endif
