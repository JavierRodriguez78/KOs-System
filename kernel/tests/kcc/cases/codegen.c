/* The shortcuts of kcc's code generator: operands named in the instruction
   (constants, locals, globals, members), values computed in ecx, direct
   stores, conditional jumps and the long long and floating forms. Every
   line must match the host gcc. */
#include "kt.h"

typedef struct { char c; unsigned char uc; short s; unsigned short us; int i; unsigned u; long long ll; float f; double d; int arr[4]; } S;
typedef struct { S* p; int n; } Box;

static int gi = 7;
static unsigned gu = 0x80000001u;
static long long gll = -5000000000LL;
static unsigned long long gull = 0xF000000000000001ull;
static double gd = 2.5;
static float gf = 0.75f;
static S gs;

/* inlined at their calls */
static int gscale = 3;
static inline unsigned tint(unsigned t, unsigned c) { const unsigned x = t * c + 128u; return (x + (x >> 8)) >> 8; }
static inline int chan(int v) { v = (v + 0x8000) >> 16; return v < 0 ? 0 : (v > 255 ? 255 : v); }
static inline int scaled(int v) { return v * gscale; }
static inline int twice_scaled(int v) { const int a = scaled(v), b = scaled(a); return a + b; }
static inline long long lmix(long long a, int b) { a += b; return a * 3 - (a >> 2); }
static inline float fl(float x, double y) { x *= 2; return (float)(x + y); }
static inline int with_comma(int a, int b) { int t = a, u = b; a = u; b = t; return a * 10 + b; }
static inline int sat(long long v) { if (v > 1000) return 1000; if (v < -1000) return -1000; return (int)v; }
static inline unsigned tc(long long uq, long long q) {
    if (q < 1) q = 1;
    if (q > 4096) q = 4096;
    if (uq < 0) return 0;
    if ((uq >> 4) >= q) return 0xFFFFFFFFu;
    const unsigned r = (unsigned)((uq << 4) / q);
    return r + 1;
}
static inline double fclamp(double x) { if (x < 0) return 0; if (x > 1) x = 1; return x * 2; }
/* a union local without an initializer, and a call to a quiet function */
static inline int round_bits(float v) {
    union { double d; int i[2]; } u;
    u.d = (double)v + 6755399441055744.0;
    return u.i[0];
}
static inline int to_fixed(float f) { return round_bits(f * 65536.0f); }
static int g_arr[4] = { 5, 6, 7, 8 };
/* p->rows[i]: the base pointer worked out into ecx */
typedef struct { int n; unsigned* rows; short* half; } table;
static unsigned fill_table(table* t, unsigned v) {
    unsigned sum = 0;
    for (int i = 0; i < t->n; ++i) t->rows[i] = v + (unsigned)i;
    for (int i = 0; i < t->n; i += 3) t->rows[i] += 7;
    for (int i = 1; i < t->n; i += 2) t->half[i] = (short)(t->rows[i] * 3);
    for (int i = 0; i < t->n; ++i) { t->rows[i] ^= 0x55u; sum += t->rows[i] * (unsigned)(i + 1) + (unsigned)t->half[i]; }
    int below = 0, k = 0;
    for (k = 0; k < t->n; ++k) if (k < 5) ++below; else if (k == 7) below += 10; else if (k != 0) below += 100;
    return sum + (unsigned)below * 1000u;
}
/* variables passed on as the arguments of inner inlined calls, read twice */
static inline float absf(float x) { return x < 0.0f ? -x : x; }
static inline float maxabs(float a, float b) { return absf(a) > absf(b) ? absf(a) : absf(b); }
static inline int floori(float x) { int i = (int)x; return (float)i > x ? i - 1 : i; }
static inline int inside(int x, int z) { if (x < 0 || z < 0) return 0; return x < 8 && z < 8 && g_arr[(x + z) & 3] > 6; }

