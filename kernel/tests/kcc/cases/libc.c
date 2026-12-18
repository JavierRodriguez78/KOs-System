#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
static int cmp(const void* a, const void* b) { return *(const int*)a - *(const int*)b; }
int main(void) {
    printf("[%d] [%5d] [%-5d] [%05d] [%+d] [%x] [%#X] [%o] [%u]\n", 42, -7, 3, 12, 9, 255u, 48879u, 8u, 4000000000u);
    printf("[%lld] [%llu] [%llx]\n", -1234567890123LL, 18446744073709551615ull, 0x123456789abcdefull);
    printf("[%f] [%.2f] [%8.3f] [%-8.1f] [%e] [%g] [%g] [%g]\n", 3.14159, -2.005, 1.5, 2.25, 12345.678, 0.0001, 100000.0, 1e20);
    printf("[%s] [%.3s] [%10s] [%c] [%%]\n", "hola", "abcdef", "der", 'z');
    char b[64];
    int n = snprintf(b, sizeof b, "%d-%s-%.1f", 7, "x", 0.25);
    printf("%s %d\n", b, n);
    n = snprintf(b, 5, "%s", "truncado");
    printf("%s %d\n", b, n);
    int* v = malloc(10 * sizeof(int));
    for (int i = 0; i < 10; ++i) v[i] = (i * 7) % 10;
    qsort(v, 10, sizeof(int), cmp);
    for (int i = 0; i < 10; ++i) printf("%d", v[i]);
    printf("\n");
    v = realloc(v, 1000 * sizeof(int));
    v[999] = 5;
    free(v);
    char* d = strdup("cadena");
    printf("%s %d %d\n", d, (int)strlen(d), strcmp(d, "cadena"));
    printf("%.4f %.4f %.4f %.4f\n", sqrt(2.0), sin(1.0), cos(1.0), atan2(1.0, 2.0));
    printf("%.4f %.4f %.4f %.4f\n", floor(-2.5), ceil(2.1), fmod(7.5, 2.0), pow(2.0, 10.0));
    printf("%.4f %.4f %.4f\n", exp(1.0), log(10.0), pow(2.0, 0.5));
    printf("%d %ld %.3f\n", atoi("-123"), strtol("0x1f", 0, 0), atof("2.5e2"));
    return 3;
}
