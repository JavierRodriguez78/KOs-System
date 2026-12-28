/* `cpustat sched` (#320): the ABI, the line format and its checks. */
#include <kos/cpustat_command.h>
#include <kos/sched_stats_format.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static char output[8192];
static unsigned used;
static int capture(const char* line, unsigned n, void* ctx) {
    (void)ctx;
    assert(n < 512 && used + n < sizeof output);
    memcpy(output + used, line, n); used += n; output[used] = 0;
    return 1;
}
static const char* u64(uint32_t hi, uint32_t lo) {
    static kos_cpu_line_t l;
    memset(&l, 0, sizeof l); l.ok = 1;
    sched_u64(&l, hi, lo); l.buf[l.n] = 0;
    return l.buf;
}
static kos_sched_stats_t sample(void) {
    kos_sched_stats_t s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s; s.version = KOS_SCHED_STATS_VERSION;
    s.detected = 3; s.online = 2; s.online_mask = 5;      /* CPU 1 listed but not started */
    s.tick = 1234; s.tsc_hi = 2; s.tsc_lo = 5;
    s.threads = 14; s.ready_now = 1; s.free_kernel = 3; s.free_program = 0;
    s.core[0].state = KOS_SCHED_CPU_ONLINE; s.core[0].busy_ticks = 10; s.core[0].idle_ticks = 90;
    s.core[0].halted_hi = 0; s.core[0].halted_lo = 4000000000u;
    s.core[0].runs = 7; s.core[0].stranded = 0; s.core[0].pinned_kernel = 5; s.core[0].pinned_program = 2;
    s.core[0].running = KOS_SCHED_RUN_PINNED_PROGRAM; s.core[0].placed = 4;
    s.core[1].state = KOS_SCHED_CPU_DETECTED;
    s.core[2].state = KOS_SCHED_CPU_ONLINE; s.core[2].stranded = 9; s.core[2].running = KOS_SCHED_RUN_IDLE;
    return s;
}

int main(void) {
    assert(sizeof(kos_sched_stats_t) == KOS_SCHED_STATS_SIZE);
    assert(!strcmp(u64(0, 0), "0"));
    assert(!strcmp(u64(0, 4294967295u), "4294967295"));
    assert(!strcmp(u64(1, 0), "4294967296"));
    assert(!strcmp(u64(2, 5), "8589934597"));
    assert(!strcmp(u64(0xffffffffu, 0xffffffffu), "18446744073709551615"));

    kos_sched_stats_t s = sample();
    assert(kos_sched_stats_render(&s, capture, 0));
    assert(strstr(output, "cpustat-sched: detected=3 online=2 online_mask=5 tick=1234 tsc=8589934597 "
                          "threads=14 ready=1 free_kernel=3 free_program=0\n"));
    assert(strstr(output, "cpustat-sched-core: cpu=0 state=online busy=10 idle=90 halted=4000000000 "));
    assert(strstr(output, " handovers=0 placed=4 pinned_kernel=5 pinned_program=2 running=pinned-program\n"));
    assert(strstr(output, "cpustat-sched-core: cpu=1 state=detected\n"));
    assert(strstr(output, "cpustat-sched-core: cpu=2 state=online ") && strstr(output, " stranded=9 "));
    assert(strstr(output, " running=idle\n"));

    /* Inconsistent readings are refused, never printed half */
    kos_sched_stats_t bad = s; bad.version = 2; assert(!kos_sched_stats_render(&bad, capture, 0));
    bad = s; bad.size = 0; assert(!kos_sched_stats_render(&bad, capture, 0));
    bad = s; bad.online_mask = 8; assert(!kos_sched_stats_render(&bad, capture, 0));     /* past detected */
    bad = s; bad.core[1].state = KOS_SCHED_CPU_ONLINE; assert(!kos_sched_stats_render(&bad, capture, 0));
    bad = s; bad.core[0].running = 9; assert(!kos_sched_stats_render(&bad, capture, 0));
    bad = s; bad.detected = KOS_SCHED_STATS_SLOTS + 1; assert(!kos_sched_stats_render(&bad, capture, 0));
    bad = s; bad.online = 4; assert(!kos_sched_stats_render(&bad, capture, 0));

    kos_cpustat_options_t opt;
    const char* a[] = {"cpustat", "sched"}; assert(kos_cpustat_parse(2, a, &opt) && opt.mode == KOS_CPUSTAT_SCHED);
    const char* b[] = {"cpustat", "sched", "1"}; assert(!kos_cpustat_parse(3, b, &opt));
    const char* c[] = {"cpustat", "5"}; assert(kos_cpustat_parse(2, c, &opt) && opt.mode == KOS_CPUSTAT_SNAPSHOT);
    puts("Scheduler counters ABI, line format and checks: PASS");
    return 0;
}
