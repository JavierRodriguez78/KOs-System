/* Adivina el numero: usa scanf, rand y time. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int main(void) {
    int secreto, intento, intentos = 0;
    srand(time(NULL) + clock());
    secreto = rand() % 100 + 1;
    printf("He pensado un numero del 1 al 100.\n");
    do {
        printf("Tu intento: ");
        if (scanf("%d", &intento) != 1) {
            printf("Escribe un numero.\n");
            while (getchar() != '\n') ;
            continue;
        }
        intentos++;
        if (intento < secreto) printf("Mas alto.\n");
        else if (intento > secreto) printf("Mas bajo.\n");
    } while (intento != secreto);
    printf("Correcto! Lo has adivinado en %d intentos.\n", intentos);
    return 0;
}
