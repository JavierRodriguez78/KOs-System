/*
 * kcc's runtime for Ring 3 programs (.uelf): the C library that kcc-user
 * compiles ahead of every isolated program. It only talks to the kernel
 * through the system call gate (int 0x83, <kos/user_syscall.h>), never the
 * legacy table. kcc supports everything used here; a program may define a
 * function with the same name to replace the one below.
 *
 * #include <stdio.h>, <stdlib.h>, <string.h>, <math.h>, ... are accepted and
 * ignored: all of this is always available. <kos/gfx.h> and <kos/audio.h>
 * are the real headers; <kos/gfx3d.h> also brings the CPU renderer
 * (libgfx3d), compiled with the program. See kernel/docs/kcc.md.
 */

typedef unsigned int size_t;
typedef int ssize_t;
typedef int ptrdiff_t;
typedef int intptr_t;
typedef unsigned int uintptr_t;
typedef signed char int8_t;
typedef unsigned char uint8_t;
typedef short int16_t;
typedef unsigned short uint16_t;
typedef int int32_t;
typedef unsigned int uint32_t;
typedef long long int64_t;
typedef unsigned long long uint64_t;
typedef long long intmax_t;
typedef unsigned long long uintmax_t;
typedef int time_t;
typedef int clock_t;
typedef char* va_list;

#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, type) __builtin_va_arg(ap, type)
#define va_end(ap) __builtin_va_end(ap)
#define va_copy(d, s) ((d) = (s))

#define NULL ((void*)0)
#define EOF (-1)
#define bool _Bool
#define true 1
#define false 0
#define RAND_MAX 32767
#define CHAR_BIT 8
#define SCHAR_MIN (-128)
#define SCHAR_MAX 127
#define CHAR_MIN (-128)
#define CHAR_MAX 127
#define UCHAR_MAX 255
#define SHRT_MIN (-32768)
#define SHRT_MAX 32767
#define USHRT_MAX 65535
#define INT_MIN (-2147483647 - 1)
#define INT_MAX 2147483647
#define UINT_MAX 4294967295u
#define LONG_MIN (-2147483647 - 1)
#define LONG_MAX 2147483647
#define ULONG_MAX 4294967295u
#define LLONG_MAX 9223372036854775807LL
#define LLONG_MIN (-9223372036854775807LL - 1)
#define ULLONG_MAX 18446744073709551615ull
#define INT8_MIN (-128)
#define INT8_MAX 127
#define UINT8_MAX 255
#define INT16_MIN (-32768)
#define INT16_MAX 32767
#define UINT16_MAX 65535
#define INT32_MIN (-2147483647 - 1)
#define INT32_MAX 2147483647
#define UINT32_MAX 4294967295u
#define INT64_MAX 9223372036854775807LL
#define INT64_MIN (-9223372036854775807LL - 1)
#define UINT64_MAX 18446744073709551615ull
#define SIZE_MAX 4294967295u
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define CLOCKS_PER_SEC 1000
#define BUFSIZ 512
#define offsetof(type, member) ((size_t)&((type*)0)->member)
#define assert(e) ((e) ? (void)0 : __kcc_assert_fail(#e, __FILE__, __LINE__))

/* <math.h> and <float.h> */
#define M_PI 3.14159265358979323846
#define M_PI_2 1.57079632679489661923
#define M_E 2.7182818284590452354
#define M_SQRT2 1.41421356237309504880
#define HUGE_VAL (1.0 / 0.0)
#define INFINITY (1.0f / 0.0f)
#define NAN (0.0f / 0.0f)
#define FLT_MAX 3.402823466e+38f
#define FLT_MIN 1.175494351e-38f
#define FLT_EPSILON 1.192092896e-07f
#define DBL_MAX 1.7976931348623158e+308
#define DBL_MIN 2.2250738585072014e-308
#define DBL_EPSILON 2.2204460492503131e-016
#define isnan(x) ((x) != (x))
#define isinf(x) (!isnan(x) && isnan((x) - (x)))
#define isfinite(x) (!isnan((x) - (x)))

#include <kos/user_syscall.h>
#include <kos/gfx.h>
#include <kos/audio.h>

/* ---- the system call gate ---- */
#define __KCC_SC(op) ((KOS_SC_ABI_VERSION << 16) | (op))
static int32_t __kcc_sys(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return __builtin_kos_syscall(__KCC_SC(op), a, b, c);
}
/* calls that may answer "busy, try again": yield and retry */
static int32_t __kcc_sys_retry(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    for (;;) {
        int32_t r = __kcc_sys(op, a, b, c);
        if (r != KOS_SC_E_AGAIN) return r;
        __kcc_sys(KOS_SC_YIELD, 0, 0, 0);
    }
}
void sched_yield(void) { __kcc_sys(KOS_SC_YIELD, 0, 0, 0); }

/* ---- 64-bit division, called by the code kcc generates ----
   p = {b.lo, b.hi, a.lo, a.hi}; returns a / b in p[0..1] and a % b in p[2..3] */
