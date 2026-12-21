// System Process Monitor: the desktop's graphical view of the threads.
//
// It reads the same data as top (kos_kernel_proc_list / kos_kernel_cpu_stats)
// and acts on threads through kos_kernel_proc_control, so the same threads are
// protected. A thread's CPU% is relative to one CPU: with n CPUs the threads
// add up to n x 100%.

#include <ui/process_viewer.hpp>
#include <ui/framework.hpp>
#include <ui/theme.hpp>
#include <graphics/compositor.hpp>
#include <graphics/font8x8_basic.hpp>
#include <lib/libc/proc.h>
#include <lib/stdio.hpp>
#include <services/service_manager.hpp>

extern "C" {
int32_t kos_kernel_proc_list(kos_proc_t* out, int32_t max);
int32_t kos_kernel_proc_control(uint32_t tid, int32_t op, int32_t arg);
int32_t kos_kernel_cpu_stats(kos_cpu_t* out, int32_t max);
}

using kos::gfx::Compositor;

namespace kos { namespace ui {

namespace {

// ------------------------------------------------------------------ state

constexpr uint32_t kMaxThreads = 96;
constexpr uint32_t kMaxCpus = 16;

kos_proc_t g_procs[kMaxThreads];
uint32_t g_cpu10[kMaxThreads];          // CPU share of each thread, tenths of % of one CPU
uint32_t g_nprocs = 0;
uint32_t g_order[kMaxThreads];           // display order (indexes into g_procs)
struct Prev { uint32_t tid, runtime; };
Prev g_prev[kMaxThreads];
uint32_t g_nprev = 0;

kos_cpu_t g_cpus[kMaxCpus], g_cpus_prev[kMaxCpus];
uint32_t g_ncpu = 1;
uint32_t g_cpu_pct10[kMaxCpus];
uint32_t g_total_pct10 = 0;
uint32_t g_mem_total_kb = 0, g_mem_used_kb = 0, g_heap_total_kb = 0, g_heap_used_kb = 0;
uint32_t g_last_sample_ms = 0;

uint32_t g_win = 0;
uint32_t g_sel_tid = 0;                  // the selection follows the thread
uint32_t g_top_row = 0;                  // first row shown

enum Col : uint8_t { C_TID, C_NAME, C_STATE, C_PRIO, C_CORE, C_CPU, C_TIME, C_STACK, C_DISK, C_COUNT };
const char* const kColName[C_COUNT] = {"TID", "Name", "State", "Priority", "Core", "CPU%", "Time", "Stack", "Disk"};
const uint32_t kColChars[C_COUNT] = {5, 17, 10, 10, 6, 8, 11, 8, 8};
const bool kColRight[C_COUNT] = {true, false, false, false, true, true, true, true, true};
Col g_sort = C_CPU;
bool g_desc = true;

// Confirmation and the status line
uint32_t g_confirm_tid = 0;              // asking whether to end this thread
char g_msg[96];
uint32_t g_msg_color = 0;
uint32_t g_msg_until = 0;

// Clickable areas of the last frame
struct Area { uint32_t x, y, w, h; };
enum Btn { B_END, B_STOP, B_RESUME, B_UP, B_DOWN, B_YES, B_NO, B_COUNT };
Area g_btn[B_COUNT];
bool g_btn_on[B_COUNT];
Area g_head[C_COUNT];
Area g_rows;                             // the list (rows of kRowH)
Area g_scroll;
uint32_t g_visible_rows = 1;

constexpr uint32_t kRowH = 14, kHeadH = 16, kBarH = 24, kPad = 8;

// ------------------------------------------------------------------ helpers

uint32_t slen(const char* s) { uint32_t n = 0; while (s && s[n]) ++n; return n; }
char* put(char* o, const char* s) { while (*s) *o++ = *s++; *o = 0; return o; }
char* put_uint(char* o, uint32_t v) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) *o++ = t[--n];
    *o = 0;
    return o;
}
char* put_2(char* o, uint32_t v) { *o++ = (char)('0' + (v / 10) % 10); *o++ = (char)('0' + v % 10); *o = 0; return o; }
char* put_tenths(char* o, uint32_t v10) { o = put_uint(o, v10 / 10); *o++ = '.'; *o++ = (char)('0' + v10 % 10); *o = 0; return o; }
// KiB -> 512K / 12.3M
char* put_kb(char* o, uint32_t kb) {
    if (kb < 1024u) { o = put_uint(o, kb); return put(o, "K"); }
    o = put_tenths(o, kb * 10u / 1024u);
    return put(o, "M");
}
// timer ticks (100 Hz) -> m:ss.cc
char* put_time(char* o, uint32_t cs) {
    o = put_uint(o, cs / 6000u); *o++ = ':';
    o = put_2(o, (cs / 100u) % 60u); *o++ = '.';
    return put_2(o, cs % 100u);
}

void text(uint32_t x, uint32_t y, const char* s, uint32_t fg, uint32_t maxChars = 0xFFFFu) {
    for (uint32_t i = 0; s && s[i] && i < maxChars; ++i) {
        char c = s[i];
        if (c < 32 || c > 126) c = '?';
        Compositor::DrawGlyph8x8(x + i * 8u, y, kos::gfx::kFont8x8Basic[c - 32], fg, 0);
    }
}

bool inside(int32_t x, int32_t y, const Area& a) {
    return a.w && x >= (int32_t)a.x && x < (int32_t)(a.x + a.w) && y >= (int32_t)a.y && y < (int32_t)(a.y + a.h);
}

void say(const char* m, uint32_t color) {
    uint32_t i = 0;
    for (; m[i] && i + 1 < sizeof(g_msg); ++i) g_msg[i] = m[i];
    g_msg[i] = 0;
    g_msg_color = color;
    g_msg_until = kos::services::ServiceManager::UptimeMs() + 5000u;
}

const char* state_name(uint8_t s) {
    switch (s) {
        case KOS_PROC_RUNNING: return "Running";
        case KOS_PROC_READY: return "Ready";
        case KOS_PROC_BLOCKED: return "Blocked";
        case KOS_PROC_SLEEPING: return "Sleeping";
        case KOS_PROC_SUSPENDED: return "Stopped";
        default: return "Ended";
    }
}
uint32_t state_color(uint8_t s) {
    switch (s) {
        case KOS_PROC_RUNNING: return 0xFF4ADE80u;
        case KOS_PROC_READY: return 0xFF86EFACu;
        case KOS_PROC_BLOCKED: return 0xFFFACC15u;
        case KOS_PROC_SLEEPING: return 0xFF94A3B8u;
        case KOS_PROC_SUSPENDED: return 0xFFF87171u;
        default: return 0xFF64748Bu;
    }
}
const char* prio_name(uint8_t p) {
    switch (p) {
        case 0: return "Critical";
        case 1: return "High";
        case 2: return "Normal";
        case 3: return "Low";
        case 4: return "Idle";
        default: return "?";
    }
}
uint32_t load_color(uint32_t pct10) {
    if (pct10 >= 800u) return 0xFFF87171u;
    if (pct10 >= 500u) return 0xFFFACC15u;
    return 0xFF4ADE80u;
}

int32_t find_tid(uint32_t tid) {
    for (uint32_t i = 0; i < g_nprocs; ++i) if (g_procs[i].tid == tid) return (int32_t)i;
    return -1;
}
int32_t sel_row() {
    for (uint32_t r = 0; r < g_nprocs; ++r) if (g_procs[g_order[r]].tid == g_sel_tid) return (int32_t)r;
    return -1;
}

int cmp_name(const char* a, const char* b) {
    for (uint32_t i = 0;; ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y || !x) return (x > y) - (x < y);
    }
}
// true if a goes before b
bool before(uint32_t ia, uint32_t ib) {
    const kos_proc_t& a = g_procs[ia];
    const kos_proc_t& b = g_procs[ib];
    int r = 0;
    switch (g_sort) {
        case C_TID: r = (a.tid > b.tid) - (a.tid < b.tid); break;
        case C_NAME: r = cmp_name(a.name, b.name); break;
        case C_STATE: r = (a.state > b.state) - (a.state < b.state); break;
        case C_PRIO: r = (a.priority > b.priority) - (a.priority < b.priority); break;
        case C_CORE: r = (a.cpu > b.cpu) - (a.cpu < b.cpu); break;
        case C_CPU: r = (g_cpu10[ia] > g_cpu10[ib]) - (g_cpu10[ia] < g_cpu10[ib]); break;
        case C_TIME: r = (a.runtime > b.runtime) - (a.runtime < b.runtime); break;
        case C_STACK: r = (a.stack_size > b.stack_size) - (a.stack_size < b.stack_size); break;
        case C_DISK: {
            const uint32_t da = a.disk_read_kb + a.disk_write_kb, db = b.disk_read_kb + b.disk_write_kb;
            r = (da > db) - (da < db);
            break;
        }
        default: break;
    }
    if (g_desc) r = -r;
    if (r) return r < 0;
    return a.tid < b.tid;
}

