#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../kernel/user/process_list_format.h"
#include "../../kernel/user/cpu_view.h"
static char output[4096];
static unsigned used;
static int capture(const char* line, unsigned size) {
    assert(used + size < sizeof(output));
    memcpy(output + used, line, size);
    used += size; output[used] = 0;
    return 1;
}
int main(void) {
    kos_user_monitor_info_t info = {0};
    info.size = sizeof(info); info.count = 2;
    info.rows[0].pid = 0x80000022u; info.rows[0].state = KOS_USER_PROC_RUNNING;
    info.rows[0].cpu = 3; info.rows[0].runtime_ticks = 4294967295u;
    strcpy(info.rows[0].name, "ps");
    info.rows[0].affinity = KOS_USER_AFFINITY_ANY; info.rows[0].flags = KOS_USER_ROW_MIGRATE;
    info.rows[1].pid = 0x80000023u; info.rows[1].state = KOS_USER_PROC_WAITING;
    info.rows[1].affinity = 0;
    strcpy(info.rows[1].name, "peer");
    assert(kos_list_valid(&info, 0x80000022u));
    assert(kos_list_render(&info, 1001, 0, capture));
    assert(strstr(output, "UID 1001 | count 2"));
    assert(strstr(output, "PID UID CORE AFF STATE TICKS COMMAND\n"));
    assert(strstr(output, "2147483682 1001 3 mig running 4294967295 ps\n"));
    assert(strstr(output, "2147483683 1001 0 0 waiting 0 peer\n"));
    used = 0;
    info.rows[1].affinity = KOS_USER_AFFINITY_ANY; info.rows[1].flags = KOS_USER_ROW_NEW;
    info.rows[1].state = KOS_USER_PROC_READY;
    assert(kos_list_valid(&info, 0x80000022u));
    assert(kos_list_render(&info, 1001, 1, capture));
    assert(strstr(output, "22 2147483682 1001 3 mig running 4294967295 ps\n"));
    assert(strstr(output, "23 2147483683 1001 - any ready 0 peer\n"));
    // #325 fields: unknown flags, CPUs past the ABI and pinned migration are rejected
    info.rows[1].flags = 0x80;
    assert(!kos_list_valid(&info, 0x80000022u));
    info.rows[1].flags = 0; info.rows[1].affinity = 16;
    assert(!kos_list_valid(&info, 0x80000022u));
    info.rows[1].affinity = 15; info.rows[1].flags = KOS_USER_ROW_MIGRATE;
    assert(!kos_list_valid(&info, 0x80000022u));
    info.rows[1].flags = 0; info.rows[1].cpu = 16;
    assert(!kos_list_valid(&info, 0x80000022u));
    info.rows[1].cpu = 0; info.rows[1].state = KOS_USER_PROC_WAITING;
    used = 0;
    assert(kos_list_render(&info, 1001, 0, capture));
    assert(strstr(output, "2147483683 1001 0 15 waiting 0 peer\n"));
    info.rows[1].pid = info.rows[0].pid;
    assert(!kos_list_valid(&info, info.rows[0].pid));
    info.rows[1].pid = 0x80000023u; info.rows[1].state = 99;
    assert(!kos_list_valid(&info, info.rows[0].pid));
    info.rows[1].state = KOS_USER_PROC_WAITING;
    memset(info.rows[1].name, 'x', sizeof(info.rows[1].name));
    assert(!kos_list_valid(&info, info.rows[0].pid));
    info.rows[1].name[0] = 1; info.rows[1].name[1] = 0;
    assert(!kos_list_valid(&info, info.rows[0].pid));
    strcpy(info.rows[1].name, "peer");
    assert(!kos_list_valid(&info, 0x80000024u));
    info.count = 33;
    assert(!kos_list_valid(&info, info.rows[0].pid));
    puts("Process list ABI/format and malformed snapshot rejection: PASS");

    // Per-CPU view for top (#325): offline CPUs have no rates and are not idle
    static kos_sched_stats_t a, b;
    a.size = b.size = sizeof(a); a.version = b.version = KOS_SCHED_STATS_VERSION;
    a.detected = b.detected = 4; a.online = b.online = 3; a.tick = 100; b.tick = 200;
    for (unsigned i = 0; i < 4; ++i)
        a.core[i].state = b.core[i].state = i == 2 ? KOS_SCHED_CPU_DETECTED : KOS_SCHED_CPU_ONLINE;
    a.core[0].busy_ticks = 4294967290u; b.core[0].busy_ticks = 94;   // wraps: 100 busy
    a.core[1].idle_ticks = 0;   b.core[1].busy_ticks = 25; b.core[1].idle_ticks = 75;
    a.core[3].idle_ticks = 50;  b.core[3].idle_ticks = 150;
    a.core[0].ready_samples = 10; b.core[0].ready_samples = 110;
    a.core[0].ready_eligible = 5; b.core[0].ready_eligible = 128;  // 1.23 → 1.2
    b.core[1].ready_samples = 100;
    b.core[0].running = KOS_SCHED_RUN_FREE_PROGRAM;
    kos_cpu_view_t view[KOS_SCHED_STATS_SLOTS];
    assert(kos_cpu_view(&a, &b, view) == 4);
    assert(view[0].busy == 100 && view[0].ready == 12 && view[0].running == KOS_SCHED_RUN_FREE_PROGRAM);
    assert(view[1].busy == 25 && view[1].ready == 0);
    assert(view[2].state == KOS_SCHED_CPU_DETECTED && view[2].busy == KOS_CPU_VIEW_UNKNOWN &&
           view[2].ready == KOS_CPU_VIEW_UNKNOWN);
    assert(view[3].busy == 0 && view[3].ready == KOS_CPU_VIEW_UNKNOWN);  // no ready samples
    assert(kos_cpu_view(0, &b, view) == 4 && view[0].busy == KOS_CPU_VIEW_UNKNOWN);
    assert(kos_cpu_view(&b, &b, view) == 4 && view[1].busy == KOS_CPU_VIEW_UNKNOWN);  // same tick
    a.core[1].state = KOS_SCHED_CPU_DETECTED;                       // came online in between
    assert(kos_cpu_view(&a, &b, view) == 4 && view[1].busy == KOS_CPU_VIEW_UNKNOWN);
    b.version = 2;
    assert(kos_cpu_view(&a, &b, view) == 0);
    char text[8];
    *kos_cpu_view_tenths(text, 12) = 0; assert(!strcmp(text, "1.2"));
    *kos_cpu_view_tenths(text, 5) = 0; assert(!strcmp(text, "0.5"));
    *kos_cpu_view_tenths(text, 1234) = 0; assert(!strcmp(text, "123.4"));
    *kos_cpu_view_tenths(text, KOS_CPU_VIEW_UNKNOWN) = 0; assert(!strcmp(text, "--"));
    puts("Per-CPU top view (offline, wrap, ready mean): PASS");
}
