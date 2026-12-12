// top: interactive thread viewer in the style of htop.
//
// Usage: top [-d TENTHS] [-t] [-K]
//   -d  refresh interval in tenths of a second (default 10)
//   -t  start in tree view       -K  hide kernel/service threads
//
// The screen is built in a cell buffer and handed to the terminal in one call
// per refresh (kos_term_screen), so it works on the graphical terminal and in
// text mode alike, without flicker.
//
// Keys (as in htop):
//   Up/Down PgUp/PgDn Home/End  move the selection     Space  tag, U untag all
//   F1 h ?  help                F2 S  setup            F3 /   search (F3 next)
//   F4 \    filter              F5 t  tree view        F6 < > sort column menu
//   P M T N sort by CPU, MEM, TIME, PID                 I      invert order
//   F7 ]    raise priority      F8 [  lower priority   F9 k   kill / stop / continue
//   K       hide kernel threads F10 q Ctrl+C quit

#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/proc.h>
#include <lib/libc/keys.h>
#include <lib/libc/net.h>

// ---------------------------------------------------------------- colours

enum {
    BLACK = 0, BLUE = 1, GREEN = 2, CYAN = 3, RED = 4, MAGENTA = 5, BROWN = 6, GRAY = 7,
    DGRAY = 8, LBLUE = 9, LGREEN = 10, LCYAN = 11, LRED = 12, LMAGENTA = 13, YELLOW = 14, WHITE = 15
};
#define A(fg, bg) ((uint8_t)(((bg) << 4) | (fg)))

#define AT_TEXT      A(GRAY, BLACK)
#define AT_LABEL     A(LCYAN, BLACK)
#define AT_BRACKET   A(WHITE, BLACK)
#define AT_VALUE     A(WHITE, BLACK)
#define AT_HEADER    A(BLACK, GREEN)
#define AT_SORTCOL   A(BLACK, CYAN)
#define AT_SELECT    A(BLACK, CYAN)
#define AT_FKEY      A(WHITE, BLACK)
#define AT_FLABEL    A(BLACK, CYAN)
#define AT_TAG       A(YELLOW, BLACK)
#define AT_KTHREAD   A(LGREEN, BLACK)
#define AT_PANEL     A(BLACK, GREEN)
#define AT_MSG       A(YELLOW, BLACK)
#define AT_ERR       A(WHITE, RED)

// ---------------------------------------------------------------- screen

#define MAXW 132
#define MAXH 60
static uint16_t scr[MAXW * MAXH];
static uint32_t W = 80, H = 25;

static void put(uint32_t x, uint32_t y, char c, uint8_t a) {
    if (x < W && y < H) scr[y * W + x] = (uint16_t)(((uint16_t)a << 8) | (uint8_t)c);
}
static void fill(uint32_t x, uint32_t y, uint32_t w, char c, uint8_t a) {
    for (uint32_t i = 0; i < w; ++i) put(x + i, y, c, a);
}
// Write s at x (at most maxw chars); returns the column after it.
static uint32_t text(uint32_t x, uint32_t y, const char* s, uint8_t a, uint32_t maxw) {
    uint32_t i = 0;
    for (; s && s[i] && i < maxw; ++i) put(x + i, y, s[i], a);
    return x + i;
}
static uint32_t slen(const char* s) { uint32_t n = 0; while (s && s[n]) ++n; return n; }
// Right-align s in [x, x + w)
static void rtext(uint32_t x, uint32_t y, uint32_t w, const char* s, uint8_t a) {
    uint32_t n = slen(s);
    if (n > w) n = w;
    fill(x, y, w - n, ' ', a);
    text(x + w - n, y, s, a, n);
}

// ---------------------------------------------------------------- formatting

