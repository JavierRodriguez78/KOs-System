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

// A large client is a bounded maximized window: use the actual first
// RESIZE from the desktop to size both the render target and the projection.
static int32_t cz_open_window(cz_screen* s, uint32_t width, uint32_t height) {
    kos_gfx_window_desc_t d;
    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_GFX_ABI_VERSION;
    d.width = width;
    d.height = height;
    d.format = KOS_GFX_FORMAT_XRGB8888;
    if (width > CZ_SMALL_W || height > CZ_SMALL_H) d.flags = KOS_GFX_WINDOW_MAXIMIZED;
    snprintf(d.title, sizeof d.title, "Ceniza");
    int32_t r = kos_gfx_open(&d, &s->window);
    if (r != KOS_GFX_OK) return r;
    s->width = width;
    s->height = height;
    if (d.flags) {
        kos_gfx_event_t ev;
        r = kos_gfx_next_event(s->window, &ev, 2000);
        if (r != 1 || ev.type != KOS_GFX_EVENT_RESIZE ||
            KOS_GFX_RESIZE_W(ev) < CZ_MIN_W || KOS_GFX_RESIZE_W(ev) > width ||
            KOS_GFX_RESIZE_H(ev) < CZ_MIN_H || KOS_GFX_RESIZE_H(ev) > height) {
            kos_gfx_close(s->window);
            return KOS_GFX_E_UNAVAILABLE;
        }
        s->width = KOS_GFX_RESIZE_W(ev);
        s->height = KOS_GFX_RESIZE_H(ev);
    }
    return KOS_GFX_OK;
}

int cz_screen_open(cz_screen* s, const cz_options* o) {
    s->presented = s->device_lost = 0;
    int32_t r = cz_open_window(s, o->width, o->height);
    // Keep the older 320x240 window available if the large desktop surface
    // cannot be opened, but never silently override an explicit size.
    if (r != KOS_GFX_OK && !o->explicit_size) {
        r = cz_open_window(s, CZ_SMALL_W, CZ_SMALL_H);
        if (r == KOS_GFX_OK) printf("ceniza: large window unavailable; using 320x240\n");
    }
    if (r != KOS_GFX_OK) {
        printf(r == KOS_GFX_E_UNAVAILABLE ? "ceniza: needs the graphical desktop\n"
                                         : "ceniza: cannot open a window\n");
        return -1;
    }
    if (cz_open_renderer(s, o->mode) != 0) {
        kos_gfx_close(s->window);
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
    if (r == KOS_GFX_OK) { ++s->presented; return r; }
    if (r != KOS_GFX_E_DEVICE_LOST) {
        printf("ceniza: drawing failed (error %d)\n", r);
        return r;
    }
    s->device_lost = 1;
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
    return CZ_SCREEN_RETRY;
}
