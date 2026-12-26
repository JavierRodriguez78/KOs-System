/* Freestanding Ring 3 console/PCM adapter; no legacy API table. */
#include <stdarg.h>
#include "audio_app_runtime.h"
#include <kos/user_media.h>

int vsnprintf(char*, size_t, const char*, va_list);
extern int kos_audio_app_main(void);
static int argc_saved;
static char** argv_saved;
static int32_t file = -1;

static void yield(void) { kos_user_media_call(KOS_SC_YIELD, 0, 0, 0); }
static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    for (;;) {
        int32_t r = kos_user_media_call(op, a, b, c);
        if (r != KOS_SC_E_AGAIN) return r;
        yield();
    }
}

int main(int argc, char** argv) {
    argc_saved = argc;
    argv_saved = argv;
    const int r = kos_audio_app_main();
    audio_app_close_input();
    return r;
}
int32_t kos_argc(void) { return argc_saved; }
const int8_t* kos_argv(int32_t i) { return i >= 0 && i < argc_saved ? argv_saved[i] : 0; }

int kos_printf(const char* fmt, ...) {
    char text[1024];
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (len < 0) return len;
    if ((uint32_t)len >= sizeof(text)) len = sizeof(text)-1;
    for (int sent = 0; sent < len;) {
        uint32_t n = len - sent;
        if (n > KOS_SC_MAX_WRITE) n = KOS_SC_MAX_WRITE;
        const int32_t r = call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)(uintptr_t)(text + sent), n);
        if (r <= 0) return r;
        sent += r;
    }
    return len;
}

void audio_app_close_input(void) {
    if (file >= 0) call(KOS_SC_FILE_CLOSE, file, 0, 0);
    file = -1;
}

uint32_t audio_app_uid(void) {
    kos_user_process_info_t info;
    return call(KOS_SC_PROCESS_INFO, (uint32_t)(uintptr_t)&info, sizeof(info), 0) < 0
        ? 0xffffffffu : info.uid;
}

void audio_app_enum_files(const char* directory,
                          int (*offer)(const char* name, uint32_t size)) {
    const int32_t dir = call(KOS_SC_FILE_OPEN, (uint32_t)(uintptr_t)directory, KOS_SC_OPEN_DIRECTORY, 0);
    if (dir < 0) return;
    kos_user_dirent_t e;
    for (unsigned i = 0; i < 256; ++i) {
        if (call(KOS_SC_FILE_LIST, dir, (uint32_t)(uintptr_t)&e, sizeof(e)) <= 0) break;
        if (!(e.flags & (KOS_SC_DIRENT_DIR | KOS_SC_DIRENT_HIDDEN)) && !offer(e.name, e.size)) break;
    }
    call(KOS_SC_FILE_CLOSE, dir, 0, 0);
}

int32_t audio_app_read_at(const int8_t* path, uint32_t offset, uint8_t* bytes,
                          uint32_t len, uint32_t* size) {
    /* The WAV/Ogg frontends each open exactly one input path per command. */
    if (file < 0) file = call(KOS_SC_FILE_OPEN, (uint32_t)(uintptr_t)path, KOS_SC_OPEN_READ, 0);
    if (file < 0) return file;
    if (offset + len < offset) return KOS_SC_E_ARGUMENT;
    uint32_t done = 0;
    do {
        uint32_t n = len - done;
        if (n > KOS_SC_READ_AT_BYTES) n = KOS_SC_READ_AT_BYTES;
        kos_user_read_at_t req = {offset + done, (uint32_t)(uintptr_t)(bytes + done), n, 0};
        const int32_t r = call(KOS_SC_FILE_READ_AT, file, (uint32_t)(uintptr_t)&req, sizeof(req));
        if (r < 0) return r;
        if (size) *size = req.file_size;
        done += r;
        if ((uint32_t)r < n) break;
    } while (done < len);
    return (int32_t)done;
}

int audio_app_stop_asked(void) {
    /* Non-interactive callers have no STDIN grant; that is not an abort. */
    for (int i = 0; i < 32; ++i) {
        const int32_t ch = kos_user_media_call(KOS_SC_CONSOLE_READ, KOS_SC_STDIN, 0, 0);
        if (ch < 0) break;
        if (ch == 27 || ch == 'q' || ch == 'Q') return 1;
    }
    return 0;
}
uint32_t audio_app_uptime(void) { return (uint32_t)call(KOS_SC_UPTIME, 0, 0, 0); }
uint32_t kos_uptime_ms(void) { return audio_app_uptime(); }
void kos_sleep_ms(uint32_t ms) {
    const uint32_t start = audio_app_uptime();
    while (audio_app_uptime() - start < ms) yield();
}

