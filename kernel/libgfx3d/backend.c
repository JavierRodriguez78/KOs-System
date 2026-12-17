/* Backends of libgfx3d: choosing the CPU or a 3D device, and what happens
 * when the device is lost (#44). See g3d_device.h for the device contract,
 * <kos/gfx3d.h> for the public side and kernel/docs/gfx3d.md#backends. */

#include "g3d_internal.h"
#include "g3d_device.h"

static const g3d_device_t* g_device;    /* NULL: the system's, if any */

void g3d_set_device(const g3d_device_t* dev) { g_device = dev; }
const g3d_device_t* g3d_get_device(void) { return g_device ? g_device : g3d_system_device(); }

/* In a program, its system call stubs replace it and ask the kernel */
__attribute__((weak)) const g3d_device_t* g3d_system_device(void) { return 0; }
/* The same for the window that kos_g3d_present shows the buffer in */
__attribute__((weak)) int32_t kos_gfx_present(kos_gfx_window_t window, const kos_gfx_surface_t* surface) {
    (void)window; (void)surface;
    return KOS_GFX_E_UNAVAILABLE;
}

uint32_t g3d_select(uint32_t mode, const g3d_device_status_t* status, uint32_t dev_interface,
                    const kos_g3d_target_t* target, uint32_t* reason) {
    uint32_t why;
    if (mode == KOS_G3D_MODE_SOFTWARE) {
        *reason = KOS_G3D_REASON_SOFTWARE_MODE;
        return KOS_G3D_BACKEND_CPU;
    }
    if (!status || status->stage == G3D_STAGE_ABSENT) why = KOS_G3D_REASON_NO_DEVICE;
    else if (dev_interface != G3D_DEVICE_INTERFACE) why = KOS_G3D_REASON_INTERFACE;
    else if (status->stage == G3D_STAGE_DISPLAY_ONLY) why = KOS_G3D_REASON_DISPLAY_ONLY;
    else if (status->stage != G3D_STAGE_READY_3D) why = KOS_G3D_REASON_NOT_STARTED;   /* found, failed, unknown */
    else if ((status->caps & KOS_G3D_CAPS_REQUIRED) != KOS_G3D_CAPS_REQUIRED) why = KOS_G3D_REASON_MISSING_CAPS;
    else if (target->width > status->max_size || target->height > status->max_size)
        why = KOS_G3D_REASON_TARGET_TOO_LARGE;
    else {
        *reason = KOS_G3D_REASON_DEVICE_READY;
        return KOS_G3D_BACKEND_DEVICE;
    }
    *reason = why;
    return mode == KOS_G3D_MODE_HARDWARE ? KOS_G3D_BACKEND_NONE : KOS_G3D_BACKEND_CPU;
}

const char* kos_g3d_reason_text(uint32_t reason) {
    switch (reason) {
    case KOS_G3D_REASON_NONE:             return "not initialised";
    case KOS_G3D_REASON_DEVICE_READY:     return "3D device ready";
    case KOS_G3D_REASON_SOFTWARE_MODE:    return "software mode requested";
    case KOS_G3D_REASON_NO_DEVICE:        return "no 3D device";
    case KOS_G3D_REASON_NOT_STARTED:      return "3D device found but not started";
    case KOS_G3D_REASON_DISPLAY_ONLY:     return "device only displays (no 3D)";
    case KOS_G3D_REASON_MISSING_CAPS:     return "3D device lacks a required feature";
    case KOS_G3D_REASON_TARGET_TOO_LARGE: return "target larger than the 3D device allows";
    case KOS_G3D_REASON_OPEN_FAILED:      return "3D device could not create a context";
    case KOS_G3D_REASON_DEVICE_LOST:      return "3D device lost";
    case KOS_G3D_REASON_INTERFACE:        return "3D device interface not supported";
    default:                              return "unknown";
    }
}

static void zero(void* p, uint32_t n) {
    uint8_t* b = (uint8_t*)p;
    for (uint32_t i = 0; i < n; ++i) b[i] = 0;
}

