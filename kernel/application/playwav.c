// playwav: plays a WAV file through the audio API (<kos/audio.h>) (#37).
//
//   playwav FILE        play it; Esc or q stops it
//   playwav -i FILE     only check it and show its format
//   playwav -q FILE     play it without the progress lines
//
// The file is read in 16 KiB blocks as it plays (kos_readfile_at): its size
// does not matter, the memory used is the same. It plays 16-bit PCM, mono
// or stereo, at 44100 or 48000 Hz (the service converts the rate the sound
// card does not use). A file that is truncated, has sizes that do not agree
// or another format is refused with the reason (see wav_parse.h).
//
// Exit code: 0 played (or checked) to the end, 1 error, 2 stopped by the user.

#ifdef KOS_RING3_AUDIO_APP
#include "../user/audio_app_runtime.h"
#define kos_readfile_at audio_app_read_at
#else
#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/keys.h>
#include <kos/audio.h>
static void audio_app_abort(kos_audio_stream_t s) {
    kos_audio_stop(s);
    kos_audio_close(s);
}
#endif
#include "wav_parse.h"

#define BLOCK_BYTES 16384u

static int16_t g_block[BLOCK_BYTES / 2];
static const char* g_path;

static int32_t read_file(void* ctx, uint32_t offset, uint8_t* buf, uint32_t len) {
    (void)ctx;
    return kos_readfile_at((const int8_t*)g_path, offset, buf, len, 0);
}

// m:ss.t of a number of frames
static void print_time(uint32_t frames, uint32_t rate) {
    uint32_t tenths = frames / rate * 10u + frames % rate * 10u / rate;   // no 64-bit division
    kos_printf("%u:%02u.%u", tenths / 600u, (tenths / 10u) % 60u, tenths % 10u);
}

// Esc or q pressed since the last look
static int stop_asked(void) {
#ifdef KOS_RING3_AUDIO_APP
    return audio_app_stop_asked();
#else
    int8_t c;
    while (kos_key_poll(&c))
        if (c == KOS_KEY_ESC || c == 'q' || c == 'Q') return 1;
    return 0;
#endif
}

static int fail(const char* what, const char* why) {
    kos_printf("playwav: %s: %s\n", what, why);
    return 1;
}

static const char* audio_error(int32_t r) {
    switch (r) {
        case KOS_AUDIO_E_UNAVAILABLE: return "no sound card";
        case KOS_AUDIO_E_DEVICE:      return "the sound card failed (or is in use by hdatone)";
        case KOS_AUDIO_E_LIMIT:       return "too many streams open";
        case KOS_AUDIO_E_UNSUPPORTED: return "the sound card does not take this format";
        case KOS_AUDIO_E_NO_MEMORY:   return "no memory";
        default:                      return "audio error";
    }
}

static uint32_t played_frames(kos_audio_stream_t s, uint32_t* underruns) {
    kos_audio_status_t st;
    memset(&st, 0, sizeof st);
    st.struct_size = sizeof st;
    if (kos_audio_status(s, &st) != KOS_AUDIO_OK) return 0;
    if (underruns) *underruns = st.underruns;
    return st.played_lo;
}

