// fputest: checks that each thread keeps its own x87 FPU state.
//
//   fputest [THREADS] [SECONDS]      default 4 threads for 3 seconds
//
// Every thread (the workers and the main one) sets its own rounding mode and
// fills all eight x87 registers with its own values. It then spins with
// integer instructions only, long enough to be switched out several times,
// and checks that the eight registers, the control word and a rounding done
// in its own mode are still its own. Half of the workers share CPU 0 with
// the main thread, so switches between them happen on one processor too.
//
// Prints "fputest: ok ..." and returns 0, or "fputest: FAIL ..." and 1.

#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/proc.h>

#define MAX_THREADS 16
#define SPIN        200000u

typedef struct {
    uint32_t tag;                // values loaded are tag * 16 + k
    uint32_t rounds;
    uint32_t bad_regs;           // a register came back changed
    uint32_t bad_cw;             // the control word came back changed
    uint32_t bad_round;          // a rounding was done in another mode
    uint32_t first_error;        // round of the first error, plus one
} fpu_job_t;

static fpu_job_t g_jobs[MAX_THREADS + 1];
static volatile uint32_t g_stop;

// 7 / 2 = 3.5 rounds to 4 (nearest even), 3 (down or toward zero), 4 (up)
static const int32_t k_expect_round[4] = { 4, 3, 4, 3 };

// One round: load eight values in rounding mode `rc`, spin, read them back.
// Returns a bit mask of what came back wrong (1 registers, 2 control word,
// 4 rounding).
static uint32_t fpu_round(uint32_t tag, uint32_t rc) {
    int32_t in[8], out[8], rounded = 0;
    uint16_t cw = (uint16_t)(0x037Fu | (rc << 10)), cw_out = 0;
    int32_t seven = 7, two = 2;
    uint32_t spin = SPIN, k, bad = 0;
    for (k = 0; k < 8; ++k) in[k] = (int32_t)(tag * 16u + k);
    __asm__ __volatile__(
        "fldcw %[cw]\n\t"
        "fildl 0(%[in])\n\t"  "fildl 4(%[in])\n\t"  "fildl 8(%[in])\n\t"  "fildl 12(%[in])\n\t"
        "fildl 16(%[in])\n\t" "fildl 20(%[in])\n\t" "fildl 24(%[in])\n\t" "fildl 28(%[in])\n\t"
        "1:\n\t"
        "decl %[spin]\n\t"
        "jnz 1b\n\t"
        "fistpl 28(%[out])\n\t" "fistpl 24(%[out])\n\t" "fistpl 20(%[out])\n\t" "fistpl 16(%[out])\n\t"
        "fistpl 12(%[out])\n\t" "fistpl 8(%[out])\n\t"  "fistpl 4(%[out])\n\t"  "fistpl 0(%[out])\n\t"
        "fnstcw %[cw_out]\n\t"
        // 3.5 rounded in the thread's own mode
        "fildl %[seven]\n\t"
        "fidivl %[two]\n\t"
        "fistpl %[rounded]\n\t"
        "fldcw %[def]\n\t"
        : [spin] "+r"(spin), [cw_out] "=m"(cw_out), [rounded] "=m"(rounded)
        : [cw] "m"(cw), [in] "r"(in), [out] "r"(out), [seven] "m"(seven), [two] "m"(two),
          [def] "m"((uint16_t){0x037F})
        : "memory", "cc");
    for (k = 0; k < 8; ++k)
        if (out[k] != in[k]) bad |= 1;
    if (cw_out != cw) bad |= 2;
    if (rounded != k_expect_round[rc]) bad |= 4;
    return bad;
}

static void run_job(fpu_job_t* j) {
    const uint32_t rc = j->tag & 3u;
    while (!g_stop) {
        uint32_t bad = fpu_round(j->tag, rc);
        ++j->rounds;
        if (bad) {
            if (bad & 1) ++j->bad_regs;
            if (bad & 2) ++j->bad_cw;
            if (bad & 4) ++j->bad_round;
            if (!j->first_error) j->first_error = j->rounds;
        }
    }
}

static void worker(void* arg) { run_job((fpu_job_t*)arg); }

static uint32_t parse_u(const char* s, uint32_t def) {
    uint32_t v = 0;
    if (!s || !*s) return def;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return def;
        v = v * 10u + (uint32_t)(*s - '0');
    }
    return v;
}

int main(void) {
    int32_t argc = kos_argc();
    uint32_t threads = parse_u(argc > 1 ? (const char*)kos_argv(1) : 0, 4);
    uint32_t seconds = parse_u(argc > 2 ? (const char*)kos_argv(2) : 0, 3);
    uint32_t tids[MAX_THREADS], i, total_rounds = 0, total_bad = 0;
    int32_t cpus = kos_cpu_count();
    if (threads < 1) threads = 1;
    if (threads > MAX_THREADS) threads = MAX_THREADS;
    if (seconds < 1) seconds = 1;
    memset(g_jobs, 0, sizeof g_jobs);
    g_stop = 0;
    kos_printf("fputest: %u workers and the main thread, %u s, %d CPU(s)\n", threads, seconds, cpus);

    for (i = 0; i < threads; ++i) {
        g_jobs[i].tag = i + 1;
        // Even workers share CPU 0 with the main thread; odd ones go anywhere
        tids[i] = kos_thread_create(worker, &g_jobs[i], (i & 1) ? KOS_CPU_ANY : 0);
        if (!tids[i]) {
            kos_printf("fputest: FAIL cannot create worker %u\n", i);
            g_stop = 1;
            threads = i;
            break;
        }
    }
    // The main thread takes part until the time is up (its rounds are short:
    // it looks at the clock between them)
    {
        fpu_job_t* m = &g_jobs[MAX_THREADS];
        uint32_t ms = 0;
        m->tag = 0;
        while (ms < seconds * 1000u && !g_stop) {
            uint32_t bad = fpu_round(0, 0);
            ++m->rounds;
            if (bad) {
                if (bad & 1) ++m->bad_regs;
                if (bad & 2) ++m->bad_cw;
                if (bad & 4) ++m->bad_round;
                if (!m->first_error) m->first_error = m->rounds;
            }
            if ((m->rounds & 7u) == 0) {
                kos_sleep_ms(10);
                ms += 10;
            }
        }
    }
    g_stop = 1;
    for (i = 0; i < threads; ++i) kos_thread_join(tids[i]);

    for (i = 0; i <= threads; ++i) {
        fpu_job_t* j = (i == threads) ? &g_jobs[MAX_THREADS] : &g_jobs[i];
        uint32_t bad = j->bad_regs + j->bad_cw + j->bad_round;
        total_rounds += j->rounds;
        total_bad += bad;
        if (bad)
            kos_printf("  %s %u: %u rounds, registers %u, control word %u, rounding %u (first at round %u)\n",
                       i == threads ? "main" : "worker", i == threads ? 0 : i, j->rounds,
                       j->bad_regs, j->bad_cw, j->bad_round, j->first_error);
    }
    if (total_bad) {
        kos_printf("fputest: FAIL %u of %u rounds lost FPU state\n", total_bad, total_rounds);
        return 1;
    }
    kos_printf("fputest: ok %u rounds, FPU state kept in every thread\n", total_rounds);
    return 0;
}
