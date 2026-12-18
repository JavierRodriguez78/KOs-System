/* Tests of the backend choice of libgfx3d (#44), run on the build machine
 * like the other gfx3d tests, with a simulated 3D device.
 *
 * The simulated device can be put at any stage (absent, found, failed,
 * display only, ready), with any capabilities and size limit. When it
 * draws, it hands the work to a CPU context of its own, so its pixels must
 * equal the CPU renderer's: that checks that the library passes it the
 * right matrices, culling, texture and vertices. It can also fail to open
 * or be lost after a number of calls.
 *
 * Checked: a ready device is chosen in auto and hardware mode; an absent,
 * detected-only, failed, 2D-only, incomplete or too small device gives the
 * CPU in auto mode and a clear error in hardware mode; software mode never
 * asks the device; a lost device moves an auto context to the CPU and
 * leaves a hardware context failing; device contexts are never leaked. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "g3d_internal.h"
#include "g3d_device.h"

static int g_pass, g_fail;

#define CHECK(name, cond) do { if (cond) { ++g_pass; } \
                               else { ++g_fail; printf("FAIL %s (%s:%d)\n", name, __FILE__, __LINE__); } } while (0)

#define W 64
#define H 48

/* ---- The simulated device ---------------------------------------------- */

static struct {
    g3d_device_status_t status;
    int      open_fails;
    int      lose_after;            /* calls (clear or draw) that work; -1: never lost */
    int      lost;
    int      queries, opens, closes, clears, draws;
    uint32_t open_handle;
    /* the CPU context it draws with */
    kos_g3d_context_t inner;
    uint32_t inner_depth[W * H];
    int      inner_open;
    uint32_t last_cull;     /* g3d_device_draw_t.cull of the last draw */
} sim;

static void sim_query(g3d_device_status_t* out) { ++sim.queries; *out = sim.status; }

static int32_t sim_open(const kos_g3d_target_t* target, uint32_t with_depth, uint32_t* handle) {
    ++sim.opens;
    if (sim.open_fails || sim.inner_open) return KOS_GFX_E_NO_MEMORY;   /* one context at a time */
    const kos_g3d_options_t sw = { sizeof sw, KOS_G3D_MODE_SOFTWARE, 0 };
    if (kos_g3d_init_ex(&sim.inner, target, with_depth ? sim.inner_depth : 0, sizeof sim.inner_depth, &sw, 0)
        != KOS_GFX_OK) return KOS_GFX_E_INVALID;
    sim.inner_open = 1;
    *handle = sim.open_handle = 0x5100u + (uint32_t)sim.opens;
    return KOS_GFX_OK;
}

static void sim_close(uint32_t handle) {
    ++sim.closes;
    if (handle == sim.open_handle && sim.inner_open) {
        kos_g3d_destroy(&sim.inner);
        sim.inner_open = 0;
    }
}

static int sim_alive(void) {
    if (sim.lost) return 0;
    if (sim.lose_after >= 0 && sim.clears + sim.draws >= sim.lose_after) { sim.lost = 1; return 0; }
    return 1;
}

static int32_t sim_clear(uint32_t handle, uint32_t flags, uint32_t color) {
    if (handle != sim.open_handle || !sim.inner_open) return KOS_GFX_E_HANDLE;
    if (!sim_alive()) return KOS_GFX_E_DEVICE_LOST;
    ++sim.clears;
    return kos_g3d_clear(&sim.inner, flags, color);
}

static int32_t sim_draw(uint32_t handle, const g3d_device_draw_t* d) {
    if (handle != sim.open_handle || !sim.inner_open) return KOS_GFX_E_HANDLE;
    if (!sim_alive()) return KOS_GFX_E_DEVICE_LOST;
    ++sim.draws;
    kos_g3d_mat4_t id;
    kos_g3d_mat4_identity(&id);
    kos_g3d_set_projection(&sim.inner, d->mvp);     /* mvp as given: the others identity */
    kos_g3d_set_view(&sim.inner, &id);
    kos_g3d_set_model(&sim.inner, &id);
    sim.last_cull = d->cull;
    kos_g3d_set_cull(&sim.inner, d->cull & G3D_DRAW_CULL);
    kos_g3d_set_texture_mode(&sim.inner, (d->cull & G3D_DRAW_MODULATE) ? KOS_G3D_TEXTURE_MODULATE : KOS_G3D_TEXTURE_REPLACE);
    kos_g3d_set_texture(&sim.inner, d->texture);
    if (d->indices) return kos_g3d_draw_indexed(&sim.inner, d->vertices, d->vertex_count, d->indices, d->index_count);
    return kos_g3d_draw_triangles(&sim.inner, d->vertices, d->vertex_count);
}

static g3d_device_t sim_dev = { G3D_DEVICE_INTERFACE, sim_query, sim_open, sim_close, sim_clear, sim_draw, 0 };

static void sim_reset(uint32_t stage, uint32_t caps) {
    if (sim.inner_open) kos_g3d_destroy(&sim.inner);
    memset(&sim, 0, sizeof sim);
    sim.status.stage = stage;
    sim.status.caps = caps;
    sim.status.max_size = 1024;
    strcpy(sim.status.name, "sim-gpu");
    sim.lose_after = -1;
    sim_dev.interface = G3D_DEVICE_INTERFACE;
    g3d_set_device(&sim_dev);
}

