// Ceniza: the window and the renderer (see screen.h)
#include <stdio.h>
#include <string.h>
#include "screen.h"

static uint32_t g_color[CZ_MAX_W * CZ_MAX_H];
static uint32_t g_depth[CZ_MAX_W * CZ_MAX_H];
static uint32_t g_atlas[CZ_ATLAS_SIZE * CZ_ATLAS_SIZE];

static const char* cz_renderer_name(const kos_g3d_backend_info_t* info) {
    return info->backend == KOS_G3D_BACKEND_DEVICE ? "GPU" : "CPU";
}

static int cz_open_renderer(cz_screen* s, uint32_t mode) {
    const kos_g3d_target_t target = { g_color, s->width, s->height, s->width * 4 };
    // The game writes no pixel by hand and clears every frame, so its frames
    // need not leave the GPU (kernel/docs/gfx3d.md)
    const kos_g3d_options_t opts = { sizeof opts, mode, KOS_G3D_FLAG_DEVICE_PIXELS };
    kos_g3d_backend_info_t info;
    memset(&info, 0, sizeof info);
    info.struct_size = sizeof info;
    const int32_t r = kos_g3d_init_ex(&s->ctx, &target, g_depth, KOS_G3D_DEPTH_BYTES(s->width, s->height), &opts, &info);
    if (r != KOS_GFX_OK) {
        printf("ceniza: no renderer: %s\n", kos_g3d_reason_text(info.reason));
        return -1;
    }
    s->renderer = cz_renderer_name(&info);
    if (info.backend == KOS_G3D_BACKEND_DEVICE)
        printf("ceniza: %ux%u, drawn by the GPU: %s, %s\n", s->width, s->height, info.device_name,
               info.frames == KOS_G3D_FRAMES_DEVICE ? "shown without a copy" : "each frame copied back");
    else
        printf("ceniza: %ux%u, drawn by the CPU: %s\n", s->width, s->height, kos_g3d_reason_text(info.reason));
    return 0;
}

int cz_screen_open(cz_screen* s, const cz_options* o) {
    s->width = o->width;
    s->height = o->height;
    if (cz_open_renderer(s, o->mode) != 0) return -1;
    kos_gfx_window_desc_t d;
    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_GFX_ABI_VERSION;
    d.width = s->width;
    d.height = s->height;
    d.format = KOS_GFX_FORMAT_XRGB8888;
    snprintf(d.title, sizeof d.title, "Ceniza");
    const int32_t r = kos_gfx_open(&d, &s->window);
    if (r != KOS_GFX_OK) {
        printf(r == KOS_GFX_E_UNAVAILABLE ? "ceniza: needs the graphical desktop\n"
                                              : "ceniza: cannot open a window\n");
        kos_g3d_destroy(&s->ctx);
        return -1;
    }
    cz_atlas_build(g_atlas);
    s->atlas.pixels = g_atlas;
    s->atlas.width = s->atlas.height = CZ_ATLAS_SIZE;
    s->atlas.stride = CZ_ATLAS_SIZE * 4;
    return 0;
}

void cz_screen_close(cz_screen* s) {
    kos_g3d_destroy(&s->ctx);
    kos_gfx_close(s->window);
}

int32_t cz_screen_show(cz_screen* s, int32_t drawn) {
    const int32_t r = drawn == KOS_GFX_OK ? kos_g3d_present(&s->ctx, s->window) : drawn;
    if (r == KOS_GFX_OK) return r;
    if (r != KOS_GFX_E_DEVICE_LOST) {
        printf("ceniza: drawing failed (error %d)\n", r);
        return r;
    }
    kos_g3d_backend_info_t info;
    memset(&info, 0, sizeof info);
    info.struct_size = sizeof info;
    kos_g3d_backend_info(&s->ctx, &info);
    if (info.backend != KOS_G3D_BACKEND_CPU) {
        printf("ceniza: stopped: %s\n", kos_g3d_reason_text(info.reason));
        return r;
    }
    s->renderer = cz_renderer_name(&info);
    printf("ceniza: 3D device lost, the CPU draws from now on\n");
    return KOS_GFX_OK;
}
