// C-only implementations of minimal string/memory functions for applications.
#include <lib/libc/stdint.h>
#include <lib/libc/string.h>

static const size_t kRepMovslThresholdWords = 8;
static const size_t kRepMovsbThresholdBytes = 64;

static int g_hasErms = -1;

static inline int cpuid_supported(void) {
#if defined(__GNUC__) && defined(__i386__)
    uint32_t before;
    uint32_t after;
    asm volatile(
        "pushfl\n\t"
        "pushfl\n\t"
        "popl %0\n\t"
        "movl %0, %1\n\t"
        "xorl $0x200000, %0\n\t"
        "pushl %0\n\t"
        "popfl\n\t"
        "pushfl\n\t"
        "popl %0\n\t"
        "popfl"
        : "=&r"(after), "=&r"(before)
        :
        : "cc", "memory");
    return ((before ^ after) & 0x200000u) != 0;
#elif defined(__GNUC__) && defined(__x86_64__)
    return 1;
#else
    return 0;
#endif
}

static inline void cpuid_regs(uint32_t leaf, uint32_t subleaf, uint32_t regs[4]) {
#if defined(__GNUC__) && (defined(__i386__) || defined(__x86_64__))
    asm volatile(
        "cpuid"
        : "=a"(regs[0]), "=b"(regs[1]), "=c"(regs[2]), "=d"(regs[3])
        : "a"(leaf), "c"(subleaf)
        : "memory");
#else
    (void)leaf;
    (void)subleaf;
    regs[0] = regs[1] = regs[2] = regs[3] = 0;
#endif
}

static inline int has_erms(void) {
    if (g_hasErms >= 0) {
        return g_hasErms;
    }
    g_hasErms = 0;
    if (!cpuid_supported()) {
        return 0;
    }

    uint32_t regs[4];
    cpuid_regs(0, 0, regs);
    if (regs[0] < 7u) {
        return 0;
    }

    cpuid_regs(7, 0, regs);
    g_hasErms = (regs[1] & (1u << 9)) ? 1 : 0;
    return g_hasErms;
}

static inline void copy_bytes_forward(void* dest, const void* src, size_t count) {
    unsigned char* d = (unsigned char*)dest;
    const unsigned char* s = (const unsigned char*)src;
    while (count >= 16) {
        d[0] = s[0];
        d[1] = s[1];
        d[2] = s[2];
        d[3] = s[3];
        d[4] = s[4];
        d[5] = s[5];
        d[6] = s[6];
        d[7] = s[7];
        d[8] = s[8];
        d[9] = s[9];
        d[10] = s[10];
        d[11] = s[11];
        d[12] = s[12];
        d[13] = s[13];
        d[14] = s[14];
        d[15] = s[15];
        d += 16;
        s += 16;
        count -= 16;
    }
    while (count--) {
        *d++ = *s++;
    }
}

static inline void copy_bytes_backward(void* dest_end, const void* src_end, size_t count) {
    unsigned char* d = (unsigned char*)dest_end;
    const unsigned char* s = (const unsigned char*)src_end;
    while (count >= 16) {
        d -= 16;
        s -= 16;
        d[15] = s[15];
        d[14] = s[14];
        d[13] = s[13];
        d[12] = s[12];
        d[11] = s[11];
        d[10] = s[10];
        d[9] = s[9];
        d[8] = s[8];
        d[7] = s[7];
        d[6] = s[6];
        d[5] = s[5];
        d[4] = s[4];
        d[3] = s[3];
        d[2] = s[2];
        d[1] = s[1];
        d[0] = s[0];
        count -= 16;
    }
    while (count--) {
        --d;
        --s;
        *d = *s;
    }
}

static inline void copy_bytes_rep_movsb(void* dest, const void* src, size_t count) {
    if (!count) {
        return;
    }
    asm volatile(
        "cld\n\t"
        "rep movsb"
        : "+D"(dest), "+S"(src), "+c"(count)
        :
        : "memory");
}

static inline void copy_bytes_backward_rep_movsb(void* dest_end, const void* src_end, size_t count) {
    if (!count) {
        return;
    }
    unsigned char* d = (unsigned char*)dest_end - 1;
    const unsigned char* s = (const unsigned char*)src_end - 1;
    asm volatile(
        "std\n\t"
        "rep movsb\n\t"
        "cld"
        : "+D"(d), "+S"(s), "+c"(count)
        :
        : "memory");
}

static inline void copy_words32(void* dest, const void* src, size_t words) {
    if (!words) {
        return;
    }
    if (words < kRepMovslThresholdWords) {
        unsigned int* d = (unsigned int*)dest;
        const unsigned int* s = (const unsigned int*)src;
        while (words >= 4) {
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
            d[3] = s[3];
            d += 4;
            s += 4;
            words -= 4;
        }
        while (words--) {
            *d++ = *s++;
        }
        return;
    }
    asm volatile(
        "cld\n\t"
        "rep movsl"
        : "+D"(dest), "+S"(src), "+c"(words)
        :
        : "memory");
}

static inline void copy_words32_backward(void* dest, const void* src, size_t words) {
    unsigned int* d = (unsigned int*)dest;
    const unsigned int* s = (const unsigned int*)src;
    while (words >= 4) {
        d[words - 1] = s[words - 1];
        d[words - 2] = s[words - 2];
        d[words - 3] = s[words - 3];
        d[words - 4] = s[words - 4];
        words -= 4;
    }
    while (words) {
        --words;
        d[words] = s[words];
    }
}

