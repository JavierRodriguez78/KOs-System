/* Cubo 3D con textura, dibujado por el renderer 3D de KOs (<kos/gfx3d.h>)
 * en una ventana de la API grafica (<kos/gfx.h>).
 *
 * El renderer trabaja en punto fijo 16.16 (kos_fx): KOS_FX_ONE es 1.0,
 * KOS_FX_INT(3) es 3.0 y KOS_FX_RATIO(1, 2) es 0.5. Los angulos van en
 * KOS_G3D_DEG(grados). Toda la memoria (pixeles, profundidad, textura) es
 * del programa.
 *
 * Flechas izquierda/derecha: girar. Arriba/abajo: acercar y alejar.
 * Espacio: textura o colores. Esc o la X: salir.
 *
 * Abre cubo.kcc en el IDE grafico y pulsa F9 para compilar y ejecutar
 * en Ring 3, o usa kcc-user desde el terminal (ver LEEME.txt). */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <kos/gfx.h>
#include <kos/gfx3d.h>

#define W 320
#define H 240
#define TEX 32

static uint32_t color[W * H];           /* imagen que se muestra */
static uint32_t depth[W * H];           /* buffer de profundidad */
static uint32_t texels[TEX * TEX];      /* la textura */
static kos_g3d_context_t ctx;

#define P KOS_FX_ONE
#define N (-KOS_FX_ONE)

/* 6 caras x 4 esquinas: posicion x, y, z, coordenadas de textura u, v y un
   color para cuando no hay textura. Cada cara empieza por su esquina
   superior izquierda vista desde fuera. */
static kos_g3d_vertex_t cubo[24] = {
    { N, P, P, 0, 0, 0xE04040 }, { P, P, P, P, 0, 0xE0A040 }, { P, N, P, P, P, 0xE0E040 }, { N, N, P, 0, P, 0xE04090 },
    { P, P, P, 0, 0, 0x40E040 }, { P, P, N, P, 0, 0x40E0A0 }, { P, N, N, P, P, 0x40A0E0 }, { P, N, P, 0, P, 0x40E040 },
    { N, P, N, 0, 0, 0x4040E0 }, { P, P, N, P, 0, 0x9040E0 }, { P, P, P, P, P, 0xE040E0 }, { N, P, P, 0, P, 0x4090E0 },
    { P, P, N, 0, 0, 0xE0E0E0 }, { N, P, N, P, 0, 0xA0A0A0 }, { N, N, N, P, P, 0x606060 }, { P, N, N, 0, P, 0xA0A0A0 },
    { N, P, N, 0, 0, 0x40E0E0 }, { N, P, P, P, 0, 0x40A0E0 }, { N, N, P, P, P, 0x4060E0 }, { N, N, N, 0, P, 0x40E0E0 },
    { N, N, P, 0, 0, 0xE09040 }, { P, N, P, P, 0, 0xE06040 }, { P, N, N, P, P, 0xA04020 }, { N, N, N, 0, P, 0xE09040 },
};
static uint16_t indices[36];

/* Tablero de 4x4 casillas con un degradado y la esquina (0, 0) roja */
static void crear_textura() {
    for (int y = 0; y < TEX; y++)
        for (int x = 0; x < TEX; x++) {
            int casilla = ((x / 8) + (y / 8)) % 2;
            texels[y * TEX + x] = casilla ? KOS_GFX_RGB(240, 240, 230) : KOS_GFX_RGB(40, 60 + x * 4, 120 + y * 4);
        }
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) texels[y * TEX + x] = KOS_GFX_RGB(220, 40, 40);
}

