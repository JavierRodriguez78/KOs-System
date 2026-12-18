#include "kt.h"
typedef struct { int a, b; } pair;
typedef struct { char tag; short s; int big[5]; } fat;
typedef struct { unsigned char r, g, b; } rgb;
static pair mkpair(int a, int b) { pair p; p.a = a; p.b = b; return p; }
static pair swap(pair p) { int t = p.a; p.a = p.b; p.b = t; return p; }
static int sum_fat(fat f) { int s = f.tag + f.s; for (int i = 0; i < 5; ++i) s += f.big[i]; f.big[0] = 999; return s; }
static fat mkfat(int base) { fat f; f.tag = 'x'; f.s = (short)(base * 2); for (int i = 0; i < 5; ++i) f.big[i] = base + i; return f; }
static rgb mix(rgb a, rgb b) { rgb r; r.r = (unsigned char)((a.r + b.r) / 2); r.g = (unsigned char)((a.g + b.g) / 2); r.b = (unsigned char)((a.b + b.b) / 2); return r; }
static int (*fp)(fat) = sum_fat;
_Static_assert(sizeof(pair) == 8, "pair");
static pair g_p;
int main(void) {
    pair p = mkpair(3, 4);
    pair q = swap(p);
    KT("pair", (kt_int(p.a), kt_int(p.b), kt_int(q.a), kt_int(q.b)));
    KT("member", kt_int(swap(mkpair(10, 20)).a));
    fat f = mkfat(7);
    KT("fat", kt_int(sum_fat(f)));
    KT("fat kept", kt_int(f.big[0]));
    KT("fp", kt_int(fp(mkfat(1))));
    rgb a, b; a.r = 10; a.g = 200; a.b = 30; b.r = 20; b.g = 100; b.b = 255;
    rgb c = mix(a, b);
    KT("rgb", (kt_int(c.r), kt_str(","), kt_int(c.g), kt_str(","), kt_int(c.b)));
    g_p = swap(p);
    KT("global", kt_int(g_p.a * 10 + g_p.b));
    pair arr[3];
    for (int i = 0; i < 3; ++i) arr[i] = mkpair(i, i * i);
    KT("arr", kt_int(arr[2].b + arr[1].a));
    pair* pp = &arr[1];
    *pp = swap(*pp);
    KT("deref", kt_int(arr[1].a * 10 + arr[1].b));
    KT("cond", kt_int((p.a > 1 ? mkpair(1, 2) : mkpair(3, 4)).b));
    return 0;
}