void sort_rows() {
    for (uint32_t i = 0; i < g_nprocs; ++i) g_order[i] = i;
    for (uint32_t i = 1; i < g_nprocs; ++i) {
        const uint32_t key = g_order[i];
        uint32_t j = i;
        while (j > 0 && before(key, g_order[j - 1])) { g_order[j] = g_order[j - 1]; --j; }
        g_order[j] = key;
    }
}

void keep_selection_visible() {
    const int32_t r = sel_row();
    if (r < 0) return;
    if ((uint32_t)r < g_top_row) g_top_row = (uint32_t)r;
    if ((uint32_t)r >= g_top_row + g_visible_rows) g_top_row = (uint32_t)r - g_visible_rows + 1;
}

void move_selection(int32_t delta) {
    if (!g_nprocs) return;
    int32_t r = sel_row();
    if (r < 0) r = 0;
    else r += delta;
    if (r < 0) r = 0;
    if (r >= (int32_t)g_nprocs) r = (int32_t)g_nprocs - 1;
    g_sel_tid = g_procs[g_order[r]].tid;
    g_confirm_tid = 0;
    keep_selection_visible();
}

const kos_proc_t* selected() {
    const int32_t i = find_tid(g_sel_tid);
    return i >= 0 ? &g_procs[i] : nullptr;
}

