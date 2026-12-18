/* Context of libgfx3d: buffers, state and clearing (see <kos/gfx3d.h>). */

#include "g3d_internal.h"
#include "g3d_device.h"

_Static_assert(G3D_STATE_MODULATE == G3D_DRAW_MODULATE && G3D_CULL_MASK == G3D_DRAW_CULL,
               "the context's cull word goes to the device as it is");

static int initialised(const kos_g3d_context_t* ctx) { return ctx && ctx->magic == G3D_MAGIC; }

int32_t g3d_check_target(const kos_g3d_target_t* t) {
    if (!t || !t->pixels || ((uintptr_t)t->pixels & 3u)) return KOS_GFX_E_INVALID;
    if (t->width == 0 || t->height == 0 || t->width > KOS_G3D_MAX_SIZE || t->height > KOS_G3D_MAX_SIZE)
        return KOS_GFX_E_INVALID;
    if (t->stride < t->width * 4u || (t->stride & 3u)) return KOS_GFX_E_INVALID;
    return KOS_GFX_OK;
}

int32_t g3d_init_cpu(kos_g3d_context_t* ctx, const kos_g3d_target_t* target,
                     uint32_t* depth, uint32_t depth_bytes) {
    if (!ctx) return KOS_GFX_E_INVALID;
    if (g3d_check_target(target) != KOS_GFX_OK) return KOS_GFX_E_INVALID;
    if (depth) {
        if (((uintptr_t)depth & 3u) || depth_bytes < KOS_G3D_DEPTH_BYTES(target->width, target->height))
            return KOS_GFX_E_INVALID;
    }
    if (initialised(ctx)) g3d_device_release(ctx);     /* init again without destroy */
    uint8_t* p = (uint8_t*)ctx;
    for (uint32_t i = 0; i < sizeof *ctx; ++i) p[i] = 0;
    ctx->target = *target;
    ctx->depth = depth;
    ctx->cull = KOS_G3D_CULL_BACK;
    kos_g3d_mat4_identity(&ctx->model);
    kos_g3d_mat4_identity(&ctx->view);
    kos_g3d_mat4_identity(&ctx->projection);
    kos_g3d_mat4_identity(&ctx->mvp);
    ctx->magic = G3D_MAGIC;
    if (depth) g3d_clear_cpu(ctx, KOS_G3D_CLEAR_DEPTH, 0);    /* the first frame starts clear */
    return KOS_GFX_OK;
}

void kos_g3d_destroy(kos_g3d_context_t* ctx) {
    if (!ctx) return;
    if (initialised(ctx)) g3d_device_release(ctx);
    uint8_t* p = (uint8_t*)ctx;
    for (uint32_t i = 0; i < sizeof *ctx; ++i) p[i] = 0;    /* magic too: unusable until init */
}

int32_t kos_g3d_clear(kos_g3d_context_t* ctx, uint32_t flags, uint32_t color) {
    if (!initialised(ctx)) return KOS_GFX_E_INVALID;
    if (flags & ~(KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH)) return KOS_GFX_E_UNSUPPORTED;
    if (ctx->backend == KOS_G3D_BACKEND_DEVICE) {
        const g3d_device_t* dev = (const g3d_device_t*)ctx->device;
        if (!dev) return KOS_GFX_E_DEVICE_LOST;           /* hardware mode, lost earlier */
        return g3d_device_result(ctx, dev->clear(ctx->device_handle, flags, color & 0x00FFFFFFu));
    }
    g3d_clear_cpu(ctx, flags, color);
    return KOS_GFX_OK;
}

