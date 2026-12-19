// playogg: plays an Ogg Vorbis file through the audio API (#38).
//
//   playogg FILE        play it; Esc or q stops it
//   playogg -i FILE     only read its headers and show its format
//   playogg -t FILE     decode it all without playing: checks the whole file
//                       and measures the CPU time decoding takes
//   playogg -q FILE     play it without the progress lines
//
// The file is read one Ogg page at a time (kos_readfile_at) and decoded in
// this program (application/ogg/vorbis_dec.c, stb_vorbis): the kernel never
// sees anything but PCM. The memory is fixed: a 192 KiB window of pages and
// a 512 KiB block for the decoder's tables, whatever the file's size. It
// plays mono or stereo at 44100 or 48000 Hz. Every page is checked (CRC,
// sequence, one stream): a damaged or cut file stops with the reason, and
// the audio stream is stopped and closed first.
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
#include <lib/libc/proc.h>
#include <kos/audio.h>
static void audio_app_abort(kos_audio_stream_t s) {
    kos_audio_stop(s);
    kos_audio_close(s);
}
#endif
#include "ogg/vorbis_dec.h"

static int16_t g_pcm[VD_MAX_PACKET_FRAMES * 2];
static const char* g_path;

static int read_file(void* ctx, unsigned offset, unsigned char* buf, unsigned len) {
    (void)ctx;
    return kos_readfile_at((const int8_t*)g_path, offset, buf, len, 0);
}

// m:ss.t of a number of frames
static void print_time(uint32_t frames, uint32_t rate) {
    uint32_t tenths = frames / rate * 10u + frames % rate * 10u / rate;   // no 64-bit division
    kos_printf("%u:%02u.%u", tenths / 600u, (tenths / 10u) % 60u, tenths % 10u);
}

// Only the legacy player has process CPU accounting. The isolated player
// measures elapsed time instead, without a process-monitoring capability.
static uint32_t time_ticks(void) {
#ifdef KOS_RING3_AUDIO_APP
    return audio_app_uptime();
#else
    static kos_proc_t list[64];
    int32_t n = kos_proc_list(list, 64), i;
    for (i = 0; i < n; ++i)
        if (list[i].flags & KOS_PROC_F_CURRENT) return list[i].runtime;
    return 0;
#endif
}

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