void report(int32_t r, const char* done) {
    const kos_proc_t* p = selected();
    char m[96], *o = m;
    if (r == 0) {
        o = put(o, p ? p->name : "thread"); o = put(o, " ");
        put(o, done);
        say(m, 0xFF86EFACu);
    } else if (r == -1) {
        say("Refused: the system needs this thread", 0xFFFCA5A5u);
    } else {
        say("The thread could not be changed", 0xFFFCA5A5u);
    }
}

void act(Btn b) {
    const kos_proc_t* p = selected();
    if (!p && b != B_NO) { say("Select a thread first", 0xFFFDE68Au); return; }
    switch (b) {
        case B_END: {
            g_confirm_tid = p->tid;
            break;
        }
        case B_YES: {
            const uint32_t tid = g_confirm_tid;
            g_confirm_tid = 0;
            if (!tid) break;
            const int32_t r = kos_kernel_proc_control(tid, KOS_PROC_OP_KILL, 0);
            report(r, "ended");
            break;
        }
        case B_NO: g_confirm_tid = 0; break;
        case B_STOP: report(kos_kernel_proc_control(p->tid, KOS_PROC_OP_SUSPEND, 0), "stopped"); break;
        case B_RESUME: report(kos_kernel_proc_control(p->tid, KOS_PROC_OP_RESUME, 0), "resumed"); break;
        case B_UP:
            if (p->priority <= 1) { say("Already at the highest priority allowed", 0xFFFDE68Au); break; }
            report(kos_kernel_proc_control(p->tid, KOS_PROC_OP_PRIORITY, p->priority - 1), "has a higher priority");
            break;
        case B_DOWN:
            if (p->priority >= 3) { say("Already at the lowest priority allowed", 0xFFFDE68Au); break; }
            report(kos_kernel_proc_control(p->tid, KOS_PROC_OP_PRIORITY, p->priority + 1), "has a lower priority");
            break;
        default: break;
    }
    if (b != B_END && b != B_NO) ProcessViewer::RefreshProcessList();
}

bool client(uint32_t& cx, uint32_t& cy, uint32_t& cw, uint32_t& ch) {
    kos::gfx::WindowDesc d;
    if (!g_win || !kos::ui::GetWindowDesc(g_win, d)) return false;
    const uint32_t tb = kos::ui::TitleBarHeight();
    if (d.w < 120 || d.h < tb + 80) return false;
    cx = d.x + 1; cy = d.y + tb + 1; cw = d.w - 2; ch = d.h - tb - 2;
    return true;
}