void __kcc_udivmod64(uint32_t* p) {
    uint32_t blo = p[0], bhi = p[1], alo = p[2], ahi = p[3];
    uint32_t qlo = 0, qhi = 0, rlo = 0, rhi = 0;
    if (!bhi) {
        if (!blo) { p[0] = p[1] = p[2] = p[3] = 0; return; }     /* division by zero: 0 */
        qhi = ahi / blo;
        rlo = ahi % blo;
        qlo = __builtin_udiv64_32(((unsigned long long)rlo << 32) | alo, blo);
        rlo = __builtin_umod64_32(((unsigned long long)rlo << 32) | alo, blo);
        p[0] = qlo; p[1] = qhi; p[2] = rlo; p[3] = 0;
        return;
    }
    /* divisor of more than 32 bits: shift and subtract */
    for (int i = 63; i >= 0; --i) {
        rhi = (rhi << 1) | (rlo >> 31);
        rlo = (rlo << 1) | ((i >= 32 ? ahi >> (i - 32) : alo >> i) & 1u);
        if (rhi > bhi || (rhi == bhi && rlo >= blo)) {
            uint32_t borrow = rlo < blo;
            rlo -= blo;
            rhi -= bhi + borrow;
            if (i >= 32) qhi |= 1u << (i - 32); else qlo |= 1u << i;
        }
    }
    p[0] = qlo; p[1] = qhi; p[2] = rlo; p[3] = rhi;
}
void __kcc_sdivmod64(uint32_t* p) {
    int nb = (int)p[1] < 0, na = (int)p[3] < 0;
    if (nb) { p[0] = ~p[0] + 1; p[1] = ~p[1] + (p[0] == 0); }
    if (na) { p[2] = ~p[2] + 1; p[3] = ~p[3] + (p[2] == 0); }
    __kcc_udivmod64(p);
    if (na != nb) { p[0] = ~p[0] + 1; p[1] = ~p[1] + (p[0] == 0); }
    if (na) { p[2] = ~p[2] + 1; p[3] = ~p[3] + (p[2] == 0); }
}

/* ---- strings and memory ---- */
size_t strlen(const char* s) { const char* p = s; while (*p) ++p; return p - s; }
char* strcpy(char* d, const char* s) { char* r = d; while ((*d++ = *s++)) ; return r; }
char* strncpy(char* d, const char* s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; ++i) d[i] = s[i];
    for (; i < n; ++i) d[i] = 0;
    return d;
}
char* strcat(char* d, const char* s) { strcpy(d + strlen(d), s); return d; }
char* strncat(char* d, const char* s, size_t n) {
    char* p = d + strlen(d);
    while (n-- && *s) *p++ = *s++;
    *p = 0;
    return d;
}
int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char* a, const char* b, size_t n) {
    for (; n; --n, ++a, ++b) {
        if (*a != *b || !*a) return (unsigned char)*a - (unsigned char)*b;
    }
    return 0;
}
char* strchr(const char* s, int c) {
    for (;; ++s) { if (*s == (char)c) return (char*)s; if (!*s) return NULL; }
}
char* strrchr(const char* s, int c) {
    const char* r = NULL;
    for (;; ++s) { if (*s == (char)c) r = s; if (!*s) return (char*)r; }
}
char* strstr(const char* h, const char* n) {
    size_t nl = strlen(n);
    if (!nl) return (char*)h;
    for (; *h; ++h) if (*h == *n && strncmp(h, n, nl) == 0) return (char*)h;
    return NULL;
}
void* memcpy(void* d, const void* s, size_t n) {
    char* a = d; const char* b = s;
    if (!(((uint32_t)a | (uint32_t)b | n) & 3u)) {
        uint32_t* wa = (uint32_t*)a; const uint32_t* wb = (const uint32_t*)b;
        for (n >>= 2; n; --n) *wa++ = *wb++;
        return d;
    }
    while (n--) *a++ = *b++;
    return d;
}
void* memmove(void* d, const void* s, size_t n) {
    char* a = d; const char* b = s;
    if (a < b) while (n--) *a++ = *b++;
    else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
void* memset(void* d, int c, size_t n) {
    char* a = d;
    if (!(((uint32_t)a | n) & 3u)) {
        uint32_t v = (uint32_t)(c & 255) * 0x01010101u;
        uint32_t* w = (uint32_t*)a;
        for (n >>= 2; n; --n) *w++ = v;
        return d;
    }
    while (n--) *a++ = (char)c;
    return d;
}
int memcmp(const void* x, const void* y, size_t n) {
    const unsigned char* a = x; const unsigned char* b = y;
    for (; n; --n, ++a, ++b) if (*a != *b) return *a - *b;
    return 0;
}
void* memchr(const void* s, int c, size_t n) {
    const unsigned char* p = s;
    for (; n; --n, ++p) if (*p == (unsigned char)c) return (void*)p;
    return NULL;
}

/* ---- character classes ---- */
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isspace(int c) { return c == ' ' || (c >= 9 && c <= 13); }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isprint(int c) { return c >= 32 && c < 127; }
int ispunct(int c) { return isprint(c) && !isalnum(c) && c != ' '; }
int iscntrl(int c) { return (c >= 0 && c < 32) || c == 127; }
int toupper(int c) { return islower(c) ? c - 32 : c; }
int tolower(int c) { return isupper(c) ? c + 32 : c; }

/* ---- memory allocation: first fit over a heap in the program's bss ---- */
#define __KCC_HEAP (1024 * 1024)
struct __kcc_blk { unsigned size; unsigned free; struct __kcc_blk* next; unsigned pad; };
static char __kcc_heap[__KCC_HEAP];
static struct __kcc_blk* __kcc_first;
static struct __kcc_blk* __kcc_last;
static unsigned __kcc_top;

void* malloc(size_t n) {
    struct __kcc_blk* b;
    if (n == 0) n = 1;
    if (n > __KCC_HEAP) return NULL;
    n = (n + 15) & ~15u;
    for (b = __kcc_first; b; b = b->next) {
        if (b->free && b->size >= n) {
            if (b->size >= n + 48) {
                struct __kcc_blk* r = (struct __kcc_blk*)((char*)(b + 1) + n);
                r->size = b->size - n - 16; r->free = 1; r->next = b->next;
                if (__kcc_last == b) __kcc_last = r;
                b->next = r; b->size = n;
            }
            b->free = 0;
            return b + 1;
        }
    }
    if (__kcc_top + 16 + n > __KCC_HEAP) return NULL;
    b = (struct __kcc_blk*)(__kcc_heap + __kcc_top);
    __kcc_top += 16 + n;
    b->size = n; b->free = 0; b->next = NULL;
    if (__kcc_last) __kcc_last->next = b; else __kcc_first = b;
    __kcc_last = b;
    return b + 1;
}
void free(void* p) {
    struct __kcc_blk* b;
    if (!p) return;
    b = (struct __kcc_blk*)p - 1;
    b->free = 1;
    while (b->next && b->next->free) {
        if (__kcc_last == b->next) __kcc_last = b;
        b->size += 16 + b->next->size;
        b->next = b->next->next;
    }
}
void* calloc(size_t n, size_t size) {
    void* p = malloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}
void* realloc(void* p, size_t n) {
    struct __kcc_blk* b;
    void* q;
    if (!p) return malloc(n);
    b = (struct __kcc_blk*)p - 1;
    if (b->size >= n) return p;
    q = malloc(n);
    if (!q) return NULL;
    memcpy(q, p, b->size);
    free(p);
    return q;
}
char* strdup(const char* s) {
    char* d = malloc(strlen(s) + 1);
    if (d) strcpy(d, s);
    return d;
}

/* ---- numbers ---- */
int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
long long llabs(long long x) { return x < 0 ? -x : x; }
long long strtoll(const char* s, char** end, int base) {
    unsigned long long v = 0;
    int neg = 0, d;
    while (isspace(*s)) ++s;
    if (*s == '-') { neg = 1; ++s; } else if (*s == '+') ++s;
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; base = 16; }
    else if (base == 0 && s[0] == '0') base = 8;
    else if (base == 0) base = 10;
    for (;; ++s) {
        if (isdigit(*s)) d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * (unsigned)base + (unsigned)d;
    }
    if (end) *end = (char*)s;
    return neg ? -(long long)v : (long long)v;
}
long strtol(const char* s, char** end, int base) { return (long)strtoll(s, end, base); }
unsigned long strtoul(const char* s, char** end, int base) { return (unsigned long)strtoll(s, end, base); }
unsigned long long strtoull(const char* s, char** end, int base) { return (unsigned long long)strtoll(s, end, base); }
int atoi(const char* s) { return (int)strtol(s, NULL, 10); }
long atol(const char* s) { return strtol(s, NULL, 10); }
long long atoll(const char* s) { return strtoll(s, NULL, 10); }
double strtod(const char* s, char** end) {
    double v = 0, scale = 1;
    int neg = 0, e = 0, eneg = 0;
    while (isspace(*s)) ++s;
    if (*s == '-') { neg = 1; ++s; } else if (*s == '+') ++s;
    while (isdigit(*s)) v = v * 10 + (*s++ - '0');
    if (*s == '.') { ++s; while (isdigit(*s)) { scale /= 10; v += (*s++ - '0') * scale; } }
    if ((*s == 'e' || *s == 'E') && (isdigit(s[1]) || ((s[1] == '-' || s[1] == '+') && isdigit(s[2])))) {
        ++s;
        if (*s == '-') { eneg = 1; ++s; } else if (*s == '+') ++s;
        while (isdigit(*s)) e = e * 10 + (*s++ - '0');
        while (e--) v = eneg ? v / 10 : v * 10;
    }
    if (end) *end = (char*)s;
    return neg ? -v : v;
}
double atof(const char* s) { return strtod(s, NULL); }

