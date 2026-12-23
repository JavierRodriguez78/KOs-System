#ifndef KOS_PROCESS_CONTROL_H
#define KOS_PROCESS_CONTROL_H
#include <kos/user_syscall.h>
#define KOS_CONTROL_PID_BIT 0x80000000u

// Legacy unprefixed 1..8 hex digits are TIDs (or full hex PIDs).
// Public decimal PIDs from ps are exactly 10 digits, by construction.
// 0x explicitly selects hexadecimal. Reject signs, overflow and suffixes.
static inline uint32_t kos_control_parse_pid(const char* text) {
    if (!text || !*text) return 0;
    unsigned n = 0;
    while (n < 11 && text[n]) ++n;
    if (n > 10 || text[n]) return 0;
    unsigned base = 16, start = 0;
    if (n >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) start = 2;
    else if (n == 10) base = 10;
    if (n == start || (base == 16 && n-start > 8)) return 0;
    uint32_t value = 0;
    for (unsigned i = start; i < n; ++i) {
        unsigned digit;
        const char ch = text[i];
        if (ch >= '0' && ch <= '9') digit = (unsigned)(ch-'0');
        else if (base == 16 && ch >= 'a' && ch <= 'f') digit = (unsigned)(ch-'a'+10);
        else if (base == 16 && ch >= 'A' && ch <= 'F') digit = (unsigned)(ch-'A'+10);
        else return 0;
        if (digit >= base || value > (0xffffffffu-digit)/base) return 0;
        value = value*base+digit;
    }
    if (base == 10 && !(value & KOS_CONTROL_PID_BIT)) return 0;
    if (!(value & ~KOS_CONTROL_PID_BIT)) return 0;
    return value | KOS_CONTROL_PID_BIT;
}
#endif