static int32_t audio_status(int32_t r) {
    switch (r) {
    case KOS_SC_E_ARGUMENT: case KOS_SC_E_ADDRESS: return KOS_AUDIO_E_INVALID;
    case KOS_SC_E_UNAVAILABLE: return KOS_AUDIO_E_UNAVAILABLE;
    case KOS_SC_E_MEMORY: return KOS_AUDIO_E_NO_MEMORY;
    case KOS_SC_E_CAPACITY: return KOS_AUDIO_E_LIMIT;
    case KOS_SC_E_HANDLE: return KOS_AUDIO_E_HANDLE;
    case KOS_SC_E_TIMEOUT: return KOS_AUDIO_E_TIMEOUT;
    case KOS_SC_E_CANCELLED: return KOS_AUDIO_E_STOPPED;
    case KOS_SC_E_IO: return KOS_AUDIO_E_DEVICE;
    default: return r < 0 ? KOS_AUDIO_E_UNSUPPORTED : r;
    }
}

int32_t kos_audio_device_count(void) {
    const int32_t r = call(KOS_SC_MEDIA_FEATURES, 0, 0, 0);
    return r < 0 ? audio_status(r) : !!(r & KOS_USER_MEDIA_AUDIO);
}
int32_t kos_audio_device_info(uint32_t i, kos_audio_device_info_t* out) {
    if (!out || out->struct_size != sizeof(*out)) return KOS_AUDIO_E_INVALID;
    return audio_status(call(KOS_SC_AUDIO_DEVICE_INFO, i, (uint32_t)(uintptr_t)out, sizeof(*out)));
}
int32_t kos_audio_open(const kos_audio_stream_desc_t* d, kos_audio_stream_t* out) {
    if (!d || !out) return KOS_AUDIO_E_INVALID;
    kos_audio_stream_desc_t request = *d;
    if (request.buffer_frames > KOS_USER_AUDIO_BUFFER) request.buffer_frames = KOS_USER_AUDIO_BUFFER;
    const int32_t r = call(KOS_SC_AUDIO_OPEN, (uint32_t)(uintptr_t)&request, sizeof(request), 0);
    if (r < 0) return audio_status(r);
    *out = (uint32_t)r;
    return KOS_AUDIO_OK;
}
int32_t kos_audio_status(kos_audio_stream_t s, kos_audio_status_t* out) {
    if (!out || out->struct_size != sizeof(*out)) return KOS_AUDIO_E_INVALID;
    return audio_status(call(KOS_SC_AUDIO_STATUS, s, (uint32_t)(uintptr_t)out, sizeof(*out)));
}
int32_t kos_audio_write(kos_audio_stream_t s, const void* src, uint32_t frames, uint32_t ms) {
    if ((!src && frames) || frames > 0x7fffffffu) return KOS_AUDIO_E_INVALID;
    /* A short write is normal: the caller advances by the returned frames. */
    if (frames > KOS_USER_AUDIO_WRITE) frames = KOS_USER_AUDIO_WRITE;
    const uint32_t start = audio_app_uptime();
    for (;;) {
        const int32_t r = audio_status(call(KOS_SC_AUDIO_WRITE, s, (uint32_t)(uintptr_t)src, frames));
        if (r != 0 || !frames || audio_app_uptime() - start >= ms) return r;
        yield();
    }
}
int32_t kos_audio_drain(kos_audio_stream_t s, uint32_t ms) {
    const uint32_t start = audio_app_uptime();
    for (;;) {
        const int32_t r = audio_status(call(KOS_SC_AUDIO_DRAIN, s, 0, 0));
        if (r != KOS_AUDIO_E_TIMEOUT || audio_app_uptime() - start >= ms) return r;
        yield();
    }
}
int32_t kos_audio_close(kos_audio_stream_t s) {
    return audio_status(call(KOS_SC_AUDIO_CLOSE, s, 0, 0));
}
void audio_app_abort(kos_audio_stream_t s) { kos_audio_close(s); }