uint32_t draw_button(uint32_t x, uint32_t y, Btn b, const char* label, bool enabled, uint32_t accent = 0) {
    const uint32_t w = slen(label) * 8u + 14u, h = kBarH - 6u;
    Compositor::FillRect(x, y, w, h, accent ? accent : theme::kSurfaceRaised);
    Compositor::FillRect(x, y, w, 1, theme::kBorderStrong);
    text(x + 7, y + 5, label, enabled ? theme::kTextPrimary : theme::kTextMuted);
    g_btn[b] = {x, y, w, h};
    g_btn_on[b] = enabled;
    return x + w + 6u;
}

}  // namespace

// ------------------------------------------------------------------ API

void ProcessViewer::Initialize(uint32_t windowId) {
    g_win = windowId;
    g_top_row = 0;
    g_confirm_tid = 0;
    RefreshProcessList();
}

void ProcessViewer::RefreshProcessList() {
    const int32_t n = kos_kernel_proc_list(g_procs, (int32_t)kMaxThreads);
    g_nprocs = n > 0 ? (uint32_t)n : 0;

    // Time each thread ran since the previous sample
    uint32_t delta[kMaxThreads];
    for (uint32_t i = 0; i < g_nprocs; ++i) {
        uint32_t before_rt = g_procs[i].runtime;
        for (uint32_t j = 0; j < g_nprev; ++j)
            if (g_prev[j].tid == g_procs[i].tid) { before_rt = g_prev[j].runtime; break; }
        delta[i] = g_procs[i].runtime - before_rt;
    }

    // Busy share of each CPU; a thread's share is relative to one CPU
    const int32_t nc = kos_kernel_cpu_stats(g_cpus, (int32_t)kMaxCpus);
    uint32_t per_cpu_ticks = 0;
    if (nc > 0) {
        g_ncpu = (uint32_t)nc;
        uint32_t sum_busy = 0, sum_all = 0;
        for (uint32_t c = 0; c < g_ncpu; ++c) {
            const uint32_t db = g_cpus[c].busy_ticks - g_cpus_prev[c].busy_ticks;
            const uint32_t di = g_cpus[c].idle_ticks - g_cpus_prev[c].idle_ticks;
            g_cpu_pct10[c] = (db + di) ? (db * 1000u + (db + di) / 2) / (db + di) : 0;
            sum_busy += db; sum_all += db + di;
            g_cpus_prev[c] = g_cpus[c];
        }
        g_total_pct10 = sum_all ? (sum_busy * 1000u + sum_all / 2) / sum_all : 0;
        per_cpu_ticks = sum_all / g_ncpu;
    } else {
        g_ncpu = 1;
        for (uint32_t i = 0; i < g_nprocs; ++i) per_cpu_ticks += delta[i];
    }
    for (uint32_t i = 0; i < g_nprocs; ++i) {
        const uint32_t v = per_cpu_ticks ? (delta[i] * 1000u + per_cpu_ticks / 2) / per_cpu_ticks : 0;
        g_cpu10[i] = v > 1000u ? 1000u : v;
    }
    g_nprev = g_nprocs;
    for (uint32_t i = 0; i < g_nprocs; ++i) g_prev[i] = {g_procs[i].tid, g_procs[i].runtime};

    // Memory: 4 KiB frames and the kernel heap
    if (kos::sys::ApiTable* t = kos::sys::table()) {
        const uint32_t tf = t->get_total_frames ? t->get_total_frames() : 0;
        const uint32_t ff = t->get_free_frames ? t->get_free_frames() : 0;
        g_mem_total_kb = tf * 4u;
        g_mem_used_kb = (tf - ff) * 4u;
        g_heap_total_kb = t->get_heap_size ? t->get_heap_size() / 1024u : 0;
        g_heap_used_kb = t->get_heap_used ? t->get_heap_used() / 1024u : 0;
    }

    sort_rows();
    if (find_tid(g_sel_tid) < 0) g_sel_tid = g_nprocs ? g_procs[g_order[0]].tid : 0;
    if (g_confirm_tid && find_tid(g_confirm_tid) < 0) g_confirm_tid = 0;
    if (g_top_row + 1 > g_nprocs) g_top_row = g_nprocs ? g_nprocs - 1 : 0;
    g_last_sample_ms = kos::services::ServiceManager::UptimeMs();
}

