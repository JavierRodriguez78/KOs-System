/* libc for the bundled QuickJS (js_runtime.h, kernel/docs/browser-js.md):
 * a heap on one arena, a complete snprintf, the string functions KOs's
 * lib/libc/string.c lacks, Date's clock, and the single-threaded atomics
 * that gcc calls for -march=i386. No system calls. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "js_runtime.h"

int errno;

/* --- fatal errors -------------------------------------------------------- */

static void (*fatal_hook)(const char *);

void kos_js_set_fatal(void (*fatal)(const char *)) { fatal_hook = fatal; }

static void __attribute__((noreturn)) fatal(const char *why) {
    if (fatal_hook) fatal_hook(why);
    for (;;) {}
}

void abort(void) { fatal("QuickJS aborted"); }
void kos_js_assert_failed(const char *file, int line) {
    (void)file; (void)line;
    fatal("QuickJS assertion failed");
}

int abs(int v) { return v < 0 ? -v : v; }

/* --- heap -----------------------------------------------------------------
 * Boundary tags: each block starts with a 4-byte head (its size, a multiple
 * of 8, plus USED and PREV_USED); payloads are 8-byte aligned. A free block
 * also holds its list links and ends with a copy of its size, so free() can
 * merge with both neighbours. Free blocks sit in 8-byte size classes up to
 * 1 KiB and in four classes per power of two above; a bitmap finds the next
 * non-empty one. */

#define USED 1u
#define PREV_USED 2u
#define MIN_BLOCK 16u
#define SMALL_BINS 128u
#define BINS (SMALL_BINS + 22u * 4u)

struct free_block { uint32_t head; struct free_block *next, *prev; };

static uint8_t *heap_lo, *heap_hi;     /* the blocks; heap_hi holds the end marker */
static struct free_block *bins[BINS];
static uint32_t bin_map[(BINS + 31u) / 32u];
static size_t in_use, peak;

static uint32_t size_of(const void *b) { return *(const uint32_t *)b & ~7u; }
static uint32_t *head_of(void *b) { return (uint32_t *)b; }

static unsigned bin_of(uint32_t size) {
    if (size < SMALL_BINS * 8u) return size >> 3;
    unsigned log = 31u - (unsigned)__builtin_clz(size);       /* >= 10 */
    unsigned b = SMALL_BINS + (log - 10u) * 4u + ((size >> (log - 2u)) & 3u);
    return b < BINS ? b : BINS - 1u;
}

static void bin_insert(struct free_block *b) {
    const unsigned i = bin_of(size_of(b));
    b->prev = 0;
    b->next = bins[i];
    if (b->next) b->next->prev = b;
    bins[i] = b;
    bin_map[i >> 5] |= 1u << (i & 31u);
}

static void bin_remove(struct free_block *b) {
    const unsigned i = bin_of(size_of(b));
    if (b->prev) b->prev->next = b->next; else bins[i] = b->next;
    if (b->next) b->next->prev = b->prev;
    if (!bins[i]) bin_map[i >> 5] &= ~(1u << (i & 31u));
}

/* Marks b (size bytes) free and files it; its neighbours are not free */
static void make_free(uint8_t *b, uint32_t size) {
    uint32_t *h = head_of(b);
    *h = size | (*h & PREV_USED);
    *(uint32_t *)(b + size - 4u) = size;
    *head_of(b + size) &= ~PREV_USED;
    bin_insert((struct free_block *)b);
}

void kos_js_heap_init(void *base, uint32_t bytes) {
    uintptr_t lo = ((uintptr_t)base + 4u + 7u) & ~(uintptr_t)7u;   /* payload aligned */
    uintptr_t hi = ((uintptr_t)base + bytes - 4u) & ~(uintptr_t)7u;
    memset(bins, 0, sizeof bins);
    memset(bin_map, 0, sizeof bin_map);
    in_use = peak = 0;
    heap_lo = (uint8_t *)(lo - 4u);
    heap_hi = (uint8_t *)(hi - 4u);
    *head_of(heap_hi) = 0 | USED;                     /* end marker */
    *head_of(heap_lo) = PREV_USED;
    make_free(heap_lo, (uint32_t)(heap_hi - heap_lo));
}

uint32_t kos_js_heap_used(void) { return (uint32_t)in_use; }
uint32_t kos_js_heap_peak(void) { return (uint32_t)peak; }

