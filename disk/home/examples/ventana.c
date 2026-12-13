/* Ventana 2D con la API grafica de KOs (<kos/gfx.h>).
 *
 * Abre una ventana de 320x200, dibuja cada fotograma en un buffer propio
 * (un pixel = 0x00RRGGBB) y lo muestra con kos_gfx_present. Las flechas
 * mueven el cuadrado; Esc o la X de la ventana terminan.
 *
 * Compilalo con  kcc ventana.c  y ejecutalo con  ./ventana  desde el
 * terminal del escritorio, o abrelo con  ide ventana.c  y pulsa F9. */
#include <stdio.h>
#include <string.h>
#include <kos/gfx.h>

#define W 320
#define H 200
#define LADO 24

static uint32_t pixels[W * H];          /* el lienzo: es memoria del programa */

/* Fondo: un degradado que se desplaza con el tiempo */
static void fondo(int t) {
    for (int y = 0; y < H; y++) {
        uint32_t* fila = &pixels[y * W];
        int g = (y * 255) / H;
        for (int x = 0; x < W; x++)
            fila[x] = KOS_GFX_RGB(x + t, g, 96);
    }
}

static void rectangulo(int x0, int y0, int ancho, int alto, uint32_t color) {
    for (int y = y0; y < y0 + alto; y++) {
        if (y < 0 || y >= H) continue;
        for (int x = x0; x < x0 + ancho; x++)
            if (x >= 0 && x < W) pixels[y * W + x] = color;
    }
}

int main() {
    kos_gfx_window_desc_t desc;
    memset(&desc, 0, sizeof desc);
    desc.struct_size = sizeof desc;
    desc.abi_version = KOS_GFX_ABI_VERSION;
    desc.width = W;
    desc.height = H;
    desc.format = KOS_GFX_FORMAT_XRGB8888;
    strcpy(desc.title, "Ventana 2D");

    kos_gfx_window_t ventana;
    int r = kos_gfx_open(&desc, &ventana);
    if (r != KOS_GFX_OK) {
        printf("No se pudo abrir la ventana (error %d).\n", r);
        printf("Los programas graficos necesitan el escritorio.\n");
        return 1;
    }

    /* Descripcion del lienzo para kos_gfx_present */
    kos_gfx_surface_t lienzo;
    lienzo.struct_size = sizeof lienzo;
    lienzo.format = KOS_GFX_FORMAT_XRGB8888;
    lienzo.width = W;
    lienzo.height = H;
    lienzo.stride = W * 4;
    lienzo.length = W * H * 4;
    lienzo.pixels = pixels;

    int x = (W - LADO) / 2, y = (H - LADO) / 2;
    int izq = 0, der = 0, arriba = 0, abajo = 0;    /* teclas pulsadas */
    int foco = 1, salir = 0, fotogramas = 0;
    printf("Flechas: mover el cuadrado. Esc o la X: salir.\n");

    while (!salir) {
        /* Atender todos los eventos pendientes sin esperar */
        kos_gfx_event_t ev;
        while (kos_gfx_next_event(ventana, &ev, 0) > 0) {
            if (ev.type == KOS_GFX_EVENT_CLOSE) salir = 1;
            else if (ev.type == KOS_GFX_EVENT_FOCUS_IN) foco = 1;
            else if (ev.type == KOS_GFX_EVENT_FOCUS_OUT) foco = 0;
            else if (ev.type == KOS_GFX_EVENT_KEY_DOWN || ev.type == KOS_GFX_EVENT_KEY_UP) {
                int pulsada = ev.type == KOS_GFX_EVENT_KEY_DOWN;
                if (ev.key == KOS_GFX_KEY_ESCAPE && pulsada) salir = 1;
                if (ev.key == KOS_GFX_KEY_LEFT) izq = pulsada;
                if (ev.key == KOS_GFX_KEY_RIGHT) der = pulsada;
                if (ev.key == KOS_GFX_KEY_UP) arriba = pulsada;
                if (ev.key == KOS_GFX_KEY_DOWN) abajo = pulsada;
            }
        }

        /* Mover: 3 pixeles por fotograma mientras la tecla siga pulsada */
        x += (der - izq) * 3;
        y += (abajo - arriba) * 3;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x > W - LADO) x = W - LADO;
        if (y > H - LADO) y = H - LADO;

        /* Dibujar y mostrar */
        fondo(fotogramas);
        rectangulo(x - 2, y - 2, LADO + 4, LADO + 4, foco ? KOS_GFX_RGB(255, 255, 255) : KOS_GFX_RGB(90, 90, 90));
        rectangulo(x, y, LADO, LADO, KOS_GFX_RGB(230, 60, 40));
        kos_gfx_present(ventana, &lienzo);
        fotogramas++;
        sleep_ms(16);
    }

    kos_gfx_close(ventana);
    printf("Hasta luego: %d fotogramas.\n", fotogramas);
    return 0;
}