void ProcessViewer::Render() {
    uint32_t cx, cy, cw, ch;
    if (!client(cx, cy, cw, ch)) return;
    for (uint32_t b = 0; b < B_COUNT; ++b) g_btn[b] = {0, 0, 0, 0};

    Compositor::FillRect(cx, cy, cw, ch, theme::kSurface);
    char buf[128];

    // ---- Summary: one meter per CPU, then memory
    const uint32_t meterW = 230u;
    uint32_t perLine = (cw > 2 * kPad) ? (cw - 2 * kPad) / meterW : 1;
    if (perLine < 1) perLine = 1;
    uint32_t y = cy + kPad;
    for (uint32_t c = 0; c < g_ncpu; ++c) {
        const uint32_t x = cx + kPad + (c % perLine) * meterW;
        const uint32_t yy = y + (c / perLine) * 14u;
        char* o = put(buf, "CPU"); put_uint(o, c);
        text(x, yy + 2, buf, theme::kTextSecondary);
        const uint32_t bx = x + 40u, bw = 120u;
        Compositor::FillRect(bx, yy, bw, 11, 0xFF0F141Du);
        const uint32_t fill = bw * (g_cpu_pct10[c] > 1000u ? 1000u : g_cpu_pct10[c]) / 1000u;
        if (fill) Compositor::FillRect(bx, yy, fill, 11, load_color(g_cpu_pct10[c]));
        o = put_tenths(buf, g_cpu_pct10[c]); put(o, "%");
        text(bx + bw + 8u, yy + 2, buf, theme::kTextPrimary);
    }
    y += ((g_ncpu + perLine - 1) / perLine) * 14u + 4u;
    {
        char* o = put(buf, "CPU ");
        o = put_tenths(o, g_total_pct10); o = put(o, "%   Memory ");
        o = put_kb(o, g_mem_used_kb); o = put(o, " / "); o = put_kb(o, g_mem_total_kb);
        o = put(o, "   Kernel heap "); o = put_kb(o, g_heap_used_kb); o = put(o, " / "); o = put_kb(o, g_heap_total_kb);
        o = put(o, "   Threads "); put_uint(o, g_nprocs);
        text(cx + kPad, y + 2, buf, theme::kTextPrimary, (cw - 2 * kPad) / 8u);
    }
    y += 16u;

    // ---- Column headers (click to sort)
    const uint32_t listX = cx + kPad, scrollW = 10u;
    const uint32_t listW = cw > 2 * kPad + scrollW ? cw - 2 * kPad - scrollW : cw;
    Compositor::FillRect(cx, y, cw, kHeadH, 0xFF232C3Bu);
    uint32_t colX[C_COUNT];
    {
        uint32_t x = listX;
        for (uint32_t c = 0; c < C_COUNT; ++c) {
            colX[c] = x;
            const uint32_t w = kColChars[c] * 8u;
            g_head[c] = {x, y, w, kHeadH};
            const bool sorted = (c == g_sort);
            char* o = put(buf, kColName[c]);
            if (sorted) put(o, g_desc ? " v" : " ^");
            const uint32_t tw = slen(buf) * 8u;
            const uint32_t tx = kColRight[c] && tw + 8u < w ? x + w - tw - 8u : x;
            if (x < listX + listW) text(tx, y + 4, buf, sorted ? theme::kAccentHover : theme::kTextPrimary);
            x += w;
        }
    }
    y += kHeadH;

    // ---- Rows
    const uint32_t barY = cy + ch - kBarH;
    const uint32_t rowsH = barY > y + 4 ? barY - y - 4 : kRowH;
    g_visible_rows = rowsH / kRowH;
    if (g_visible_rows < 1) g_visible_rows = 1;
    if (g_nprocs > g_visible_rows && g_top_row > g_nprocs - g_visible_rows) g_top_row = g_nprocs - g_visible_rows;
    if (g_nprocs <= g_visible_rows) g_top_row = 0;
    g_rows = {listX, y, listW, g_visible_rows * kRowH};
    for (uint32_t r = 0; r < g_visible_rows && g_top_row + r < g_nprocs; ++r) {
        const kos_proc_t& p = g_procs[g_order[g_top_row + r]];
        const uint32_t cpu10 = g_cpu10[g_order[g_top_row + r]];
        const uint32_t ry = y + r * kRowH;
        const bool sel = (p.tid == g_sel_tid);
        const bool confirming = (p.tid == g_confirm_tid);
        if (confirming) Compositor::FillRect(listX, ry, listW, kRowH, 0xFF7F1D1Du);
        else if (sel) Compositor::FillRect(listX, ry, listW, kRowH, 0xFF2B4A7Au);
        else if (r & 1) Compositor::FillRect(listX, ry, listW, kRowH, 0xFF19202Cu);
        const uint32_t fg = sel ? 0xFFFFFFFFu : theme::kTextPrimary;
        const uint32_t ty = ry + 3;
        for (uint32_t c = 0; c < C_COUNT; ++c) {
            uint32_t color = fg;
            switch (c) {
                case C_TID: put_uint(buf, p.tid); break;
                case C_NAME: put(buf, p.name); break;
                case C_STATE: put(buf, state_name(p.state)); color = sel ? fg : state_color(p.state); break;
                case C_PRIO: put(buf, prio_name(p.priority)); break;
                case C_CORE: put_uint(buf, p.cpu); break;
                case C_CPU:
                    put_tenths(buf, cpu10);
                    if (!sel) color = (p.priority == 4) ? theme::kTextMuted : (cpu10 >= 500u ? 0xFFFACC15u : fg);
                    break;
                case C_TIME: put_time(buf, p.runtime); break;
                case C_STACK: put_kb(buf, p.stack_size / 1024u); break;
                case C_DISK: put_kb(buf, p.disk_read_kb + p.disk_write_kb); break;
                default: buf[0] = 0; break;
            }
            const uint32_t w = kColChars[c] * 8u;
            const uint32_t maxc = kColChars[c] - 1u;
            uint32_t tw = slen(buf); if (tw > maxc) tw = maxc;
            const uint32_t tx = kColRight[c] ? colX[c] + w - (tw + 1u) * 8u : colX[c];
            if (colX[c] < listX + listW) text(tx, ty, buf, color, maxc);
        }
    }

    // ---- Scrollbar
    const uint32_t sx = listX + listW;
    g_scroll = {sx, y, scrollW, g_visible_rows * kRowH};
    Compositor::FillRect(sx + 2, y, scrollW - 4, g_visible_rows * kRowH, 0xFF10151Du);
    if (g_nprocs > g_visible_rows) {
        const uint32_t total = g_visible_rows * kRowH;
        uint32_t th = total * g_visible_rows / g_nprocs;
        if (th < 10) th = 10;
        const uint32_t ty = y + (total - th) * g_top_row / (g_nprocs - g_visible_rows);
        Compositor::FillRect(sx + 2, ty, scrollW - 4, th, 0xFF3A465Au);
    }

    // ---- Bottom bar: actions, or the question before ending a thread
    Compositor::FillRect(cx, barY, cw, kBarH, 0xFF1A2130u);
    Compositor::FillRect(cx, barY, cw, 1, theme::kBorder);
    uint32_t bx = cx + kPad;
    const uint32_t by = barY + 3;
    const bool any = selected() != nullptr;
    if (g_confirm_tid) {
        const int32_t i = find_tid(g_confirm_tid);
        char* o = put(buf, "End ");
        o = put(o, i >= 0 ? g_procs[i].name : "thread");
        o = put(o, " (TID "); o = put_uint(o, g_confirm_tid); put(o, ")?");
        text(bx, by + 5, buf, 0xFFFDE68Au);
        bx += slen(buf) * 8u + 12u;
        bx = draw_button(bx, by, B_YES, "Yes, end it  Y", true, 0xFF8E2A33u);
        bx = draw_button(bx, by, B_NO, "No  N", true);
    } else {
        bx = draw_button(bx, by, B_END, "End  Del", any);
        bx = draw_button(bx, by, B_STOP, "Stop  S", any);
        bx = draw_button(bx, by, B_RESUME, "Resume  C", any);
        bx = draw_button(bx, by, B_UP, "Priority +", any);
        bx = draw_button(bx, by, B_DOWN, "Priority -", any);
        const uint32_t now = kos::services::ServiceManager::UptimeMs();
        const char* m = (g_msg[0] && (int32_t)(g_msg_until - now) > 0) ? g_msg
                                                                        : "Click a column to sort it";
        const uint32_t color = (m == g_msg) ? g_msg_color : theme::kTextMuted;
        if (bx + 40 < cx + cw) text(bx + 8, by + 5, m, color, (cx + cw - bx - 16) / 8u);
    }
}