static uint32_t block_size(size_t n) {
    if (n > 0x7fffff00u) return 0;
    uint32_t s = ((uint32_t)n + 4u + 7u) & ~7u;
    return s < MIN_BLOCK ? MIN_BLOCK : s;
}

/* Hands out the first size bytes of free block b, filing what remains */
static void *take(uint8_t *b, uint32_t size) {
    const uint32_t have = size_of(b);
    bin_remove((struct free_block *)b);
    if (have - size >= MIN_BLOCK) {
        *head_of(b) = size | USED | (*head_of(b) & PREV_USED);
        *head_of(b + size) = PREV_USED;
        make_free(b + size, have - size);
    } else {
        size = have;
        *head_of(b) |= USED;
        *head_of(b + size) |= PREV_USED;
    }
    in_use += size;
    if (in_use > peak) peak = in_use;
    return b + 4u;
}

void *malloc(size_t n) {
    const uint32_t size = block_size(n);
    if (!size || !heap_lo) return 0;
    unsigned i = bin_of(size);
    /* A large class holds sizes on both sides of the request */
    if (i >= SMALL_BINS) {
        for (struct free_block *b = bins[i]; b; b = b->next)
            if (size_of(b) >= size) return take((uint8_t *)b, size);
        ++i;
    }
    while (i < BINS) {
        const uint32_t word = bin_map[i >> 5] & (~0u << (i & 31u));
        if (word) {
            i = (i & ~31u) + (unsigned)__builtin_ctz(word);
            return take((uint8_t *)bins[i], size);   /* every block here is large enough */
        }
        i = (i | 31u) + 1u;
    }
    return 0;
}

void free(void *p) {
    if (!p) return;
    uint8_t *b = (uint8_t *)p - 4u;
    uint32_t size = size_of(b);
    in_use -= size;
    uint8_t *next = b + size;
    if (!(*head_of(next) & USED)) {
        bin_remove((struct free_block *)next);
        size += size_of(next);
    }
    if (!(*head_of(b) & PREV_USED)) {
        const uint32_t prev = *(uint32_t *)(b - 4u);
        b -= prev;
        bin_remove((struct free_block *)b);
        size += prev;
    }
    *head_of(b) &= ~USED;
    make_free(b, size);
}

size_t malloc_usable_size(void *p) { return p ? size_of((uint8_t *)p - 4u) - 4u : 0; }

void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    const uint32_t size = block_size(n);
    if (!size) return 0;
    uint8_t *b = (uint8_t *)p - 4u;
    uint32_t have = size_of(b);
    uint8_t *next = b + have;
    /* Grow into a free neighbour */
    if (have < size && !(*head_of(next) & USED) && have + size_of(next) >= size) {
        bin_remove((struct free_block *)next);
        in_use += size_of(next);
        have += size_of(next);
        *head_of(b) = have | (*head_of(b) & 7u);
        *head_of(b + have) |= PREV_USED;
        if (in_use > peak) peak = in_use;
    }
    if (have >= size) {
        if (have - size >= MIN_BLOCK) {               /* give back the tail */
            *head_of(b) = size | (*head_of(b) & 7u);
            *head_of(b + size) = (have - size) | PREV_USED | USED;
            free(b + size + 4u);                      /* and count it free */
        }
        return p;
    }
    void *q = malloc(n);
    if (!q) return 0;
    memcpy(q, p, have - 4u);
    free(p);
    return q;
}

/* --- strings the kernel's string.c lacks ---------------------------------- */

char *strchr(const char *s, int c) {
    for (;; ++s) {
        if (*s == (char)c) return (char *)s;
        if (!*s) return 0;
    }
}

char *strrchr(const char *s, int c) {
    const char *found = 0;
    for (;; ++s) {
        if (*s == (char)c) found = s;
        if (!*s) return (char *)found;
    }
}

/* --- snprintf -------------------------------------------------------------
 * Flags - 0 + space #, widths and precisions (also *), hh h l ll z j t, and
 * d i u x X o c s p %. Floating-point conversions only occur in QuickJS's
 * debugging dumps; they consume their argument and print '?'. */

struct out { char *p; size_t cap, n; };

