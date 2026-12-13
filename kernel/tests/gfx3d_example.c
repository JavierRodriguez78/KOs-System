/* Minimal use of the 3D renderer API (<kos/gfx3d.h>): one coloured, spinning
 * triangle in a 320x200 window. Compiled (not linked) by the normal build as
 * target gfx3d_example, with the applications' -m32 flags and -Werror, to
 * keep the header usable from C. Depth (#13) and textures (#14) come later.
 *
 * Everything lives in static memory the program owns: the library never
 * allocates. */

#include <kos/gfx.h>
#include <kos/gfx3d.h>

#define W 320
#define H 200

static uint32_t g_color[W * H];
static uint32_t g_depth[W * H];             /* KOS_G3D_DEPTH_BYTES(W, H) bytes */
static kos_g3d_context_t g_ctx;

static const kos_g3d_vertex_t g_tri[3] = {
    /*   x             y              z   u  v  colour */
    { KOS_FX(-0.8), KOS_FX(-0.6), 0, 0, 0, 0xFF0000 },
    { KOS_FX( 0.8), KOS_FX(-0.6), 0, 0, 0, 0x00FF00 },
    { 0,            KOS_FX( 0.7), 0, 0, 0, 0x0000FF },
};

int32_t gfx3d_example(void);
int32_t gfx3d_example(void) {
    kos_gfx_window_desc_t d = { sizeof d, KOS_GFX_ABI_VERSION, W, H, KOS_GFX_FORMAT_XRGB8888, 0, "triangle" };
    kos_gfx_window_t win;
    int32_t r = kos_gfx_open(&d, &win);
    if (r != KOS_GFX_OK) return r;

    kos_g3d_target_t target = { g_color, W, H, W * 4 };
    r = kos_g3d_init(&g_ctx, &target, g_depth, sizeof g_depth);
    if (r != KOS_GFX_OK) { kos_gfx_close(win); return r; }

    /* Camera 3 units back, 60 degree vertical field of view */
    kos_g3d_mat4_t proj, view, model;
    kos_g3d_mat4_perspective(&proj, KOS_G3D_DEG(60), KOS_FX_RATIO(W, H), KOS_FX(0.1), KOS_FX_INT(100));
    kos_g3d_mat4_translate(&view, 0, 0, KOS_FX_INT(-3));
    kos_g3d_set_projection(&g_ctx, &proj);
    kos_g3d_set_view(&g_ctx, &view);
    kos_g3d_set_cull(&g_ctx, KOS_G3D_CULL_NONE);      /* both sides of the triangle */

    kos_gfx_surface_t surface;
    kos_g3d_surface(&g_ctx, &surface);
    for (int32_t angle = 0; ; angle += KOS_G3D_DEG(2)) {
        kos_gfx_event_t ev;
        if (kos_gfx_next_event(win, &ev, 16) > 0 && ev.type == KOS_GFX_EVENT_CLOSE) break;
        kos_g3d_mat4_rotate_y(&model, angle);
        kos_g3d_set_model(&g_ctx, &model);
        kos_g3d_clear(&g_ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, 0x101828);
        kos_g3d_draw_triangles(&g_ctx, g_tri, 3);
        kos_gfx_present(win, &surface);
    }
    kos_g3d_destroy(&g_ctx);
    kos_gfx_close(win);
    return 0;
}
