// Ceniza: the window and who draws in it: the 3D device (the GPU) when there
// is one, else the CPU. Nothing else in the game knows which.
#ifndef CZ_SCREEN_H
#define CZ_SCREEN_H

#include <kos/gfx.h>
#include <kos/gfx3d.h>
#include "options.h"
#include "../gfx/render.h"

typedef struct cz_screen {
    kos_g3d_context_t ctx;
    kos_gfx_window_t window;
    uint32_t width, height;
    const char* renderer;       // "GPU" or "CPU"
    uint32_t presented, device_lost;
    kos_g3d_texture_t atlas;    // painted by cz_screen_open
} cz_screen;

// 0, or -1 with the reason printed
int cz_screen_open(cz_screen* s, const cz_options* o);
void cz_screen_close(cz_screen* s);

// Shows the frame drawn in s->ctx. `drawn` is what cz_render_frame returned.
#define CZ_SCREEN_RETRY 1  // automatic GPU loss; no frame was presented
// KOS_GFX_OK: frame presented. CZ_SCREEN_RETRY: CPU renders from the next
// frame. Negative (printed): the game cannot go on
int32_t cz_screen_show(cz_screen* s, int32_t drawn);

#endif