static void put(struct out *o, char c) {
    if (o->n + 1u < o->cap) o->p[o->n] = c;
    ++o->n;
}

static void pad(struct out *o, char c, int count) { while (count-- > 0) put(o, c); }

int vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap) {
    struct out o = {buf, cap, 0};
    while (*fmt) {
        if (*fmt != '%') { put(&o, *fmt++); continue; }
        ++fmt;
        int left = 0, zero = 0, plus = 0, space = 0, alt = 0, width = 0, prec = -1, len = 0;
        for (;; ++fmt) {
            if (*fmt == '-') left = 1;
            else if (*fmt == '0') zero = 1;
            else if (*fmt == '+') plus = 1;
            else if (*fmt == ' ') space = 1;
            else if (*fmt == '#') alt = 1;
            else break;
        }
        if (*fmt == '*') { width = va_arg(ap, int); if (width < 0) { left = 1; width = -width; } ++fmt; }
        else while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            ++fmt;
            prec = 0;
            if (*fmt == '*') { prec = va_arg(ap, int); ++fmt; }
            else while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0');
        }
        for (;; ++fmt) {
            if (*fmt == 'h') len = len == -1 ? -2 : -1;
            else if (*fmt == 'l') ++len;
            else if (*fmt == 'z' || *fmt == 't') len = 0;   /* 32-bit */
            else if (*fmt == 'j') len = 2;
            else break;
        }
        const char c = *fmt ? *fmt++ : 0;
        char digits[24];
        const char *text = digits, *prefix = "";
        int n = 0;
        switch (c) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'p': {
            uint64_t v;
            int negative = 0;
            unsigned base = c == 'x' || c == 'X' || c == 'p' ? 16u : c == 'o' ? 8u : 10u;
            if (c == 'p') { v = (uintptr_t)va_arg(ap, void *); alt = 1; }
            else if (c == 'd' || c == 'i') {
                int64_t s = len >= 2 ? va_arg(ap, long long) : len == 1 ? va_arg(ap, long) : va_arg(ap, int);
                if (len == -1) s = (short)s; else if (len == -2) s = (signed char)s;
                negative = s < 0;
                v = negative ? (uint64_t)0 - (uint64_t)s : (uint64_t)s;
            } else {
                v = len >= 2 ? va_arg(ap, unsigned long long) : len == 1 ? va_arg(ap, unsigned long) : va_arg(ap, unsigned);
                if (len == -1) v = (unsigned short)v; else if (len == -2) v = (unsigned char)v;
            }
            const char *set = c == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
            char tmp[24];
            int t = 0;
            while (v) { tmp[t++] = set[v % base]; v /= base; }
            if (prec < 0 && !t) tmp[t++] = '0';
            for (int z = t; z < prec; ++z) tmp[t++] = '0';
            while (t) digits[n++] = tmp[--t];
            if (negative) prefix = "-"; else if (plus && (c == 'd' || c == 'i')) prefix = "+";
            else if (space && (c == 'd' || c == 'i')) prefix = " ";
            if (alt && base == 16u && (n > 1 || digits[0] != '0' || c == 'p')) prefix = c == 'X' ? "0X" : "0x";
            if (prec >= 0) zero = 0;
            break;
        }
        case 'c': digits[n++] = (char)va_arg(ap, int); break;
        case 's':
            text = va_arg(ap, const char *);
            if (!text) text = "(null)";
            while ((prec < 0 || n < prec) && text[n]) ++n;
            zero = 0;
            break;
        case 'f': case 'F': case 'g': case 'G': case 'e': case 'E': case 'a': case 'A':
            (void)va_arg(ap, double);
            digits[n++] = '?';
            zero = 0;
            break;
        case '%': digits[n++] = '%'; zero = 0; break;
        default: continue;                            /* drop unknown conversions */
        }
        const int plen = (int)strlen(prefix);
        const int fill = width - n - plen;
        if (!left && !zero) pad(&o, ' ', fill);
        for (const char *q = prefix; *q; ++q) put(&o, *q);
        if (!left && zero) pad(&o, '0', fill);
        for (int k = 0; k < n; ++k) put(&o, text[k]);
        if (left) pad(&o, ' ', fill);
    }
    if (cap) buf[o.n < cap ? o.n : cap - 1u] = 0;
    return (int)o.n;
}

int snprintf(char *buf, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}

