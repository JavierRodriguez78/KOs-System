/* Minimal freestanding runtime for the bundled Ring 3 graphics demos. */
#include <stdarg.h>
#include "gfx_demo_runtime.h"
int vsnprintf(char*, size_t, const char*, va_list);
#include <lib/libc/string.h>
#include <kos/user_media.h>

static kos_gfx_window_t windows[KOS_USER_GFX_WINDOWS];
static unsigned cursor;
#ifndef KOS_GFX_ONLY
static int arg_count;
static char** args;
extern int kos_demo_main(void);

int main(int argc, char** argv) {
    arg_count = argc;
    args = argv;
    return kos_demo_main();
}
int32_t kos_argc(void) { return arg_count; }
const int8_t* kos_argv(int32_t i) { return i >= 0 && i < arg_count ? args[i] : 0; }

#endif

static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    for (;;) {
        int32_t r = kos_user_media_call(op, a, b, c);
        if (r != KOS_SC_E_AGAIN) return r;
        kos_user_media_call(KOS_SC_YIELD, 0, 0, 0);
    }
}
#ifndef KOS_GFX_ONLY
uint32_t kos_uptime_us(void) {
    uint64_t us = 0;
    call(KOS_SC_UPTIME, (uint32_t)(uintptr_t)&us, sizeof us, 0);
    return (uint32_t)us;
}
uint32_t kos_uptime_ms(void) { return (uint32_t)call(KOS_SC_UPTIME, 0, 0, 0); }
void kos_sleep_ms(uint32_t ms) {
    const uint32_t start = kos_uptime_ms();
    while (((kos_uptime_ms() - start) & 0x7fffffffu) < ms)
        kos_user_media_call(KOS_SC_YIELD, 0, 0, 0);
}

static int32_t write_all(uint32_t op, int32_t fd, const uint8_t* src, uint32_t size) {
    uint32_t sent = 0;
    while (sent < size) {
        uint32_t n = size - sent < KOS_SC_MAX_WRITE ? size - sent : KOS_SC_MAX_WRITE;
        int32_t r = call(op, fd, (uint32_t)(uintptr_t)(src + sent), n);
        if (r <= 0) return sent ? (int32_t)sent : r;
        sent += (uint32_t)r;
    }
    return (int32_t)sent;
}
void kos_puts(const int8_t* text) {
    (void)write_all(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (const uint8_t*)text, strlen(text));
}
int kos_printf(const char* fmt, ...) {
    char text[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    return write_all(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (const uint8_t*)text, (uint32_t)n);
}
int32_t kos_writefile(const int8_t* path, const uint8_t* data, uint32_t len, uint32_t append) {
    if (!append) return KOS_SC_E_UNSUPPORTED;
    int32_t fd = call(KOS_SC_FILE_OPEN, (uint32_t)(uintptr_t)path, KOS_SC_OPEN_APPEND, 0);
    if (fd < 0) return fd;
    int32_t r = write_all(KOS_SC_FILE_WRITE, fd, data, len);
    int32_t closed = call(KOS_SC_FILE_CLOSE, fd, 0, 0);
    return r < 0 || closed >= 0 ? r : closed;
}

#endif

static int32_t gfx_status(int32_t r) {
    switch (r) {
    case KOS_SC_E_ARGUMENT: case KOS_SC_E_ADDRESS: return KOS_GFX_E_INVALID;
    case KOS_SC_E_UNAVAILABLE: return KOS_GFX_E_UNAVAILABLE;
    case KOS_SC_E_MEMORY: return KOS_GFX_E_NO_MEMORY;
    case KOS_SC_E_CAPACITY: return KOS_GFX_E_LIMIT;
    case KOS_SC_E_HANDLE: return KOS_GFX_E_HANDLE;
    default: return r < 0 ? KOS_GFX_E_UNSUPPORTED : r;
    }
}
int32_t kos_gfx_open(const kos_gfx_window_desc_t* d, kos_gfx_window_t* out) {
    if (!d || !out) return KOS_GFX_E_INVALID;
    int32_t r = call(KOS_SC_GFX_OPEN, (uint32_t)(uintptr_t)d, sizeof(*d), 0);
    if (r < 0) return gfx_status(r);
    for (unsigned i = 0; i < KOS_USER_GFX_WINDOWS; ++i) {
        if (!windows[i]) { windows[i] = *out = (uint32_t)r; return KOS_GFX_OK; }
    }
    kos_user_gfx_close((uint32_t)r);
    return KOS_GFX_E_LIMIT;
}
int32_t kos_gfx_present(kos_gfx_window_t w, const kos_gfx_surface_t* surface) {
    if (!surface) return KOS_GFX_E_INVALID;
    return gfx_status(call(KOS_SC_GFX_PRESENT, w, (uint32_t)(uintptr_t)surface, sizeof(*surface)));
}
int32_t kos_gfx_next_event(kos_gfx_window_t w, kos_gfx_event_t* ev, uint32_t ms) {
    if (!ev) return KOS_GFX_E_INVALID;
    const uint32_t start = kos_uptime_ms();
    for (;;) {
        if (w) {
            int32_t r = kos_user_gfx_event(w, ev);
            if (r) return gfx_status(r);
        } else {
            /* Any-window polling is local to this process: no global queue. */
            for (unsigned i = 0; i < KOS_USER_GFX_WINDOWS; ++i) {
                unsigned k = (cursor + i) % KOS_USER_GFX_WINDOWS;
                if (!windows[k]) continue;
                int32_t r = kos_user_gfx_event(windows[k], ev);
                if (r) {
                    cursor = (k + 1) % KOS_USER_GFX_WINDOWS;
                    return gfx_status(r);
                }
            }
        }
        if (!ms || (ms != 0xffffffffu && ((kos_uptime_ms() - start) & 0x7fffffffu) >= ms)) return 0;
        kos_user_media_call(KOS_SC_YIELD, 0, 0, 0);
    }
}
int32_t kos_gfx_close(kos_gfx_window_t w) {
    int32_t r = gfx_status(kos_user_gfx_close(w));
    if (r == KOS_GFX_OK)
        for (unsigned i = 0; i < KOS_USER_GFX_WINDOWS; ++i)
            if (windows[i] == w) windows[i] = 0;
    return r;
}