static char* fmt_uint(char* p, uint32_t v) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n) *p++ = t[--n];
    *p = 0;
    return p;
}
static char* fmt_2(char* p, uint32_t v) { *p++ = (char)('0' + (v / 10) % 10); *p++ = (char)('0' + v % 10); *p = 0; return p; }
// tenths -> "12.3"
static void fmt_tenths(char* o, uint32_t v) { char* p = fmt_uint(o, v / 10u); *p++ = '.'; *p++ = (char)('0' + v % 10u); *p = 0; }
// ticks (centiseconds) -> "m:ss.cc"
static void fmt_time(char* o, uint32_t cs) {
    char* p = fmt_uint(o, cs / 6000u); *p++ = ':';
    p = fmt_2(p, (cs / 100u) % 60u); *p++ = '.';
    fmt_2(p, cs % 100u);
}
// KiB -> "512K" / "12.3M" / "1.2G"
static void fmt_kb(char* o, uint32_t kb) {
    if (kb < 1024u) { char* p = fmt_uint(o, kb); *p++ = 'K'; *p = 0; return; }
    uint32_t mb10 = kb * 10u / 1024u;
    if (kb >= 1024u * 1024u) { uint32_t gb10 = kb / 1024u * 10u / 1024u; fmt_tenths(o, gb10); char* p = o + slen(o); *p++ = 'G'; *p = 0; return; }
    if (mb10 >= 1000u) { char* p = fmt_uint(o, mb10 / 10u); *p++ = 'M'; *p = 0; return; }
    fmt_tenths(o, mb10); char* p = o + slen(o); *p++ = 'M'; *p = 0;
}
static void fmt_hms(char* o, uint32_t s) {
    char* p = o;
    if (s >= 86400u) { p = fmt_uint(p, s / 86400u); const char* d = " days, "; while (*d) *p++ = *d++; s %= 86400u; }
    p = fmt_2(p, s / 3600u); *p++ = ':';
    p = fmt_2(p, (s / 60u) % 60u); *p++ = ':';
    fmt_2(p, s % 60u);
}
static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int contains(const char* hay, const char* needle) {
    if (!needle[0]) return 1;
    for (uint32_t i = 0; hay[i]; ++i) {
        uint32_t j = 0;
        while (needle[j] && hay[i + j] && lower(hay[i + j]) == lower(needle[j])) ++j;
        if (!needle[j]) return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- data

#define MAXP 96
static kos_proc_t procs[MAXP];
static uint32_t nprocs;
static uint32_t cpu10[MAXP];                 // per thread, tenths of a percent
static struct { uint32_t tid, runtime; } prev[MAXP];
static uint32_t nprev;
static uint32_t cpu_total10;                 // all CPUs, busy share
#define MAXCPU 16
static kos_cpu_t cpus[MAXCPU], cpus_prev[MAXCPU];
static uint32_t ncpu = 1;
static uint32_t cpu_pct10[MAXCPU];           // per CPU, busy share
static uint32_t mem_total_kb, mem_used_kb, heap_total_kb, heap_used_kb;
static uint32_t load1000[3];                 // load averages x1000
static uint32_t last_sample_ms;
static uint32_t running_now;

static uint32_t tagged[MAXP]; static uint32_t ntagged;
static int is_tagged(uint32_t tid) { for (uint32_t i = 0; i < ntagged; ++i) if (tagged[i] == tid) return 1; return 0; }
static void toggle_tag(uint32_t tid) {
    for (uint32_t i = 0; i < ntagged; ++i) if (tagged[i] == tid) { tagged[i] = tagged[--ntagged]; return; }
    if (ntagged < MAXP) tagged[ntagged++] = tid;
}

static int is_idle(const kos_proc_t* p) {         // idle-thread (CPU 0), idle-cpuN
    return p->name[0] == 'i' && p->name[1] == 'd' && p->name[2] == 'l' && p->name[3] == 'e' && p->name[4] == '-';
}

static void sample(void) {
    nprocs = (uint32_t)kos_proc_list(procs, MAXP);
    // CPU share of each thread since the previous sample
    uint32_t delta[MAXP], total = 0, idle = 0;
    for (uint32_t i = 0; i < nprocs; ++i) {
        uint32_t before = procs[i].runtime;                    // new thread: count from 0... of this sample
        int found = 0;
        for (uint32_t j = 0; j < nprev; ++j) if (prev[j].tid == procs[i].tid) { before = prev[j].runtime; found = 1; break; }
        if (!found) before = procs[i].runtime;
        delta[i] = procs[i].runtime - before;
        total += delta[i];
        if (is_idle(&procs[i])) idle += delta[i];
    }
    // Per-CPU busy time. A thread's CPU% is relative to one CPU (as in htop):
    // with n CPUs the threads add up to n x 100%.
    int32_t nc = kos_cpu_stats(cpus, MAXCPU);
    uint32_t per_cpu_ticks = 0;
    if (nc > 0) {
        uint32_t sum_busy = 0, sum_all = 0;
        ncpu = (uint32_t)nc;
        for (uint32_t c = 0; c < ncpu; ++c) {
            const uint32_t db = cpus[c].busy_ticks - cpus_prev[c].busy_ticks;
            const uint32_t di = cpus[c].idle_ticks - cpus_prev[c].idle_ticks;
            cpu_pct10[c] = (db + di) ? (db * 1000u + (db + di) / 2) / (db + di) : 0;
            sum_busy += db; sum_all += db + di;
            cpus_prev[c] = cpus[c];
        }
        cpu_total10 = sum_all ? (sum_busy * 1000u + sum_all / 2) / sum_all : 0;
        per_cpu_ticks = sum_all / ncpu;
    } else {                                   // older kernel: one CPU
        ncpu = 1;
        cpu_total10 = total ? ((total - idle) * 1000u + total / 2) / total : 0;
        cpu_pct10[0] = cpu_total10;
        per_cpu_ticks = total;
    }
    for (uint32_t i = 0; i < nprocs; ++i) {
        uint32_t v = per_cpu_ticks ? (delta[i] * 1000u + per_cpu_ticks / 2) / per_cpu_ticks : 0;
        cpu10[i] = v > 1000u ? 1000u : v;
    }
    nprev = nprocs;
    for (uint32_t i = 0; i < nprocs; ++i) { prev[i].tid = procs[i].tid; prev[i].runtime = procs[i].runtime; }

    // Memory (4 KiB frames) and kernel heap
    ApiTableC* api = kos_sys_table();
    uint32_t tf = api->get_total_frames ? api->get_total_frames() : 0;
    uint32_t ff = api->get_free_frames ? api->get_free_frames() : 0;
    mem_total_kb = tf * 4u; mem_used_kb = (tf - ff) * 4u;
    heap_total_kb = api->get_heap_size ? api->get_heap_size() / 1024u : 0;
    heap_used_kb = api->get_heap_used ? api->get_heap_used() / 1024u : 0;

    // Load average: runnable threads (idle excluded), decayed per elapsed second
    running_now = 0;
    for (uint32_t i = 0; i < nprocs; ++i)
        if ((procs[i].state == KOS_PROC_RUNNING || procs[i].state == KOS_PROC_READY) && !is_idle(&procs[i]))
            ++running_now;
    const uint32_t now = kos_uptime_ms();
    uint32_t secs = last_sample_ms ? (now - last_sample_ms + 500u) / 1000u : 1u;
    if (secs > 900u) secs = 900u;
    static const uint32_t decay[3] = {9835u, 9967u, 9989u};  // exp(-1/60), exp(-1/300), exp(-1/900) x10000
    for (uint32_t s = 0; s < secs; ++s)
        for (int k = 0; k < 3; ++k)
            load1000[k] = (load1000[k] * decay[k] + running_now * 1000u * (10000u - decay[k])) / 10000u;
    last_sample_ms = now;
}

// ---------------------------------------------------------------- view state

enum { SORT_PID, SORT_USER, SORT_PRI, SORT_STATE, SORT_PROCESSOR, SORT_CPU, SORT_MEM, SORT_RES, SORT_TIME, SORT_NAME, SORT_COUNT };
static const char* sort_names[SORT_COUNT] = {"PID", "USER", "PRI", "STATE", "PROCESSOR", "PERCENT_CPU", "PERCENT_MEM", "RES", "TIME", "Command"};
static int sort_key = SORT_CPU;
static int sort_desc = 1;
static int tree_view = 0;
static int hide_kernel = 0;
static uint32_t delay_tenths = 10;
static char search[32], filter[32];

enum { M_NORMAL, M_SEARCH, M_FILTER, M_SORT, M_KILL, M_SETUP, M_HELP };
static int mode = M_NORMAL;
static int panel_sel = 0;

static uint32_t order[MAXP], depth[MAXP], last_child[MAXP];
static uint32_t nshown;
static int sel = 0, scroll_top = 0;
static uint32_t sel_tid = 0;

static char message[80];
static uint8_t message_attr = AT_MSG;
static uint32_t message_until;

static void say(const char* m, uint8_t a) {
    uint32_t i = 0;
    for (; m[i] && i + 1 < sizeof(message); ++i) message[i] = m[i];
    message[i] = 0; message_attr = a; message_until = kos_uptime_ms() + 3000u;
}

static const char* user_of(const kos_proc_t* p) { return (p->flags & KOS_PROC_F_SYSTEM) ? "system" : "root"; }
static char state_char(uint8_t s) {
    switch (s) { case KOS_PROC_RUNNING: return 'R'; case KOS_PROC_READY: return 'R'; case KOS_PROC_BLOCKED: return 'D';
                 case KOS_PROC_SLEEPING: return 'S'; case KOS_PROC_SUSPENDED: return 'T'; default: return 'Z'; }
}
static uint32_t mem10(const kos_proc_t* p) {
    return mem_total_kb ? (p->stack_size / 1024u * 1000u + mem_total_kb / 2) / mem_total_kb : 0;
}

static int cmp(uint32_t a, uint32_t b) {
    const kos_proc_t* x = &procs[a]; const kos_proc_t* y = &procs[b];
    int r = 0;
    switch (sort_key) {
        case SORT_PID:   r = (x->tid > y->tid) - (x->tid < y->tid); break;
        case SORT_USER:  r = strcmp(user_of(x), user_of(y)); break;
        case SORT_PRI:   r = (x->priority > y->priority) - (x->priority < y->priority); break;
        case SORT_STATE: r = (state_char(x->state) > state_char(y->state)) - (state_char(x->state) < state_char(y->state)); break;
        case SORT_PROCESSOR: r = (x->cpu > y->cpu) - (x->cpu < y->cpu); break;
        case SORT_CPU:   r = (cpu10[a] > cpu10[b]) - (cpu10[a] < cpu10[b]); break;
        case SORT_MEM:
        case SORT_RES:   r = (x->stack_size > y->stack_size) - (x->stack_size < y->stack_size); break;
        case SORT_TIME:  r = (x->runtime > y->runtime) - (x->runtime < y->runtime); break;
        case SORT_NAME:  r = strcmp(x->name, y->name); break;
    }
    if (r == 0) r = (x->tid > y->tid) - (x->tid < y->tid);
    return sort_desc ? -r : r;
}

static int visible(uint32_t i) {
    if (hide_kernel && (procs[i].flags & KOS_PROC_F_SYSTEM) && !(procs[i].flags & KOS_PROC_F_CURRENT)) return 0;
    if (filter[0] && !contains(procs[i].name, filter)) return 0;
    return 1;
}

static void sort_idx(uint32_t* v, uint32_t n) {           // insertion sort (small n)
    for (uint32_t i = 1; i < n; ++i) {
        uint32_t k = v[i]; int j = (int)i - 1;
        while (j >= 0 && cmp(v[j], k) > 0) { v[j + 1] = v[j]; --j; }
        v[j + 1] = k;
    }
}

static int find_tid(uint32_t tid) { for (uint32_t i = 0; i < nprocs; ++i) if (procs[i].tid == tid) return (int)i; return -1; }

static void add_subtree(uint32_t i, uint32_t d, uint32_t is_last) {
    if (nshown >= MAXP) return;
    order[nshown] = i; depth[nshown] = d; last_child[nshown] = is_last; ++nshown;
    uint32_t kids[MAXP], nk = 0;
    for (uint32_t j = 0; j < nprocs; ++j)
        if (j != i && procs[j].parent == procs[i].tid && visible(j)) kids[nk++] = j;
    sort_idx(kids, nk);
    for (uint32_t k = 0; k < nk; ++k) add_subtree(kids[k], d + 1, k + 1 == nk);
}

static void build_view(void) {
    nshown = 0;
    if (tree_view) {
        uint32_t roots[MAXP], nr = 0;
        for (uint32_t i = 0; i < nprocs; ++i)
            if (visible(i) && (procs[i].parent == 0 || find_tid(procs[i].parent) < 0 || !visible((uint32_t)find_tid(procs[i].parent))))
                roots[nr++] = i;
        sort_idx(roots, nr);
        for (uint32_t r = 0; r < nr; ++r) add_subtree(roots[r], 0, 1);
    } else {
        for (uint32_t i = 0; i < nprocs; ++i) if (visible(i)) { order[nshown] = i; depth[nshown] = 0; ++nshown; }
        sort_idx(order, nshown);
    }
    // Keep the selection on the same thread
    sel = 0;
    for (uint32_t k = 0; k < nshown; ++k) if (procs[order[k]].tid == sel_tid) { sel = (int)k; break; }
    if (nshown && sel >= (int)nshown) sel = (int)nshown - 1;
    if (nshown) sel_tid = procs[order[sel]].tid;
}

// ---------------------------------------------------------------- drawing

static void meter(uint32_t x, uint32_t y, uint32_t w, const char* label, uint32_t part10, const char* right, uint8_t bar) {
    // "  CPU[|||||||          23.4%]"
    text(x, y, label, AT_LABEL, 3);
    put(x + 3, y, '[', AT_BRACKET);
    const uint32_t inner = w > 5 ? w - 5 : 1;
    uint32_t fillw = part10 > 1000u ? inner : part10 * inner / 1000u;
    const uint32_t rl = slen(right);
    for (uint32_t i = 0; i < inner; ++i) {
        char c = i < fillw ? '|' : ' ';
        uint8_t a = i < fillw ? bar : AT_TEXT;
        if (i + rl >= inner) { c = right[i + rl - inner]; a = A(GRAY, BLACK); }
        put(x + 4 + i, y, c, a);
    }
    put(x + 4 + inner, y, ']', AT_BRACKET);
}

// Rows taken by the meters: one per CPU (two per row past 4 CPUs), Mem, Heap.
static uint32_t cpu_rows(void) { return ncpu <= 4 ? ncpu : (ncpu + 1) / 2; }
static uint32_t header_rows(void) { uint32_t r = cpu_rows() + 2; return r < 3 ? 3 : r; }

static void draw_header(void) {
    const uint32_t lw = W / 2 - 1;
    char t[40], u[24];
    // One meter per CPU, labelled with its number as in htop
    const uint32_t two = ncpu > 4;
    const uint32_t mw = two ? (lw - 2) / 2 : lw - 2;
    for (uint32_t c = 0; c < ncpu; ++c) {
        const uint32_t row = two ? c / 2 : c;
        const uint32_t x = 2 + (two ? (c % 2) * (mw + 1) : 0);
        char lab[4]; lab[0] = ' '; lab[1] = c >= 10 ? (char)('0' + c / 10) : ' '; lab[2] = (char)('0' + c % 10); lab[3] = 0;
        fmt_tenths(t, cpu_pct10[c]); { char* p = t + slen(t); *p++ = '%'; *p = 0; }
        meter(x, row, mw, lab, cpu_pct10[c], t, A(LGREEN, BLACK));
    }
    const uint32_t my = cpu_rows();
    fmt_kb(t, mem_used_kb); { char* p = t + slen(t); *p++ = '/'; fmt_kb(p, mem_total_kb); }
    meter(2, my, lw - 2, "Mem", mem_total_kb ? mem_used_kb * 1000u / mem_total_kb : 0, t, A(LGREEN, BLACK));
    fmt_kb(t, heap_used_kb); { char* p = t + slen(t); *p++ = '/'; fmt_kb(p, heap_total_kb); }
    meter(2, my + 1, lw - 2, "Hep", heap_total_kb ? heap_used_kb * 1000u / heap_total_kb : 0, t, A(LCYAN, BLACK));

    const uint32_t rx = lw + 3;
    uint32_t user = 0;
    for (uint32_t i = 0; i < nprocs; ++i) if (!(procs[i].flags & KOS_PROC_F_SYSTEM)) ++user;
    uint32_t x = text(rx, 0, "Tasks: ", AT_LABEL, 20);
    fmt_uint(u, user); x = text(x, 0, u, AT_VALUE, 8); x = text(x, 0, ", ", AT_LABEL, 2);
    fmt_uint(u, nprocs); x = text(x, 0, u, AT_VALUE, 8); x = text(x, 0, " thr; ", AT_LABEL, 6);
    fmt_uint(u, running_now); x = text(x, 0, u, A(LGREEN, BLACK), 8); text(x, 0, " running", AT_LABEL, 8);

    x = text(rx, 1, "Load average: ", AT_LABEL, 20);
    for (int k = 0; k < 3; ++k) {
        char* p = fmt_uint(u, load1000[k] / 1000u); *p++ = '.'; fmt_2(p, (load1000[k] % 1000u) / 10u);
        x = text(x, 1, u, k == 0 ? AT_VALUE : AT_TEXT, 8); x = text(x, 1, " ", AT_TEXT, 1);
    }
    x = text(rx, 2, "Uptime: ", AT_LABEL, 20);
    fmt_hms(t, kos_uptime_ms() / 1000u);
    text(x, 2, t, AT_VALUE, 30);
    if (ncpu > 1) {
        x = text(rx, 3, "CPUs: ", AT_LABEL, 20);
        fmt_uint(u, ncpu); x = text(x, 3, u, AT_VALUE, 8);
        fmt_tenths(t, cpu_total10); { char* p = t + slen(t); *p++ = '%'; *p = 0; }
        x = text(x, 3, "  avg ", AT_LABEL, 6); text(x, 3, t, AT_VALUE, 10);
    }

    if (message[0] && kos_uptime_ms() < message_until) text(2, header_rows(), message, message_attr, W - 4);
    else message[0] = 0;
}

// Column layout
#define C_PID   0
#define C_USER  6
#define C_PRI   13
#define C_S     17
#define C_PROC  19
#define C_CPU   23
#define C_MEM   29
#define C_RES   35
#define C_TIME  41
#define C_CMD   51

static void draw_columns(uint32_t y) {
    fill(0, y, W, ' ', AT_HEADER);
    struct { uint32_t x, w; int right; const char* name; int key; } cols[] = {
        {C_PID, 5, 1, "PID", SORT_PID}, {C_USER, 6, 0, "USER", SORT_USER}, {C_PRI, 3, 1, "PRI", SORT_PRI},
        {C_S, 1, 0, "S", SORT_STATE}, {C_PROC, 3, 1, "CPU", SORT_PROCESSOR}, {C_CPU, 5, 1, "CPU%", SORT_CPU}, {C_MEM, 5, 1, "MEM%", SORT_MEM},
        {C_RES, 5, 1, "RES", SORT_RES}, {C_TIME, 9, 1, "TIME+", SORT_TIME}, {C_CMD, 7, 0, "Command", SORT_NAME},
    };
    for (uint32_t i = 0; i < sizeof(cols) / sizeof(cols[0]); ++i) {
        uint8_t a = (cols[i].key == sort_key && !tree_view) ? AT_SORTCOL : AT_HEADER;
        if (cols[i].right) rtext(cols[i].x, y, cols[i].w, cols[i].name, a);
        else { fill(cols[i].x, y, cols[i].w, ' ', a); text(cols[i].x, y, cols[i].name, a, cols[i].w); }
    }
}

static void draw_row(uint32_t y, uint32_t k, int selected) {
    const uint32_t i = order[k];
    const kos_proc_t* p = &procs[i];
    const int tag = is_tagged(p->tid);
    uint8_t base = selected ? AT_SELECT : (tag ? AT_TAG : AT_TEXT);
    fill(0, y, W, ' ', base);
    char t[32];
    fmt_uint(t, p->tid); rtext(C_PID, y, 5, t, base);
    text(C_USER, y, user_of(p), base, 6);
    fmt_uint(t, p->priority); rtext(C_PRI, y, 3, t, base);
    char sc = state_char(p->state);
    put(C_S, y, sc, selected || tag ? base : (sc == 'R' ? A(LGREEN, BLACK) : sc == 'D' ? A(LRED, BLACK) :
                                              sc == 'T' ? A(YELLOW, BLACK) : base));
    fmt_uint(t, p->cpu); rtext(C_PROC, y, 3, t, base);
    fmt_tenths(t, cpu10[i]); rtext(C_CPU, y, 5, t, base);
    fmt_tenths(t, mem10(p)); rtext(C_MEM, y, 5, t, base);
    fmt_kb(t, p->stack_size / 1024u); rtext(C_RES, y, 5, t, base);
    fmt_time(t, p->runtime); rtext(C_TIME, y, 9, t, base);
    uint32_t x = C_CMD;
    if (tree_view && depth[k]) {
        for (uint32_t d = 1; d < depth[k]; ++d) x = text(x, y, "   ", base, 3);
        x = text(x, y, last_child[k] ? "`- " : "|- ", selected ? base : A(DGRAY, BLACK), 3);
    }
    uint8_t na = selected ? base : tag ? AT_TAG : (p->flags & KOS_PROC_F_SYSTEM) ? AT_KTHREAD : A(WHITE, BLACK);
    text(x, y, p->name, na, W > x ? W - x : 0);
}

static void fkeys(uint32_t y, const char* const* items, uint32_t n) {
    fill(0, y, W, ' ', AT_FLABEL);
    uint32_t x = 0;
    for (uint32_t i = 0; i + 1 < n * 2 && i < n * 2; i += 2) {
        x = text(x, y, items[i], AT_FKEY, W - x);
        x = text(x, y, items[i + 1], AT_FLABEL, W - x);
    }
}

static void draw_footer(void) {
    const uint32_t y = H - 1;
    if (mode == M_SEARCH || mode == M_FILTER) {
        const char* k[4];
        k[0] = mode == M_SEARCH ? "F3" : "Enter"; k[1] = mode == M_SEARCH ? "Next  " : "Done  ";
        k[2] = "Esc"; k[3] = mode == M_SEARCH ? "Cancel  " : "Clear  ";
        fkeys(y, k, 2);
        uint32_t x = slen(k[0]) + slen(k[1]) + slen(k[2]) + slen(k[3]);
        x = text(x, y, mode == M_SEARCH ? " Search: " : " Filter: ", AT_FKEY, W - x);
        const char* s = mode == M_SEARCH ? search : filter;
        int miss = 0;
        if (mode == M_SEARCH && s[0]) { miss = 1; for (uint32_t i = 0; i < nshown; ++i) if (contains(procs[order[i]].name, s)) { miss = 0; break; } }
        x = text(x, y, s, miss ? AT_ERR : AT_FKEY, W - x);
        put(x, y, '_', AT_FKEY);
        return;
    }
    static const char* const k[] = {"F1", "Help  ", "F2", "Setup ", "F3", "Search", "F4", "Filter", "F5", "Tree  ",
                                    "F6", "SortBy", "F7", "Nice -", "F8", "Nice +", "F9", "Kill  ", "F10", "Quit"};
    fkeys(y, k, 10);
    if (filter[0]) {                       // htop shows the active filter in the bar
        uint32_t x = W > 24 ? W - 24 : 0;
        fill(x, y, W - x, ' ', AT_FKEY);
        x = text(x, y, " Filter: ", AT_FKEY, 9);
        text(x, y, filter, AT_FKEY, W - x);
    }
}

static const char* kill_items[] = {"15 SIGTERM", " 9 SIGKILL", "19 SIGSTOP", "18 SIGCONT"};
#define KILL_N 4

static void panel(const char* title, const char* const* items, uint32_t n, int cur) {
    const uint32_t pw = 18, y0 = header_rows() + 1;
    fill(0, y0, pw, ' ', AT_PANEL);
    text(0, y0, title, AT_PANEL, pw);
    for (uint32_t i = 0; i < n && y0 + 1 + i < H - 1; ++i) {
        uint8_t a = ((int)i == cur) ? AT_SELECT : AT_TEXT;
        fill(0, y0 + 1 + i, pw, ' ', a);
        text(1, y0 + 1 + i, items[i], a, pw - 1);
        put(pw, y0 + 1 + i, '|', AT_TEXT);
    }
    for (uint32_t y = y0 + 1 + n; y < H - 1; ++y) { fill(0, y, pw, ' ', AT_TEXT); put(pw, y, '|', AT_TEXT); }
}

static const char* setup_items[4];
static char setup_buf[4][24];
#define SETUP_N 4
static void build_setup(void) {
    const char* names[SETUP_N] = {"Tree view", "Hide kernel thr", "Sort descending", "Delay"};
    int vals[SETUP_N] = {tree_view, hide_kernel, sort_desc, 0};
    for (int i = 0; i < SETUP_N; ++i) {
        char* p = setup_buf[i];
        if (i < 3) { *p++ = '['; *p++ = vals[i] ? 'x' : ' '; *p++ = ']'; *p++ = ' '; }
        const char* n = names[i]; while (*n) *p++ = *n++;
        if (i == 3) { *p++ = ' '; char t[8]; fmt_tenths(t, delay_tenths); const char* q = t; while (*q) *p++ = *q++; *p++ = 's'; }
        *p = 0;
        setup_items[i] = setup_buf[i];
    }
}

static const char* const help_lines[] = {
    "KOs top - an htop-style thread viewer",
    "",
    "The numbered meters are the CPUs (busy time). CPU% is a thread's use of one",
    "CPU since the last refresh, CPU the processor it runs on. RES/MEM%: its stack.",
    "State: R running/ready  S sleeping  D blocked  T stopped (SIGSTOP)",
    "",
    "Arrows PgUp PgDn Home End  select      Space  tag thread   U  untag all",
    "F2 S      setup                         F3 /   search (F3: next match)",
    "F4 \\      filter by name                F5 t   tree view",
    "F6 < >    choose sort column            P M T N  sort by CPU, MEM, TIME, PID",
    "I         invert sort order             K      hide kernel threads",
    "F7 ]      raise priority (Nice -)       F8 [   lower priority (Nice +)",
    "F9 k      send signal: TERM/KILL end the thread, STOP suspends, CONT resumes",
    "          (to the tagged threads, else the selected one)",
    "F10 q     quit                          Ctrl+C quit",
    "",
    "Priorities: 0 critical, 1 high, 2 normal, 3 low, 4 idle.",
    "System threads vital to the kernel (idle, keyboard, timer, main) are protected.",
    "",
    "Press any key to return.",
};

static void render(void) {
    for (uint32_t i = 0; i < W * H; ++i) scr[i] = (uint16_t)((AT_TEXT << 8) | ' ');
    if (mode == M_HELP) {
        for (uint32_t i = 0; i < sizeof(help_lines) / sizeof(help_lines[0]) && i + 1 < H; ++i)
            text(1, i + 1, help_lines[i], i == 0 ? A(WHITE, BLACK) : AT_TEXT, W - 2);
        kos_term_screen(scr, W, H);
        return;
    }
    draw_header();
    const uint32_t hdr = header_rows() + 1;          // meters + message line
    draw_columns(hdr);
    const uint32_t list_y = hdr + 1, list_h = H > list_y + 2 ? H - list_y - 1 : 1;
    if (sel < scroll_top) scroll_top = sel;
    if (sel >= scroll_top + (int)list_h) scroll_top = sel - (int)list_h + 1;
    if (scroll_top > 0 && scroll_top + (int)list_h > (int)nshown) scroll_top = (int)nshown > (int)list_h ? (int)nshown - (int)list_h : 0;
    for (uint32_t r = 0; r < list_h && (uint32_t)scroll_top + r < nshown; ++r)
        draw_row(list_y + r, (uint32_t)scroll_top + r, (int)(scroll_top + r) == sel);
    if (mode == M_SORT) panel("Sort by", sort_names, SORT_COUNT, panel_sel);
    else if (mode == M_KILL) panel("Send signal:", kill_items, KILL_N, panel_sel);
    else if (mode == M_SETUP) { build_setup(); panel("Setup", setup_items, SETUP_N, panel_sel); }
    draw_footer();
    kos_term_screen(scr, W, H);
}

// ---------------------------------------------------------------- actions

static void apply_to_targets(int op, int arg_delta, int arg_abs) {
    uint32_t targets[MAXP], n = 0;
    if (ntagged) { for (uint32_t i = 0; i < ntagged; ++i) targets[n++] = tagged[i]; }
    else if (nshown) targets[n++] = procs[order[sel]].tid;
    uint32_t ok = 0, refused = 0, failed = 0;
    for (uint32_t i = 0; i < n; ++i) {
        int idx = find_tid(targets[i]);
        int32_t arg = arg_abs;
        if (op == KOS_PROC_OP_PRIORITY) {
            if (idx < 0) { ++failed; continue; }
            arg = (int32_t)procs[idx].priority + arg_delta;
        }
        int32_t r = kos_proc_control(targets[i], op, arg);
        if (r == 0) ++ok; else if (r == -1) ++refused; else ++failed;
    }
    char m[80]; char* p = m;
    const char* what = op == KOS_PROC_OP_KILL ? "terminated" : op == KOS_PROC_OP_SUSPEND ? "stopped" :
                       op == KOS_PROC_OP_RESUME ? "continued" : "reprioritised";
    p = fmt_uint(p, ok); *p++ = ' '; while (*what) *p++ = *what++;
    if (refused) { const char* s = ", refused (protected or out of range): "; while (*s) *p++ = *s++; p = fmt_uint(p, refused); }
    if (failed) { const char* s = ", failed: "; while (*s) *p++ = *s++; p = fmt_uint(p, failed); }
    *p = 0;
    say(m, (refused || failed) ? AT_ERR : AT_MSG);
    if (op == KOS_PROC_OP_KILL) ntagged = 0;
}

static void search_next(int from) {
    if (!search[0] || !nshown) return;
    for (uint32_t s = 0; s < nshown; ++s) {
        uint32_t k = (uint32_t)(from + (int)s) % nshown;
        if (contains(procs[order[k]].name, search)) { sel = (int)k; sel_tid = procs[order[k]].tid; return; }
    }
}

static void edit_line(char* buf, uint32_t size, int8_t c) {
    uint32_t n = slen(buf);
    if ((c == '\b' || c == 127) && n) buf[n - 1] = 0;
    else if (c >= 32 && c < 127 && n + 1 < size) { buf[n] = (char)c; buf[n + 1] = 0; }
}

static void move_sel(int d) {
    sel += d;
    if (sel < 0) sel = 0;
    if (sel >= (int)nshown) sel = nshown ? (int)nshown - 1 : 0;
    if (nshown) sel_tid = procs[order[sel]].tid;
}

// Returns 0 to quit.
static int handle_key(int8_t c) {
    const uint32_t page = H > header_rows() + 4 ? H - header_rows() - 3 : 1;
    if (c == 3) return 0;                                   // Ctrl+C
    if (mode == M_HELP) { mode = M_NORMAL; return 1; }
    if (mode == M_SEARCH || mode == M_FILTER) {
        if (c == KOS_KEY_ESC) { if (mode == M_FILTER) filter[0] = 0; search[0] = 0; mode = M_NORMAL; }
        else if (c == '\n') mode = M_NORMAL;
        else if (c == KOS_KEY_F3 && mode == M_SEARCH) search_next(sel + 1);
        else if (c == KOS_KEY_UP) move_sel(-1);
        else if (c == KOS_KEY_DOWN) move_sel(1);
        else if (mode == M_SEARCH) { edit_line(search, sizeof(search), c); search_next(sel); }
        else { edit_line(filter, sizeof(filter), c); build_view(); }
        return 1;
    }
    if (mode == M_SORT || mode == M_KILL || mode == M_SETUP) {
        const int n = mode == M_SORT ? SORT_COUNT : mode == M_KILL ? KILL_N : SETUP_N;
        if (c == KOS_KEY_UP && panel_sel > 0) --panel_sel;
        else if (c == KOS_KEY_DOWN && panel_sel + 1 < n) ++panel_sel;
        else if (c == KOS_KEY_ESC || c == KOS_KEY_F10 || c == 'q') mode = M_NORMAL;
        else if (c == '\n' || c == ' ') {
            if (mode == M_SORT) { sort_key = panel_sel; tree_view = 0; mode = M_NORMAL; }
            else if (mode == M_KILL) {
                static const int ops[KILL_N] = {KOS_PROC_OP_KILL, KOS_PROC_OP_KILL, KOS_PROC_OP_SUSPEND, KOS_PROC_OP_RESUME};
                apply_to_targets(ops[panel_sel], 0, 0);
                mode = M_NORMAL;
                return 2;                                   // resample now
            } else {
                if (panel_sel == 0) tree_view = !tree_view;
                else if (panel_sel == 1) hide_kernel = !hide_kernel;
                else if (panel_sel == 2) sort_desc = !sort_desc;
                else delay_tenths = delay_tenths == 5 ? 10 : delay_tenths == 10 ? 20 : delay_tenths == 20 ? 50 : 5;
            }
        }
        build_view();
        return 1;
    }
    switch (c) {
        case 'q': case 'Q': case KOS_KEY_F10: return 0;
        case KOS_KEY_UP:       move_sel(-1); break;
        case KOS_KEY_DOWN:     move_sel(1); break;
        case KOS_KEY_PAGEUP:   move_sel(-(int)page); break;
        case KOS_KEY_PAGEDOWN: move_sel((int)page); break;
        case KOS_KEY_HOME:     move_sel(-(int)MAXP); break;
        case KOS_KEY_END:      move_sel((int)MAXP); break;
        case ' ': if (nshown) { toggle_tag(procs[order[sel]].tid); move_sel(1); } break;
        case 'U': case 'u': ntagged = 0; break;
        case KOS_KEY_F1: case 'h': case '?': mode = M_HELP; break;
        case KOS_KEY_F2: case 'S': mode = M_SETUP; panel_sel = 0; break;
        case KOS_KEY_F3: case '/': mode = M_SEARCH; search[0] = 0; break;
        case KOS_KEY_F4: case '\\': mode = M_FILTER; break;
        case KOS_KEY_F5: case 't': tree_view = !tree_view; break;
        case KOS_KEY_F6: case '<': case '>': case '.': case ',':
            if (c == '<' || c == ',') sort_key = (sort_key + SORT_COUNT - 1) % SORT_COUNT;
            else if (c == '>' || c == '.') sort_key = (sort_key + 1) % SORT_COUNT;
            else { mode = M_SORT; panel_sel = sort_key; }
            tree_view = 0;
            break;
        case 'P': case 'p': sort_key = SORT_CPU; sort_desc = 1; tree_view = 0; break;
        case 'M': case 'm': sort_key = SORT_MEM; sort_desc = 1; tree_view = 0; break;
        case 'T':           sort_key = SORT_TIME; sort_desc = 1; tree_view = 0; break;
        case 'N': case 'n': sort_key = SORT_PID; sort_desc = 0; tree_view = 0; break;
        case 'I': case 'i': sort_desc = !sort_desc; break;
        case 'K':           hide_kernel = !hide_kernel; break;
        case KOS_KEY_F7: case ']': apply_to_targets(KOS_PROC_OP_PRIORITY, -1, 0); return 2;
        case KOS_KEY_F8: case '[': apply_to_targets(KOS_PROC_OP_PRIORITY, +1, 0); return 2;
        case KOS_KEY_F9: case 'k': mode = M_KILL; panel_sel = 0; break;
        default: break;
    }
    build_view();
    return 1;
}

// ---------------------------------------------------------------- main

static uint32_t parse_uint(const char* s) { uint32_t v = 0; while (s && *s >= '0' && *s <= '9') v = v * 10u + (uint32_t)(*s++ - '0'); return v; }

int top_main(void) {
    int32_t argc = kos_argc();
    for (int32_t i = 1; i < argc; ++i) {
        const char* a = (const char*)kos_argv(i);
        if (!a) continue;
        if (strcmp(a, "-d") == 0 && i + 1 < argc) { uint32_t d = parse_uint((const char*)kos_argv(++i)); if (d) delay_tenths = d; }
        else if (strcmp(a, "-t") == 0) tree_view = 1;
        else if (strcmp(a, "-K") == 0) hide_kernel = 1;
        else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            kos_puts((const int8_t*)"Usage: top [-d tenths] [-t] [-K]\n  -d  refresh interval (tenths of a second)\n"
                                    "  -t  tree view\n  -K  hide kernel threads\nPress F1 or h inside top for keys.\n");
            return 0;
        }
    }
    kos_term_size(&W, &H);
    if (W > MAXW) W = MAXW;
    if (H > MAXH) H = MAXH;

    int8_t junk; while (kos_key_poll(&junk)) {}            // drop keys typed before start
    sample();
    kos_sleep_ms(300);                                      // a first CPU delta
    sample();
    build_view();
    uint32_t next = kos_uptime_ms() + delay_tenths * 100u;
    for (;;) {
        render();
        // Wait for a key or the next refresh
        int quit = 0, resample = 0, redraw = 0;
        while (!redraw) {
            int8_t c;
            while (kos_key_poll(&c)) {
                int r = handle_key(c);
                if (r == 0) { quit = 1; break; }
                if (r == 2) resample = 1;
                redraw = 1;
            }
            if (quit) break;
            if ((int32_t)(kos_uptime_ms() - next) >= 0) { resample = 1; redraw = 1; }
            if (!redraw) kos_sleep_ms(30);
        }
        if (quit) break;
        if (resample) {
            sample();
            build_view();
            if (mode == M_SEARCH) search_next(sel);
            next = kos_uptime_ms() + delay_tenths * 100u;
        }
    }
    kos_clear();
    return 0;
}

#ifndef APP_EMBED
int main(void) {
    return top_main();
}
#endif