static unsigned __kcc_seed = 1;
int rand(void) { __kcc_seed = __kcc_seed * 1103515245u + 12345u; return (__kcc_seed >> 16) & 0x7FFF; }
void srand(unsigned s) { __kcc_seed = s; }

static void __kcc_swap(char* a, char* b, size_t n) { while (n--) { char t = *a; *a++ = *b; *b++ = t; } }
void qsort(void* base, size_t n, size_t size, int (*cmp)(const void*, const void*)) {
    char* a = base;
    size_t gap, i, j;
    for (gap = n / 2; gap > 0; gap /= 2)
        for (i = gap; i < n; ++i)
            for (j = i; j >= gap && cmp(a + (j - gap) * size, a + j * size) > 0; j -= gap)
                __kcc_swap(a + (j - gap) * size, a + j * size, size);
}
void* bsearch(const void* key, const void* base, size_t n, size_t size, int (*cmp)(const void*, const void*)) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        const char* p = (const char*)base + mid * size;
        int c = cmp(key, p);
        if (c == 0) return (void*)p;
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}

/* ---- maths (the x87 does the work) ---- */
double sqrt(double x) { return __builtin_sqrt(x); }
float sqrtf(float x) { return __builtin_sqrtf(x); }
double fabs(double x) { return __builtin_fabs(x); }
float fabsf(float x) { return __builtin_fabsf(x); }
double sin(double x) { return __builtin_sin(x); }
double cos(double x) { return __builtin_cos(x); }
float sinf(float x) { return (float)__builtin_sin(x); }
float cosf(float x) { return (float)__builtin_cos(x); }
double tan(double x) { return __builtin_sin(x) / __builtin_cos(x); }
float tanf(float x) { return (float)tan(x); }
double atan2(double y, double x) { return __builtin_atan2(y, x); }
float atan2f(float y, float x) { return (float)__builtin_atan2(y, x); }
double atan(double x) { return __builtin_atan2(x, 1.0); }
double asin(double x) { return __builtin_atan2(x, __builtin_sqrt(1.0 - x * x)); }
double acos(double x) { return __builtin_atan2(__builtin_sqrt(1.0 - x * x), x); }
double floor(double x) {
    if (!(x > -9e18 && x < 9e18)) return x;
    double t = (double)(long long)x;
    return t > x ? t - 1.0 : t;
}
double ceil(double x) { return -floor(-x); }
float floorf(float x) { return (float)floor(x); }
float ceilf(float x) { return (float)ceil(x); }
double trunc(double x) { return (x > -9e18 && x < 9e18) ? (double)(long long)x : x; }
double round(double x) { return x < 0 ? -floor(-x + 0.5) : floor(x + 0.5); }
float roundf(float x) { return (float)round(x); }
double fmod(double x, double y) { return y == 0 ? 0.0 / 0.0 : x - trunc(x / y) * y; }
float fmodf(float x, float y) { return (float)fmod(x, y); }
double fmin(double a, double b) { return a < b ? a : b; }
double fmax(double a, double b) { return a > b ? a : b; }
float fminf(float a, float b) { return a < b ? a : b; }
float fmaxf(float a, float b) { return a > b ? a : b; }
double exp(double x) {
    /* e^x = 2^k * e^r, |r| <= ln2/2, with a series for e^r */
    if (x > 709) return 1.0 / 0.0;
    if (x < -745) return 0;
    int k = (int)floor(x / 0.69314718055994530942 + 0.5);
    double r = x - k * 0.69314718055994530942, term = 1, sum = 1;
    for (int i = 1; i < 20; ++i) { term *= r / i; sum += term; }
    for (; k > 0; --k) sum *= 2;
    for (; k < 0; ++k) sum *= 0.5;
    return sum;
}
double log(double x) {
    if (x <= 0) return x == 0 ? -1.0 / 0.0 : 0.0 / 0.0;
    int k = 0;
    while (x > 1.41421356) { x *= 0.5; ++k; }
    while (x < 0.70710678) { x *= 2; --k; }
    double y = (x - 1) / (x + 1), y2 = y * y, term = y, sum = 0;
    for (int i = 1; i < 40; i += 2) { sum += term / i; term *= y2; }
    return 2 * sum + k * 0.69314718055994530942;
}
double log10(double x) { return log(x) / 2.30258509299404568402; }
double pow(double x, double y) {
    if (y == 0) return 1;
    if (y == (double)(int)y && y > -64 && y < 64) {
        int n = (int)y, neg = n < 0;
        double r = 1;
        if (neg) n = -n;
        for (; n; n >>= 1, x *= x) if (n & 1) r *= x;
        return neg ? 1 / r : r;
    }
    if (x <= 0) return x == 0 ? 0 : 0.0 / 0.0;
    return exp(y * log(x));
}
float powf(float x, float y) { return (float)pow(x, y); }
float expf(float x) { return (float)exp(x); }
float logf(float x) { return (float)log(x); }

