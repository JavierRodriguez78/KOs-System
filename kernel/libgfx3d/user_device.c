/* libgfx3d's 3D device in an isolated (Ring 3) program: a g3d_device_t whose
 * calls are system calls (g3d_user.h). kcc-user compiles it with every
 * program that includes <kos/gfx3d.h>; native protected demos can link this
 * same adapter using the normal i386 syscall wrapper. On a kernel without
 * these calls, query() says there is no device and the CPU draws. */

#include <kos/user_syscall.h>
#include "g3d_device.h"
#include "g3d_user.h"

#ifdef KOS_G3D_RING3_NATIVE
#define G3D_USER_CALL(op,a,b,c) kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,op),a,b,c)
#else
#define G3D_USER_CALL(op,a,b,c) __builtin_kos_syscall((KOS_SC_ABI_VERSION << 16) | (op),a,b,c)
#endif

static int32_t user_call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    for (;;) {
        const int32_t r = G3D_USER_CALL(op,a,b,c);
        if (r != KOS_SC_E_AGAIN) return r;
        G3D_USER_CALL(KOS_SC_YIELD,0,0,0);
    }
}

static int32_t user_result(int32_t r) {
    switch (r) {
    case KOS_SC_E_IO:          return KOS_GFX_E_DEVICE_LOST;
    case KOS_SC_E_HANDLE:      return KOS_GFX_E_HANDLE;
    case KOS_SC_E_UNAVAILABLE: return KOS_GFX_E_UNAVAILABLE;
    case KOS_SC_E_UNSUPPORTED: return KOS_GFX_E_UNSUPPORTED;
    case KOS_SC_E_MEMORY:      return KOS_GFX_E_NO_MEMORY;
    case KOS_SC_E_CAPACITY:    return KOS_GFX_E_LIMIT;
    default:                   return r >= 0 ? KOS_GFX_OK : KOS_GFX_E_INVALID;
    }
}

/* The targets of the open contexts, for the frames that come back */
static struct { uint32_t handle; kos_g3d_target_t target; } g_open[G3D_USER_CONTEXTS];

static void user_query(g3d_device_status_t* out) {
    if (user_call(KOS_SC_G3D_QUERY, (uint32_t)out, sizeof *out, 0) < 0) out->stage = G3D_STAGE_ABSENT;
}

static int32_t user_open(const kos_g3d_target_t* target, uint32_t flags, uint32_t* handle) {
    uint32_t slot = 0;
    /* The program wants to see each draw in its buffer: the CPU does that */
    if (!(flags & G3D_OPEN_DEVICE_PIXELS)) return KOS_GFX_E_UNSUPPORTED;
    while (slot < G3D_USER_CONTEXTS && g_open[slot].handle) ++slot;
    if (slot == G3D_USER_CONTEXTS) return KOS_GFX_E_LIMIT;
    g3d_user_open_t o;
    o.struct_size = sizeof o;
    o.flags = flags & G3D_OPEN_DEPTH;
    o.target = *target;
    o.handle = 0;
    const int32_t r = user_call(KOS_SC_G3D_OPEN, (uint32_t)&o, sizeof o, 0);
    if (r < 0) return user_result(r);
    g_open[slot].handle = o.handle;
    g_open[slot].target = *target;
    *handle = o.handle;
    return KOS_GFX_OK;
}

static void user_close(uint32_t handle) {
    for (uint32_t i = 0; i < G3D_USER_CONTEXTS; ++i)
        if (g_open[i].handle == handle) g_open[i].handle = 0;
    user_call(KOS_SC_G3D_CLOSE, handle, 0, 0);
}

static int32_t user_clear(uint32_t handle, uint32_t flags, uint32_t color) {
    return user_result(user_call(KOS_SC_G3D_CLEAR, handle, flags, color));
}

static int32_t user_draw(uint32_t handle, const g3d_device_draw_t* draw) {
    g3d_user_draw_t d;
    const uint32_t total = draw->indices ? draw->index_count : draw->vertex_count;
    d.struct_size = sizeof d;
    d.cull = draw->cull;
    d.textured = draw->texture != 0;
    if (draw->texture) d.texture = *draw->texture;
    d.vertices = draw->vertices;
    d.vertex_count = draw->vertex_count;
    d.indices = 0;
    d.index_count = 0;
    d.mvp = *draw->mvp;
    for (uint32_t first = 0; first < total; first += G3D_USER_MAX_CORNERS) {
        const uint32_t n = total - first < G3D_USER_MAX_CORNERS ? total - first : G3D_USER_MAX_CORNERS;
        if (draw->indices) {
            d.indices = draw->indices + first;
            d.index_count = n;
        } else {
            d.vertices = draw->vertices + first;
            d.vertex_count = n;
        }
        const int32_t r = user_call(KOS_SC_G3D_DRAW, handle, (uint32_t)&d, sizeof d);
        if (r < 0) return user_result(r);
    }
    return KOS_GFX_OK;
}

static int32_t user_present(uint32_t handle, kos_gfx_window_t window) {
    const int32_t r = user_call(KOS_SC_G3D_PRESENT, handle, window, 0);
    if (r != 1) return user_result(r);
    /* The desktop cannot show the device's frame: it is in the buffer now */
    for (uint32_t i = 0; i < G3D_USER_CONTEXTS; ++i) {
        if (g_open[i].handle != handle) continue;
        const kos_g3d_target_t* t = &g_open[i].target;
        kos_gfx_surface_t s;
        s.struct_size = sizeof s;
        s.format = KOS_GFX_FORMAT_XRGB8888;
        s.width = t->width;
        s.height = t->height;
        s.stride = t->stride;
        s.length = t->stride * (t->height - 1u) + t->width * 4u;
        s.pixels = t->pixels;
        return kos_gfx_present(window, &s);
    }
    return KOS_GFX_E_DEVICE_LOST;
}

static const g3d_device_t g_user_device = {
    G3D_DEVICE_INTERFACE, user_query, user_open, user_close, user_clear, user_draw, user_present
};

/* Replaces backend.c's weak one */
const g3d_device_t* g3d_system_device(void) { return &g_user_device; }
