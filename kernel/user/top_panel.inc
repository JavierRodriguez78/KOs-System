/* Included by hello.c, sharing its bounded process monitor helpers. */
#include <lib/libc/keys.h>

static uint16_t top_cells[KOS_TOP_ROWS * KOS_TOP_COLS];
static unsigned top_width, top_height;
enum { TOP_BODY = 0x07, TOP_TITLE = 0x2F, TOP_HILITE = 0x3F, TOP_GOOD = 0x0A, TOP_DIM = 0x08 };

static unsigned top_text(unsigned x, unsigned y, const char* s, unsigned attr) {
    if (y >= top_height) return x;
    while (*s && x < top_width) {
        const unsigned c = (uint8_t)*s++;
        top_cells[y * KOS_TOP_COLS + x++] = (uint16_t)((attr << 8) | (c >= 32 && c <= 126 ? c : '?'));
    }
    return x;
}

static unsigned top_number(unsigned x, unsigned y, uint32_t n, unsigned attr) {
    char v[11]; unsigned i = sizeof(v) - 1;
    v[i] = 0;
    do { v[--i] = (char)('0' + n % 10u); n /= 10u; } while (n);
    return top_text(x, y, v + i, attr);
}

static unsigned top_meter(unsigned x, unsigned y, unsigned percent, unsigned width) {
    x = top_text(x, y, "[", TOP_BODY);
    const unsigned filled = percent <= 100 ? percent * width / 100u : 0;
    for (unsigned i = 0; i < width && x < top_width; ++i)
        x = top_text(x, y, i < filled ? "#" : "-", i < filled ? TOP_GOOD : TOP_DIM);
    x = top_text(x, y, "] ", TOP_BODY);
    if (percent > 100) return top_text(x, y, "--%", TOP_BODY);
    return top_text(top_number(x, y, percent, TOP_BODY), y, "%", TOP_BODY);
}

static unsigned top_percent(uint32_t used, uint32_t total) {
    if (!total) return 101;
    if (used >= total) return 100;
    while (total > 0x00FFFFFFu) { total >>= 1; used >>= 1; }
    return used * 100u / total;
}

static char top_lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c; }
static int top_matches(const char* name, const char* filter) {
    if (!*filter) return 1;
    for (; *name; ++name) {
        unsigned i = 0;
        while (filter[i] && name[i] && top_lower(filter[i]) == top_lower(name[i])) ++i;
        if (!filter[i]) return 1;
    }
    return 0;
}
static int top_name_before(const char* a, const char* b) {
    while (*a && top_lower(*a) == top_lower(*b)) { ++a; ++b; }
    return top_lower(*a) < top_lower(*b);
}
enum { TOP_CPU_SORT, TOP_PID_SORT, TOP_TIME_SORT, TOP_NAME_SORT };
static int top_before(const kos_user_monitor_info_t* sample, const unsigned* cpu, unsigned a,
                      unsigned b, unsigned sort, int invert) {
    if (invert) { const unsigned v = a; a = b; b = v; }
    const kos_user_monitor_row_t* x = &sample->rows[a], *y = &sample->rows[b];
    if (sort == TOP_CPU_SORT && cpu[a] != cpu[b])
        return (cpu[a] <= 100 ? 1 + cpu[a] : 0) > (cpu[b] <= 100 ? 1 + cpu[b] : 0);
    if (sort == TOP_TIME_SORT && x->runtime_ticks != y->runtime_ticks) return x->runtime_ticks > y->runtime_ticks;
    if (sort == TOP_NAME_SORT) {
        if (top_name_before(x->name, y->name)) return 1;
        if (top_name_before(y->name, x->name)) return 0;
    }
    return x->pid < y->pid;
}

static int top_panel_query(kos_top_panel_info_t* v) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TOP_PANEL),
                             (uint32_t)v, sizeof(*v), KOS_TOP_QUERY);
}