/* ---- A scene ----------------------------------------------------------- */

typedef struct {
    uint32_t color[W * H];
    uint32_t depth[W * H];
    kos_g3d_target_t t;
    kos_g3d_context_t ctx;
} Scene;

static const uint32_t k_texels[4] = { 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0x00FFFFFFu };
static const kos_g3d_texture_t k_tex = { k_texels, 2, 2, 8 };

/* A cube (indexed, its front and back textured by a second call) and a floor
   crossing the near plane (consecutive vertices), back faces culled */
static const kos_g3d_vertex_t k_cube[8] = {
    { -KOS_FX_ONE, -KOS_FX_ONE,  KOS_FX_ONE, 0, 0, 0x00FF4040u },
    {  KOS_FX_ONE, -KOS_FX_ONE,  KOS_FX_ONE, KOS_FX_ONE, 0, 0x0040FF40u },
    {  KOS_FX_ONE,  KOS_FX_ONE,  KOS_FX_ONE, KOS_FX_ONE, KOS_FX_ONE, 0x004040FFu },
    { -KOS_FX_ONE,  KOS_FX_ONE,  KOS_FX_ONE, 0, KOS_FX_ONE, 0x00FFFF40u },
    { -KOS_FX_ONE, -KOS_FX_ONE, -KOS_FX_ONE, KOS_FX_ONE, 0, 0x00FF40FFu },
    {  KOS_FX_ONE, -KOS_FX_ONE, -KOS_FX_ONE, 0, 0, 0x0040FFFFu },
    {  KOS_FX_ONE,  KOS_FX_ONE, -KOS_FX_ONE, 0, KOS_FX_ONE, 0x00808080u },
    { -KOS_FX_ONE,  KOS_FX_ONE, -KOS_FX_ONE, KOS_FX_ONE, KOS_FX_ONE, 0x00C0C0C0u },
};
static const uint16_t k_faces[36] = {
    0, 1, 2, 0, 2, 3,  5, 4, 7, 5, 7, 6,  4, 0, 3, 4, 3, 7,
    1, 5, 6, 1, 6, 2,  3, 2, 6, 3, 6, 7,  4, 5, 1, 4, 1, 0,
};
static const kos_g3d_vertex_t k_floor[6] = {
    { -KOS_FX_INT(6), -KOS_FX_INT(2), -KOS_FX_INT(20), 0, 0, 0x00306030u },
    {  KOS_FX_INT(6), -KOS_FX_INT(2),  KOS_FX_INT(8),  0, 0, 0x00306030u },
    {  KOS_FX_INT(6), -KOS_FX_INT(2), -KOS_FX_INT(20), 0, 0, 0x00306030u },
    { -KOS_FX_INT(6), -KOS_FX_INT(2), -KOS_FX_INT(20), 0, 0, 0x00603030u },
    { -KOS_FX_INT(6), -KOS_FX_INT(2),  KOS_FX_INT(8),  0, 0, 0x00603030u },
    {  KOS_FX_INT(6), -KOS_FX_INT(2),  KOS_FX_INT(8),  0, 0, 0x00603030u },
};

static int32_t scene_init(Scene* s, uint32_t mode, kos_g3d_backend_info_t* info) {
    memset(s->color, 0xAB, sizeof s->color);
    s->t.pixels = s->color;
    s->t.width = W;
    s->t.height = H;
    s->t.stride = W * 4;
    const kos_g3d_options_t o = { sizeof o, mode, 0 };
    return kos_g3d_init_ex(&s->ctx, &s->t, s->depth, sizeof s->depth, &o, info);
}

/* One frame; returns the first error, or KOS_GFX_OK */
static int32_t scene_frame(Scene* s, int32_t angle) {
    int32_t rc, first = KOS_GFX_OK;
#define STEP(call) do { rc = (call); if (rc != KOS_GFX_OK && first == KOS_GFX_OK) first = rc; } while (0)
    kos_g3d_mat4_t p, v, m, rx, ry;
    kos_g3d_mat4_perspective(&p, KOS_G3D_DEG(60), KOS_FX_RATIO(W, H), KOS_FX(0.5), KOS_FX_INT(40));
    kos_g3d_mat4_translate(&v, 0, 0, -KOS_FX_INT(5));
    kos_g3d_mat4_rotate_y(&ry, angle);
    kos_g3d_mat4_rotate_x(&rx, angle / 3);
    kos_g3d_mat4_mul(&m, &rx, &ry);
    STEP(kos_g3d_set_projection(&s->ctx, &p));
    STEP(kos_g3d_set_view(&s->ctx, &v));
    STEP(kos_g3d_clear(&s->ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, 0x00101820u));
    kos_g3d_mat4_t id;
    kos_g3d_mat4_identity(&id);
    STEP(kos_g3d_set_model(&s->ctx, &id));
    STEP(kos_g3d_set_cull(&s->ctx, KOS_G3D_CULL_NONE));
    STEP(kos_g3d_set_texture(&s->ctx, 0));
    STEP(kos_g3d_draw_triangles(&s->ctx, k_floor, 6));
    STEP(kos_g3d_set_model(&s->ctx, &m));
    STEP(kos_g3d_set_cull(&s->ctx, KOS_G3D_CULL_BACK));
    STEP(kos_g3d_draw_indexed(&s->ctx, k_cube, 8, k_faces + 12, 24));
    STEP(kos_g3d_set_texture(&s->ctx, &k_tex));          /* the front and back faces */
    STEP(kos_g3d_draw_indexed(&s->ctx, k_cube, 8, k_faces, 12));
#undef STEP
    return first;
}

