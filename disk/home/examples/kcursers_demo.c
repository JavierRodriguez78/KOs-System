/* Dibujar en la salida de esta sesion, sin acceder a VGA ni al teclado global. */
#ifndef KOS_BUNDLED_CONSOLE_DEMO
#include <stdio.h>
#endif

static int kcursers_demo(void) {
    const char* frame =
        "+-------------------------+\n"
        "| kcursers demo (Ring 3)  |\n"
        "| Pulsa Q o Intro.        |\n"
        "+-------------------------+\n";
#ifdef KOS_BUNDLED_CONSOLE_DEMO
    if (!print(frame)) return 1;
#else
    fputs(frame, stdout);
    fflush(stdout);
#endif
    for (;;) {
#ifdef KOS_BUNDLED_CONSOLE_DEMO
        int key = demo_read_key();
#else
        int key = getchar();
#endif
        if (key < 0) return 1;
        if (key == 'q' || key == 'Q' || key == '\n') break;
    }
#ifdef KOS_BUNDLED_CONSOLE_DEMO
    return print("kcursers: fin\n") ? 0 : 1;
#else
    puts("kcursers: fin");
    return 0;
#endif
}

#ifndef KOS_BUNDLED_CONSOLE_DEMO
int main(void) {
    return kcursers_demo();
}
#endif