/* ---- time ---- */
/* microseconds since the system started */
unsigned long long uptime_us(void) {
    uint32_t us[2];
    if (__kcc_sys(KOS_SC_UPTIME, (uint32_t)us, 8, 0) < 0) return 0;
    return ((unsigned long long)us[1] << 32) | us[0];
}
unsigned uptime_ms(void) { return (unsigned)(uptime_us() / 1000u); }
/* as in the kernel's API: 32 bits, so they wrap (us after 71 minutes) */
uint32_t kos_uptime_us(void) { return (uint32_t)uptime_us(); }
uint32_t kos_uptime_ms(void) { return uptime_ms(); }
clock_t clock(void) { return (clock_t)uptime_ms(); }
time_t time(time_t* t) { time_t r = (time_t)(uptime_us() / 1000000u); if (t) *t = r; return r; }
/* no sleeping call in Ring 3 yet: give the processor away until the time is up */
void sleep_ms(unsigned ms) {
    unsigned long long end = uptime_us() + (unsigned long long)ms * 1000u;
    while (uptime_us() < end) __kcc_sys(KOS_SC_YIELD, 0, 0, 0);
}
unsigned sleep(unsigned s) { sleep_ms(s * 1000); return 0; }
int usleep(unsigned us) { sleep_ms((us + 999) / 1000); return 0; }

/* ---- console output (buffered; flushed at a newline, when full and at exit) ---- */
static char __kcc_obuf[KOS_SC_MAX_WRITE];
static int __kcc_olen;
static void __kcc_con_flush(void) {
    int at = 0;
    while (at < __kcc_olen) {
        int r = __kcc_sys_retry(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)(__kcc_obuf + at), __kcc_olen - at);
        if (r <= 0) break;
        at += r;
    }
    __kcc_olen = 0;
}
static void __kcc_con_put(int c) {
    __kcc_obuf[__kcc_olen++] = (char)c;
    if (__kcc_olen == KOS_SC_MAX_WRITE || c == '\n') __kcc_con_flush();
}

/* ---- FILE: the console, files read whole into memory, and files appended to ---- */
#define __KCC_CON_OUT 1
#define __KCC_CON_IN 2
#define __KCC_READ 3
#define __KCC_APPEND 4
typedef struct __kcc_file {
    int kind;
    char* buf;
    int len, pos;
    int eof, err;
    int handle;
} FILE;
FILE __kcc_stdin = {__KCC_CON_IN};
FILE __kcc_stdout = {__KCC_CON_OUT};
FILE __kcc_stderr = {__KCC_CON_OUT};
#define stdin (&__kcc_stdin)
#define stdout (&__kcc_stdout)
#define stderr (&__kcc_stderr)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

