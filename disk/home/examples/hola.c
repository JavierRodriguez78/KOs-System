/* Primer programa: compila con kcc-user y ejecuta el .uelf desde tu carpeta */
#include <stdio.h>

int main(int argc, char** argv) {
    printf("Hola desde KOs!\n");
    for (int i = 1; i < argc; i++)
        printf("  argumento %d: %s\n", i, argv[i]);
    return 0;
}