static Scene g_ref, g_s;

/* The CPU's picture of frame `angle`, with no device installed */
static void reference(int32_t angle) {
    const g3d_device_t* keep = g3d_get_device();
    g3d_set_device(0);
    scene_init(&g_ref, KOS_G3D_MODE_SOFTWARE, 0);
    scene_frame(&g_ref, angle);
    kos_g3d_destroy(&g_ref.ctx);
    g3d_set_device(keep);
}

static int same_picture(void) { return memcmp(g_ref.color, g_s.color, sizeof g_ref.color) == 0; }

static kos_g3d_backend_info_t new_info(void) {
    kos_g3d_backend_info_t i;
    memset(&i, 0x5A, sizeof i);
    i.struct_size = sizeof i;
    return i;
}

/* ---- Tests ------------------------------------------------------------- */

static void test_select_table(void) {
    const kos_g3d_target_t t = { g_s.color, W, H, W * 4 };
    struct { uint32_t stage, caps, max, iface, reason; } rows[] = {
        { G3D_STAGE_ABSENT,       0x0F, 1024, 1, KOS_G3D_REASON_NO_DEVICE },
        { G3D_STAGE_FOUND,        0x0F, 1024, 1, KOS_G3D_REASON_NOT_STARTED },
        { G3D_STAGE_FAILED,       0x0F, 1024, 1, KOS_G3D_REASON_NOT_STARTED },
        { 77,                     0x0F, 1024, 1, KOS_G3D_REASON_NOT_STARTED },
        { G3D_STAGE_DISPLAY_ONLY, 0x0F, 1024, 1, KOS_G3D_REASON_DISPLAY_ONLY },
        { G3D_STAGE_READY_3D,     0x0E, 1024, 1, KOS_G3D_REASON_MISSING_CAPS },
        { G3D_STAGE_READY_3D,     0x0D, 1024, 1, KOS_G3D_REASON_MISSING_CAPS },
        { G3D_STAGE_READY_3D,     0x0B, 1024, 1, KOS_G3D_REASON_MISSING_CAPS },
        { G3D_STAGE_READY_3D,     0x07, 1024, 1, KOS_G3D_REASON_MISSING_CAPS },
        { G3D_STAGE_READY_3D,     0x0F, H,    1, KOS_G3D_REASON_TARGET_TOO_LARGE },
        { G3D_STAGE_READY_3D,     0x0F, W,    1, KOS_G3D_REASON_DEVICE_READY },
        { G3D_STAGE_READY_3D,     0xFF, 1024, 1, KOS_G3D_REASON_DEVICE_READY },
        { G3D_STAGE_READY_3D,     0x0F, 1024, 2, KOS_G3D_REASON_INTERFACE },
    };
    for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
        g3d_device_status_t st;
        memset(&st, 0, sizeof st);
        st.stage = rows[i].stage;
        st.caps = rows[i].caps;
        st.max_size = rows[i].max;
        const int usable = rows[i].reason == KOS_G3D_REASON_DEVICE_READY;
        uint32_t r = 0;
        uint32_t b = g3d_select(KOS_G3D_MODE_AUTO, &st, rows[i].iface, &t, &r);
        CHECK("select auto", b == (usable ? KOS_G3D_BACKEND_DEVICE : KOS_G3D_BACKEND_CPU) && r == rows[i].reason);
        b = g3d_select(KOS_G3D_MODE_HARDWARE, &st, rows[i].iface, &t, &r);
        CHECK("select hardware", b == (usable ? KOS_G3D_BACKEND_DEVICE : KOS_G3D_BACKEND_NONE) && r == rows[i].reason);
        b = g3d_select(KOS_G3D_MODE_SOFTWARE, &st, rows[i].iface, &t, &r);
        CHECK("select software", b == KOS_G3D_BACKEND_CPU && r == KOS_G3D_REASON_SOFTWARE_MODE);
    }
    uint32_t r = 0;
    CHECK("select, no device", g3d_select(KOS_G3D_MODE_AUTO, 0, 0, &t, &r) == KOS_G3D_BACKEND_CPU &&
                               r == KOS_G3D_REASON_NO_DEVICE);
    CHECK("select hardware, no device", g3d_select(KOS_G3D_MODE_HARDWARE, 0, 0, &t, &r) == KOS_G3D_BACKEND_NONE &&
                                        r == KOS_G3D_REASON_NO_DEVICE);
}