/* Reads a whole file into memory (malloc); returns its size or a negative error */
int kos_readall(const char* path, void** out) {
    int fd = __kcc_sys_retry(KOS_SC_FILE_OPEN, (uint32_t)path, KOS_SC_OPEN_READ, 0);
    char* buf = NULL;
    int len = 0, cap = 0;
    if (fd < 0) return fd;
    for (;;) {
        if (len + KOS_SC_IO_BYTES > cap) {
            int ncap = cap ? cap * 2 : 4096;
            char* nb = realloc(buf, ncap + 1);
            if (!nb) { free(buf); __kcc_sys(KOS_SC_FILE_CLOSE, fd, 0, 0); return KOS_SC_E_MEMORY; }
            buf = nb; cap = ncap;
        }
        int r = __kcc_sys_retry(KOS_SC_FILE_READ, fd, (uint32_t)(buf + len), KOS_SC_IO_BYTES);
        if (r < 0) { free(buf); __kcc_sys(KOS_SC_FILE_CLOSE, fd, 0, 0); return r; }
        if (r == 0) break;
        len += r;
    }
    __kcc_sys(KOS_SC_FILE_CLOSE, fd, 0, 0);
    if (!buf) buf = malloc(1);
    if (!buf) return KOS_SC_E_MEMORY;
    buf[len] = 0;
    *out = buf;
    return len;
}

/* As in the kernel's API: at most max bytes of the file into buf */
int kos_readfile(const void* path, void* buf, uint32_t max) {
    int fd = __kcc_sys_retry(KOS_SC_FILE_OPEN, (uint32_t)path, KOS_SC_OPEN_READ, 0);
    uint32_t len = 0;
    if (fd < 0) return fd;
    while (len < max) {
        uint32_t k = max - len > KOS_SC_IO_BYTES ? KOS_SC_IO_BYTES : max - len;
        int r = __kcc_sys_retry(KOS_SC_FILE_READ, fd, (uint32_t)((char*)buf + len), k);
        if (r < 0) { __kcc_sys(KOS_SC_FILE_CLOSE, fd, 0, 0); return r; }
        if (r == 0) break;
        len += r;
    }
    __kcc_sys(KOS_SC_FILE_CLOSE, fd, 0, 0);
    return (int)len;
}

