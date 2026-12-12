// smpbench: count the primes below N with one worker thread, then with one
// per CPU, and show the speed-up. Work is handed out in blocks through an
// atomic counter, so faster CPUs simply take more blocks.
//
// Usage: smpbench [N] [-t threads]     (default N = 3000000)
//        smpbench -s SECONDS            keep every CPU busy, then exit (the
//                                       kernel ends the workers left running)

#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/proc.h>
#include <lib/libc/net.h>

#define BLOCK      20000u
#define MAX_WORKERS 16

typedef struct {
    volatile uint32_t* next;      // first number of the next block to take
    volatile uint32_t* primes;    // total found
    uint32_t limit;
    uint32_t blocks;              // blocks this worker did
} job_t;

static int is_prime(uint32_t n) {
    if (n < 2) return 0;
    if (n < 4) return 1;
    if ((n & 1u) == 0) return 0;
    for (uint32_t d = 3; d * d <= n; d += 2)
        if (n % d == 0) return 0;
    return 1;
}

// Runs on any CPU: only computes and uses the atomics.
static void worker(void* arg) {
    job_t* j = (job_t*)arg;
    uint32_t found = 0;
    for (;;) {
        const uint32_t start = kos_atomic_add(j->next, BLOCK);
        if (start >= j->limit) break;
        uint32_t end = start + BLOCK;
        if (end > j->limit || end < start) end = j->limit;
        for (uint32_t n = start; n < end; ++n) found += (uint32_t)is_prime(n);
        ++j->blocks;
    }
    kos_atomic_add(j->primes, found);
}

// Stress mode: never returns; ended by the kernel when the program exits.
static void spinner(void* arg) {
    volatile uint32_t* sink = (volatile uint32_t*)arg;
    for (uint32_t n = 3;; n += 2) {
        if (is_prime(n)) kos_atomic_add(sink, 1);
        if (n > 4000000000u) n = 3;
    }
}

static volatile uint32_t g_next, g_primes;
static job_t g_jobs[MAX_WORKERS];

// Returns the elapsed milliseconds, or 0 if a worker could not be started.
static uint32_t run(uint32_t limit, uint32_t workers, uint32_t* primes) {
    uint32_t tids[MAX_WORKERS];
    g_next = 0;
    g_primes = 0;
    const uint32_t t0 = kos_uptime_ms();
    for (uint32_t i = 0; i < workers; ++i) {
        g_jobs[i].next = &g_next;
        g_jobs[i].primes = &g_primes;
        g_jobs[i].limit = limit;
        g_jobs[i].blocks = 0;
        tids[i] = kos_thread_create(worker, &g_jobs[i], KOS_CPU_ANY);
        if (!tids[i]) {
            for (uint32_t k = 0; k < i; ++k) kos_thread_join(tids[k]);
            return 0;
        }
    }
    for (uint32_t i = 0; i < workers; ++i) kos_thread_join(tids[i]);
    uint32_t ms = kos_uptime_ms() - t0;
    *primes = g_primes;
    return ms ? ms : 1;
}

static uint32_t parse_uint(const char* s) {
    uint32_t v = 0;
    while (s && *s >= '0' && *s <= '9') v = v * 10u + (uint32_t)(*s++ - '0');
    return v;
}

int main(void) {
    uint32_t limit = 3000000u;
    uint32_t threads = 0;
    uint32_t stress_s = 0;
    const int32_t argc = kos_argc();
    for (int32_t i = 1; i < argc; ++i) {
        const char* a = (const char*)kos_argv(i);
        if (!a) continue;
        if (strcmp(a, "-t") == 0 && i + 1 < argc) threads = parse_uint((const char*)kos_argv(++i));
        else if (strcmp(a, "-s") == 0 && i + 1 < argc) stress_s = parse_uint((const char*)kos_argv(++i));
        else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            kos_puts((const int8_t*)"Usage: smpbench [N] [-t threads]\n"
                                    "Counts the primes below N (default 3000000) with 1 thread and with\n"
                                    "one thread per CPU, and prints the speed-up.\n"
                                    "smpbench -s SECONDS keeps every CPU busy for that long.\n");
            return 0;
        } else if (a[0] >= '0' && a[0] <= '9') {
            limit = parse_uint(a);
        }
    }
    const uint32_t cpus = (uint32_t)kos_cpu_count();
    if (!threads) threads = cpus;
    if (threads > MAX_WORKERS) threads = MAX_WORKERS;
    if (limit < 1000u) limit = 1000u;

    if (stress_s) {
        static volatile uint32_t sink;
        uint32_t started = 0;
        for (uint32_t i = 0; i < threads; ++i)
            if (kos_thread_create(spinner, (void*)&sink, KOS_CPU_ANY)) ++started;
        kos_printf("smpbench: %u busy thread(s) for %u s...\n", started, stress_s);
        kos_sleep_ms(stress_s * 1000u);
        kos_printf("smpbench: done (%u primes seen)\n", sink);
        return 0;                       // the kernel ends the spinners
    }

    kos_printf("smpbench: primes below %u, %u CPU(s) online\n", limit, cpus);

    uint32_t p1 = 0, pn = 0;
    const uint32_t t1 = run(limit, 1, &p1);
    if (!t1) { kos_puts((const int8_t*)"smpbench: could not start a worker thread\n"); return 1; }
    kos_printf("  1 thread : %u primes in %u ms\n", p1, t1);
    if (threads < 2) return 0;

    const uint32_t tn = run(limit, threads, &pn);
    if (!tn) { kos_puts((const int8_t*)"smpbench: could not start the worker threads\n"); return 1; }
    const uint32_t x100 = t1 * 100u / tn;
    kos_printf("  %u threads: %u primes in %u ms  (speed-up x%u.%u%u)\n",
               threads, pn, tn, x100 / 100u, (x100 / 10u) % 10u, x100 % 10u);
    for (uint32_t i = 0; i < threads; ++i)
        kos_printf("    worker %u: %u blocks\n", i + 1, g_jobs[i].blocks);
    if (pn != p1) kos_puts((const int8_t*)"smpbench: RESULTS DIFFER\n");
    return 0;
}