static int play(const wav_info_t* w, int quiet) {
    kos_audio_stream_desc_t d;
    kos_audio_stream_t s = 0;
    int32_t r;
    uint32_t off = 0, next_progress = 10, underruns = 0, played;
    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_AUDIO_ABI_VERSION;
    d.format.sample_format = KOS_AUDIO_FORMAT_S16LE;
    d.format.channels = w->channels;
    d.format.rate = w->rate;
    d.buffer_frames = w->rate / 3;              // ~330 ms queued
    {
        const char* n = "playwav";
        uint32_t i = 0;
        for (; n[i]; ++i) d.name[i] = n[i];
    }
    r = kos_audio_open(&d, &s);
    if (r != KOS_AUDIO_OK) return fail(g_path, audio_error(r));

    while (off < w->data_bytes) {
        uint32_t want = w->data_bytes - off, frames, done = 0;
        int32_t got;
        if (want > BLOCK_BYTES) want = BLOCK_BYTES;
        got = kos_readfile_at((const int8_t*)g_path, w->data_offset + off, (uint8_t*)g_block, want, 0);
        if (got != (int32_t)want) {
            audio_app_abort(s);
            return fail(g_path, got < 0 ? "read error" : "the file got shorter while playing");
        }
        off += want;
        frames = want / w->block_align;
        while (done < frames) {
            r = kos_audio_write(s, g_block + done * w->channels, frames - done, 50);
            if (r < 0) {
                kos_audio_close(s);
                return fail(g_path, audio_error(r));
            }
            done += (uint32_t)r;
            if (stop_asked()) goto stopped;
        }
        if (!quiet) {
            played = played_frames(s, 0);
            if (played / w->rate >= next_progress) {
                kos_printf("  ");
                print_time(played, w->rate);
                kos_printf(" / ");
                print_time(w->frames, w->rate);
                kos_printf("\n");
                next_progress += 10;
            }
        }
    }
    // The end: wait for the last frames, still listening for Esc
    for (;;) {
        r = kos_audio_drain(s, 100);
        if (r == KOS_AUDIO_OK) break;
        if (r != KOS_AUDIO_E_TIMEOUT) {
            kos_audio_close(s);
            return fail(g_path, audio_error(r));
        }
        if (stop_asked()) goto stopped;
    }
    played = played_frames(s, &underruns);
    kos_audio_close(s);
    kos_printf("playwav: played ");
    print_time(played, w->rate);
    kos_printf(" (%u frames, %u underruns)\n", played, underruns);
    return 0;

stopped:
    // Stop silences it at once; close gives the output back
    played = played_frames(s, 0);
    audio_app_abort(s);
    kos_printf("playwav: stopped at ");
    print_time(played, w->rate);
    kos_printf("\n");
    return 2;
}

int main(void) {
    int32_t argc = kos_argc(), i;
    int info_only = 0, quiet = 0;
    uint32_t size = 0;
    wav_info_t w;
    const char* why = "";
    int32_t r;
    g_path = 0;
    for (i = 1; i < argc; ++i) {
        const char* a = (const char*)kos_argv(i);
        if (strcmp(a, "-i") == 0) info_only = 1;
        else if (strcmp(a, "-q") == 0) quiet = 1;
        else if (!g_path) g_path = a;
        else g_path = 0, i = argc;              // two files: usage
    }
    if (!g_path) {
        kos_printf("usage: playwav [-i] [-q] FILE.WAV\n"
                   "  plays 16-bit PCM WAV, mono or stereo, 44100 or 48000 Hz; Esc or q stops\n"
                   "  -i  only check the file and show its format\n"
                   "  -q  no progress lines\n");
        return 1;
    }
    // The size first: a file missing or empty is not a WAV
    if (kos_readfile_at((const int8_t*)g_path, 0, (uint8_t*)g_block, 0, &size) < 0)
        return fail(g_path, "cannot open it");

    r = wav_parse(read_file, 0, size, &w, &why);
    if (r != WAV_OK) {
        kos_printf("playwav: %s: %s: %s\n", g_path,
                   r == WAV_E_TRUNCATED ? "truncated" : r == WAV_E_FORMAT ? "unsupported format" :
                   r == WAV_E_NOT_WAV ? "not a WAV file" : r == WAV_E_READ ? "read error" : "invalid WAV",
                   why);
        return 1;
    }
    kos_printf("playwav: %s: %u Hz, %s, 16-bit PCM%s, ", g_path, w.rate,
               w.channels == 1 ? "mono" : "stereo", w.extensible ? " (extensible)" : "");
    print_time(w.frames, w.rate);
    kos_printf(" (%u frames)\n", w.frames);
    if (info_only) return 0;
    if (kos_audio_device_count() <= 0) return fail(g_path, "no sound card");
    if (!quiet) kos_printf("playwav: playing; Esc or q stops\n");
    return play(&w, quiet);
}