FILE* fopen(const char* path, const char* mode) {
    FILE* f = calloc(1, sizeof(FILE));
    if (!f) return NULL;
    if (mode[0] == 'r') {
        void* data;
        int n = kos_readall(path, &data);
        if (n < 0) { free(f); return NULL; }
        f->kind = __KCC_READ; f->buf = data; f->len = n;
        return f;
    }
    if (mode[0] == 'a' || mode[0] == 'w') {
        /* Ring 3 can only add to the end of a file (it is created if missing) */
        int fd = __kcc_sys_retry(KOS_SC_FILE_OPEN, (uint32_t)path, KOS_SC_OPEN_APPEND, 0);
        if (fd < 0) { free(f); return NULL; }
        f->kind = __KCC_APPEND; f->handle = fd;
        return f;
    }
    free(f);
    return NULL;
}
int fflush(FILE* f) { if (!f || f->kind == __KCC_CON_OUT) __kcc_con_flush(); return 0; }
int fclose(FILE* f) {
    if (!f || f->kind == __KCC_CON_OUT || f->kind == __KCC_CON_IN) return 0;
    if (f->kind == __KCC_APPEND) __kcc_sys(KOS_SC_FILE_CLOSE, f->handle, 0, 0);
    free(f->buf);
    free(f);
    return 0;
}
size_t fwrite(const void* p, size_t size, size_t n, FILE* f) {
    const char* s = p;
    size_t total = size * n, done = 0;
    if (f->kind == __KCC_CON_OUT) { while (done < total) __kcc_con_put(s[done++]); return n; }
    if (f->kind != __KCC_APPEND) return 0;
    while (done < total) {
        size_t k = total - done > KOS_SC_IO_BYTES ? KOS_SC_IO_BYTES : total - done;
        int r = __kcc_sys_retry(KOS_SC_FILE_WRITE, f->handle, (uint32_t)(s + done), k);
        if (r <= 0) { f->err = 1; break; }
        done += r;
    }
    return size ? done / size : 0;
}
size_t fread(void* p, size_t size, size_t n, FILE* f) {
    size_t want = size * n, have;
    if (f->kind != __KCC_READ) return 0;
    have = f->len - f->pos;
    if (want > have) { want = have; f->eof = 1; }
    memcpy(p, f->buf + f->pos, want);
    f->pos += want;
    return size ? want / size : 0;
}
int fputc(int c, FILE* f) { char ch = (char)c; return fwrite(&ch, 1, 1, f) == 1 ? (unsigned char)c : EOF; }
int putc(int c, FILE* f) { return fputc(c, f); }
int putchar(int c) { __kcc_con_put(c); return (unsigned char)c; }
int fputs(const char* s, FILE* f) { size_t n = strlen(s); return fwrite(s, 1, n, f) == n ? 0 : EOF; }
int puts(const char* s) { while (*s) __kcc_con_put(*s++); __kcc_con_put('\n'); return 0; }
int fgetc(FILE* f) {
    if (f->kind == __KCC_CON_IN) {
        for (;;) {
            int r = __kcc_sys(KOS_SC_CONSOLE_READ, KOS_SC_STDIN, 0, 0);
            if (r >= 0) return r;
            if (r != KOS_SC_E_AGAIN) { f->eof = 1; return EOF; }
            __kcc_sys(KOS_SC_YIELD, 0, 0, 0);
        }
    }
    if (f->kind != __KCC_READ) return EOF;
    if (f->pos >= f->len) { f->eof = 1; return EOF; }
    return (unsigned char)f->buf[f->pos++];
}
int getc(FILE* f) { return fgetc(f); }
int getchar(void) { __kcc_con_flush(); return fgetc(stdin); }
char* fgets(char* s, int n, FILE* f) {
    int i = 0, c;
    if (n <= 0) return NULL;
    while (i < n - 1) {
        c = fgetc(f);
        if (c == EOF) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    if (i == 0) return NULL;
    s[i] = 0;
    return s;
}
int feof(FILE* f) { return f->eof; }
int ferror(FILE* f) { return f->err; }
int fseek(FILE* f, long off, int whence) {
    long p;
    if (f->kind != __KCC_READ) return -1;
    p = whence == SEEK_SET ? off : whence == SEEK_CUR ? f->pos + off : f->len + off;
    if (p < 0 || p > f->len) return -1;
    f->pos = p; f->eof = 0;
    return 0;
}
long ftell(FILE* f) { return f->kind == __KCC_READ ? f->pos : -1; }
void rewind(FILE* f) { fseek(f, 0, SEEK_SET); }

/* ---- printf ---- */
typedef struct { char* buf; size_t cap, len; FILE* f; } __kcc_out;
static void __kcc_emit(__kcc_out* o, int c) {
    if (o->f) fputc(c, o->f);
    else if (o->len + 1 < o->cap) o->buf[o->len] = (char)c;
    ++o->len;
}
static void __kcc_pad(__kcc_out* o, int c, int n) { while (n-- > 0) __kcc_emit(o, c); }
static void __kcc_field(__kcc_out* o, const char* s, int n, int width, int left, int zero, int signlen) {
    int pad = width - n;
    if (!left && !zero) __kcc_pad(o, ' ', pad);
    for (int i = 0; i < signlen; ++i) __kcc_emit(o, s[i]);
    if (!left && zero) __kcc_pad(o, '0', pad);
    for (int i = signlen; i < n; ++i) __kcc_emit(o, s[i]);
    if (left) __kcc_pad(o, ' ', pad);
}
/* digits of v in base, backwards into the end of b; returns the count */
static int __kcc_digits(char* end, unsigned long long v, int base, int upper) {
    const char* d = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    if (base == 10 && !(v >> 32)) {
        uint32_t w = (uint32_t)v;
        do { *--end = d[w % 10]; w /= 10; ++n; } while (w);
        return n;
    }
    do { *--end = d[(int)(v % (unsigned)base)]; v /= (unsigned)base; ++n; } while (v);
    return n;
}
/* %f %e %g: prec digits; the value is split into integer and fraction parts
   that fit a long long (|v| < 9e18), larger values use the exponent form */
static int __kcc_ftoa(char* b, double v, int prec, int conv, int alt) {
    int n = 0, e = 0;
    if (v != v) { strcpy(b, "nan"); return 3; }
    if (v < 0) { b[n++] = '-'; v = -v; }
    if (v - v != 0) { strcpy(b + n, "inf"); return n + 3; }
    if (prec > 17) prec = 17;
    if (conv == 'g' || conv == 'G') {
        if (prec == 0) prec = 1;
        double t = v;
        if (t != 0) { while (t >= 10) { t /= 10; ++e; } while (t < 1) { t *= 10; --e; } }
        if (e < -4 || e >= prec) { conv = conv == 'g' ? 'e' : 'E'; prec -= 1; }
        else { conv = 'f'; prec = prec - 1 - e; }
        if (!alt) alt = -1;                       /* strip trailing zeros */
    }
    if (conv == 'e' || conv == 'E' || v >= 9e18) {
        e = 0;
        if (v != 0) { while (v >= 10) { v /= 10; ++e; } while (v < 1) { v *= 10; --e; } }
        double scale = 1;
        for (int i = 0; i < prec; ++i) scale *= 10;
        unsigned long long m = (unsigned long long)(v * scale + 0.5);
        unsigned long long lim = (unsigned long long)(scale * 10);
        if (m >= lim) { m /= 10; ++e; }
        char tmp[40]; int k = __kcc_digits(tmp + 40, m, 10, 0);
        char* d = tmp + 40 - k;
        b[n++] = d[0];
        if (prec > 0 || alt > 0) b[n++] = '.';
        for (int i = 1; i < k; ++i) b[n++] = d[i];
        if (alt < 0) { while (b[n - 1] == '0') --n; if (b[n - 1] == '.') --n; }
        b[n++] = conv == 'E' || conv == 'G' ? 'E' : 'e';
        b[n++] = e < 0 ? '-' : '+';
        if (e < 0) e = -e;
        if (e >= 100) b[n++] = (char)('0' + e / 100);
        b[n++] = (char)('0' + e / 10 % 10);
        b[n++] = (char)('0' + e % 10);
        return n;
    }
    double scale = 1;
    for (int i = 0; i < prec; ++i) scale *= 10;
    unsigned long long ip = (unsigned long long)v;
    double x = (v - (double)ip) * scale;
    unsigned long long fp = (unsigned long long)x;
    double rest = x - (double)fp;           /* round to nearest, ties to even */
    if (rest > 0.5 || (rest == 0.5 && ((prec ? fp : ip) & 1))) ++fp;
    if ((double)fp >= scale) { ++ip; fp -= (unsigned long long)scale; }
    char tmp[24]; int k = __kcc_digits(tmp + 24, ip, 10, 0);
    for (int i = 0; i < k; ++i) b[n++] = tmp[24 - k + i];
    if (prec > 0 || alt > 0) {
        b[n++] = '.';
        k = __kcc_digits(tmp + 24, fp, 10, 0);
        for (int i = k; i < prec; ++i) b[n++] = '0';
        for (int i = 0; i < k; ++i) b[n++] = tmp[24 - k + i];
        if (alt < 0) { while (b[n - 1] == '0') --n; if (b[n - 1] == '.') --n; }
    }
    return n;
}
static int __kcc_format(__kcc_out* o, const char* f, va_list ap) {
    char buf[64];
    for (; *f; ++f) {
        if (*f != '%') { __kcc_emit(o, *f); continue; }
        ++f;
        int left = 0, plus = 0, space = 0, zero = 0, alt = 0, width = 0, prec = -1, lng = 0;
        for (;; ++f) {
            if (*f == '-') left = 1;
            else if (*f == '+') plus = 1;
            else if (*f == ' ') space = 1;
            else if (*f == '0') zero = 1;
            else if (*f == '#') alt = 1;
            else break;
        }
        if (*f == '*') { width = va_arg(ap, int); if (width < 0) { left = 1; width = -width; } ++f; }
        else while (isdigit(*f)) width = width * 10 + (*f++ - '0');
        if (*f == '.') {
            ++f; prec = 0;
            if (*f == '*') { prec = va_arg(ap, int); ++f; }
            else while (isdigit(*f)) prec = prec * 10 + (*f++ - '0');
        }
        for (;; ++f) {
            if (*f == 'l') ++lng;
            else if (*f == 'h' || *f == 'z' || *f == 't' || *f == 'L') ;
            else if (*f == 'j') lng = 2;
            else break;
        }
        if (left) zero = 0;
        int c = *f, n = 0, signlen = 0;
        if (!c) break;
        if (c == 'd' || c == 'i') {
            long long v = lng >= 2 ? va_arg(ap, long long) : (long long)va_arg(ap, int);
            unsigned long long u = v < 0 ? 0ull - (unsigned long long)v : (unsigned long long)v;
            char* end = buf + sizeof(buf);
            int k = __kcc_digits(end, u, 10, 0);
            if (prec >= 0) { zero = 0; while (k < prec) { *(end - ++k) = '0'; } if (!prec && !v) k = 0; }
            if (v < 0 || plus || space) { *(end - ++k) = v < 0 ? '-' : plus ? '+' : ' '; signlen = 1; }
            __kcc_field(o, end - k, k, width, left, zero, signlen);
        } else if (c == 'u' || c == 'x' || c == 'X' || c == 'o' || c == 'p') {
            unsigned long long v;
            int base = c == 'o' ? 8 : c == 'u' ? 10 : 16;
            if (c == 'p') { v = (uint32_t)va_arg(ap, void*); alt = 1; }
            else v = lng >= 2 ? va_arg(ap, unsigned long long) : (unsigned long long)va_arg(ap, unsigned);
            char* end = buf + sizeof(buf);
            int k = __kcc_digits(end, v, base, c == 'X');
            if (prec >= 0) { zero = 0; while (k < prec) { *(end - ++k) = '0'; } if (!prec && !v) k = 0; }
            if (alt && base == 16 && (v || c == 'p')) { *(end - ++k) = c == 'X' ? 'X' : 'x'; *(end - ++k) = '0'; signlen = 2; }
            else if (alt && base == 8 && *(end - k) != '0') *(end - ++k) = '0';
            __kcc_field(o, end - k, k, width, left, zero, signlen);
        } else if (c == 'f' || c == 'F' || c == 'e' || c == 'E' || c == 'g' || c == 'G') {
            double v = va_arg(ap, double);
            n = __kcc_ftoa(buf + 1, v, prec < 0 ? 6 : prec, c == 'F' ? 'f' : c, alt);
            char* s = buf + 1;
            if (s[0] == '-') signlen = 1;
            else if (plus || space) { *--s = plus ? '+' : ' '; ++n; signlen = 1; }
            if (s[signlen] == 'n' || s[signlen] == 'i') zero = 0;
            __kcc_field(o, s, n, width, left, zero, signlen);
        } else if (c == 'c') {
            buf[0] = (char)va_arg(ap, int);
            __kcc_field(o, buf, 1, width, left, 0, 0);
        } else if (c == 's') {
            const char* s = va_arg(ap, const char*);
            if (!s) s = "(null)";
            n = 0;
            while (s[n] && (prec < 0 || n < prec)) ++n;
            __kcc_field(o, s, n, width, left, 0, 0);
        } else if (c == 'n') {
            *va_arg(ap, int*) = (int)o->len;
        } else __kcc_emit(o, c);
    }
    return (int)o->len;
}
int vsnprintf(char* b, size_t n, const char* f, va_list ap) {
    __kcc_out o; o.buf = b; o.cap = n; o.len = 0; o.f = NULL;
    __kcc_format(&o, f, ap);
    if (n) b[o.len < n ? o.len : n - 1] = 0;
    return (int)o.len;
}
int snprintf(char* b, size_t n, const char* f, ...) { va_list ap; va_start(ap, f); int r = vsnprintf(b, n, f, ap); va_end(ap); return r; }
int vsprintf(char* b, const char* f, va_list ap) { return vsnprintf(b, 0x7FFFFFFF, f, ap); }
int sprintf(char* b, const char* f, ...) { va_list ap; va_start(ap, f); int r = vsnprintf(b, 0x7FFFFFFF, f, ap); va_end(ap); return r; }
int vfprintf(FILE* fp, const char* f, va_list ap) {
    __kcc_out o; o.buf = NULL; o.cap = 0; o.len = 0; o.f = fp;
    return __kcc_format(&o, f, ap);
}
int fprintf(FILE* fp, const char* f, ...) { va_list ap; va_start(ap, f); int r = vfprintf(fp, f, ap); va_end(ap); return r; }
int vprintf(const char* f, va_list ap) { return vfprintf(stdout, f, ap); }
int printf(const char* f, ...) { va_list ap; va_start(ap, f); int r = vfprintf(stdout, f, ap); va_end(ap); return r; }
int kos_printf(const char* f, ...) { va_list ap; va_start(ap, f); int r = vfprintf(stdout, f, ap); va_end(ap); return r; }

/* ---- leaving ---- */
static void (*__kcc_atexit[8])(void);
static int __kcc_natexit;
int atexit(void (*fn)(void)) { if (__kcc_natexit == 8) return -1; __kcc_atexit[__kcc_natexit++] = fn; return 0; }
void exit(int code) {
    while (__kcc_natexit) __kcc_atexit[--__kcc_natexit]();
    __kcc_con_flush();
    __builtin_exit(code);
}
void _exit(int code) { __kcc_con_flush(); __builtin_exit(code); }
void abort(void) { __kcc_con_flush(); __builtin_exit(134); }
void __kcc_assert_fail(const char* e, const char* file, int line) {
    printf("%s:%d: assertion failed: %s\n", file, line, e);
    exit(134);
}

/* ---- the program's arguments and directory ---- */
static int __kcc_argc;
static char** __kcc_argv;
static kos_user_process_info_t __kcc_proc;
int kos_argc(void) { return __kcc_argc; }
const char* kos_argv(int i) { return i >= 0 && i < __kcc_argc ? __kcc_argv[i] : NULL; }
const char* kos_cwd(void) { return __kcc_proc.cwd; }
uint32_t kos_uid(void) { return __kcc_proc.uid; }

/* ---- windows: <kos/gfx.h> through the Ring 3 calls (320x240 at most) ---- */
int32_t kos_gfx_open(const kos_gfx_window_desc_t* desc, kos_gfx_window_t* out) {
    int32_t h = __kcc_sys_retry(KOS_SC_GFX_OPEN, (uint32_t)desc, sizeof(*desc), 0);
    if (h < 0) return h;
    *out = (kos_gfx_window_t)h;
    return KOS_GFX_OK;
}
int32_t kos_gfx_present(kos_gfx_window_t window, const kos_gfx_surface_t* surface) {
    /* busy while the window opens or the last frame is copied: wait for it */
    return __kcc_sys_retry(KOS_SC_GFX_PRESENT, window, (uint32_t)surface, sizeof(*surface));
}
int32_t kos_gfx_next_event(kos_gfx_window_t window, kos_gfx_event_t* out, uint32_t timeout_ms) {
    unsigned long long end = 0;
    for (;;) {
        int32_t r = __kcc_sys(KOS_SC_GFX_EVENT, window, (uint32_t)out, sizeof(*out));
        if (r != 0) return r > 0 ? 1 : r;         /* 1: an event */
        if (!timeout_ms) return 0;
        if (!end) end = uptime_us() + (unsigned long long)timeout_ms * 1000u;
        else if (timeout_ms != 0xFFFFFFFFu && uptime_us() >= end) return 0;
        __kcc_sys(KOS_SC_YIELD, 0, 0, 0);
    }
}
int32_t kos_gfx_close(kos_gfx_window_t window) { return __kcc_sys(KOS_SC_GFX_CLOSE, window, 0, 0); }

/* ---- sound: <kos/audio.h> through the Ring 3 calls (S16LE stereo at 48 kHz) ---- */
int32_t kos_audio_device_count(void) { return (__kcc_sys(KOS_SC_MEDIA_FEATURES, 0, 0, 0) & 2) ? 1 : 0; }
int32_t kos_audio_open(const kos_audio_stream_desc_t* desc, kos_audio_stream_t* out) {
    int32_t h = __kcc_sys_retry(KOS_SC_AUDIO_OPEN, (uint32_t)desc, sizeof(*desc), 0);
    if (h < 0) return h;
    *out = (kos_audio_stream_t)h;
    return KOS_AUDIO_OK;
}
int32_t kos_audio_status(kos_audio_stream_t stream, kos_audio_status_t* out) {
    out->struct_size = sizeof(*out);
    return __kcc_sys_retry(KOS_SC_AUDIO_STATUS, stream, (uint32_t)out, sizeof(*out));
}
int32_t kos_audio_stream_info(kos_audio_stream_t stream, kos_audio_stream_info_t* out) {
    (void)stream;
    memset(out, 0, sizeof(*out));
    out->struct_size = sizeof(*out);
    out->format.sample_format = KOS_AUDIO_FORMAT_S16LE;
    out->format.channels = 2;
    out->format.rate = 48000;
    out->buffer_frames = 8192;
    out->period_frames = 1024;
    out->start_frames = 1024;
    return KOS_AUDIO_OK;
}
/* Writes what fits now; with a timeout, waits for room for the rest */
int32_t kos_audio_write(kos_audio_stream_t stream, const void* data, uint32_t frames, uint32_t timeout_ms) {
    const char* p = data;
    uint32_t done = 0;
    unsigned long long end = 0;
    while (done < frames) {
        uint32_t k = frames - done > 1024 ? 1024 : frames - done;
        int32_t r = __kcc_sys(KOS_SC_AUDIO_WRITE, stream, (uint32_t)(p + done * 4), k);
        if (r < 0 && r != KOS_SC_E_AGAIN) return done ? (int32_t)done : r;
        if (r > 0) { done += r; continue; }
        if (!timeout_ms) break;
        if (!end) end = uptime_us() + (unsigned long long)timeout_ms * 1000u;
        else if (timeout_ms != 0xFFFFFFFFu && uptime_us() >= end) break;
        __kcc_sys(KOS_SC_YIELD, 0, 0, 0);
    }
    return (int32_t)done;
}
int32_t kos_audio_stop(kos_audio_stream_t stream) { (void)stream; return KOS_AUDIO_OK; }
int32_t kos_audio_close(kos_audio_stream_t stream) { return __kcc_sys(KOS_SC_AUDIO_CLOSE, stream, 0, 0); }

/* ---- start: arguments, then main, then exit with its result ---- */
int main(int argc, char** argv);
void __kcc_start(int argc, char** argv) {
    __kcc_argc = argc;
    __kcc_argv = argv;
    __kcc_sys(KOS_SC_PROCESS_INFO, (uint32_t)&__kcc_proc, sizeof(__kcc_proc), 0);
    exit(main(argc, argv));
}