/* Fill the part of `info` the caller's struct_size covers */
static void fill_info(kos_g3d_backend_info_t* info, uint32_t backend, uint32_t mode, uint32_t reason,
                      const g3d_device_status_t* st, uint32_t flags) {
    if (!info) return;
    kos_g3d_backend_info_t full;
    zero(&full, sizeof full);
    full.struct_size = info->struct_size;
    full.backend = backend;
    full.mode = mode;
    full.reason = reason;
    if (backend == KOS_G3D_BACKEND_DEVICE)
        full.frames = (flags & KOS_G3D_FLAG_DEVICE_PIXELS) && st && (st->caps & KOS_G3D_CAP_NO_COPY)
                      ? KOS_G3D_FRAMES_DEVICE : KOS_G3D_FRAMES_COPIED;
    if (st && st->stage != G3D_STAGE_ABSENT) {
        full.device_caps = st->caps;
        for (uint32_t i = 0; i + 1 < sizeof full.device_name && st->name[i]; ++i)
            full.device_name[i] = st->name[i];
    }
    uint32_t n = info->struct_size < sizeof full ? info->struct_size : (uint32_t)sizeof full;
    const uint8_t* src = (const uint8_t*)&full;
    uint8_t* dst = (uint8_t*)info;
    for (uint32_t i = 0; i < n; ++i) dst[i] = src[i];
}

int32_t kos_g3d_init_ex(kos_g3d_context_t* ctx, const kos_g3d_target_t* target,
                        uint32_t* depth, uint32_t depth_bytes,
                        const kos_g3d_options_t* options, kos_g3d_backend_info_t* info) {
    uint32_t mode = KOS_G3D_MODE_AUTO, flags = 0;
    if (info && info->struct_size < 4u * 4u) return KOS_GFX_E_INVALID;    /* up to reason, at least */
    if (options) {
        if (options->struct_size < 2u * 4u) return KOS_GFX_E_INVALID;
        mode = options->mode;
        flags = options->struct_size >= 3u * 4u ? options->flags : 0u;
        if (mode > KOS_G3D_MODE_HARDWARE || (flags & ~KOS_G3D_FLAG_DEVICE_PIXELS)) {
            fill_info(info, KOS_G3D_BACKEND_NONE, mode, KOS_G3D_REASON_NONE, 0, 0);
            return KOS_GFX_E_UNSUPPORTED;
        }
    }
    /* The same checks as the CPU renderer, before any device is asked */
    const int32_t rc = g3d_init_cpu(ctx, target, depth, depth_bytes);
    if (rc != KOS_GFX_OK) {
        fill_info(info, KOS_G3D_BACKEND_NONE, mode, KOS_G3D_REASON_NONE, 0, 0);
        return rc;
    }

    const g3d_device_t* dev = mode == KOS_G3D_MODE_SOFTWARE ? 0 : g3d_get_device();
    g3d_device_status_t st;
    zero(&st, sizeof st);
    if (dev && dev->interface == G3D_DEVICE_INTERFACE) dev->query(&st);
    else if (dev) st.stage = G3D_STAGE_FOUND;     /* there, but not one we can ask */
    uint32_t reason;
    uint32_t backend = g3d_select(mode, dev ? &st : 0, dev ? dev->interface : 0, target, &reason);

    if (backend == KOS_G3D_BACKEND_DEVICE) {
        uint32_t handle = 0;
        if (!(st.caps & KOS_G3D_CAP_PRESENT)) flags = 0;      /* it copies after every draw */
        const uint32_t how = (depth ? G3D_OPEN_DEPTH : 0u) | (flags ? G3D_OPEN_DEVICE_PIXELS : 0u);
        if (dev->open(target, how, &handle) == KOS_GFX_OK) {
            ctx->device = dev;
            ctx->device_handle = handle;
            ctx->device_caps = st.caps;
        } else {
            reason = KOS_G3D_REASON_OPEN_FAILED;
            backend = mode == KOS_G3D_MODE_HARDWARE ? KOS_G3D_BACKEND_NONE : KOS_G3D_BACKEND_CPU;
        }
    }
    fill_info(info, backend, mode, reason, dev ? &st : 0, flags);
    if (backend == KOS_G3D_BACKEND_NONE) {
        kos_g3d_destroy(ctx);           /* hardware mode: no silent CPU fallback */
        return KOS_GFX_E_UNAVAILABLE;
    }
    ctx->backend = backend;
    ctx->selection = mode | reason << 8 | flags << 16;
    if (!ctx->device) ctx->device_caps = st.caps;
    return KOS_GFX_OK;
}