int main() {
    /* Cada cara son dos triangulos en sentido antihorario vistos desde fuera */
    for (int c = 0; c < 6; c++) {
        int b = c * 4;
        indices[c * 6 + 0] = b;     indices[c * 6 + 1] = b + 3; indices[c * 6 + 2] = b + 2;
        indices[c * 6 + 3] = b;     indices[c * 6 + 4] = b + 2; indices[c * 6 + 5] = b + 1;
    }
    crear_textura();

    kos_gfx_window_desc_t desc;
    memset(&desc, 0, sizeof desc);
    desc.struct_size = sizeof desc;
    desc.abi_version = KOS_GFX_ABI_VERSION;
    desc.width = W;
    desc.height = H;
    desc.format = KOS_GFX_FORMAT_XRGB8888;
    strcpy(desc.title, "Cubo 3D");
    kos_gfx_window_t ventana;
    int r = kos_gfx_open(&desc, &ventana);
    if (r != KOS_GFX_OK) {
        printf("No se pudo abrir la ventana (error %d).\n", r);
        printf("Los programas graficos necesitan el escritorio.\n");
        return 1;
    }

    /* El renderer dibuja en color[] y usa depth[] para ocultar caras */
    kos_g3d_target_t destino;
    destino.pixels = color;
    destino.width = W;
    destino.height = H;
    destino.stride = W * 4;
    kos_g3d_init(&ctx, &destino, depth, sizeof depth);

    kos_g3d_texture_t textura;
    textura.pixels = texels;
    textura.width = TEX;
    textura.height = TEX;
    textura.stride = TEX * 4;
    kos_g3d_set_texture(&ctx, &textura);

    /* Camara: 60 grados de campo de vision, mirando al centro desde arriba */
    kos_g3d_mat4_t proyeccion, vista, giro_y, giro_x, modelo;
    kos_g3d_mat4_perspective(&proyeccion, KOS_G3D_DEG(60), KOS_FX_RATIO(W, H), KOS_FX_RATIO(1, 10), KOS_FX_INT(100));
    kos_g3d_set_projection(&ctx, &proyeccion);

    kos_gfx_surface_t lienzo;
    kos_g3d_surface(&ctx, &lienzo);       /* describe color[] para kos_gfx_present */

    int angulo = 0, velocidad = KOS_G3D_DEG(2), distancia = KOS_FX_INT(4);
    int con_textura = 1, salir = 0, fotogramas = 0;
    clock_t inicio = clock();
    printf("Flechas: girar y acercar. Espacio: textura. Esc: salir.\n");

    while (!salir) {
        kos_gfx_event_t ev;
        while (kos_gfx_next_event(ventana, &ev, 0) > 0) {
            if (ev.type == KOS_GFX_EVENT_CLOSE) salir = 1;
            if (ev.type != KOS_GFX_EVENT_KEY_DOWN) continue;
            if (ev.key == KOS_GFX_KEY_ESCAPE) salir = 1;
            if (ev.key == KOS_GFX_KEY_LEFT) velocidad -= KOS_G3D_DEG(1);
            if (ev.key == KOS_GFX_KEY_RIGHT) velocidad += KOS_G3D_DEG(1);
            if (ev.key == KOS_GFX_KEY_UP && distancia > KOS_FX_INT(2)) distancia -= KOS_FX_RATIO(1, 4);
            if (ev.key == KOS_GFX_KEY_DOWN && distancia < KOS_FX_INT(12)) distancia += KOS_FX_RATIO(1, 4);
            if (ev.key == KOS_GFX_KEY_SPACE) {
                con_textura = !con_textura;
                kos_g3d_set_texture(&ctx, con_textura ? &textura : NULL);
            }
        }

        kos_g3d_vec3_t ojo, centro, arriba;
        ojo.x = 0; ojo.y = distancia / 2; ojo.z = distancia;
        centro.x = 0; centro.y = 0; centro.z = 0;
        arriba.x = 0; arriba.y = KOS_FX_ONE; arriba.z = 0;
        kos_g3d_mat4_look_at(&vista, &ojo, &centro, &arriba);
        kos_g3d_set_view(&ctx, &vista);

        angulo += velocidad;
        kos_g3d_mat4_rotate_y(&giro_y, angulo);
        kos_g3d_mat4_rotate_x(&giro_x, angulo / 3);
        kos_g3d_mat4_mul(&modelo, &giro_y, &giro_x);
        kos_g3d_set_model(&ctx, &modelo);

        kos_g3d_clear(&ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, KOS_GFX_RGB(16, 24, 40));
        kos_g3d_draw_indexed(&ctx, cubo, 24, indices, 36);
        kos_gfx_present(ventana, &lienzo);
        fotogramas++;
    }

    int ms = (int)(clock() - inicio);
    kos_g3d_destroy(&ctx);
    kos_gfx_close(ventana);
    if (ms > 0)
        printf("%d fotogramas en %d ms: %d fotogramas por segundo (%d ms por fotograma).\n",
               fotogramas, ms, fotogramas * 1000 / ms, ms / (fotogramas ? fotogramas : 1));
    return 0;
}
