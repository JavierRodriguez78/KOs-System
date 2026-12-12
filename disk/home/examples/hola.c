/* Primer programa: compilalo con  kcc hola.c  y ejecutalo con  ./hola */
#include <stdio.h>

int main(int argc, char** argv) {
    printf("Hola desde KOs!\n");
    for (int i = 1; i < argc; i++)
        printf("  argumento %d: %s\n", i, argv[i]);
    return 0;
}