int32_t kos_g3d_init(kos_g3d_context_t* ctx, const kos_g3d_target_t* target,
                     uint32_t* depth, uint32_t depth_bytes) {
    return kos_g3d_init_ex(ctx, target, depth, depth_bytes, 0, 0);
}

int32_t kos_g3d_backend_info(const kos_g3d_context_t* ctx, kos_g3d_backend_info_t* info) {
    if (!info || info->struct_size < 4u * 4u) return KOS_GFX_E_INVALID;
    if (!ctx || ctx->magic != G3D_MAGIC) {
        fill_info(info, KOS_G3D_BACKEND_NONE, 0, KOS_G3D_REASON_NONE, 0, 0);
        return KOS_GFX_E_INVALID;
    }
    g3d_device_status_t st;
    zero(&st, sizeof st);
    const g3d_device_t* dev = (const g3d_device_t*)ctx->device;
    if (dev) dev->query(&st);           /* the device in use: its name */
    else st.caps = ctx->device_caps;    /* none in use: the caps seen at init (name not kept) */
    if (!dev && st.caps) st.stage = G3D_STAGE_FOUND;
    fill_info(info, ctx->backend, ctx->selection & 0xFFu, ctx->selection >> 8 & 0xFFu, &st, ctx->selection >> 16);
    return KOS_GFX_OK;
}

int32_t kos_g3d_present(kos_g3d_context_t* ctx, kos_gfx_window_t window) {
    kos_gfx_surface_t surface;
    const int32_t rc = kos_g3d_surface(ctx, &surface);
    if (rc != KOS_GFX_OK) return rc;
    if (ctx->backend == KOS_G3D_BACKEND_DEVICE) {
        const g3d_device_t* dev = (const g3d_device_t*)ctx->device;
        if (!dev) return KOS_GFX_E_DEVICE_LOST;           /* hardware mode, lost earlier */
        if (ctx->selection >> 16 & KOS_G3D_FLAG_DEVICE_PIXELS)
            return g3d_device_result(ctx, dev->present(ctx->device_handle, window));
    }
    return kos_gfx_present(window, &surface);
}

/* ---- Device in use ------------------------------------------------------ */

void g3d_device_release(kos_g3d_context_t* ctx) {
    const g3d_device_t* dev = (const g3d_device_t*)ctx->device;
    if (dev) dev->close(ctx->device_handle);
    ctx->device = 0;
    ctx->device_handle = 0;
}

int32_t g3d_device_result(kos_g3d_context_t* ctx, int32_t rc) {
    if (rc != KOS_GFX_E_DEVICE_LOST) return rc;
    g3d_device_release(ctx);
    const uint32_t mode = ctx->selection & 0xFFu;
    ctx->selection = mode | KOS_G3D_REASON_DEVICE_LOST << 8;
    if (mode == KOS_G3D_MODE_AUTO) {
        /* The CPU takes over. Its depth buffer never saw this frame: start
           it clear, so the frame drawn again is right. */
        ctx->backend = KOS_G3D_BACKEND_CPU;
        if (ctx->depth) g3d_clear_cpu(ctx, KOS_G3D_CLEAR_DEPTH, 0);
    }
    /* Hardware mode: backend stays DEVICE with no device: every clear and
       draw returns KOS_GFX_E_DEVICE_LOST until kos_g3d_destroy. */
    return KOS_GFX_E_DEVICE_LOST;
}
