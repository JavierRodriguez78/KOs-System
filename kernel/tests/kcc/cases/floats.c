#include "kt.h"
typedef struct { float x, y, z; } vec3;
typedef struct { double a; int b; long long c; } mix;
static vec3 v3(float x, float y, float z) { vec3 r; r.x = x; r.y = y; r.z = z; return r; }
static vec3 add(vec3 a, vec3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static float dot(vec3 a, vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static mix mk(double a, int b, long long c) { mix m; m.a = a; m.b = b; m.c = c; return m; }
static double sum3(double a, float b, int c) { return a + b + c; }
static float half(float x) { return x * 0.5f; }
static double g_tab[4] = {1.5, -2.25, 3.0e-3, 1e10};
static float g_f = 0.1f;
static long long g_big = 0x123456789ALL;
static unsigned long long g_ubig = 18446744073709551615ull;
static const float k_pi = 3.14159265f;
static int fcmp(double a, double b) { return (a < b) * 1 + (a <= b) * 2 + (a == b) * 4 + (a != b) * 8 + (a > b) * 16 + (a >= b) * 32; }
static double vsum(int n, ...);
#ifdef __kcc__
#define VA_LIST char*
#define VA_START(ap, last) __builtin_va_start(ap, last)
#define VA_ARG(ap, t) __builtin_va_arg(ap, t)
#else
#include <stdarg.h>
#define VA_LIST va_list
#define VA_START(ap, last) va_start(ap, last)
#define VA_ARG(ap, t) va_arg(ap, t)
#endif
static double vsum(int n, ...) { VA_LIST ap; VA_START(ap, n); double s = 0; for (int i = 0; i < n; ++i) s += VA_ARG(ap, double); return s; }
int main(void) {
    float f = 1.25f, g = -3.5f;
    double d = 2.0 / 3.0;
    KT("f+g", kt_dbl(f + g));
    KT("f*g", kt_dbl(f * g));
    KT("f/g", kt_dbl(f / g));
    KT("f-g", kt_dbl(f - g));
    KT("d", kt_dbl(d));
    KT("-d", kt_dbl(-d));
    KT("int", kt_int((int)(d * 100)));
    KT("int neg", kt_int((int)(-7.9)));
    KT("uint", kt_ll((long long)(unsigned)3000000000.0));
    KT("from int", kt_dbl((double)-12345 / 7));
    KT("from uint", kt_dbl((double)4000000000u));
    KT("from ll", kt_dbl((double)-1234567890123LL));
    KT("from ull", kt_dbl((double)g_ubig / 1e10));
    KT("to ll", kt_ll((long long)-123456789012.75));
    KT("cmp", kt_int(fcmp(1.0, 2.0)));
    KT("cmp eq", kt_int(fcmp(2.0, 2.0)));
    KT("cmp gt", kt_int(fcmp(3.0, 2.0)));
    double z = 0.0; double nan = z / z;
    KT("cmp nan", kt_int(fcmp(nan, 1.0)));
    KT("truth", kt_int((0.0 ? 1 : 0) + (0.5 ? 2 : 0) + (nan ? 4 : 0) + (!0.0 ? 8 : 0) + (!g ? 16 : 0)));
    KT("and", kt_int(f && g));
    KT("tab", kt_dbl(g_tab[0] + g_tab[1] + g_tab[2]));
    KT("tab big", kt_dbl(g_tab[3] / 3));
    KT("gf", kt_dbl(g_f * 10));
    KT("pi", kt_dbl(k_pi));
    vec3 a = v3(1, 2, 3), b = v3(0.5f, -1, 4);
    vec3 c = add(a, b);
    KT("vec", (kt_dbl(c.x), kt_str(" "), kt_dbl(c.y), kt_str(" "), kt_dbl(c.z)));
    KT("dot", kt_dbl(dot(a, b)));
    KT("dot2", kt_dbl(dot(add(a, a), v3(1, 1, 1))));
    mix m = mk(1.5, -3, 1LL << 40);
    KT("mix", (kt_dbl(m.a), kt_str(" "), kt_int(m.b), kt_str(" "), kt_ll(m.c)));
    KT("sum3", kt_dbl(sum3(1.5, 2.25f, -4)));
    KT("half", kt_dbl(half(3)));
    float acc = 0;
    for (int i = 0; i < 10; ++i) acc += 0.25f;
    KT("acc", kt_dbl(acc));
    double dd = 10; dd *= 1.5; dd -= 0.25; dd /= 2;
    KT("ops", kt_dbl(dd));
    float pp = 1.5f; float q = pp++; float r = ++pp; pp--;
    KT("inc", (kt_dbl(q), kt_str(" "), kt_dbl(r), kt_str(" "), kt_dbl(pp)));
    int i = 7; i += 2.6; i *= 1.5;
    KT("int ops", kt_int(i));
    KT("vsum", kt_dbl(vsum(3, 1.5, 2.5, (double)f)));
    KT("cond", kt_dbl(i > 3 ? 1.5 : 2));
    KT("sizes", (kt_int(sizeof(float)), kt_int(sizeof(double)), kt_int(sizeof(long long)), kt_int(sizeof(mix) >= 20)));
    union { double d; int i[2]; } u;
    u.d = (double)2.5f + 6755399441055744.0;
    KT("round", kt_int(u.i[0]));
    u.d = -3.5 + 6755399441055744.0;
    KT("round2", kt_int(u.i[0]));
    KT("big", kt_ll(g_big));
    KT("ubig", kt_ull(g_ubig));
    KT("char", kt_dbl((char)65 + 0.5));
    unsigned char uc = 200; float third = uc / 3.0f; KT("uchar", kt_dbl(third));
    short sh = -300; KT("short", kt_dbl(sh * 0.5));
    float arr[3] = {1, 2.5f, -1};
    KT("arr", kt_dbl(arr[0] + arr[1] * arr[2]));
    return 0;
}