static inline void fill_words32(void* dest, unsigned int value, size_t words) {
    if (!words) {
        return;
    }
    asm volatile(
        "cld\n\t"
        "rep stosl"
        : "+D"(dest), "+c"(words)
        : "a"(value)
        : "memory");
}

void* memcpy(void* dest, const void* src, size_t n) {
    unsigned char* d = (unsigned char*)dest;
    const unsigned char* s = (const unsigned char*)src;

    if (n >= kRepMovsbThresholdBytes && has_erms()) {
        copy_bytes_rep_movsb(d, s, n);
        return dest;
    }

    if (n < 16) {
        copy_bytes_forward(d, s, n);
        return dest;
    }

    while (n && ((uintptr_t)d & 3u)) {
        *d++ = *s++;
        --n;
    }

    size_t words = n >> 2;
    copy_words32(d, s, words);

    d += words << 2;
    s += words << 2;
    for (size_t i = (n & 3u); i != 0; --i) {
        *d++ = *s++;
    }
    return dest;
}

void* memmove(void* dest, const void* src, size_t n) {
    unsigned char* d = (unsigned char*)dest;
    const unsigned char* s = (const unsigned char*)src;
    if (d == s || n == 0) {
        return dest;
    }
    if (n >= kRepMovsbThresholdBytes && has_erms()) {
        if (d < s || d >= (s + n)) {
            copy_bytes_rep_movsb(d, s, n);
        } else {
            copy_bytes_backward_rep_movsb(d + n, s + n, n);
        }
        return dest;
    }
    if (n < 16) {
        if (d < s) {
            copy_bytes_forward(d, s, n);
        } else {
            copy_bytes_backward(d + n, s + n, n);
        }
        return dest;
    }
    if (d < s) {
        while (n && ((uintptr_t)d & 3u)) {
            *d++ = *s++;
            --n;
        }

        size_t words = n >> 2;
        copy_words32(d, s, words);

        d += words << 2;
        s += words << 2;
        for (size_t i = (n & 3u); i != 0; --i) {
            *d++ = *s++;
        }
    } else {
        unsigned char* dend = d + n;
        const unsigned char* send = s + n;

        while (n && ((uintptr_t)dend & 3u)) {
            --dend;
            --send;
            *dend = *send;
            --n;
        }

        size_t words = n >> 2;
        dend -= words << 2;
        send -= words << 2;
        copy_words32_backward(dend, send, words);

        for (size_t i = (n & 3u); i != 0; --i) {
            --dend;
            --send;
            *dend = *send;
        }
    }
    return dest;
}

void* memchr(const void* s, int c, size_t n) {
    const unsigned char* p = (const unsigned char*)s;
    unsigned char target = (unsigned char)(c & 0xFF);
    for (size_t i = 0; i < n; ++i) {
        if (p[i] == target) {
            return (void*)(p + i);
        }
    }
    return 0; // NULL
}

int memcmp(const void* s1, const void* s2, size_t n) {
    const unsigned char* a = (const unsigned char*)s1;
    const unsigned char* b = (const unsigned char*)s2;
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i]) {
            return (int)a[i] - (int)b[i];
        }
    }
    return 0;
}

void* memset(void* s, int c, size_t n) {
    unsigned char* p = (unsigned char*)s;
    unsigned char v = (unsigned char)(c & 0xFF);

    while (n && ((uintptr_t)p & 3u)) {
        *p++ = v;
        --n;
    }

    size_t words = n >> 2;
    fill_words32(p, (unsigned int)v * 0x01010101u, words);

    p += words << 2;
    for (size_t i = (n & 3u); i != 0; --i) {
        *p++ = v;
    }
    return s;
}

int strcmp(const char* a, const char* b) {
    const unsigned char* pa = (const unsigned char*)a;
    const unsigned char* pb = (const unsigned char*)b;
    while (*pa && (*pa == *pb)) {
        ++pa; ++pb;
    }
    return (int)(*pa) - (int)(*pb);
}

int strncmp(const char* a, const char* b, size_t len) {
    const unsigned char* pa = (const unsigned char*)a;
    const unsigned char* pb = (const unsigned char*)b;
    for (size_t i = 0; i < len; ++i) {
        unsigned char ca = pa[i];
        unsigned char cb = pb[i];
        if (ca != cb || ca == 0 || cb == 0) {
            return (int)ca - (int)cb;
        }
    }
    return 0;
}

size_t strlen(const char* s) {
    size_t len = 0;
    while (*s++) { ++len; }
    return len;
}

char* strstr(const char* haystack, const char* needle) {
    // Per C standard: if needle is empty, return haystack
    if (!needle || *needle == '\0') {
        return (char*)haystack;
    }
    const char* h = haystack;
    const char* n = needle;
    for (; *h; ++h) {
        if (*h == *n) {
            const char* h2 = h;
            const char* n2 = n;
            while (*n2 && (*h2 == *n2)) { ++h2; ++n2; }
            if (*n2 == '\0') {
                return (char*)h;
            }
        }
    }
    return 0; // NULL when no match
}

char* strncat(char* dest, const char* src, size_t n) {
    // Append at most n characters from src to the end of dest
    // Behavior mirrors POSIX/ISO C: always NUL-terminate result
    char* d = dest;
    while (*d) ++d; // move to end of dest
    size_t i = 0;
    for (; i < n && src[i] != '\0'; ++i) {
        d[i] = src[i];
    }
    d[i] = '\0';
    return dest;
}
