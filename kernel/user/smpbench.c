#include <kos/user_syscall.h>

static int read_bound(const char* s, uint32_t* v) {
    uint32_t n = 0;
    if (!*s) return 0;
    while (*s) {
        if (*s < '0' || *s > '9' || n > 100000u) return 0;
        n = n * 10u + (uint32_t)(*s++ - '0');
    }
    if (n > 1000000u) return 0;
    *v = n;
    return 1;
}

// Only the bundled launcher selects this worker. It has no credentials, no
// shared writable pages, and returns one bounded decimal count.
int kos_user_smpbench_worker(int argc, char** argv) {
    uint32_t first, end, count = 0;
    if (argc != 3 || !read_bound(argv[1], &first) ||
        !read_bound(argv[2], &end) || first < 2 || first >= end) return 1;
    for (uint32_t n = first; n < end; ++n) {
        if ((n & 1u) == 0) { count += n == 2; continue; }
        uint32_t d = 3;
        for (; d * d <= n; d += 2)
            if (n % d == 0) break;
        if (d * d > n) ++count;
    }
    char result[10];
    uint32_t i = sizeof(result);
    result[--i] = '\n';
    do { result[--i] = (char)('0' + count % 10u); count /= 10u; } while (count);
    const uint32_t len = sizeof(result) - i;
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_WRITE),
                            KOS_SC_STDOUT, (uint32_t)(result + i), len) == (int32_t)len ? 0 : 1;
}