void g3d_clear_cpu(kos_g3d_context_t* ctx, uint32_t flags, uint32_t color) {
    const kos_g3d_target_t* t = &ctx->target;
    if (flags & KOS_G3D_CLEAR_COLOR) {
        color &= 0x00FFFFFFu;
        uint8_t* row = (uint8_t*)t->pixels;
        for (uint32_t y = 0; y < t->height; ++y, row += t->stride) {
            uint32_t* px = (uint32_t*)row;
            for (uint32_t x = 0; x < t->width; ++x) px[x] = color;
        }
    }
    if ((flags & KOS_G3D_CLEAR_DEPTH) && ctx->depth) {
        const uint32_t n = t->width * t->height;
        for (uint32_t i = 0; i < n; ++i) ctx->depth[i] = G3D_DEPTH_CLEAR;    /* farther than anything */
    }
}

int32_t kos_g3d_set_model(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m) {
    if (!initialised(ctx) || !m) return KOS_GFX_E_INVALID;
    ctx->model = *m;
    ctx->mvp_dirty = 1;
    return KOS_GFX_OK;
}

int32_t kos_g3d_set_view(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m) {
    if (!initialised(ctx) || !m) return KOS_GFX_E_INVALID;
    ctx->view = *m;
    ctx->mvp_dirty = 1;
    return KOS_GFX_OK;
}

int32_t kos_g3d_set_projection(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m) {
    if (!initialised(ctx) || !m) return KOS_GFX_E_INVALID;
    ctx->projection = *m;
    ctx->mvp_dirty = 1;
    return KOS_GFX_OK;
}

int32_t kos_g3d_set_cull(kos_g3d_context_t* ctx, uint32_t mode) {
    if (!initialised(ctx)) return KOS_GFX_E_INVALID;
    if (mode > KOS_G3D_CULL_FRONT) return KOS_GFX_E_UNSUPPORTED;
    ctx->cull = (ctx->cull & ~G3D_CULL_MASK) | mode;
    return KOS_GFX_OK;
}

int32_t kos_g3d_set_texture_mode(kos_g3d_context_t* ctx, uint32_t mode) {
    if (!initialised(ctx)) return KOS_GFX_E_INVALID;
    if (mode > KOS_G3D_TEXTURE_MODULATE) return KOS_GFX_E_UNSUPPORTED;
    if (mode == KOS_G3D_TEXTURE_MODULATE && ctx->backend == KOS_G3D_BACKEND_DEVICE &&
        !(ctx->device_caps & KOS_G3D_CAP_MODULATE)) return KOS_GFX_E_UNSUPPORTED;
    ctx->cull = (ctx->cull & G3D_CULL_MASK) | (mode == KOS_G3D_TEXTURE_MODULATE ? G3D_STATE_MODULATE : 0u);
    return KOS_GFX_OK;
}

static int power_of_two(uint32_t v) { return v && !(v & (v - 1u)); }

int32_t kos_g3d_set_texture(kos_g3d_context_t* ctx, const kos_g3d_texture_t* tex) {
    if (!initialised(ctx)) return KOS_GFX_E_INVALID;
    if (tex) {
        if (!tex->pixels || ((uintptr_t)tex->pixels & 3u)) return KOS_GFX_E_INVALID;
        if (!power_of_two(tex->width) || !power_of_two(tex->height) ||
            tex->width > KOS_G3D_MAX_TEXTURE || tex->height > KOS_G3D_MAX_TEXTURE) return KOS_GFX_E_INVALID;
        if (tex->stride < tex->width * 4u || (tex->stride & 3u)) return KOS_GFX_E_INVALID;
    }
    ctx->texture = tex;
    return KOS_GFX_OK;
}

int32_t kos_g3d_surface(const kos_g3d_context_t* ctx, kos_gfx_surface_t* out) {
    if (!initialised(ctx) || !out) return KOS_GFX_E_INVALID;
    const kos_g3d_target_t* t = &ctx->target;
    out->struct_size = sizeof *out;
    out->format = KOS_GFX_FORMAT_XRGB8888;
    out->width = t->width;
    out->height = t->height;
    out->stride = t->stride;
    out->length = t->stride * (t->height - 1u) + t->width * 4u;
    out->pixels = t->pixels;
    return KOS_GFX_OK;
}
