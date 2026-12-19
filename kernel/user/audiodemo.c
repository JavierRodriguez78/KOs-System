/* Ring 3 tone and stream smoke test. Hardware diagnostics and device-wide
   mixer controls remain in the explicitly legacy program. */
#include "audio_app_runtime.h"

static int number(const int8_t* s, uint32_t min, uint32_t max, uint32_t* out) {
    uint32_t n = 0;
    if (!s || !*s) return 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return 0;
        const uint32_t digit = *s - '0';
        if (n > max / 10u || (n == max / 10u && digit > max % 10u)) return 0;
        n = n * 10u + digit;
    }
    if (n < min) return 0;
    *out = n;
    return 1;
}

int main(void) {
    uint32_t hz = 440, ms = 1000;
    int32_t argc = kos_argc();
    const int8_t* mode = kos_argv(1);
    if (argc > 1 && (!mode || strcmp(mode, "play") || argc > 4 ||
        (argc > 2 && !number(kos_argv(2), 20, 20000, &hz)) ||
        (argc > 3 && !number(kos_argv(3), 1, 60000, &ms)))) {
        kos_printf("usage: audiodemo [play [HZ [MS]]]; Esc or q stops\n");
        return 1;
    }
    kos_audio_stream_desc_t d = {0};
    d.struct_size = sizeof(d);
    d.abi_version = KOS_AUDIO_ABI_VERSION;
    d.format = (kos_audio_format_t){KOS_AUDIO_FORMAT_S16LE, 2, 48000};
    d.buffer_frames = 4096;
    memcpy(d.name, "audiodemo", sizeof("audiodemo"));
    kos_audio_stream_t stream = 0;
    int32_t r = kos_audio_open(&d, &stream);
    if (r < 0) {
        if (r == KOS_AUDIO_E_UNAVAILABLE) kos_printf("audiodemo: no sound card\n");
        else kos_printf("audiodemo: cannot open PCM (%d)\n", r);
        return 1;
    }
    kos_printf("audiodemo: playing %u Hz; Esc or q stops\n", hz);
    uint32_t phase = 0, queued = 0;
    const uint32_t total = ms * 48u;
    int16_t block[512 * 2];
    while (queued < total) {
        const uint32_t n = total - queued > 512 ? 512 : total - queued;
        uint32_t next = phase;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t p = next < 24000u ? next : 48000u - next;
            int16_t s = (int32_t)(p * 16000u / 24000u) - 8000;
            block[2*i] = block[2*i+1] = s;
            next += hz;
            if (next >= 48000u) next -= 48000u;
        }
        r = kos_audio_write(stream, block, n, 50);
        if (r < 0) break;
        phase = (phase + (uint32_t)r * hz) % 48000u;
        queued += r;
        if (audio_app_stop_asked()) goto stopped;
    }
    if (r >= 0) {
        do {
            r = kos_audio_drain(stream, 50);
            if (audio_app_stop_asked()) goto stopped;
        } while (r == KOS_AUDIO_E_TIMEOUT);
    }
    kos_audio_close(stream);
    if (r < 0) { kos_printf("audiodemo: PCM error %d\n", r); return 1; }
    kos_printf("audiodemo: played %u frames at %u Hz\n", queued, hz);
    return 0;
stopped:
    audio_app_abort(stream);
    kos_printf("audiodemo: stopped\n");
    return 2;
}
