/* Adivina el numero: entrada de la terminal de tu programa y azar para jugar. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int main(void) {
    int intentos = 0;
    srand((unsigned)time(NULL) + (unsigned)clock());
    int secreto = rand() % 100 + 1;
    puts("He pensado un numero del 1 al 100.");
    puts("Escribe un numero y pulsa Intro, o Q e Intro para salir.");
    for (;;) {
        char texto[12];
        int n = 0, omitidos = 0, c;
        printf("Tu intento: ");
        for (;;) {
            c = getchar();
            if (c < 0) return 1;
            if (c == '\n') break;
            if (c == '\b') {
                if (omitidos != 0) omitidos--;
                else if (n != 0) n--;
            } else if (n < 11 && omitidos == 0) {
                texto[n++] = (char)c;
                putchar(c);
            } else if (omitidos < 1000) {
                omitidos++;
            }
        }
        putchar('\n');
        if (omitidos == 0 && n == 1 && (texto[0] == 'q' || texto[0] == 'Q')) {
            puts("Hasta luego.");
            return 0;
        }
        int intento = 0, i = 0;
        while (i < n && texto[i] >= '0' && texto[i] <= '9' && intento <= 100) {
            intento = intento * 10 + texto[i++] - '0';
        }
        if (omitidos || i != n || intento < 1 || intento > 100) {
            puts("Escribe un numero del 1 al 100.");
            continue;
        }
        intentos++;
        if (intento < secreto) puts("Mas alto.");
        else if (intento > secreto) puts("Mas bajo.");
        else {
            printf("Correcto! Lo has adivinado en %d intentos.\n", intentos);
            return 0;
        }
    }
}