static const char* decode_error(int r) {
    switch (r) {
        case VD_E_READ:       return "read error";
        case VD_E_NOT_OGG:    return "not an Ogg file";
        case VD_E_NOT_VORBIS: return "not Ogg Vorbis";
        case VD_E_CORRUPT:    return "damaged";
        case VD_E_TRUNCATED:  return "truncated";
        case VD_E_TOO_BIG:    return "too large for the decoder";
        case VD_E_NO_MEMORY:  return "the decoder has not enough memory";
        default:              return "decoder error";
    }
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

// CPU time against the sound's length: "1.23 s CPU for 24.0 s (5.1%)"
static void print_cpu(uint32_t ticks, uint32_t frames, uint32_t rate) {
    uint32_t sound_cs = frames / rate * 100u + frames % rate * 100u / rate;   // hundredths
#ifdef KOS_RING3_AUDIO_APP
    uint32_t cpu_cs = ticks / 10u;
    kos_printf("%u.%02u s elapsed for ", cpu_cs / 100u, cpu_cs % 100u);
#else
    uint32_t cpu_cs = ticks * (100u / KOS_PROC_TIMER_HZ);
    kos_printf("%u.%02u s CPU for ", cpu_cs / 100u, cpu_cs % 100u);
#endif
    print_time(frames, rate);
    if (sound_cs) kos_printf(" of sound (%u.%u%%)", cpu_cs * 100u / sound_cs, cpu_cs * 1000u / sound_cs % 10u);
}

// -t: decode everything, play nothing
static int test_decode(const vd_info* info) {
    uint32_t total = 0, t0 = time_ticks();
    int frames = 0, r;
    const char* why = "";
    for (;;) {
        r = vd_decode(g_pcm, VD_MAX_PACKET_FRAMES, &frames, &why);
        if (r != VD_OK) break;
        total += (uint32_t)frames;
        if (stop_asked()) { vd_close(); kos_printf("playogg: stopped\n"); return 2; }
    }
    if (r != VD_END) {
        kos_printf("playogg: %s: %s at byte %u: %s (after %u frames)\n", g_path, decode_error(r),
                   vd_file_offset(), why, total);
        vd_close();
        return 1;
    }
    kos_printf("playogg: decoded %u frames, ", total);
    print_cpu(time_ticks() - t0, total, info->rate);
    kos_printf("\n");
    vd_close();
    return 0;
}

static int play(const vd_info* info, int quiet) {
    kos_audio_stream_desc_t d;
    kos_audio_stream_t s = 0;
    int32_t r;
    int frames = 0, dr;
    uint32_t next_progress = 10, underruns = 0, played, decoded = 0, t0;
    const char* why = "";
    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_AUDIO_ABI_VERSION;
    d.format.sample_format = KOS_AUDIO_FORMAT_S16LE;
    d.format.channels = (uint32_t)info->channels;
    d.format.rate = info->rate;
    d.buffer_frames = info->rate / 2;           // ~500 ms queued: a packet takes a few ms to decode
    {
        const char* n = "playogg";
        uint32_t i = 0;
        for (; n[i]; ++i) d.name[i] = n[i];
    }
    r = kos_audio_open(&d, &s);
    if (r != KOS_AUDIO_OK) {
        vd_close();
        kos_printf("playogg: %s: %s\n", g_path, audio_error(r));
        return 1;
    }
    t0 = time_ticks();
    for (;;) {
        int done = 0;
        dr = vd_decode(g_pcm, VD_MAX_PACKET_FRAMES, &frames, &why);
        if (dr != VD_OK) break;
        decoded += (uint32_t)frames;
        while (done < frames) {
            r = kos_audio_write(s, g_pcm + done * info->channels, (uint32_t)(frames - done), 50);
            if (r < 0) {
                audio_app_abort(s);
                vd_close();
                kos_printf("playogg: %s: %s\n", g_path, audio_error(r));
                return 1;
            }
            done += r;
            if (stop_asked()) goto stopped;
        }
        if (!quiet) {
            played = played_frames(s, 0);
            if (played / info->rate >= next_progress) {
                kos_printf("  ");
                print_time(played, info->rate);
                kos_printf("\n");
                next_progress += 10;
            }
        }
    }
    if (dr != VD_END) {
        // A damaged or cut file: silence it now, give the output back
        played = played_frames(s, 0);
        audio_app_abort(s);
        kos_printf("playogg: %s: %s at byte %u: %s\n", g_path, decode_error(dr), vd_file_offset(), why);
        kos_printf("playogg: stopped at ");
        print_time(played, info->rate);
        kos_printf("\n");
        vd_close();
        return 1;
    }
    vd_close();
    for (;;) {
        r = kos_audio_drain(s, 100);
        if (r == KOS_AUDIO_OK) break;
        if (r != KOS_AUDIO_E_TIMEOUT) {
            kos_audio_close(s);
            kos_printf("playogg: %s: %s\n", g_path, audio_error(r));
            return 1;
        }
        if (stop_asked()) goto stopped;
    }
    played = played_frames(s, &underruns);
    kos_audio_close(s);
    kos_printf("playogg: played ");
    print_time(played, info->rate);
    kos_printf(" (%u frames, %u underruns), ", played, underruns);
    print_cpu(time_ticks() - t0, decoded, info->rate);
    kos_printf("\n");
    return 0;

stopped:
    played = played_frames(s, 0);
    audio_app_abort(s);
    vd_close();
    kos_printf("playogg: stopped at ");
    print_time(played, info->rate);
    kos_printf("\n");
    return 2;
}

int main(void) {
    int32_t argc = kos_argc(), i;
    int info_only = 0, quiet = 0, test = 0, r;
    uint32_t size = 0;
    vd_info info;
    const char* why = "";
    g_path = 0;
    for (i = 1; i < argc; ++i) {
        const char* a = (const char*)kos_argv(i);
        if (strcmp(a, "-i") == 0) info_only = 1;
        else if (strcmp(a, "-q") == 0) quiet = 1;
        else if (strcmp(a, "-t") == 0) test = 1;
        else if (!g_path) g_path = a;
        else g_path = 0, i = argc;              // two files: usage
    }
    if (!g_path) {
        kos_printf("usage: playogg [-i] [-t] [-q] FILE.OGG\n"
                   "  plays Ogg Vorbis, mono or stereo, 44100 or 48000 Hz; Esc or q stops\n"
                   "  -i  only read the headers and show the format\n"
                   "  -t  decode the whole file without playing (checks it, measures CPU)\n"
                   "  -q  no progress lines\n");
        return 1;
    }
    if (kos_readfile_at((const int8_t*)g_path, 0, (uint8_t*)g_pcm, 0, &size) < 0) {
        kos_printf("playogg: %s: cannot open it\n", g_path);
        return 1;
    }
    r = vd_open(read_file, 0, size, &info, &why);
    if (r != VD_OK) {
        kos_printf("playogg: %s: %s: %s\n", g_path, decode_error(r), why);
        return 1;
    }
    kos_printf("playogg: %s: Ogg Vorbis, %u Hz, %s, %u KB", g_path, info.rate,
               info.channels == 1 ? "mono" : info.channels == 2 ? "stereo" : "multichannel", size / 1024u);
    if (info.title[0]) kos_printf(", \"%s\"", info.title);
    if (info.artist[0]) kos_printf(" by %s", info.artist);
    kos_printf("\nplayogg: decoder memory %u KB of %u KB\n", vd_memory_used() / 1024u, VD_DECODER_BYTES / 1024u);
    if (info_only) { vd_close(); return 0; }
    if (test) return test_decode(&info);
    // What the audio service plays: refused before a stream is opened
    if (info.channels > 2) {
        vd_close();
        kos_printf("playogg: %s: unsupported format: %d channels (mono or stereo only)\n", g_path, info.channels);
        return 1;
    }
    if (info.rate != 44100 && info.rate != 48000) {
        vd_close();
        kos_printf("playogg: %s: unsupported format: %u Hz (44100 or 48000 only)\n", g_path, info.rate);
        return 1;
    }
    if (kos_audio_device_count() <= 0) {
        vd_close();
        kos_printf("playogg: %s: no sound card\n", g_path);
        return 1;
    }
    if (!quiet) kos_printf("playogg: playing; Esc or q stops\n");
    return play(&info, quiet);
}
