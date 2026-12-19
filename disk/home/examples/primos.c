/* Criba de Eratostenes con memoria dinamica y medida del tiempo. */
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char** argv) {
    int n = 100000;
    if (argc > 1) {
        const char* p = argv[1];
        n = 0;
        while (*p >= '0' && *p <= '9' && n <= 500000) n = n * 10 + *p++ - '0';
        if (*p || n < 2 || n > 500000 || argc != 2) {
            puts("Uso: primos.uelf [2..500000]");
            return 2;
        }
    }
    char* compuesto = calloc(n + 1, 1);
    unsigned t0 = clock();
    int total = 0;
    if (!compuesto) { printf("sin memoria\n"); return 1; }
    for (int i = 2; i <= n; i++) {
        if (compuesto[i]) continue;
        total++;
        for (int j = i + i; j <= n; j += i) compuesto[j] = 1;
    }
    printf("%d primos hasta %d (%u ms)\n", total, n, clock() - t0);
    free(compuesto);
    return 0;
}