static int top_panel_run(unsigned tenths) {
    kos_user_monitor_info_t samples[2];
    kos_top_panel_info_t cores[2];
    kos_user_monitor_info_t* before = &samples[0], *now = &samples[1];
    kos_top_panel_info_t* prev = &cores[0], *panel = &cores[1];
    before->count = before->tick = prev->online_cpus = 0;
    char filter[24] = {0};
    unsigned filter_size = 0, selected = 0, selection_pid = 0, first = 0;
    unsigned order[KOS_USER_MONITOR_ROWS], cpu[KOS_USER_MONITOR_ROWS];
    unsigned sort = TOP_CPU_SORT, remaining = 0;
    int editing = 0, help = 0, invert = 0, readonly_notice = 0, changed = 0;
    kos_user_memory_info_t mem;
    int memory_ok = 0;
    for (;;) {
        if (!remaining) {
            if (top_panel_query(panel) != KOS_SC_OK ||
                snapshot(KOS_SC_PROCESS_LIST, now, sizeof(*now)) != KOS_SC_OK ||
                now->size != sizeof(*now) || now->count > KOS_USER_MONITOR_ROWS) return 1;
            memory_ok = snapshot(KOS_SC_MEMORY_INFO, &mem, sizeof(mem)) == KOS_SC_OK &&
                        mem.total_frames && mem.free_frames <= mem.total_frames && mem.page_bytes == 4096;
        }
        top_width = panel->cols < KOS_TOP_COLS ? panel->cols : KOS_TOP_COLS;
        top_height = panel->rows < KOS_TOP_ROWS ? panel->rows : KOS_TOP_ROWS;
        if (!top_width || !top_height) return 1;
        const int narrow = top_width < 46 || top_height < 9;
        const unsigned per_row = top_width >= 72 ? 4u : top_width >= 54 ? 3u : 2u;
        const unsigned ncpu = panel->online_cpus < KOS_TOP_CPUS ? panel->online_cpus : KOS_TOP_CPUS;
        unsigned cpu_rows = (ncpu + per_row - 1) / per_row;
        if (cpu_rows > top_height / 3) cpu_rows = top_height / 3;
        const unsigned header = 3 + cpu_rows;
        const unsigned page = narrow ? 1 : top_height - header - 2;
        unsigned count = 0;
        for (unsigned i = 0; i < now->count; ++i) {
            cpu[i] = monitor_cpu(before, now, i);
            if (!top_matches(now->rows[i].name, filter)) continue;
            unsigned j = count++;
            while (j && top_before(now, cpu, i, order[j - 1], sort, invert)) { order[j] = order[j - 1]; --j; }
            order[j] = i;
        }
        if (!changed && selection_pid)
            for (unsigned i = 0; i < count; ++i)
                if (now->rows[order[i]].pid == selection_pid) { selected = i; break; }
        changed = 0;
        if (selected >= count) selected = count ? count - 1 : 0;
        selection_pid = count ? now->rows[order[selected]].pid : 0;
        if (selected < first) first = selected;
        if (selected >= first + page) first = selected - page + 1;
        if (count < page || first > count - page) first = count < page ? 0 : count - page;

        for (unsigned i = 0; i < KOS_TOP_COLS * KOS_TOP_ROWS; ++i) top_cells[i] = (TOP_BODY << 8) | ' ';
        for (unsigned i = 0; i < top_width; ++i) top_cells[i] = (TOP_TITLE << 8) | ' ';
        top_text(1, 0, "KOs top | Ring 3 | read-only", TOP_TITLE);
        if (narrow) {
            top_text(0, 2, "Enlarge terminal; q to quit", TOP_BODY);
        } else if (help) {
            top_text(1, 2, "Up/Down, PgUp/PgDn, Home/End: navigate", TOP_BODY);
            top_text(1, 3, "F3/F4 or /: filter by name; Esc: clear", TOP_BODY);
            top_text(1, 4, "F6: change sort; P CPU, N PID, T TIME, C NAME", TOP_BODY);
            top_text(1, 5, "I: reverse; F1/h: help; F10/q: quit", TOP_BODY);
            top_text(1, 6, "Only processes owned by your UID are shown.", TOP_BODY);
            top_text(1, 7, "Process signals and priority stay unavailable.", TOP_BODY);
        } else {
            for (unsigned i = 0; i < ncpu && i < cpu_rows * per_row; ++i) {
                unsigned pct = 101;
                if (i < prev->online_cpus) {
                    const uint32_t used = panel->cpu[i].busy - prev->cpu[i].busy;
                    const uint32_t idle = panel->cpu[i].idle - prev->cpu[i].idle;
                    pct = top_percent(used, used + idle);
                }
                const unsigned y = 1 + i / per_row;
                unsigned x = top_text(i % per_row * (top_width / per_row), y, "CPU", TOP_BODY);
                x = top_number(x, y, i, TOP_BODY);
                top_meter(x + 1, y, pct, 6);
            }
            unsigned x = top_text(0, 1 + cpu_rows, "Mem ", TOP_BODY);
            if (memory_ok) {
                const uint32_t used = mem.total_frames - mem.free_frames;
                x = top_meter(x, 1 + cpu_rows, top_percent(used, mem.total_frames), 10);
                x = top_number(x + 1, 1 + cpu_rows, used / 256, TOP_BODY);
                x = top_text(x, 1 + cpu_rows, "/", TOP_BODY);
                x = top_number(x, 1 + cpu_rows, mem.total_frames / 256, TOP_BODY);
                top_text(x, 1 + cpu_rows, " MiB", TOP_BODY);
            } else top_text(x, 1 + cpu_rows, "unavailable", TOP_DIM);
            x = top_text(0, 2 + cpu_rows, "Own processes: ", TOP_BODY);
            x = top_number(x, 2 + cpu_rows, count, TOP_BODY);
            x = top_text(x, 2 + cpu_rows, " | Sort: ", TOP_BODY);
            static const char* sorts[] = {"CPU", "PID", "TIME", "NAME"};
            x = top_text(x, 2 + cpu_rows, sorts[sort], TOP_BODY);
            x = top_text(x, 2 + cpu_rows, invert ? " ^" : " v", TOP_BODY);
            if (filter_size && !editing) top_text(top_text(x, 2 + cpu_rows, " | ", TOP_BODY), 2 + cpu_rows, filter, TOP_BODY);
            for (x = 0; x < top_width; ++x) top_cells[header * KOS_TOP_COLS + x] = (TOP_TITLE << 8) | ' ';
            top_text(1, header, "PID          CPU% CORE STATE   TIME(s) COMMAND", TOP_TITLE);
            for (unsigned j = first; j < count && j - first < page; ++j) {
                const unsigned i = order[j], y = header + 1 + j - first;
                const kos_user_monitor_row_t* p = &now->rows[i];
                const unsigned attr = j == selected ? TOP_HILITE : TOP_BODY;
                if (j == selected)
                    for (x = 0; x < top_width; ++x) top_cells[y * KOS_TOP_COLS + x] = (attr << 8) | ' ';
                top_number(1, y, p->pid, attr);
                if (cpu[i] == 101) top_text(14, y, "--", attr); else top_number(14, y, cpu[i], attr);
                top_number(19, y, p->cpu, attr);
                top_text(24, y, monitor_state(p->state), attr);
                top_number(32, y, p->runtime_ticks / KOS_USER_MONITOR_HZ, attr);
                top_text(40, y, p->name, attr);
            }
            if (!count) top_text(1, header + 1, "No matching processes", TOP_BODY);
        }
        if (editing) {
            top_text(top_text(0, top_height - 1, "Filter: ", TOP_HILITE), top_height - 1, filter, TOP_HILITE);
        } else if (readonly_notice) {
            top_text(0, top_height - 1, "Read-only: process controls are unavailable", TOP_HILITE);
        } else {
            top_text(0, top_height - 1, "F1 Help  F4 Filter  F6 Sort  F10 Quit", TOP_HILITE);
        }
        if (kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TOP_PANEL),
                              (uint32_t)top_cells, sizeof(top_cells), KOS_TOP_PRESENT) != KOS_SC_OK) return 1;

        int32_t key;
        if (!remaining) remaining = tenths;
        for (;;) {
            if (call(KOS_SC_SLEEP_TICKS, KOS_USER_MONITOR_HZ / 10u, 0, 0) != KOS_SC_OK) return 1;
            key = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_READ), KOS_SC_STDIN, 0, 0);
            --remaining;
            if (key >= 0 || !remaining) break;
            if (key != KOS_SC_E_AGAIN) return 1;
        }
        if (key >= 0) {
            const unsigned k = (unsigned)key;
            readonly_notice = 0;
            if (k == (uint8_t)KOS_KEY_F10 || (!editing && (k == 'q' || k == 'Q'))) return 0;
            if (editing) {
                if (k == KOS_KEY_ESC) { filter_size = 0; filter[0] = 0; editing = 0; }
                else if (k == '\n') editing = 0;
                else if (k == '\b' && filter_size) filter[--filter_size] = 0;
                else if (k >= 32 && k <= 126 && filter_size + 1 < sizeof(filter)) {
                    filter[filter_size++] = (char)k; filter[filter_size] = 0;
                }
                selected = first = 0; changed = 1;
            } else if (k == (uint8_t)KOS_KEY_F1 || k == 'h' || k == '?') help = !help;
            else if (k == KOS_KEY_ESC) { if (help) help = 0; else { filter_size = 0; filter[0] = 0; } }
            else if (!help) {
                if (k == '/' || k == (uint8_t)KOS_KEY_F3 || k == (uint8_t)KOS_KEY_F4) editing = 1;
                else if (k == (uint8_t)KOS_KEY_DOWN || k == 'j') { ++selected; changed = 1; }
                else if (k == (uint8_t)KOS_KEY_UP || k == 'k') { if (selected) --selected; changed = 1; }
                else if (k == (uint8_t)KOS_KEY_PAGEDOWN) { selected += page; changed = 1; }
                else if (k == (uint8_t)KOS_KEY_PAGEUP) { selected = selected > page ? selected - page : 0; changed = 1; }
                else if (k == (uint8_t)KOS_KEY_HOME) { selected = 0; changed = 1; }
                else if (k == (uint8_t)KOS_KEY_END) { selected = count ? count - 1 : 0; changed = 1; }
                else if (k == (uint8_t)KOS_KEY_F6) sort = (sort + 1) % 4;
                else if (k == 'P' || k == 'p') sort = TOP_CPU_SORT;
                else if (k == 'N' || k == 'n') sort = TOP_PID_SORT;
                else if (k == 'T' || k == 't') sort = TOP_TIME_SORT;
                else if (k == 'C' || k == 'c') sort = TOP_NAME_SORT;
                else if (k == 'I' || k == 'i') invert = !invert;
                else if (k == (uint8_t)KOS_KEY_F9 || k == (uint8_t)KOS_KEY_F7 || k == (uint8_t)KOS_KEY_F8) readonly_notice = 1;
            }
        }
        if (!remaining) {
            kos_user_monitor_info_t* tmp = before; before = now; now = tmp;
            kos_top_panel_info_t* tmp_panel = prev; prev = panel; panel = tmp_panel;
        }
    }
}