static void test_no_device(void) {
    g3d_set_device(0);
    reference(1000);
    kos_g3d_backend_info_t i = new_info();
    /* kos_g3d_init, as every program before version 2 calls it */
    g_s.t = (kos_g3d_target_t){ g_s.color, W, H, W * 4 };
    CHECK("init", kos_g3d_init(&g_s.ctx, &g_s.t, g_s.depth, sizeof g_s.depth) == KOS_GFX_OK);
    CHECK("init: info", kos_g3d_backend_info(&g_s.ctx, &i) == KOS_GFX_OK && i.backend == KOS_G3D_BACKEND_CPU &&
                        i.mode == KOS_G3D_MODE_AUTO && i.reason == KOS_G3D_REASON_NO_DEVICE &&
                        i.device_caps == 0 && i.device_name[0] == 0);
    CHECK("init: draws", scene_frame(&g_s, 1000) == KOS_GFX_OK && same_picture());
    kos_g3d_destroy(&g_s.ctx);

    i = new_info();
    CHECK("software", scene_init(&g_s, KOS_G3D_MODE_SOFTWARE, &i) == KOS_GFX_OK &&
                      i.backend == KOS_G3D_BACKEND_CPU && i.reason == KOS_G3D_REASON_SOFTWARE_MODE);
    kos_g3d_destroy(&g_s.ctx);

    i = new_info();
    CHECK("hardware fails", scene_init(&g_s, KOS_G3D_MODE_HARDWARE, &i) == KOS_GFX_E_UNAVAILABLE);
    CHECK("hardware: why", i.backend == KOS_G3D_BACKEND_NONE && i.mode == KOS_G3D_MODE_HARDWARE &&
                           i.reason == KOS_G3D_REASON_NO_DEVICE);
    CHECK("hardware: context unusable", kos_g3d_clear(&g_s.ctx, KOS_G3D_CLEAR_COLOR, 0) == KOS_GFX_E_INVALID &&
                                        kos_g3d_backend_info(&g_s.ctx, &i) == KOS_GFX_E_INVALID);
}

static void test_ready_device(void) {
    reference(2500);
    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED);
    kos_g3d_backend_info_t i = new_info();
    CHECK("auto: device", scene_init(&g_s, KOS_G3D_MODE_AUTO, &i) == KOS_GFX_OK &&
                          i.backend == KOS_G3D_BACKEND_DEVICE && i.reason == KOS_G3D_REASON_DEVICE_READY &&
                          i.device_caps == KOS_G3D_CAPS_REQUIRED && strcmp(i.device_name, "sim-gpu") == 0);
    CHECK("auto: one context", sim.opens == 1 && sim.closes == 0);
    CHECK("auto: frame", scene_frame(&g_s, 2500) == KOS_GFX_OK);
    CHECK("auto: drawn by the device", sim.clears == 1 && sim.draws == 3);
    CHECK("auto: same picture as the CPU", same_picture());
    unsigned drawn = 0, textured = 0;
    for (unsigned k = 0; k < W * H; ++k) {
        drawn += g_s.color[k] != 0x00101820u;
        textured += g_s.color[k] == 0x00FFFFFFu || g_s.color[k] == 0x0000FF00u;
    }
    CHECK("auto: the picture is not empty", drawn > W * H / 4 && textured > 20);
    CHECK("auto: CPU idle", g_s.ctx.stats_triangles == 0);
    /* The same rejections as the CPU: nothing reaches the device */
    const uint16_t bad[3] = { 0, 1, 8 };
    CHECK("bad index", kos_g3d_draw_indexed(&g_s.ctx, k_cube, 8, bad, 3) == KOS_GFX_E_INVALID);
    CHECK("bad count", kos_g3d_draw_triangles(&g_s.ctx, k_floor, 5) == KOS_GFX_E_INVALID);
    CHECK("bad clear", kos_g3d_clear(&g_s.ctx, 0x10, 0) == KOS_GFX_E_UNSUPPORTED);
    CHECK("not sent", sim.clears == 1 && sim.draws == 3);
    /* init again without destroy (cube3d does) releases the old context */
    CHECK("init again", scene_init(&g_s, KOS_G3D_MODE_AUTO, 0) == KOS_GFX_OK && sim.opens == 2 && sim.closes == 1);
    kos_g3d_destroy(&g_s.ctx);
    CHECK("destroy closes", sim.closes == 2 && !sim.inner_open);
    kos_g3d_destroy(&g_s.ctx);
    CHECK("destroy twice", sim.closes == 2);

    i = new_info();
    CHECK("hardware: device", scene_init(&g_s, KOS_G3D_MODE_HARDWARE, &i) == KOS_GFX_OK &&
                              i.backend == KOS_G3D_BACKEND_DEVICE && i.mode == KOS_G3D_MODE_HARDWARE);
    CHECK("hardware: frame", scene_frame(&g_s, 2500) == KOS_GFX_OK && same_picture());
    kos_g3d_destroy(&g_s.ctx);

    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED);
    i = new_info();
    CHECK("software: CPU", scene_init(&g_s, KOS_G3D_MODE_SOFTWARE, &i) == KOS_GFX_OK &&
                           i.backend == KOS_G3D_BACKEND_CPU && i.reason == KOS_G3D_REASON_SOFTWARE_MODE);
    CHECK("software: frame", scene_frame(&g_s, 2500) == KOS_GFX_OK && same_picture());
    CHECK("software: device never asked", sim.queries == 0 && sim.opens == 0 && sim.draws == 0);
    kos_g3d_destroy(&g_s.ctx);
}

/* KOS_G3D_TEXTURE_MODULATE: sent to a device that has KOS_G3D_CAP_MODULATE,
   refused on one without it, always there on the CPU */