static int count_ll(long long a, long long b) {
    int r = 0;
    if (a < b) r |= 1;
    if (a <= b) r |= 2;
    if (a > b) r |= 4;
    if (a >= b) r |= 8;
    if (a == b) r |= 16;
    if (a != b) r |= 32;
    if (a < 0) r |= 64;
    if (a <= 5000000000LL) r |= 128;
    if (-5000000000LL < a) r |= 256;
    if (a == gll) r |= 512;
    if (gll >= a) r |= 1024;
    if (a + 1 < b - 1) r |= 2048;                    /* neither side in memory */
    r |= (a < b) << 12 | (a >= b) << 13 | (a == b) << 14;
    return r;
}
static int count_ull(unsigned long long a, unsigned long long b) {
    int r = 0;
    if (a < b) r |= 1;
    if (a <= b) r |= 2;
    if (a > b) r |= 4;
    if (a >= b) r |= 8;
    if (a < 0x100000000ull) r |= 16;
    if (gull > a) r |= 32;
    if (a + 0 <= b + 0) r |= 64;
    return r;
}
static int count_int(int a, int b, unsigned u) {
    int r = 0;
    if (a < b && b > 0) r |= 1;
    if (a < 0 || b < 0) r |= 2;
    if (!(a == b)) r |= 4;
    if (u > 5u) r |= 8;
    if (a <= gi) r |= 16;
    if (u < gu) r |= 32;
    r |= (a > b ? 64 : 0);
    r |= (a && b) << 7 | (a || b) << 8 | !a << 9;
    return r;
}