bool ProcessViewer::OnKeyDown(int8_t ch) {
    const uint8_t c = (uint8_t)ch;
    if (g_confirm_tid) {
        if (c == 'y' || c == 'Y' || c == '\n' || c == '\r') act(B_YES);
        else if (c == 'n' || c == 'N' || c == 27) act(B_NO);
        return true;
    }
    switch (c) {
        case 0xF3: move_selection(-1); break;                                // Up
        case 0xF4: move_selection(1); break;                                 // Down
        case 0xF1: move_selection(-(int32_t)(g_visible_rows - 1)); break;    // PgUp
        case 0xF2: move_selection((int32_t)(g_visible_rows - 1)); break;     // PgDn
        case 0xF7: move_selection(-(int32_t)kMaxThreads); break;             // Home
        case 0xF8: move_selection((int32_t)kMaxThreads); break;              // End
        case 0xF9: case 'k': case 'K': act(B_END); break;                    // Delete
        case 's': case 'S': act(B_STOP); break;
        case 'c': case 'C': act(B_RESUME); break;
        case '+': case ']': act(B_UP); break;
        case '-': case '[': act(B_DOWN); break;
        case 'r': case 'R': RefreshProcessList(); break;
        case 'p': case 'P': g_sort = C_CPU; g_desc = true; sort_rows(); keep_selection_visible(); break;
        case 't': case 'T': g_sort = C_TIME; g_desc = true; sort_rows(); keep_selection_visible(); break;
        case 'n': case 'N': g_sort = C_NAME; g_desc = false; sort_rows(); keep_selection_visible(); break;
        case 27: g_msg[0] = 0; break;
        default: return false;
    }
    return true;
}