static void tinted_frame(Scene* s) {
    scene_frame(s, 2500);
    kos_g3d_set_texture_mode(&s->ctx, KOS_G3D_TEXTURE_MODULATE);
    kos_g3d_clear(&s->ctx, KOS_G3D_CLEAR_DEPTH, 0);            /* at the same depth they would not pass */
    kos_g3d_draw_indexed(&s->ctx, k_cube, 8, k_faces, 12);     /* the textured faces again, tinted */
}

static void test_modulate_device(void) {
    const g3d_device_t* keep = g3d_get_device();
    g3d_set_device(0);
    scene_init(&g_ref, KOS_G3D_MODE_SOFTWARE, 0);
    tinted_frame(&g_ref);
    kos_g3d_destroy(&g_ref.ctx);
    g3d_set_device(keep);

    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED | KOS_G3D_CAP_MODULATE);
    CHECK("modulate: device with the capability", scene_init(&g_s, KOS_G3D_MODE_AUTO, 0) == KOS_GFX_OK &&
                                                  g_s.ctx.backend == KOS_G3D_BACKEND_DEVICE);
    tinted_frame(&g_s);
    CHECK("modulate: the device is told (G3D_DRAW_MODULATE with the culling)",
          sim.draws == 4 && sim.clears == 2 && sim.last_cull == (G3D_DRAW_MODULATE | KOS_G3D_CULL_BACK));
    CHECK("modulate: the device's picture is the CPU's", same_picture());
    kos_g3d_destroy(&g_s.ctx);
    reference(2500);                                /* untinted */
    CHECK("modulate: and the tint shows (it differs from the untinted frame)", !same_picture());

    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED);
    scene_init(&g_s, KOS_G3D_MODE_AUTO, 0);
    CHECK("modulate: refused on a device without the capability, the mode unchanged",
          kos_g3d_set_texture_mode(&g_s.ctx, KOS_G3D_TEXTURE_MODULATE) == KOS_GFX_E_UNSUPPORTED &&
          kos_g3d_set_texture_mode(&g_s.ctx, KOS_G3D_TEXTURE_REPLACE) == KOS_GFX_OK &&
          !(g_s.ctx.cull & G3D_STATE_MODULATE));
    scene_frame(&g_s, 2500);
    CHECK("modulate: replace still reaches that device without the bit", sim.last_cull == KOS_G3D_CULL_BACK);
    kos_g3d_destroy(&g_s.ctx);
}

/* A device that cannot draw: auto gives the CPU, hardware a clear error */
static void unusable(const char* name, uint32_t reason) {
    char label[96];
    reference(4000);
    kos_g3d_backend_info_t i = new_info();
    snprintf(label, sizeof label, "%s: auto gives the CPU", name);
    CHECK(label, scene_init(&g_s, KOS_G3D_MODE_AUTO, &i) == KOS_GFX_OK && i.backend == KOS_G3D_BACKEND_CPU &&
                 i.reason == reason);
    snprintf(label, sizeof label, "%s: the CPU draws", name);
    CHECK(label, scene_frame(&g_s, 4000) == KOS_GFX_OK && same_picture() && sim.draws == 0 && sim.clears == 0);
    kos_g3d_destroy(&g_s.ctx);
    i = new_info();
    snprintf(label, sizeof label, "%s: hardware refused", name);
    CHECK(label, scene_init(&g_s, KOS_G3D_MODE_HARDWARE, &i) == KOS_GFX_E_UNAVAILABLE &&
                 i.backend == KOS_G3D_BACKEND_NONE && i.reason == reason);
    snprintf(label, sizeof label, "%s: no context left open", name);
    CHECK(label, sim.closes == 0 && !sim.inner_open && sim.opens == (sim.open_fails ? 2 : 0));
}

static void test_unusable_devices(void) {
    sim_reset(G3D_STAGE_ABSENT, 0);
    unusable("absent", KOS_G3D_REASON_NO_DEVICE);
    sim_reset(G3D_STAGE_FOUND, 0);                  /* PCI found: not enough */
    unusable("found only", KOS_G3D_REASON_NOT_STARTED);
    sim_reset(G3D_STAGE_FAILED, KOS_G3D_CAPS_REQUIRED);
    unusable("driver failed", KOS_G3D_REASON_NOT_STARTED);
    sim_reset(G3D_STAGE_DISPLAY_ONLY, 0);           /* a 2D framebuffer */
    unusable("2D only", KOS_G3D_REASON_DISPLAY_ONLY);
    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAP_TRIANGLES);
    unusable("triangles only", KOS_G3D_REASON_MISSING_CAPS);
    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED & ~KOS_G3D_CAP_TEXTURES);
    unusable("no textures", KOS_G3D_REASON_MISSING_CAPS);
    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED);
    sim.status.max_size = 32;
    unusable("too small", KOS_G3D_REASON_TARGET_TOO_LARGE);
    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED);
    sim.open_fails = 1;
    unusable("open fails", KOS_G3D_REASON_OPEN_FAILED);
    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED);
    sim_dev.interface = 99;
    unusable("other interface", KOS_G3D_REASON_INTERFACE);
    CHECK("other interface: never queried", sim.queries == 0 && sim.opens == 0);
    sim_dev.interface = G3D_DEVICE_INTERFACE;
}

