// C++ LibC class implementation and C ABI wrappers
#include <lib/string.hpp>
#include <common/hot.hpp>
#include <lib/libc/string.h>


using namespace kos::lib;

namespace {
constexpr uint32_t kRepMovslThresholdWords = 8;
constexpr uint32_t kRepMovsbThresholdBytes = 64;

int g_hasErms = -1;

inline bool cpuid_supported() {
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
    return true;
#else
    return false;
#endif
}

inline void cpuid_regs(uint32_t leaf, uint32_t subleaf, uint32_t regs[4]) {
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

inline bool has_erms() {
    if (g_hasErms >= 0) {
        return g_hasErms != 0;
    }
    g_hasErms = 0;
    if (!cpuid_supported()) {
        return false;
    }

    uint32_t regs[4];
    cpuid_regs(0, 0, regs);
    if (regs[0] < 7u) {
        return false;
    }

    cpuid_regs(7, 0, regs);
    g_hasErms = (regs[1] & (1u << 9)) ? 1 : 0;
    return g_hasErms != 0;
}

inline void copy_bytes_forward(void* dest, const void* src, uint32_t count) {
    uint8_t* d = (uint8_t*)dest;
    const uint8_t* s = (const uint8_t*)src;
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

inline void copy_bytes_backward(void* dest_end, const void* src_end, uint32_t count) {
    uint8_t* d = (uint8_t*)dest_end;
    const uint8_t* s = (const uint8_t*)src_end;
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

inline void copy_bytes_rep_movsb(void* dest, const void* src, uint32_t count) {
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

inline void copy_bytes_backward_rep_movsb(void* dest_end, const void* src_end, uint32_t count) {
    if (!count) {
        return;
    }
    uint8_t* d = (uint8_t*)dest_end - 1;
    const uint8_t* s = (const uint8_t*)src_end - 1;
    asm volatile(
        "std\n\t"
        "rep movsb\n\t"
        "cld"
        : "+D"(d), "+S"(s), "+c"(count)
        :
        : "memory");
}

inline void copy_words32(void* dest, const void* src, uint32_t words) {
    if (!words) {
        return;
    }
    if (words < kRepMovslThresholdWords) {
        uint32_t* d = (uint32_t*)dest;
        const uint32_t* s = (const uint32_t*)src;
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

inline void copy_words32_backward(void* dest, const void* src, uint32_t words) {
    uint32_t* d = (uint32_t*)dest;
    const uint32_t* s = (const uint32_t*)src;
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

inline void fill_words32(void* dest, uint32_t value, uint32_t words) {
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
}

int32_t String::strcmp(const char* a, const char* b) {
    while (*a && (*a == *b)) {
        a++;
        b++;
    }
    return (int32_t)((unsigned char)*a) - (int32_t)((unsigned char)*b);
}



char* String::strcat(char* dest, const char* src) {
    char* d = dest;
    while (*d) ++d; // move to end of dest
    while (*src) *d++ = *src++;
    *d = '\0';
    return dest;
}

char* String::strncat(char* dest, const char* src, uint32_t n) {
    char* d = dest;
    while (*d) ++d; // move to end
    uint32_t i = 0;
    for (; i < n && src[i] != '\0'; ++i) {
        d[i] = src[i];
    }
    d[i] = '\0';
    return dest;
}

char* String::strstr(const char* haystack, const char* needle) {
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
    return 0;
}
int32_t String::strcmp(const uint8_t* a, const uint8_t* b){
    while(*a && (*a == *b)){
        a++;
        b++;
    }
    return (int32_t)(uint8_t)(*a) - (int32_t)(uint8_t)(*b);
}

int32_t String::strcmp(int8_t* a, const int8_t* b, uint32_t len){
    for (uint32_t i= 0; i< len; i++){
        uint8_t ca = (uint8_t)a[i];
        uint8_t cb = (uint8_t)b[i];
        if(ca != cb || ca== 0 || cb == 0){
            return ca-cb;
        }
    }
    return 0;
}

int32_t String::strcmp(const int8_t* a, const int8_t* b, uint32_t len){
    for (uint32_t i= 0; i< len; i++){
        uint8_t ca = (uint8_t)a[i];
        uint8_t cb = (uint8_t)b[i];
        if(ca != cb || ca== 0 || cb == 0){
            return ca-cb;
        }
    }
    return 0;
}

uint32_t String::strlen(const int8_t* s){
    uint32_t len = 0;
    while(*s++){
        len++;
    }
    return len;
}

KOS_IN_ONE_PAGE(1024)
void* String::memmove(void* dest, const void* src, uint32_t n) {
    uint8_t* d = (uint8_t*)dest;
    const uint8_t* s = (const uint8_t*)src;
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
        while (n && (reinterpret_cast<uintptr_t>(d) & 3u)) {
            *d++ = *s++;
            --n;
        }

        uint32_t words = n >> 2;
        copy_words32(d, s, words);

        d += words << 2;
        s += words << 2;
        for (uint32_t i = (n & 3u); i != 0; --i) {
            *d++ = *s++;
        }
    } else {
        uint8_t* dend = d + n;
        const uint8_t* send = s + n;

        while (n && (reinterpret_cast<uintptr_t>(dend) & 3u)) {
            --dend;
            --send;
            *dend = *send;
            --n;
        }

        uint32_t words = n >> 2;
        dend -= words << 2;
        send -= words << 2;
        copy_words32_backward(dend, send, words);

        for (uint32_t i = (n & 3u); i != 0; --i) {
            --dend;
            --send;
            *dend = *send;
        }
    }
    return dest;
}

void* String::memchr(const void* s, int c, uint32_t n) {
    const uint8_t* p = (const uint8_t*)s;
    uint8_t target = (uint8_t)(c & 0xFF);
    for (uint32_t i = 0; i < n; ++i) {
        if (p[i] == target) {
            return (void*)(p + i);
        }
    }
    return 0;
}

int32_t String::memcmp(const void* a, const void* b, uint32_t n) {
    const uint8_t* pa = (const uint8_t*)a;
    const uint8_t* pb = (const uint8_t*)b;
    for (uint32_t i = 0; i < n; ++i) {
        if (pa[i] != pb[i]) {
            return (int32_t)pa[i] - (int32_t)pb[i];
        }
    }
    return 0;
}

KOS_IN_ONE_PAGE(256)
void* String::memset(void* s, int c, uint32_t n) {
    uint8_t* p = (uint8_t*)s;
    uint8_t v = (uint8_t)(c & 0xFF);

    while (n && (reinterpret_cast<uintptr_t>(p) & 3u)) {
        *p++ = v;
        --n;
    }

    uint32_t words = n >> 2;
    fill_words32(p, (uint32_t)v * 0x01010101u, words);

    p += words << 2;
    for (uint32_t i = (n & 3u); i != 0; --i) {
        *p++ = v;
    }
    return s;
}



int8_t* String::strncpy(int8_t* dest, const int8_t* src, uint32_t n) {
    uint32_t i = 0;
    for (; i < n - 1 && src[i]; ++i) {
        dest[i] = src[i];
    }
    dest[i] = '\0';
    return dest;
}