bool ProcessViewer::OnWheel(int32_t rows) {
    if (!rows || g_nprocs <= g_visible_rows) return false;
    const uint32_t max = g_nprocs - g_visible_rows;
    uint32_t top = g_top_row;
    if (rows < 0) top = top > (uint32_t)-rows ? top - (uint32_t)-rows : 0;
    else top = top + (uint32_t)rows < max ? top + (uint32_t)rows : max;
    if (top == g_top_row) return false;
    g_top_row = top;
    return true;
}

bool ProcessViewer::OnMouseDown(int32_t x, int32_t y) {
    for (uint32_t b = 0; b < B_COUNT; ++b) {
        if (inside(x, y, g_btn[b])) {
            if (g_btn_on[b]) act((Btn)b);
            return true;
        }
    }
    for (uint32_t c = 0; c < C_COUNT; ++c) {
        if (inside(x, y, g_head[c])) {
            if (g_sort == (Col)c) g_desc = !g_desc;
            else { g_sort = (Col)c; g_desc = (c != C_NAME && c != C_TID); }
            sort_rows();
            keep_selection_visible();
            return true;
        }
    }
    if (inside(x, y, g_scroll)) {
        const bool up = y < (int32_t)(g_scroll.y + g_scroll.h / 2);
        if (up) g_top_row = g_top_row > g_visible_rows ? g_top_row - g_visible_rows : 0;
        else g_top_row += g_visible_rows;
        if (g_nprocs > g_visible_rows && g_top_row > g_nprocs - g_visible_rows) g_top_row = g_nprocs - g_visible_rows;
        return true;
    }
    if (inside(x, y, g_rows)) {
        const uint32_t r = g_top_row + (uint32_t)(y - (int32_t)g_rows.y) / kRowH;
        if (r < g_nprocs) {
            g_sel_tid = g_procs[g_order[r]].tid;
            if (g_confirm_tid != g_sel_tid) g_confirm_tid = 0;
        }
        return true;
    }
    return false;
}

}}  // namespace kos::ui