static int depth_all_far(const Scene* s) {
    for (unsigned k = 0; k < W * H; ++k) if (s->depth[k] != 0xFFFFFFFFu) return 0;
    return 1;
}

static void test_loss_auto(void) {
    /* Lost at each call of a frame: clear, then each of the three draws */
    for (int after = 0; after <= 3; ++after) {
        reference(6000 + after);
        sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED);
        CHECK("loss auto: device", scene_init(&g_s, KOS_G3D_MODE_AUTO, 0) == KOS_GFX_OK &&
                                   g_s.ctx.backend == KOS_G3D_BACKEND_DEVICE);
        memset(g_s.depth, 0, sizeof g_s.depth);     /* stale: never drawn by the CPU */
        sim.lose_after = after;
        CHECK("loss auto: reported once", scene_frame(&g_s, 6000 + after) == KOS_GFX_E_DEVICE_LOST);
        kos_g3d_backend_info_t i = new_info();
        CHECK("loss auto: on the CPU now", kos_g3d_backend_info(&g_s.ctx, &i) == KOS_GFX_OK &&
                                           i.backend == KOS_G3D_BACKEND_CPU && i.mode == KOS_G3D_MODE_AUTO &&
                                           i.reason == KOS_G3D_REASON_DEVICE_LOST);
        CHECK("loss auto: device closed", sim.closes == 1 && !sim.inner_open);
        const int calls = sim.clears + sim.draws;
        CHECK("loss auto: frame again", scene_frame(&g_s, 6000 + after) == KOS_GFX_OK && same_picture());
        CHECK("loss auto: device left alone", sim.clears + sim.draws == calls);
        kos_g3d_destroy(&g_s.ctx);
        CHECK("loss auto: no second close", sim.closes == 1);
    }
}

/* At the moment of the loss, the CPU's depth buffer starts clear */
static void test_loss_depth(void) {
    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED);
    CHECK("loss depth: device", scene_init(&g_s, KOS_G3D_MODE_AUTO, 0) == KOS_GFX_OK);
    memset(g_s.depth, 0, sizeof g_s.depth);
    sim.lose_after = 1;
    CHECK("loss depth: clear on the device", kos_g3d_clear(&g_s.ctx, KOS_G3D_CLEAR_DEPTH, 0) == KOS_GFX_OK &&
                                             !depth_all_far(&g_s));
    CHECK("loss depth: lost", kos_g3d_draw_triangles(&g_s.ctx, k_floor, 6) == KOS_GFX_E_DEVICE_LOST);
    CHECK("loss depth: CPU depth cleared", depth_all_far(&g_s));
    kos_g3d_destroy(&g_s.ctx);
}

static void test_loss_hardware(void) {
    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED);
    CHECK("loss hw: device", scene_init(&g_s, KOS_G3D_MODE_HARDWARE, 0) == KOS_GFX_OK);
    CHECK("loss hw: frame", scene_frame(&g_s, 7000) == KOS_GFX_OK);
    sim.lose_after = sim.clears + sim.draws + 1;    /* the clear works, the first draw finds it lost */
    CHECK("loss hw: reported", scene_frame(&g_s, 7000) == KOS_GFX_E_DEVICE_LOST);
    CHECK("loss hw: closed", sim.closes == 1);
    kos_g3d_mat4_t id;
    kos_g3d_mat4_identity(&id);
    CHECK("loss hw: state still set", kos_g3d_set_model(&g_s.ctx, &id) == KOS_GFX_OK &&
                                      kos_g3d_set_cull(&g_s.ctx, KOS_G3D_CULL_NONE) == KOS_GFX_OK &&
                                      kos_g3d_set_texture(&g_s.ctx, &k_tex) == KOS_GFX_OK);
    const int calls = sim.clears + sim.draws;
    memcpy(g_ref.color, g_s.color, sizeof g_ref.color);
    CHECK("loss hw: clear fails", kos_g3d_clear(&g_s.ctx, KOS_G3D_CLEAR_COLOR, 0x123456) == KOS_GFX_E_DEVICE_LOST);
    CHECK("loss hw: draw fails", kos_g3d_draw_triangles(&g_s.ctx, k_floor, 6) == KOS_GFX_E_DEVICE_LOST &&
                                 kos_g3d_draw_indexed(&g_s.ctx, k_cube, 8, k_faces, 36) == KOS_GFX_E_DEVICE_LOST);
    CHECK("loss hw: no CPU fallback", same_picture() && g_s.ctx.stats_triangles == 0 &&
                                      sim.clears + sim.draws == calls);
    kos_g3d_backend_info_t i = new_info();
    CHECK("loss hw: info", kos_g3d_backend_info(&g_s.ctx, &i) == KOS_GFX_OK && i.backend == KOS_G3D_BACKEND_DEVICE &&
                           i.reason == KOS_G3D_REASON_DEVICE_LOST && i.device_name[0] == 0);
    kos_g3d_destroy(&g_s.ctx);
    CHECK("loss hw: destroy, no second close", sim.closes == 1);
    /* The driver now reports the device failed: hardware mode is refused */
    sim.status.stage = G3D_STAGE_FAILED;
    i = new_info();
    CHECK("loss hw: init again refused", scene_init(&g_s, KOS_G3D_MODE_HARDWARE, &i) == KOS_GFX_E_UNAVAILABLE &&
                                         i.reason == KOS_G3D_REASON_NOT_STARTED);
}