/* QuickJS writes only its debugging dumps to stdio; KOs drops them */
struct kos_js_file { int unused; };
static struct kos_js_file sink;
FILE *const kos_js_stdout = &sink, *const kos_js_stderr = &sink;
int fprintf(FILE *f, const char *fmt, ...) { (void)f; (void)fmt; return 0; }
int printf(const char *fmt, ...) { (void)fmt; return 0; }
int putchar(int c) { return c; }
int fputc(int c, FILE *f) { (void)f; return c; }
int putc(int c, FILE *f) { (void)f; return c; }
int fputs(const char *s, FILE *f) { (void)s; (void)f; return 0; }
size_t fwrite(const void *p, size_t size, size_t count, FILE *f) { (void)p; (void)size; (void)f; return count; }
int fflush(FILE *f) { (void)f; return 0; }

/* --- Date ------------------------------------------------------------------ */

static uint64_t (*clock_hook)(void);

void kos_js_set_clock(uint64_t (*now_us)(void)) { clock_hook = now_us; }

static uint64_t now_us(void) { return clock_hook ? clock_hook() : 0; }

int gettimeofday(struct timeval *tv, void *tz) {
    (void)tz;
    const uint64_t us = now_us();
    tv->tv_sec = (time_t)(us / 1000000u);
    tv->tv_usec = (long)(us % 1000000u);
    return 0;
}

int clock_gettime(int clock, struct timespec *ts) {
    (void)clock;
    const uint64_t us = now_us();
    ts->tv_sec = (time_t)(us / 1000000u);
    ts->tv_nsec = (long)(us % 1000000u) * 1000;
    return 0;
}

/* Pages see UTC: QuickJS asks only for the offset */
struct tm *localtime_r(const time_t *t, struct tm *tm) {
    (void)t;
    memset(tm, 0, sizeof *tm);
    return tm;
}

/* --- atomics ---------------------------------------------------------------
 * A renderer has one thread and nothing else maps its memory, so plain loads
 * and stores are atomic enough. The asm names keep gcc from treating these
 * definitions as its builtins. */

#define ATOMICS(N, T)                                                                          \
    T kos_atomic_load_##N(const volatile void *p, int m) __asm__("__atomic_load_" #N);         \
    T kos_atomic_load_##N(const volatile void *p, int m) { (void)m; return *(const volatile T *)p; } \
    void kos_atomic_store_##N(volatile void *p, T v, int m) __asm__("__atomic_store_" #N);     \
    void kos_atomic_store_##N(volatile void *p, T v, int m) { (void)m; *(volatile T *)p = v; }  \
    T kos_atomic_exchange_##N(volatile void *p, T v, int m) __asm__("__atomic_exchange_" #N);  \
    T kos_atomic_exchange_##N(volatile void *p, T v, int m) {                                  \
        (void)m; T old = *(volatile T *)p; *(volatile T *)p = v; return old; }                 \
    _Bool kos_atomic_cas_##N(volatile void *p, void *e, T v, _Bool w, int s, int f)            \
        __asm__("__atomic_compare_exchange_" #N);                                              \
    _Bool kos_atomic_cas_##N(volatile void *p, void *e, T v, _Bool w, int s, int f) {          \
        (void)w; (void)s; (void)f;                                                             \
        T old = *(volatile T *)p;                                                              \
        if (old == *(T *)e) { *(volatile T *)p = v; return 1; }                                \
        *(T *)e = old; return 0; }                                                             \
    ATOMIC_OP(N, T, add, +) ATOMIC_OP(N, T, sub, -) ATOMIC_OP(N, T, and, &)                    \
    ATOMIC_OP(N, T, or, |) ATOMIC_OP(N, T, xor, ^)
#define ATOMIC_OP(N, T, name, op)                                                              \
    T kos_atomic_fetch_##name##_##N(volatile void *p, T v, int m) __asm__("__atomic_fetch_" #name "_" #N); \
    T kos_atomic_fetch_##name##_##N(volatile void *p, T v, int m) {                            \
        (void)m; T old = *(volatile T *)p; *(volatile T *)p = (T)(old op v); return old; }

ATOMICS(1, uint8_t)
ATOMICS(2, uint16_t)
ATOMICS(4, uint32_t)
ATOMICS(8, uint64_t)
