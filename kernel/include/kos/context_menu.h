#ifndef KOS_CONTEXT_MENU_H
#define KOS_CONTEXT_MENU_H

/* Allocation-free menu state shared by the desktop and C applications.
   Coordinates and bounds are in the same space; the caller owns rendering
   and chooses which action corresponds to each returned row. */
typedef struct kos_context_menu {
    int x, y, width, row_height, rows;
    int hover, pressed, open;
} kos_context_menu_t;

static inline void kos_menu_close(kos_context_menu_t* m) {
    m->open = 0;
    m->hover = m->pressed = -1;
}

static inline int kos_menu_open(kos_context_menu_t* m, int x, int y,
                                int width, int row_height, int rows,
                                int bound_width, int bound_height) {
    kos_menu_close(m);
    if (width <= 0 || row_height <= 0 || rows <= 0 ||
        bound_width < width || bound_height < row_height ||
        rows > bound_height / row_height) return 0;
    const int max_x = bound_width - width;
    const int max_y = bound_height - rows * row_height;
    m->x = x < 0 ? 0 : (x > max_x ? max_x : x);
    m->y = y < 0 ? 0 : (y > max_y ? max_y : y);
    m->width = width;
    m->row_height = row_height;
    m->rows = rows;
    m->open = 1;
    return 1;
}

static inline int kos_menu_item_at(const kos_context_menu_t* m, int x, int y) {
    if (!m->open || x < m->x || x >= m->x + m->width || y < m->y ||
        y >= m->y + m->rows * m->row_height) return -1;
    return (y - m->y) / m->row_height;
}

static inline int kos_menu_release(kos_context_menu_t* m, int x, int y) {
    const int row = kos_menu_item_at(m, x, y);
    const int selected = row == m->pressed ? row : -1;
    kos_menu_close(m);
    return selected;
}
#endif