static void test_options_and_info(void) {
    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED);
    kos_g3d_options_t o = { sizeof o, 3, 0 };
    kos_g3d_backend_info_t i = new_info();
    g_s.t = (kos_g3d_target_t){ g_s.color, W, H, W * 4 };
    CHECK("unknown mode", kos_g3d_init_ex(&g_s.ctx, &g_s.t, 0, 0, &o, &i) == KOS_GFX_E_UNSUPPORTED &&
                          i.backend == KOS_G3D_BACKEND_NONE && sim.opens == 0);
    o.mode = KOS_G3D_MODE_AUTO;
    o.flags = 2;
    CHECK("unknown flag", kos_g3d_init_ex(&g_s.ctx, &g_s.t, 0, 0, &o, 0) == KOS_GFX_E_UNSUPPORTED);
    o.struct_size = 8;                              /* built before `flags`: read as 0 */
    CHECK("short options", kos_g3d_init_ex(&g_s.ctx, &g_s.t, 0, 0, &o, 0) == KOS_GFX_OK &&
                           g_s.ctx.backend == KOS_G3D_BACKEND_DEVICE);
    kos_g3d_destroy(&g_s.ctx);
    o.struct_size = 4;
    CHECK("options too short", kos_g3d_init_ex(&g_s.ctx, &g_s.t, 0, 0, &o, 0) == KOS_GFX_E_INVALID);
    /* A bad target is refused before the device is asked */
    kos_g3d_target_t bad = g_s.t;
    bad.stride = 3;
    CHECK("bad target", kos_g3d_init_ex(&g_s.ctx, &bad, 0, 0, 0, 0) == KOS_GFX_E_INVALID && sim.queries == 1);
    /* info: only struct_size bytes are written */
    struct { kos_g3d_backend_info_t i; unsigned char guard[8]; } buf;
    memset(&buf, 0xEE, sizeof buf);
    buf.i.struct_size = 16;
    CHECK("short info", kos_g3d_init_ex(&g_s.ctx, &g_s.t, 0, 0, 0, &buf.i) == KOS_GFX_OK);
    kos_g3d_backend_info_t* bi = &buf.i;
    int untouched = 1;
    for (unsigned k = 16; k < sizeof buf; ++k) untouched &= ((unsigned char*)&buf)[k] == 0xEE;
    CHECK("short info: filled", bi->backend == KOS_G3D_BACKEND_DEVICE && bi->reason == KOS_G3D_REASON_DEVICE_READY);
    CHECK("short info: nothing past it", untouched);
    kos_g3d_destroy(&g_s.ctx);
    buf.i.struct_size = 12;
    CHECK("info too short", kos_g3d_init_ex(&g_s.ctx, &g_s.t, 0, 0, 0, &buf.i) == KOS_GFX_E_INVALID);
    /* a long name is cut and terminated */
    memset(sim.status.name, 'x', sizeof sim.status.name);
    i = new_info();
    CHECK("long name", kos_g3d_init_ex(&g_s.ctx, &g_s.t, 0, 0, 0, &i) == KOS_GFX_OK &&
                       strlen(i.device_name) == sizeof i.device_name - 1);
    kos_g3d_destroy(&g_s.ctx);
    /* the reasons all have their own text */
    for (uint32_t r = 0; r <= KOS_G3D_REASON_INTERFACE; ++r) {
        CHECK("reason text", strcmp(kos_g3d_reason_text(r), "unknown") != 0);
        for (uint32_t q = 0; q < r; ++q) CHECK("reason text unique", strcmp(kos_g3d_reason_text(r), kos_g3d_reason_text(q)) != 0);
    }
    CHECK("reason text, unknown", strcmp(kos_g3d_reason_text(1000), "unknown") == 0);
    g3d_set_device(0);
}

/* ---- Frames left to the device (#52) ----------------------------------- */

static int      g_shown_by_device, g_shown_from_memory;
static int32_t  g_present_result;
static const void* g_shown_pixels;
static uint32_t g_open_flags, g_shown_window;

/* The library's own is weak, as in a program */
int32_t kos_gfx_present(kos_gfx_window_t window, const kos_gfx_surface_t* surface) {
    ++g_shown_from_memory;
    g_shown_window = window;
    g_shown_pixels = surface->pixels;
    return KOS_GFX_OK;
}
static int32_t sim_present(uint32_t handle, kos_gfx_window_t window) {
    if (handle != sim.open_handle) return KOS_GFX_E_HANDLE;
    ++g_shown_by_device;
    g_shown_window = window;
    return g_present_result;
}
static int32_t flags_open(const kos_g3d_target_t* target, uint32_t flags, uint32_t* handle) {
    g_open_flags = flags;
    return sim_open(target, flags & G3D_OPEN_DEPTH, handle);
}

