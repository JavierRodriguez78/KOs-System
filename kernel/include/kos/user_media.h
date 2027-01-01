#ifndef KOS_USER_MEDIA_H
#define KOS_USER_MEDIA_H

#include <kos/user_syscall.h>
#include <kos/gfx.h>
#include <kos/audio.h>

#define KOS_USER_MEDIA_GFX      1u
#define KOS_USER_MEDIA_AUDIO    2u
#define KOS_USER_GFX_WIDTH    320u   /* largest window, unless KOS_GFX_WINDOW_MAXIMIZED: */
#define KOS_USER_GFX_HEIGHT   240u   /* then KOS_GFX_MAX_WIDTH x KOS_GFX_MAX_HEIGHT */
#define KOS_USER_GFX_WINDOWS    2u
#define KOS_USER_AUDIO_BUFFER 8192u
#define KOS_USER_AUDIO_WRITE  1024u

typedef struct kos_user_display_info {
    uint32_t size, available, width, height, bpp;
} kos_user_display_info_t;
#ifdef __cplusplus
static_assert(sizeof(kos_user_display_info_t)==20, "display info ABI");
#else
_Static_assert(sizeof(kos_user_display_info_t)==20, "display info ABI");
#endif

/* Ring 3, i386 and x86-64 (#389: the gfx records in their x86-64 layout);
   see kernel/docs/user_syscall_abi.md. Never use ApiTable. */
#if defined(__i386__) || (defined(__x86_64__) && !defined(KOS64_KERNEL))
static inline int32_t kos_user_media_call(uint32_t op, uintptr_t a, uintptr_t b, uintptr_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static inline int32_t kos_user_media_features(void) {
    return kos_user_media_call(KOS_SC_MEDIA_FEATURES, 0, 0, 0);
}
static inline int32_t kos_user_gfx_open(const kos_gfx_window_desc_t* d) {
    return kos_user_media_call(KOS_SC_GFX_OPEN, (uintptr_t)d, sizeof(*d), 0);
}
static inline int32_t kos_user_gfx_present(uint32_t h, const kos_gfx_surface_t* s) {
    return kos_user_media_call(KOS_SC_GFX_PRESENT, h, (uintptr_t)s, sizeof(*s));
}
static inline int32_t kos_user_gfx_event(uint32_t h, kos_gfx_event_t* e) {
    return kos_user_media_call(KOS_SC_GFX_EVENT, h, (uintptr_t)e, sizeof(*e));
}
static inline int32_t kos_user_gfx_close(uint32_t h) {
    return kos_user_media_call(KOS_SC_GFX_CLOSE, h, 0, 0);
}
static inline int32_t kos_user_audio_device_info(uint32_t index, kos_audio_device_info_t* out) {
    return kos_user_media_call(KOS_SC_AUDIO_DEVICE_INFO, index, (uintptr_t)out, sizeof(*out));
}
static inline int32_t kos_user_audio_open(const kos_audio_stream_desc_t* d) {
    return kos_user_media_call(KOS_SC_AUDIO_OPEN, (uintptr_t)d, sizeof(*d), 0);
}
/* The open handle selects the mono/stereo frame layout. */
static inline int32_t kos_user_audio_write(uint32_t h, const int16_t* pcm, uint32_t frames) {
    return kos_user_media_call(KOS_SC_AUDIO_WRITE, h, (uintptr_t)pcm, frames);
}
static inline int32_t kos_user_audio_status(uint32_t h, kos_audio_status_t* s) {
    return kos_user_media_call(KOS_SC_AUDIO_STATUS, h, (uintptr_t)s, sizeof(*s));
}
static inline int32_t kos_user_audio_close(uint32_t h) {
    return kos_user_media_call(KOS_SC_AUDIO_CLOSE, h, 0, 0);
}
#endif
#endif