int main(void) {
    S s;
    S* p = &s;
    Box box = { &gs, 3 };
    long long ll = 123456789012LL, z = 1LL << 40;
    unsigned long long ull = 0xFFFFFFFF00000000ull;
    int i, a = -17, b = 5;
    unsigned u = 0xFFFFFFF0u;
    double d = 1.25;
    float f = -3.5f;

    s.c = -3; s.uc = 250; s.s = -300; s.us = 60000; s.i = 1000; s.u = 3000000000u; s.ll = -7; s.f = 1.5f; s.d = -0.125;
    for (i = 0; i < 4; ++i) s.arr[i] = i * i + 1;
    gs = s;

    /* int operands: constants, locals, globals, members, ecx values */
    KT("int ops", (kt_int(a + b), kt_str(" "), kt_int(a - b), kt_str(" "), kt_int(a * b), kt_str(" "), kt_int(a / b),
                   kt_str(" "), kt_int(a % b), kt_str(" "), kt_int(a & 0xF0), kt_str(" "), kt_int(a | gi), kt_str(" "), kt_int(a ^ b)));
    KT("consts", (kt_int(a * 8), kt_str(" "), kt_int(a * 12), kt_str(" "), kt_int(a << 3), kt_str(" "), kt_int(a >> 2),
                  kt_str(" "), kt_ull(u >> 4), kt_str(" "), kt_ull(u / 16), kt_str(" "), kt_ull(u % 16), kt_str(" "), kt_int(a / 4), kt_str(" "), kt_int(a % 4)));
    KT("left const", (kt_int(100 - a), kt_str(" "), kt_int(100 / b), kt_str(" "), kt_int(1 << b), kt_str(" "), kt_int(3 - gi)));
    KT("members", (kt_int(a + p->c), kt_str(" "), kt_int(a + p->uc), kt_str(" "), kt_int(a * p->s), kt_str(" "), kt_int(b + p->us),
                   kt_str(" "), kt_int(a - p->arr[2]), kt_str(" "), kt_int(box.p->arr[b - 2] * 3), kt_str(" "), kt_int(a - box.p->s)));
    KT("ecx", (kt_int(a * (p->i + 4)), kt_str(" "), kt_int(a - (b * 4 + gi)), kt_str(" "), kt_int(b << (p->arr[1] & 3)),
               kt_str(" "), kt_int(a / p->arr[3]), kt_str(" "), kt_int(a % (s.i >> 3)), kt_str(" "), kt_ull(u / (unsigned)b)));
    KT("cmp int", kt_int(count_int(a, b, u) | count_int(b, a, 3) << 10 | count_int(gi, gi, gu) << 20));

    /* stores */
    p->arr[b - 3] = a;
    s.arr[0] += 5; s.arr[1] -= a; s.arr[3] *= 3; p->i ^= 0x55; p->c += 1; p->us -= 1;
    box.p->arr[1] = box.p->arr[2] + b;
    gi += a; gi = gi * 2;
    int post = b++, pre = ++b;
    p->i++; ++s.arr[3]; s.c--;
    KT("stores", (kt_int(s.arr[0]), kt_str(" "), kt_int(s.arr[1]), kt_str(" "), kt_int(s.arr[2]), kt_str(" "), kt_int(s.arr[3]),
                  kt_str(" "), kt_int(s.i), kt_str(" "), kt_int(s.c), kt_str(" "), kt_int(s.us), kt_str(" "), kt_int(gs.arr[1]),
                  kt_str(" "), kt_int(gi), kt_str(" "), kt_int(post), kt_str(" "), kt_int(pre), kt_str(" "), kt_int(b)));
    unsigned char bytes[4] = { 1, 2, 3, 4 };
    bytes[1] = (unsigned char)(a + 300);
    short sh = (short)(a * 1000);
    KT("narrow", (kt_int(bytes[1]), kt_str(" "), kt_int(bytes[1] + bytes[3]), kt_str(" "), kt_int(sh), kt_str(" "), kt_int((char)(s.i + 200))));

    /* long long */
    KT("ll ops", (kt_ll(ll + z), kt_str(" "), kt_ll(ll - z), kt_str(" "), kt_ll(z - ll), kt_str(" "), kt_ll(ll & 0xFFFF0000FFFFll),
                  kt_str(" "), kt_ll(ll | gll), kt_str(" "), kt_ll(ll ^ -1LL), kt_str(" "), kt_ll(5LL - ll), kt_str(" "), kt_ll(gll + ll)));
    for (i = 0; i < 64; i += 7) {
        kt_ll(ll << i); kt_str(" "); kt_ll(gll >> i); kt_str(" "); kt_ull(ull >> i); kt_str(" ");
    }
    kt_ll(ll << 32); kt_str(" "); kt_ll(gll >> 32); kt_str(" "); kt_ull(ull >> 32); kt_str(" "); kt_ll(ll << 63); kt_str(" ");
    kt_ll(gll >> 33); kt_str(" "); kt_ull(ull >> 63); kt_str(" "); kt_ll(ll >> 1); kt_str(" "); kt_ll(ll << 31); kt_nl();
    KT("mul32", (kt_ll((long long)a * b), kt_str(" "), kt_ll((long long)a * 3000000), kt_str(" "), kt_ull((unsigned long long)u * u),
                 kt_str(" "), kt_ll((long long)s.i * p->arr[3]), kt_str(" "), kt_ll(7 * (long long)a), kt_str(" "),
                 kt_ull((unsigned long long)u * 2000000000u), kt_str(" "), kt_ll((long long)a * u)));
    z += ll; z -= 77; z &= ~0xFFLL; z |= 3; z ^= gll; s.ll += z; s.ll -= 1000000000000LL; p->ll <<= 3; gll += s.ll;
    KT("ll stores", (kt_ll(z), kt_str(" "), kt_ll(s.ll), kt_str(" "), kt_ll(gll)));
    KT("cmp ll", (kt_int(count_ll(ll, z)), kt_str(" "), kt_int(count_ll(z, ll)), kt_str(" "), kt_int(count_ll(ll, ll)),
                  kt_str(" "), kt_int(count_ll(-1, 0)), kt_str(" "), kt_int(count_ll(0x100000000LL, 0xFFFFFFFFLL)),
                  kt_str(" "), kt_int(count_ll(gll, gll)), kt_str(" "), kt_int(count_ll(-0x100000000LL, -0xFFFFFFFFLL))));
    KT("cmp ull", (kt_int(count_ull(ull, 5)), kt_str(" "), kt_int(count_ull(5, ull)), kt_str(" "), kt_int(count_ull(gull, gull)),
                   kt_str(" "), kt_int(count_ull(0xFFFFFFFFull, 0x100000000ull)), kt_str(" "), kt_int(count_ull(1, 1))));
    long long sum = 0;
    for (long long k = -3; k <= 3; ++k) sum += k * k * k;
    for (long long k = 10; k > 0 && sum < 1000; k -= 3) sum += k;
    KT("ll loops", kt_ll(sum));

    /* floating */
    KT("fp ops", (kt_dbl(d + gd), kt_str(" "), kt_dbl(d - gd), kt_str(" "), kt_dbl(gd - d), kt_str(" "), kt_dbl(d * f),
                  kt_str(" "), kt_dbl(d / gd), kt_str(" "), kt_dbl(gd / d), kt_str(" "), kt_dbl(f - 0.5), kt_str(" "),
                  kt_dbl(3.0 - d), kt_str(" "), kt_dbl(10.0 / f), kt_str(" "), kt_dbl(f * gf), kt_str(" "), kt_dbl(p->d + p->f)));
    KT("fp cmp", kt_int((d < gd) | (d > gd) << 1 | (d == 1.25) << 2 | (f != gf) << 3 | (f <= -3.5f) << 4 | (gf >= f) << 5 |
                        (p->f > 1.0f) << 6 | (2.0 < d) << 7));
    int fi = -7;
    KT("fild", (kt_dbl((double)fi), kt_str(" "), kt_dbl((float)fi / 2), kt_str(" "), kt_dbl(fi * 0.5), kt_str(" "), kt_dbl(s.i + 0.25),
                kt_str(" "), kt_dbl((double)gi)));
    d += 0.5; d *= gd; d -= f; d /= 2; f += 1; f *= f; p->d += d; gd -= p->d; gf *= 2;
    KT("fp stores", (kt_dbl(d), kt_str(" "), kt_dbl(f), kt_str(" "), kt_dbl(s.d), kt_str(" "), kt_dbl(gd), kt_str(" "), kt_dbl(gf)));
    double acc = 0;
    for (double x = 0; x < 2.0; x += 0.25) if (x > 0.5 && x != 1.5) acc += x * x;
    KT("fp loop", kt_dbl(acc));
    /* long long division: 32-bit divisors (two div), larger ones, signs */
    {
        static const long long ns[] = { 0, 7, -7, 1000000007LL, -1000000007LL, 0x123456789ABCLL, -0x123456789ABCLL,
                                        0x7FFFFFFFFFFFFFFFLL, -0x7FFFFFFFFFFFFFFFLL, 4294967296LL, -4294967295LL };
        static const long long ds[] = { 1, -1, 3, -3, 10, 65536, -65536, 0xFFFFFFFFLL, 0x100000000LL, -0x100000001LL,
                                        0x123456789LL, -0x7FFFFFFFFFFFLL };
        unsigned long long h = 0;
        for (int x = 0; x < 11; ++x)
            for (int y = 0; y < 12; ++y) {
                long long q = ns[x] / ds[y], r = ns[x] % ds[y];
                unsigned long long uq = (unsigned long long)ns[x] / (unsigned long long)ds[y];
                unsigned long long ur = (unsigned long long)ns[x] % (unsigned long long)ds[y];
                if (q * ds[y] + r != ns[x]) kt_str("bad ");
                h = h * 31u + (unsigned long long)q; h = h * 31u + (unsigned long long)r; h = h * 31u + uq; h = h * 31u + ur;
            }
        long long nn = -123456789012345LL;
        nn /= 1000; nn %= 97;
        KT("lldiv", (kt_ull(h), kt_str(" "), kt_ll(nn), kt_str(" "), kt_ll(ns[5] / 7), kt_str(" "), kt_ll(ns[6] % 7)));
    }
    /* inlining */
    {
        int r = 0;
        for (int k = 0; k < 256; k += 51) r += (int)tint((unsigned)k, 200u) + chan(k * 70000 - 300000);
        int gscale = 100;                               /* hides the global the body uses: a call */
        KT("inline", (kt_int(r), kt_str(" "), kt_int(scaled(4)), kt_str(" "), kt_int(gscale), kt_str(" "), kt_int(twice_scaled(5)),
                      kt_str(" "), kt_ll(lmix(1LL << 40, -7)), kt_str(" "), kt_dbl(fl(1.25f, 0.5)), kt_str(" "), kt_int(with_comma(3, 4)),
                      kt_str(" "), kt_int(tint(tint(255u, 128u), chan(200 << 16)))));
        long long acc = 0;
        for (long long v = -3000; v <= 3000; v += 777) acc = acc * 7 + sat(v) + tc(v, v / 3) + tc(v * 1000, 5000);
        KT("inline ifs", (kt_ll(acc), kt_str(" "), kt_dbl(fclamp(-2) + fclamp(0.25) + fclamp(9))));
        int fx = 0;
        for (float f = -2.5f; f < 3.0f; f += 0.37f) fx = fx * 3 + to_fixed(f) + round_bits(f * 3.1f);
        KT("inline union", (kt_int(fx), kt_str(" "), kt_int(to_fixed(0.5f)), kt_str(" "), kt_int(round_bits(-2.5f))));
        float pa = -3.25f, pb = 2.5f;
        int fl = 0, hits = 0;
        for (float f = -4.75f; f < 4.0f; f += 0.5f) fl = fl * 5 + floori(f);
        for (int x = -2; x < 10; ++x)
            for (int z = -1; z < 9; z += 2) {
                if (inside(x, z)) ++hits;                    /* a conditional expression as a jump */
                if (inside(x, z) && (x > 3 ? z > 2 : z < 5)) hits += 100;
                if ((hits, 0) || (x == 3, z == 7)) hits += 10000;
            }
        unsigned rows[12];
        short half[12] = { 0 };
        table tb = { 12, rows, half };
        {   /* long longs just stored, then compared with 0 or read as their low word */
            long long zs = -5000000000LL, acc2 = 0;
            for (int k = 0; k < 9; ++k, zs += 1300000000LL) {
                long long zi = zs >> 6;
                if (zi < 0) acc2 += 1;
                if (zi <= 0) acc2 += 10;
                if (0 > zi) acc2 += 100;
                if (0 >= zi) acc2 += 1000;
                if (zi > 0x1000000LL) zi = 0x1000000LL;
                acc2 = acc2 * 3 + (long long)(unsigned)zi + (long long)(int)(zs >> 3);
            }
            KT("ll stored", (kt_ll(acc2)));
        }
        {   /* op= with both sides in memory (their addresses taken) */
            int ma = 7, mb = 300, mc = 0x0F0F, md = -3;
            int* keep[4] = { &ma, &mb, &mc, &md };
            for (int k = 0; k < 10; ++k) { ma += mb; mb -= md; mc ^= ma; mc &= ~md; md |= k; ma -= mc; }
            KT("op= memory", (kt_int(ma), kt_str(" "), kt_int(mb), kt_str(" "), kt_int(mc), kt_str(" "), kt_int(md + (keep[0] == &ma))));
        }
        KT("ecx base", (kt_ll((long long)fill_table(&tb, 1000u)), kt_str(" "), kt_ll((long long)rows[11]), kt_str(" "), kt_int(half[5])));
        KT("inline args", (kt_dbl(maxabs(pa, pb)), kt_str(" "), kt_dbl(maxabs(pb, pa * 0.5f)), kt_str(" "), kt_int(fl), kt_str(" "), kt_int(hits)));
    }
    /* elements of arrays in place, floating stores whose value is unused */
    {
        int a[5] = { 1, 2, 3, 4, 5 };
        struct { int n; float f[3]; double d[2]; } st = { 9, { 1.5f, 2.5f, 3.5f }, { 0.25, 0.75 } };
        a[0] = 10; a[4] += a[1]; a[2]++; --a[3]; a[1] <<= 3;
        g_arr[3] = a[4] * 2; g_arr[0] -= 1; g_arr[2] ^= 0x55;
        st.f[1] = st.f[0] * 4.0f; st.d[1] = st.f[2] + st.d[0]; st.f[2] = (float)st.d[1];
        /* only exact products: inexact float arithmetic keeps the x87's precision here, not gcc's on x86-64 */
        float third = 1.0f / 3.0f;
        double exact = (double)(third * 4.0f);
        double dd = (double)(-third / 8.0f), ddv = (double)third;
        KT("arrays in place", (kt_int(a[0]), kt_str(" "), kt_int(a[1]), kt_str(" "), kt_int(a[2]), kt_str(" "), kt_int(a[3]),
                               kt_str(" "), kt_int(a[4]), kt_str(" "), kt_int(g_arr[0] + g_arr[2] * 100 + g_arr[3] * 10000)));
        KT("fp in place", (kt_dbl(st.f[1]), kt_str(" "), kt_dbl(st.d[1]), kt_str(" "), kt_dbl(st.f[2]), kt_str(" "),
                           kt_dbl(exact * 3e8), kt_str(" "),
                           kt_dbl(dd * 3e8), kt_str(" "), kt_dbl(ddv * 3e8)));
    }
    return 0;
}