static void test_device_pixels(void) {
    static Scene s;
    const kos_g3d_target_t target = { s.color, W, H, W * 4 };
    kos_g3d_options_t o = { sizeof o, KOS_G3D_MODE_AUTO, KOS_G3D_FLAG_DEVICE_PIXELS };
    kos_g3d_backend_info_t info;
    memset(&info, 0, sizeof info);
    info.struct_size = sizeof info;
    const uint32_t extra[3] = { 0, KOS_G3D_CAP_PRESENT, KOS_G3D_CAP_PRESENT | KOS_G3D_CAP_NO_COPY };
    for (int k = 0; k < 3; ++k) for (uint32_t flag = 0; flag < 2; ++flag) {
        sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED | extra[k]);
        sim_dev.open = flags_open;
        sim_dev.present = k ? sim_present : 0;              /* an older device has none */
        g_shown_by_device = g_shown_from_memory = 0;
        g_present_result = KOS_GFX_OK;
        o.flags = flag;
        memset(&s.ctx, 0, sizeof s.ctx);
        CHECK("flag accepted", kos_g3d_init_ex(&s.ctx, &target, s.depth, sizeof s.depth, &o, &info) == KOS_GFX_OK);
        CHECK("flag reaches a device that knows it", g_open_flags == (G3D_OPEN_DEPTH | (flag && k ? G3D_OPEN_DEVICE_PIXELS : 0)));
        CHECK("route", info.frames == (flag && k == 2 ? KOS_G3D_FRAMES_DEVICE : KOS_G3D_FRAMES_COPIED));
        info.frames = 99;
        CHECK("route later", kos_g3d_backend_info(&s.ctx, &info) == KOS_GFX_OK && info.reason == KOS_G3D_REASON_DEVICE_READY &&
              info.frames == (flag && k == 2 ? KOS_G3D_FRAMES_DEVICE : KOS_G3D_FRAMES_COPIED));
        CHECK("present", kos_g3d_present(&s.ctx, 0x77) == KOS_GFX_OK && g_shown_window == 0x77);
        CHECK("who shows it", g_shown_by_device == (flag && k ? 1 : 0) && g_shown_from_memory == 1 - g_shown_by_device);
        if (flag && k) {
            g_present_result = KOS_GFX_E_HANDLE;            /* a bad window: the device stays */
            CHECK("window error", kos_g3d_present(&s.ctx, 1) == KOS_GFX_E_HANDLE && s.ctx.backend == KOS_G3D_BACKEND_DEVICE);
            g_present_result = KOS_GFX_E_DEVICE_LOST;       /* found out at present */
            CHECK("lost", kos_g3d_present(&s.ctx, 1) == KOS_GFX_E_DEVICE_LOST && s.ctx.backend == KOS_G3D_BACKEND_CPU && sim.closes == 1);
            CHECK("lost: from memory", kos_g3d_present(&s.ctx, 2) == KOS_GFX_OK && g_shown_from_memory == 1 && g_shown_pixels == s.color);
            CHECK("lost: route", kos_g3d_backend_info(&s.ctx, &info) == KOS_GFX_OK && info.frames == KOS_G3D_FRAMES_MEMORY &&
                  info.reason == KOS_G3D_REASON_DEVICE_LOST);
        }
        kos_g3d_destroy(&s.ctx);
    }
    /* Hardware mode: lost for good */
    sim_reset(G3D_STAGE_READY_3D, KOS_G3D_CAPS_REQUIRED | KOS_G3D_CAP_PRESENT);
    o.mode = KOS_G3D_MODE_HARDWARE;
    o.flags = KOS_G3D_FLAG_DEVICE_PIXELS;
    CHECK("hardware", kos_g3d_init_ex(&s.ctx, &target, 0, 0, &o, 0) == KOS_GFX_OK && g_open_flags == G3D_OPEN_DEVICE_PIXELS);
    g_present_result = KOS_GFX_E_DEVICE_LOST;
    CHECK("hardware lost", kos_g3d_present(&s.ctx, 1) == KOS_GFX_E_DEVICE_LOST && kos_g3d_present(&s.ctx, 1) == KOS_GFX_E_DEVICE_LOST);
    kos_g3d_destroy(&s.ctx);
    CHECK("destroyed", kos_g3d_present(&s.ctx, 1) == KOS_GFX_E_INVALID && kos_g3d_present(0, 1) == KOS_GFX_E_INVALID);
    /* The CPU, with or without the flag; info of a version 2 program */
    o.mode = KOS_G3D_MODE_SOFTWARE;
    struct { kos_g3d_backend_info_t i; } old;
    memset(&old, 0x5A, sizeof old);
    old.i.struct_size = 13 * 4;
    CHECK("cpu", kos_g3d_init_ex(&s.ctx, &target, s.depth, sizeof s.depth, &o, &old.i) == KOS_GFX_OK &&
          old.i.backend == KOS_G3D_BACKEND_CPU && old.i.frames == 0x5A5A5A5Au);
    g_shown_from_memory = 0;
    CHECK("cpu present", kos_g3d_present(&s.ctx, 3) == KOS_GFX_OK && g_shown_from_memory == 1);
    kos_g3d_destroy(&s.ctx);
    sim_dev.open = sim_open;
    sim_dev.present = 0;
}

int main(void) {
    test_select_table();
    test_no_device();
    test_ready_device();
    test_modulate_device();
    test_unusable_devices();
    test_loss_auto();
    test_loss_depth();
    test_loss_hardware();
    test_options_and_info();
    test_device_pixels();
    printf("gfx3d backend tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
