#ifndef KOS_PROCESS_LIST_FORMAT_H
#define KOS_PROCESS_LIST_FORMAT_H
#include <kos/user_process_monitor.h>

#define KOS_LIST_PID_BIT 0x80000000u
typedef int (*kos_list_emit_fn)(const char*, unsigned);

static const char* kos_list_state(unsigned state) {
    switch (state) {
        case KOS_USER_PROC_READY: return "ready";
        case KOS_USER_PROC_RUNNING: return "running";
        case KOS_USER_PROC_WAITING: return "waiting";
        case KOS_USER_PROC_STOPPED: return "stopped";
        default: return 0;
    }
}

static int kos_list_valid(const kos_user_monitor_info_t* info, uint32_t self) {
    if (info->size != sizeof(*info) || info->reserved || !info->count ||
        info->count > KOS_USER_MONITOR_ROWS) return 0;
    unsigned found = 0;
    for (unsigned i = 0; i < info->count; ++i) {
        const kos_user_monitor_row_t* row = &info->rows[i];
        if (!(row->pid & KOS_LIST_PID_BIT) || !(row->pid & ~KOS_LIST_PID_BIT) ||
            !kos_list_state(row->state) || row->reserved) return 0;
        unsigned n = 0;
        for (; n < sizeof(row->name) && row->name[n]; ++n)
            if ((unsigned char)row->name[n] < 32 || (unsigned char)row->name[n] > 126) return 0;
        if (n == sizeof(row->name)) return 0;
        for (unsigned j = 0; j < i; ++j) if (info->rows[j].pid == row->pid) return 0;
        if (row->pid == self) ++found;
    }
    return found == 1;
}

static char* kos_list_text(char* dst, const char* text) {
    while (*text) *dst++ = *text++;
    return dst;
}
static char* kos_list_num(char* dst, uint32_t value, unsigned base) {
    char backwards[10];
    unsigned n = 0;
    do { backwards[n++] = "0123456789abcdef"[value % base]; value /= base; } while (value);
    while (n) *dst++ = backwards[--n];
    return dst;
}

// A snapshot has one row per isolated process, currently one scheduler thread.
// Use the public PID unchanged, and the hexadecimal task ID as used by kill
// and suspend. No addresses, kernel thread IDs or other credentials are exposed.
static int kos_list_render(const kos_user_monitor_info_t* info, uint32_t uid,
                           int threads, kos_list_emit_fn emit) {
    char line[96]; char* p = line;
    p = kos_list_text(p, threads ? "Own Ring 3 threads | UID " : "Own Ring 3 processes | UID ");
    p = kos_list_num(p, uid, 10); p = kos_list_text(p, " | count ");
    p = kos_list_num(p, info->count, 10); *p++ = '\n';
    if (!emit(line, (unsigned)(p-line))) return 0;
    p = kos_list_text(line, threads ? "TID(hex) PID UID CORE STATE TICKS COMMAND\n" :
                                     "PID UID CORE STATE TICKS COMMAND\n");
    if (!emit(line, (unsigned)(p-line))) return 0;
    for (unsigned i = 0; i < info->count; ++i) {
        const kos_user_monitor_row_t* row = &info->rows[i];
        p = line;
        if (threads) { p = kos_list_num(p, row->pid & ~KOS_LIST_PID_BIT, 16); *p++ = ' '; }
        p = kos_list_num(p, row->pid, 10); *p++ = ' ';
        p = kos_list_num(p, uid, 10); *p++ = ' ';
        p = kos_list_num(p, row->cpu, 10); *p++ = ' ';
        p = kos_list_text(p, kos_list_state(row->state)); *p++ = ' ';
        p = kos_list_num(p, row->runtime_ticks, 10); *p++ = ' ';
        p = kos_list_text(p, row->name); *p++ = '\n';
        if (!emit(line, (unsigned)(p-line))) return 0;
    }
    return 1;
}
#endif
