/* Agenda: structs, ficheros y qsort. Guarda los contactos en agenda.txt */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Contacto { char nombre[24]; int telefono; };

int por_nombre(const void* a, const void* b) {
    const struct Contacto* x = a;
    const struct Contacto* y = b;
    return strcmp(x->nombre, y->nombre);
}

int main(void) {
    struct Contacto lista[] = { {"Marta", 600111222}, {"Ana", 611222333}, {"Luis", 622333444} };
    int n = sizeof(lista) / sizeof(lista[0]);
    qsort(lista, n, sizeof(struct Contacto), por_nombre);

    FILE* f = fopen("agenda.txt", "w");
    if (!f) { printf("no puedo crear agenda.txt\n"); return 1; }
    for (int i = 0; i < n; i++) fprintf(f, "%s %d\n", lista[i].nombre, lista[i].telefono);
    fclose(f);

    char linea[64];
    f = fopen("agenda.txt", "r");
    printf("Contenido de agenda.txt:\n");
    while (fgets(linea, sizeof(linea), f)) printf("  %s", linea);
    fclose(f);
    return 0;
}
