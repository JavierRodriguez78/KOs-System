/* Agenda: structs, ordenacion y escritura privada en modo append. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Contacto { char nombre[24]; int telefono; };

static int por_nombre(const void* a, const void* b) {
    const struct Contacto* x = a;
    const struct Contacto* y = b;
    return strcmp(x->nombre, y->nombre);
}

int main(void) {
    struct Contacto lista[] = { {"Marta", 600111222}, {"Ana", 611222333}, {"Luis", 622333444} };
    int n = sizeof(lista) / sizeof(lista[0]);
    qsort(lista, n, sizeof(struct Contacto), por_nombre);

    FILE* f = fopen("agenda.txt", "a");
    if (!f) {
        puts("No puedo abrir agenda.txt: ejecuta desde tu carpeta privada.");
        return 1;
    }
    for (int i = 0; i < n; i++) {
        if (fprintf(f, "%s %d\n", lista[i].nombre, lista[i].telefono) < 0 || ferror(f)) {
            fclose(f);
            puts("No se pudieron guardar todos los contactos.");
            return 1;
        }
    }
    if (fclose(f) != 0) return 1;
    puts("Contactos anadidos a agenda.txt:");
    for (int i = 0; i < n; i++) printf("  %s %d\n", lista[i].nombre, lista[i].telefono);
    return 0;
}
