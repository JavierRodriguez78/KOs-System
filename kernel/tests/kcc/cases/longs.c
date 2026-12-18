#include "kt.h"
static long long fact(int n) { return n <= 1 ? 1 : n * fact(n - 1); }
static unsigned long long rotl(unsigned long long v, int k) { return (v << k) | (v >> (64 - k)); }
static long long gl = -5;
int main(void) {
    long long a = 1234567890123LL, b = -987654321LL;
    unsigned long long u = 0xFEDCBA9876543210ull;
    KT("add", kt_ll(a + b));
    KT("sub", kt_ll(a - b));
    KT("mul", kt_ll(a * 37));
    KT("mul2", kt_ll(b * b));
    KT("div", kt_ll(a / b));
    KT("mod", kt_ll(a % b));
    KT("div neg", kt_ll(-a / 7));
    KT("mod neg", kt_ll(-a % 7));
    KT("udiv", kt_ull(u / 12345));
    KT("umod", kt_ull(u % 12345));
    KT("udiv big", kt_ull(u / 0x100000001ull));
    KT("udiv self", kt_ull(u / u));
    KT("shl", kt_ll(a << 7));
    KT("shl 40", kt_ll(a << 40));
    KT("shr", kt_ll(b >> 3));
    KT("shr 40", kt_ll(b >> 40));
    KT("ushr", kt_ull(u >> 36));
    KT("ushr 4", kt_ull(u >> 4));
    KT("and", kt_ull(u & 0xFFFF0000FFFFull));
    KT("or", kt_ull(u | 1));
    KT("xor", kt_ull(u ^ a));
    KT("not", kt_ll(~a));
    KT("neg", kt_ll(-a));
    KT("lt", kt_int((a < b) + (b < a) * 2 + (a <= a) * 4 + (a == a) * 8 + (a != b) * 16));
    KT("ult", kt_int((u < 5ull) + (5ull < u) * 2));
    KT("hi eq", kt_int(((long long)0x100000000LL < (long long)0x100000001LL) + ((long long)-1 < 0) * 2));
    KT("fact", kt_ll(fact(20)));
    KT("rotl", kt_ull(rotl(u, 12)));
    long long c = 10; c += 5; c *= 3; c -= 1; c /= 4; c <<= 33; c >>= 30; c %= 1000;
    KT("ops", kt_ll(c));
    long long d = 1; d++; ++d; d--;
    KT("inc", kt_ll(d));
    int i = 100; long long e = i * 3000000000LL;
    KT("mix", kt_ll(e));
    unsigned int x = 4000000000u; long long f = x;
    KT("uint ext", kt_ll(f));
    int n = -2; long long g = n;
    KT("int ext", kt_ll(g));
    KT("trunc", kt_int((int)0x1234567887654321LL));
    KT("glob", kt_ll(gl * gl * gl));
    KT("bool", kt_int(!a + !!a * 2 + (a && b) * 4 + (0LL || 0) * 8));
    int arr[5] = {1, 2, 3, 4, 5}; long long idx = 3;
    KT("index", kt_int(arr[idx]));
    long long big = 9223372036854775807LL;
    KT("max", kt_ll(big));
    KT("min", kt_ll(-big - 1));
    return 0;
}
