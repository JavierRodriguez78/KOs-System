// player: a music player window for WAV and Ogg Vorbis files.
//
//   player              lists the sounds in /usr/share/sounds, /home/music and /home
//   player FILE...      plays these files (and lists them first)
//
// One window (<kos/gfx.h>, mouse and keyboard) and one audio stream
// (<kos/audio.h>). Files are decoded in this program, block by block: WAV
// with the parser of playwav (wav_parse.h), Ogg Vorbis with the decoder of
// playogg (ogg/vorbis_dec.h). Mono or stereo at 44.1 or 48 kHz.
//
// Mouse: click a song to play it; the buttons play/pause, stop, go to the
// previous or next song; click or drag the progress bar to seek (WAV only)
// and the volume bar to set the volume.
// Keys: Space play/pause, Enter play the selected song, Up/Down select,
// Left/Right seek 5 s (WAV), N/P next/previous, S stop, +/- volume,
// M mute, Esc closes.
//
// Pause keeps the sound: the frames written but not heard yet when it
// pauses (the queue and what the hardware holds) are kept in a history ring
// and written again on resume.

#ifdef KOS_RING3_AUDIO_APP
#include "../user/audio_app_runtime.h"
#include <kos/user_media.h>
#define kos_readfile_at audio_app_read_at
#else
#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/proc.h>
#include <lib/libc/net.h>
#endif
#include <kos/gfx.h>
#include <kos/audio.h>
#include "wav_parse.h"
#include "ogg/vorbis_dec.h"

// The kernel's 8x8 font (src/graphics/font8x8_basic.cpp, linked into every
// program): ASCII 32..127, one byte per row, bit 0 on the left
extern const uint8_t g_font[96][8] __asm__("_ZN3kos3gfx13kFont8x8BasicE");

// ------------------------------------------------------------------ layout

#ifdef KOS_RING3_AUDIO_APP
#define W 320
#define H 240
#define LIST_Y 155
#define VOL_X 82
#define VOL_W 175
#define VOL_Y 132
#else
#define W 520
#define H 360
#define LIST_Y 150
#define VOL_X 340
#define VOL_W 140
#define VOL_Y 104
#endif
#define ROW_H 14
#define LIST_ROWS ((H - LIST_Y - 24) / ROW_H)
#define BAR_X 70
#define BAR_W (W - 140)
#define BAR_Y 68
#define BAR_H 10
#define BTN_Y 88
#define BTN_S 36

#define C_BG      KOS_GFX_RGB(18, 22, 32)
#define C_PANEL   KOS_GFX_RGB(28, 34, 48)
#define C_TEXT    KOS_GFX_RGB(220, 226, 238)
#define C_DIM     KOS_GFX_RGB(130, 140, 160)
#define C_ACCENT  KOS_GFX_RGB(90, 170, 255)
#define C_ACCENT2 KOS_GFX_RGB(60, 120, 200)
#define C_SEL     KOS_GFX_RGB(44, 56, 80)
#define C_PLAYING KOS_GFX_RGB(255, 200, 90)
#define C_ERR     KOS_GFX_RGB(255, 110, 100)
#define C_BTN     KOS_GFX_RGB(40, 48, 66)
#define C_BTN_HI  KOS_GFX_RGB(58, 70, 96)

static uint32_t g_fb[W * H];
static kos_gfx_window_t g_win;
static int g_dirty = 1;
static int32_t g_mx = -1, g_my = -1;          // pointer, for hover
static int g_drag;                             // 0, 1 progress bar, 2 volume

static void fill(int x, int y, int w, int h, uint32_t c) {
    int i, j;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    for (j = 0; j < h; ++j)
        for (i = 0; i < w; ++i) g_fb[(y + j) * W + x + i] = c;
}

static void text(int x, int y, const char* s, uint32_t c, int scale, int max_chars) {
    int n = 0;
    for (; *s && (max_chars <= 0 || n < max_chars); ++s, ++n) {
        unsigned ch = (unsigned char)*s;
        const uint8_t* g;
        int r, b;
        if (ch < 32 || ch > 127) ch = '?';
        g = g_font[ch - 32];
        for (r = 0; r < 8; ++r)
            for (b = 0; b < 8; ++b)
                if (g[r] & (1u << b)) fill(x + (n * 8 + b) * scale, y + r * scale, scale, scale, c);
    }
}

// A triangle pointing right (dir 1) or left (dir -1), height h, at (x, y)
static void triangle(int x, int y, int h, int dir, uint32_t c) {
    int j;
    for (j = 0; j < h; ++j) {
        int len = (j < h / 2 ? j : h - 1 - j) + 1;
        if (dir > 0) fill(x, y + j, len, 1, c);
        else fill(x + h / 2 - len + 1, y + j, len, 1, c);
    }
}

static int inside(int32_t px, int32_t py, int x, int y, int w, int h) {
    return px >= x && py >= y && px < x + w && py < y + h;
}

static void fmt_time(char* out, uint32_t frames, uint32_t rate) {
    uint32_t s = rate ? frames / rate : 0;
    out[0] = (char)('0' + (s / 600) % 10);
    out[1] = (char)('0' + (s / 60) % 10);
    out[2] = ':';
    out[3] = (char)('0' + (s % 60) / 10);
    out[4] = (char)('0' + s % 10);
    out[5] = 0;
    if (out[0] == '0') memmove(out, out + 1, 5);
}

// ------------------------------------------------------------------ playlist

#define MAX_TRACKS 64
typedef struct {
#ifdef KOS_RING3_AUDIO_APP
    char path[KOS_SC_PATH_CAPACITY];
    char name[40];
#else
    char path[64];
    char name[16];
#endif
    uint32_t size;
} entry_t;

static entry_t g_list[MAX_TRACKS];
static int g_count, g_sel, g_top, g_cur = -1;

static int has_ext(const char* n) {
    int len = (int)strlen(n);
    char a, b, c;
    if (len < 5 || n[len - 4] != '.') return 0;
    a = (char)(n[len - 3] | 32);
    b = (char)(n[len - 2] | 32);
    c = (char)(n[len - 1] | 32);
    return (a == 'w' && b == 'a' && c == 'v') || (a == 'o' && b == 'g' && c == 'g');
}

static void add_track(const char* dir, const char* name, uint32_t size) {
    entry_t* e;
    uint32_t i = 0, k = 0;
    if (g_count >= MAX_TRACKS) return;
    e = &g_list[g_count];
    if (dir) {
        for (; dir[i] && k < sizeof e->path - 2; ++i) e->path[k++] = dir[i];
        if (dir[i]) return;
        if (k && e->path[k - 1] != '/') e->path[k++] = '/';
    }
    for (i = 0; name[i] && k < sizeof e->path - 1; ++i) e->path[k++] = name[i];
    if (name[i]) return;
    e->path[k] = 0;
    // the name shown: the last part of the path, lower case
    {
        const char* b = e->path;
        const char* p;
        for (p = e->path; *p; ++p)
            if (*p == '/') b = p + 1;
        for (k = 0; b[k] && k < sizeof e->name - 1; ++k)
            e->name[k] = (b[k] >= 'A' && b[k] <= 'Z') ? (char)(b[k] + 32) : b[k];
        e->name[k] = 0;
    }
    for (i = 0; i < (uint32_t)g_count; ++i)
        if (strcmp(g_list[i].path, e->path) == 0) return;    // listed already
    e->size = size;
    g_count++;
}

static const char* g_scan_dir;
#ifdef KOS_RING3_AUDIO_APP
static int offer_file(const char* name, uint32_t size) {
    if (has_ext(name)) add_track(g_scan_dir, name, size);
    return g_count < MAX_TRACKS;
}
static void scan(const char* dir) {
    g_scan_dir = dir;
    audio_app_enum_files(dir, offer_file);
}
#else
static int32_t scan_entry(const void* p, void* ud) {
    const kos_direntry_t* d = (const kos_direntry_t*)p;
    (void)ud;
    if (!d->isDir && has_ext((const char*)d->name)) add_track(g_scan_dir, (const char*)d->name, d->size);
    return 1;
}

static void scan(const char* dir) {
    g_scan_dir = dir;
    kos_enumdir((const int8_t*)dir, scan_entry, 0);
}
#endif

// ------------------------------------------------------------------ sources

enum { SRC_NONE, SRC_WAV, SRC_OGG };

static struct {
    int kind;
    const char* path;
    uint32_t rate, channels, total;      // total frames, 0 if unknown
    char title[64], artist[64], format[48];
    wav_info_t wav;
    uint32_t wav_pos;                    // frames read so far (WAV)
} g_src;

static int32_t src_read_at(void* ctx, uint32_t off, uint8_t* buf, uint32_t len) {
    (void)ctx;
    return kos_readfile_at((const int8_t*)g_src.path, off, buf, len, 0);
}
static int ogg_read_at(void* ctx, unsigned off, unsigned char* buf, unsigned len) {
    return src_read_at(ctx, off, buf, len);
}

// Length of an Ogg stream: the granule position of its last page
static uint32_t ogg_total_frames(uint32_t size) {
    static uint8_t tail[16384];
    uint32_t start = size > sizeof tail ? size - (uint32_t)sizeof tail : 0, n, i;
    int32_t got = kos_readfile_at((const int8_t*)g_src.path, start, tail, size - start, 0);
    if (got < 27) return 0;
    n = (uint32_t)got;
    for (i = n - 27 + 1; i-- > 0;)
        if (tail[i] == 'O' && tail[i + 1] == 'g' && tail[i + 2] == 'g' && tail[i + 3] == 'S' &&
            tail[i + 4] == 0 && (tail[i + 5] & 0x04)) {
            if (tail[i + 10] | tail[i + 11] | tail[i + 12] | tail[i + 13]) return 0;   // over 2^32
            return wav_le32(tail + i + 6);
        }
    return 0;
}

static void copy_str(char* d, const char* s, uint32_t cap) {
    uint32_t i = 0;
    for (; s && s[i] && i + 1 < cap; ++i) d[i] = s[i];
    d[i] = 0;
}

static void append(char* d, const char* s, uint32_t cap) {
    uint32_t n = (uint32_t)strlen(d);
    copy_str(d + n, s, cap - n);
}

static void append_u(char* d, uint32_t v, uint32_t cap) {
    char b[12];
    int i = 11;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    append(d, b + i, cap);
}

// Opens g_src.path; 0 or -1 with *why set
static int src_open(const char* path, const char** why) {
    uint32_t size = 0;
    uint8_t magic[4];
    vd_close();
    memset(&g_src, 0, sizeof g_src);
    g_src.path = path;
    const int32_t got = kos_readfile_at((const int8_t*)path, 0, magic, 4, &size);
    if (got < 4) {
#ifdef KOS_RING3_AUDIO_APP
        *why = got == KOS_SC_E_ACCESS ? "Path not allowed" : "Cannot read file";
#else
        *why = "cannot read the file";
#endif
        return -1;
    }
    if (magic[0] == 'O' && magic[1] == 'g' && magic[2] == 'g' && magic[3] == 'S') {
        vd_info info;
        int r = vd_open(ogg_read_at, 0, size, &info, why);
        if (r != VD_OK) return -1;
        if (info.channels < 1 || info.channels > 2) { vd_close(); *why = "only mono or stereo"; return -1; }
        if (info.rate != 44100 && info.rate != 48000) { vd_close(); *why = "only 44100 or 48000 Hz"; return -1; }
        g_src.kind = SRC_OGG;
        g_src.rate = info.rate;
        g_src.channels = (uint32_t)info.channels;
        copy_str(g_src.title, info.title, sizeof g_src.title);
        copy_str(g_src.artist, info.artist, sizeof g_src.artist);
        g_src.total = ogg_total_frames(size);
        copy_str(g_src.format, "Ogg Vorbis", sizeof g_src.format);
    } else {
        int32_t r = wav_parse(src_read_at, 0, size, &g_src.wav, why);
        if (r != WAV_OK) return -1;
        g_src.kind = SRC_WAV;
        g_src.rate = g_src.wav.rate;
        g_src.channels = g_src.wav.channels;
        g_src.total = g_src.wav.frames;
        copy_str(g_src.format, "WAV 16-bit", sizeof g_src.format);
    }
    append(g_src.format, ", ", sizeof g_src.format);
    append_u(g_src.format, g_src.rate, sizeof g_src.format);
    append(g_src.format, g_src.channels == 1 ? " Hz mono" : " Hz stereo", sizeof g_src.format);
    return 0;
}

// Up to max frames into out. Returns frames, 0 at the end, -1 on an error
static int32_t src_read(int16_t* out, uint32_t max, const char** why) {
    if (g_src.kind == SRC_OGG) {
        int frames = 0, r = vd_decode(out, (int)max, &frames, why);
        if (r == VD_OK) return frames;
        if (r == VD_END) return 0;
        return -1;
    }
    if (g_src.kind == SRC_WAV) {
        uint32_t left = g_src.wav.frames - g_src.wav_pos, bytes;
        int32_t got;
        if (left == 0) return 0;
        if (max > left) max = left;
        bytes = max * g_src.wav.block_align;
        got = kos_readfile_at((const int8_t*)g_src.path, g_src.wav.data_offset + g_src.wav_pos * g_src.wav.block_align,
                              (uint8_t*)out, bytes, 0);
        if (got != (int32_t)bytes) { *why = "read error"; return -1; }
        g_src.wav_pos += max;
        return (int32_t)max;
    }
    return 0;
}

static void src_close(void) {
    if (g_src.kind == SRC_OGG) vd_close();
#ifdef KOS_RING3_AUDIO_APP
    audio_app_close_input();
#endif
    g_src.kind = SRC_NONE;
}

// ------------------------------------------------------------------ playback

enum { ST_STOPPED, ST_PLAYING, ST_PAUSED, ST_ENDING };

#define HIST_FRAMES 48000u                 // > the stream's buffer (rate / 4)
static int16_t g_pcm[VD_MAX_PACKET_FRAMES * 2];
static int16_t g_hist[HIST_FRAMES * 2];
#ifdef KOS_RING3_AUDIO_APP
static uint32_t g_replay;                  // raw history still to queue
#endif
static uint32_t g_hist_w;                  // frames written to the history, ever

static struct {
    int state;
    kos_audio_stream_t s;
    uint32_t pcm_len, pcm_pos;             // frames in g_pcm, and taken from it
    uint32_t written;                      // position of the next frame written (track frames)
    uint32_t paused_queued;                // frames still queued when it paused
    uint32_t volume;                       // 0..100
    int muted;
    char msg[80];
    uint32_t msg_color;
} g = { ST_STOPPED, 0, 0, 0, 0, 0, 80, 0, "", 0 };

static void set_msg(const char* a, const char* b, uint32_t color) {
    g.msg[0] = 0;
    append(g.msg, a, sizeof g.msg);
    if (b) append(g.msg, b, sizeof g.msg);
    g.msg_color = color;
    g_dirty = 1;
}

static void apply_volume(void) {
    // volume% of unity, exact at 100% (unity passes the samples unchanged)
#ifndef KOS_RING3_AUDIO_APP
    if (g.s) kos_audio_set_volume(g.s, g.volume * KOS_AUDIO_VOLUME_UNITY / 100u, (uint32_t)g.muted);
#endif
}

// Frames written and not heard yet: the stream's queue and what the service
// already handed to the hardware (delay_frames counts both; a stop drops both)
static int32_t write_samples(const int16_t* src, uint32_t frames) {
#ifdef KOS_RING3_AUDIO_APP
    // Scale only this player's stream; retain raw samples for pause/resume.
    int16_t pcm[512 * 2];
    if (frames > 512) frames = 512;
    const int32_t volume = g.muted ? 0 : (int32_t)g.volume;
    if (volume != 100) {
        for (uint32_t i = 0; i < frames * g_src.channels; ++i)
            pcm[i] = (int16_t)((int32_t)src[i] * volume / 100);
        src = pcm;
    }
#endif
    return kos_audio_write(g.s, src, frames, 0);
}

static uint32_t queued(void) {
    kos_audio_status_t st;
    uint32_t q;
    if (!g.s) return 0;
    memset(&st, 0, sizeof st);
    st.struct_size = sizeof st;
    if (kos_audio_status(g.s, &st) != KOS_AUDIO_OK) return 0;
    q = st.delay_frames > st.queued_frames ? st.delay_frames : st.queued_frames;
#ifdef KOS_RING3_AUDIO_APP
    q += g_replay;
#endif
    return q > g.written ? g.written : q;
}

// Position heard now, in the track's frames
static uint32_t position(void) {
    uint32_t q;
    if (g.state == ST_STOPPED) return 0;
    if (g.state == ST_PAUSED) return g.written - g.paused_queued;
    q = queued();
    return g.written > q ? g.written - q : 0;
}

static void close_stream(void) {
    if (g.s) {
#ifndef KOS_RING3_AUDIO_APP
        kos_audio_stop(g.s);
#endif
        kos_audio_close(g.s);
        g.s = 0;
    }
}

static void stop_playback(void) {
    close_stream();
#ifdef KOS_RING3_AUDIO_APP
    g_replay = 0;
#endif
    src_close();
    g.state = ST_STOPPED;
    g.pcm_len = g.pcm_pos = 0;
    g.written = 0;
    g_dirty = 1;
}

static int open_stream(void) {
    kos_audio_stream_desc_t d;
    int32_t r;
    const char* n = "player";
    uint32_t i;
    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_AUDIO_ABI_VERSION;
    d.format.sample_format = KOS_AUDIO_FORMAT_S16LE;
    d.format.channels = g_src.channels;
    d.format.rate = g_src.rate;
    d.buffer_frames = g_src.rate / 4;     // 250 ms: what a pause has to keep
    for (i = 0; n[i]; ++i) d.name[i] = n[i];
    r = kos_audio_open(&d, &g.s);
    if (r != KOS_AUDIO_OK) {
        g.s = 0;
        set_msg(r == KOS_AUDIO_E_UNAVAILABLE ? "No sound card" :
                r == KOS_AUDIO_E_LIMIT ? "Too many sounds playing" : "The sound card refused the stream", 0, C_ERR);
        return -1;
    }
    apply_volume();
    return 0;
}

static void play_index(int i) {
    const char* why = "";
    if (i < 0 || i >= g_count) return;
    stop_playback();
    g_cur = i;
    g_sel = i;
    if (src_open(g_list[i].path, &why) != 0) {
        src_close();
        set_msg(why, 0, C_ERR);
        g_cur = -1;
        return;
    }
    if (open_stream() != 0) { src_close(); g_cur = -1; return; }
    g.state = ST_PLAYING;
    g.written = 0;
    g_hist_w = 0;
    set_msg("", 0, C_DIM);
}

static void next_track(int dir) {
    int i;
    if (!g_count) return;
    i = (g_cur < 0 ? g_sel : g_cur) + dir;
    if (i < 0) i = g_count - 1;
    if (i >= g_count) i = 0;
    play_index(i);
}

static void hist_put(const int16_t* f, uint32_t n) {
    uint32_t ch = g_src.channels, k;
    for (k = 0; k < n; ++k) {
        uint32_t at = (g_hist_w + k) % HIST_FRAMES;
        g_hist[at * 2] = f[k * ch];
        if (ch == 2) g_hist[at * 2 + 1] = f[k * ch + 1];
    }
    g_hist_w += n;
}

static void pause_playback(void) {
    if (g.state != ST_PLAYING && g.state != ST_ENDING) return;
    g.paused_queued = queued();
    if (g.paused_queued > g_hist_w) g.paused_queued = g_hist_w;
#ifdef KOS_RING3_AUDIO_APP
    close_stream();
    g_replay = 0;
#else
    kos_audio_stop(g.s);
#endif
    g.state = ST_PAUSED;
    g_dirty = 1;
}

static void resume_playback(void) {
#ifdef KOS_RING3_AUDIO_APP
    if (g.state != ST_PAUSED) return;
    if (open_stream() != 0) { stop_playback(); return; }
    g_replay = g.paused_queued;
#else
    uint32_t n = g.paused_queued, from, ch = g_src.channels;
    if (g.state != ST_PAUSED) return;
    // What was queued and not heard yet, again
    from = g_hist_w - n;
    while (n) {
        int16_t tmp[512 * 2];
        uint32_t k, m = n > 512 ? 512 : n;
        int32_t w;
        for (k = 0; k < m; ++k) {
            uint32_t at = (from + k) % HIST_FRAMES;
            tmp[k * ch] = g_hist[at * 2];
            if (ch == 2) tmp[k * ch + 1] = g_hist[at * 2 + 1];
        }
        w = kos_audio_write(g.s, tmp, m, 100);
        if (w <= 0) break;
        from += (uint32_t)w;
        n -= (uint32_t)w;
    }
#endif
    g.paused_queued = 0;
    g.state = g.pcm_pos >= g.pcm_len && g_src.kind == SRC_NONE ? ST_ENDING : ST_PLAYING;
    g_dirty = 1;
}

// WAV only: jump to a frame
static void seek_to(uint32_t frame) {
    int was_paused = g.state == ST_PAUSED;
    if (g_src.kind != SRC_WAV || g.state == ST_STOPPED) return;
    if (frame >= g_src.total) frame = g_src.total ? g_src.total - 1 : 0;
#ifdef KOS_RING3_AUDIO_APP
    close_stream();
    g_replay = 0;
    if (!was_paused && open_stream() != 0) { stop_playback(); return; }
#else
    kos_audio_stop(g.s);
#endif
    g_src.wav_pos = frame;
    g.written = frame;
    g.pcm_len = g.pcm_pos = 0;
    g.paused_queued = 0;
    g_hist_w = 0;
    g.state = was_paused ? ST_PAUSED : ST_PLAYING;
    g_dirty = 1;
}

// Keeps the stream fed; returns 1 if it did something
static int feed(void) {
    int did = 0, n_loops = 0;
#ifdef KOS_RING3_AUDIO_APP
    if ((g.state == ST_PLAYING || g.state == ST_ENDING) && g_replay) {
        const uint32_t from = g_hist_w - g_replay;
        const uint32_t count = g_replay > 512 ? 512 : g_replay;
        int16_t raw[512 * 2];
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t at = ((from + i) % HIST_FRAMES) * 2;
            raw[i * g_src.channels] = g_hist[at];
            if (g_src.channels == 2) raw[i * 2 + 1] = g_hist[at + 1];
        }
        const int32_t w = write_samples(raw, count);
        if (w < 0) {
            stop_playback();
            set_msg("The sound card failed", 0, C_ERR);
            return 1;
        }
        g_replay -= (uint32_t)w;
        return w > 0;
    }
#endif
    if (g.state == ST_ENDING) {
        int32_t r = kos_audio_drain(g.s, 0);
        if (r == KOS_AUDIO_OK) {
            int last = g_cur;
            stop_playback();
            if (last + 1 < g_count) play_index(last + 1);
            else { g_cur = -1; set_msg("End of the list", 0, C_DIM); }
            return 1;
        }
        if (r != KOS_AUDIO_E_TIMEOUT) {
            stop_playback();
            set_msg("The sound card failed", 0, C_ERR);
            return 1;
        }
        return 0;
    }
    if (g.state != ST_PLAYING) return 0;
    while (n_loops++ < 8) {
        int32_t w;
        uint32_t avail;
        if (g.pcm_pos >= g.pcm_len) {
            const char* why = "";
            int32_t got = src_read(g_pcm, VD_MAX_PACKET_FRAMES, &why);
            if (got < 0) {
                char m[80];
                m[0] = 0;
                append(m, g_list[g_cur].name, sizeof m);
                append(m, ": ", sizeof m);
                append(m, why, sizeof m);
                stop_playback();
                g_cur = -1;
                set_msg(m, 0, C_ERR);
                return 1;
            }
            if (got == 0) {
                src_close();
                g.state = ST_ENDING;
                kos_audio_drain(g.s, 0);           // plays the tail, even a short one
                return 1;
            }
            g.pcm_len = (uint32_t)got;
            g.pcm_pos = 0;
        }
        avail = g.pcm_len - g.pcm_pos;
        w = write_samples(g_pcm + g.pcm_pos * g_src.channels, avail);
        if (w < 0) {
            stop_playback();
            set_msg("The sound card failed", 0, C_ERR);
            return 1;
        }
        if (w == 0) break;                         // the queue is full
        hist_put(g_pcm + g.pcm_pos * g_src.channels, (uint32_t)w);
        g.pcm_pos += (uint32_t)w;
        g.written += (uint32_t)w;
        did = 1;
    }
    return did;
}

static void toggle_play(void) {
    if (g.state == ST_PLAYING || g.state == ST_ENDING) pause_playback();
    else if (g.state == ST_PAUSED) resume_playback();
    else play_index(g_sel);
}

static void set_volume(int v) {
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    g.volume = (uint32_t)v;
    apply_volume();
    g_dirty = 1;
}

// ------------------------------------------------------------------ drawing

static void button(int x, int icon, int hot) {
    int cx = x + BTN_S / 2, cy = BTN_Y + BTN_S / 2;
    uint32_t c = C_TEXT;
    fill(x, BTN_Y, BTN_S, BTN_S, hot ? C_BTN_HI : C_BTN);
    switch (icon) {
        case 0:  // previous
            fill(cx - 9, cy - 7, 3, 15, c);
            triangle(cx - 6, cy - 7, 15, -1, c);
            triangle(cx + 1, cy - 7, 15, -1, c);
            break;
        case 1:  // play
            triangle(cx - 5, cy - 9, 19, 1, c);
            break;
        case 2:  // pause
            fill(cx - 7, cy - 8, 5, 17, c);
            fill(cx + 3, cy - 8, 5, 17, c);
            break;
        case 3:  // stop
            fill(cx - 7, cy - 7, 15, 15, c);
            break;
        case 4:  // next
            triangle(cx - 9, cy - 7, 15, 1, c);
            triangle(cx - 2, cy - 7, 15, 1, c);
            fill(cx + 7, cy - 7, 3, 15, c);
            break;
    }
}

static int btn_x(int i) { return 20 + i * (BTN_S + 8); }

static void draw(void) {
    char t[16], line[96];
    uint32_t pos = position(), total = g_src.total;
    int i;
    fill(0, 0, W, H, C_BG);
    // Header: the song
    fill(0, 0, W, 58, C_PANEL);
    if (g.state != ST_STOPPED) {
        const char* title = g_src.title[0] ? g_src.title : (g_cur >= 0 ? g_list[g_cur].name : "");
        text(16, 10, title, C_TEXT, 2, (W - 32) / 16);
        line[0] = 0;
        if (g_src.artist[0]) { append(line, g_src.artist, sizeof line); append(line, "  -  ", sizeof line); }
        append(line, g_src.format, sizeof line);
        text(16, 36, line, C_DIM, 1, (W - 32) / 8);
    } else {
        text(16, 10, "KOs Player", C_TEXT, 2, 30);
        text(16, 36, "WAV and Ogg Vorbis", C_DIM, 1, 60);
    }
    // Progress
    fmt_time(t, pos, g_src.rate ? g_src.rate : 1);
    text(16, BAR_Y + 1, g.state == ST_STOPPED ? "-:--" : t, C_TEXT, 1, 8);
    if (total && g.state != ST_STOPPED) fmt_time(t, total, g_src.rate);
    else copy_str(t, "-:--", sizeof t);
    text(BAR_X + BAR_W + 12, BAR_Y + 1, t, C_DIM, 1, 8);
    fill(BAR_X, BAR_Y, BAR_W, BAR_H, C_BTN);
    if (total && g.state != ST_STOPPED) {
        uint32_t per = total / BAR_W ? total / BAR_W : 1;   // frames per pixel (no 64-bit math)
        int px = (int)((pos > total ? total : pos) / per);
        if (px > BAR_W) px = BAR_W;
        fill(BAR_X, BAR_Y, px, BAR_H, g_src.kind == SRC_WAV ? C_ACCENT : C_ACCENT2);
    }
    // Buttons
    button(btn_x(0), 0, inside(g_mx, g_my, btn_x(0), BTN_Y, BTN_S, BTN_S));
    button(btn_x(1), (g.state == ST_PLAYING || g.state == ST_ENDING) ? 2 : 1,
           inside(g_mx, g_my, btn_x(1), BTN_Y, BTN_S, BTN_S));
    button(btn_x(2), 3, inside(g_mx, g_my, btn_x(2), BTN_Y, BTN_S, BTN_S));
    button(btn_x(3), 4, inside(g_mx, g_my, btn_x(3), BTN_Y, BTN_S, BTN_S));
    // Volume
    text(VOL_X - 72, VOL_Y + 1, g.muted ? "Muted" : "Volume", g.muted ? C_ERR : C_DIM, 1, 8);
    fill(VOL_X, VOL_Y, VOL_W, BAR_H, C_BTN);
    fill(VOL_X, VOL_Y, (int)(g.volume * VOL_W / 100), BAR_H, g.muted ? C_DIM : C_ACCENT);
    line[0] = 0;
    append_u(line, g.volume, sizeof line);
    append(line, "%", sizeof line);
    text(VOL_X + VOL_W + 8, VOL_Y + 1, line, C_TEXT, 1, 5);
    // List
    fill(0, LIST_Y - 8, W, 1, C_PANEL);
    if (!g_count) text(16, LIST_Y + 4, "No WAV or Ogg files found", C_DIM, 1, (W - 32) / 8);
    for (i = 0; i < LIST_ROWS && g_top + i < g_count; ++i) {
        int k = g_top + i, y = LIST_Y + i * ROW_H;
        uint32_t c = k == g_cur ? C_PLAYING : C_TEXT;
        if (k == g_sel) fill(8, y - 3, W - 16, ROW_H, C_SEL);
        else if (inside(g_mx, g_my, 8, y - 3, W - 16, ROW_H)) fill(8, y - 3, W - 16, ROW_H, C_PANEL);
        if (k == g_cur) triangle(14, y - 1, 9, 1, C_PLAYING);
        text(28, y, g_list[k].name, c, 1, (W - 96) / 8);
        line[0] = 0;
        append_u(line, g_list[k].size / 1024u, sizeof line);
        append(line, " KB", sizeof line);
        text(W - 16 - (int)strlen(line) * 8, y, line, C_DIM, 1, 12);
    }
    // Status line
    fill(0, H - 20, W, 20, C_PANEL);
    if (g.msg[0]) text(10, H - 14, g.msg, g.msg_color, 1, (W - 20) / 8);
    else text(10, H - 14, "Space play/pause  S stop  Esc close", C_DIM, 1, (W - 20) / 8);
    {
        kos_gfx_surface_t s;
        s.struct_size = sizeof s;
        s.format = KOS_GFX_FORMAT_XRGB8888;
        s.width = W;
        s.height = H;
        s.stride = W * 4;
        s.length = W * H * 4;
        s.pixels = g_fb;
        kos_gfx_present(g_win, &s);
    }
    g_dirty = 0;
}

// ------------------------------------------------------------------ input

static void ensure_visible(void) {
    if (g_sel < g_top) g_top = g_sel;
    if (g_sel >= g_top + LIST_ROWS) g_top = g_sel - LIST_ROWS + 1;
}

static void bar_drag(int32_t x) {
    if (g_drag == 1 && g_src.kind == SRC_WAV && g_src.total) {
        int32_t px = x - BAR_X;
        if (px < 0) px = 0;
        if (px > BAR_W) px = BAR_W;
        seek_to(g_src.total / BAR_W * (uint32_t)px +
                g_src.total % BAR_W * (uint32_t)px / BAR_W);
    } else if (g_drag == 2) {
        set_volume((int)((x - VOL_X) * 100 / (VOL_W - 1)));   // the last pixel is 100%
    }
}

static void on_mouse_down(int32_t x, int32_t y) {
    int i;
    for (i = 0; i < 4; ++i)
        if (inside(x, y, btn_x(i), BTN_Y, BTN_S, BTN_S)) {
            if (i == 0) next_track(-1);
            else if (i == 1) toggle_play();
            else if (i == 2) stop_playback();
            else next_track(1);
            g_dirty = 1;
            return;
        }
    if (inside(x, y, BAR_X, BAR_Y - 4, BAR_W, BAR_H + 8)) {
        if (g_src.kind == SRC_WAV) { g_drag = 1; bar_drag(x); }
        else if (g_src.kind == SRC_OGG) set_msg("Seeking works in WAV files only", 0, C_DIM);
        return;
    }
    if (inside(x, y, VOL_X, VOL_Y - 4, VOL_W, BAR_H + 8)) { g_drag = 2; bar_drag(x); return; }
    if (y >= LIST_Y - 3) {
        int row = (y - (LIST_Y - 3)) / ROW_H;
        if (row < LIST_ROWS && g_top + row < g_count) {
            g_sel = g_top + row;
            play_index(g_sel);
        }
    }
}

// Returns 0 when the window should close
static int on_event(const kos_gfx_event_t* e) {
    switch (e->type) {
        case KOS_GFX_EVENT_CLOSE: return 0;
        case KOS_GFX_EVENT_MOUSE_DOWN:
            if (KOS_GFX_MOUSE_BUTTON(*e) == KOS_GFX_BUTTON_LEFT) on_mouse_down(KOS_GFX_MOUSE_X(*e), KOS_GFX_MOUSE_Y(*e));
            break;
        case KOS_GFX_EVENT_MOUSE_UP:
            if (KOS_GFX_MOUSE_BUTTON(*e) == KOS_GFX_BUTTON_LEFT) g_drag = 0;
            break;
        case KOS_GFX_EVENT_MOUSE_MOVE:
            g_mx = KOS_GFX_MOUSE_X(*e);
            g_my = KOS_GFX_MOUSE_Y(*e);
            if (g_drag && (KOS_GFX_MOUSE_BUTTONS(*e) & KOS_GFX_BUTTON_LEFT)) bar_drag(g_mx);
            g_dirty = 1;
            break;
        case KOS_GFX_EVENT_FOCUS_OUT:
            g_drag = 0;
            break;
        case KOS_GFX_EVENT_KEY_DOWN:
            switch (e->key) {
                case KOS_GFX_KEY_ESCAPE: return 0;
                case KOS_GFX_KEY_SPACE: toggle_play(); break;
                case KOS_GFX_KEY_ENTER: play_index(g_sel); break;
                case KOS_GFX_KEY_UP: if (g_sel > 0) g_sel--; ensure_visible(); break;
                case KOS_GFX_KEY_DOWN: if (g_sel + 1 < g_count) g_sel++; ensure_visible(); break;
                case KOS_GFX_KEY_PAGEUP: g_sel -= LIST_ROWS; if (g_sel < 0) g_sel = 0; ensure_visible(); break;
                case KOS_GFX_KEY_PAGEDOWN: g_sel += LIST_ROWS; if (g_sel >= g_count) g_sel = g_count - 1; if (g_sel < 0) g_sel = 0; ensure_visible(); break;
                case KOS_GFX_KEY_LEFT: seek_to(position() > 5u * g_src.rate ? position() - 5u * g_src.rate : 0); break;
                case KOS_GFX_KEY_RIGHT: seek_to(position() + 5u * g_src.rate); break;
                default:
                    switch (e->text) {
                        case 'n': case 'N': next_track(1); break;
                        case 'p': case 'P': next_track(-1); break;
                        case 's': case 'S': stop_playback(); break;
                        case 'm': case 'M': g.muted = !g.muted; apply_volume(); break;
                        case '+': case '=': set_volume((int)g.volume + 10); break;
                        case '-': set_volume((int)g.volume - 10); break;
                    }
            }
            g_dirty = 1;
            break;
    }
    return 1;
}

// ------------------------------------------------------------------ main

int main(void) {
    kos_gfx_window_desc_t d;
    int32_t argc = kos_argc(), i, r;
    uint32_t last_draw = 0;
    int run = 1, first_arg = -1;
#ifdef KOS_RING3_AUDIO_APP
    int denied = 0;
#endif

    for (i = 1; i < argc; ++i) {
        const char* a = (const char*)kos_argv(i);
        uint32_t size = 0;
        const int32_t rc = kos_readfile_at((const int8_t*)a, 0, (uint8_t*)g_pcm, 0, &size);
#ifdef KOS_RING3_AUDIO_APP
        audio_app_close_input();
        if (rc < 0) denied = rc;
#endif
        if (rc < 0) {
            kos_printf("player: %s: %s\n", a,
#ifdef KOS_RING3_AUDIO_APP
                       rc == KOS_SC_E_ACCESS ? "path not allowed" :
#endif
                       "cannot open it");
            continue;
        }
        const int idx = g_count;
        add_track(0, a, size);
        if (first_arg < 0 && g_count > idx) first_arg = idx;
    }
    scan("/usr/share/sounds");
#ifdef KOS_RING3_AUDIO_APP
    scan("/home/examples");
    const uint32_t uid = audio_app_uid();
    if (uid != 0xffffffffu) {
        char home[40] = "/home/users/";
        append_u(home, uid, sizeof(home));
        scan(home);
        append(home, "/music", sizeof(home));
        scan(home);
    }
#else
    scan("/home/music");
    scan("/home");
#endif

    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_GFX_ABI_VERSION;
    d.width = W;
    d.height = H;
    d.format = KOS_GFX_FORMAT_XRGB8888;
    copy_str(d.title, "Music Player", sizeof d.title);
    r = kos_gfx_open(&d, &g_win);
    if (r != KOS_GFX_OK) {
        kos_printf("player: %s\n", r == KOS_GFX_E_UNAVAILABLE ? "needs the graphical desktop" : "cannot open a window");
        return 1;
    }
    if (kos_audio_device_count() <= 0) set_msg("No sound card: nothing will be heard", 0, C_ERR);
    if (first_arg >= 0) play_index(first_arg);
#ifdef KOS_RING3_AUDIO_APP
    else if (denied < 0)
        set_msg(denied == KOS_SC_E_ACCESS ? "Path not allowed" : "Cannot open file", 0, C_ERR);
#endif

    while (run) {
        kos_gfx_event_t e;
        int active = g.state == ST_PLAYING || g.state == ST_ENDING;
        uint32_t now;
        // Events: wait for one when idle, take what is there while playing
        r = kos_gfx_next_event(g_win, &e, active ? 0 : 100);
        while (r > 0) {
            if (!on_event(&e)) { run = 0; break; }
            r = kos_gfx_next_event(g_win, &e, 0);
        }
        if (!run || r < 0) break;
        if (feed()) g_dirty = g_dirty || g.state != ST_PLAYING;
        now = kos_uptime_ms();
        if (active && now - last_draw >= 250) g_dirty = 1;     // the progress bar
        if (g_dirty) {
            draw();
            last_draw = now;
        }
#ifdef KOS_RING3_AUDIO_APP
        if (g.state == ST_PLAYING || g.state == ST_ENDING) kos_sleep_ms(10);
#else
        if (g.state == ST_PLAYING && g.s)
            kos_audio_wait(g.s, g_src.rate / 16, 20);
        else if (g.state == ST_ENDING)
            kos_sleep_ms(20);
#endif
    }
    stop_playback();
    kos_gfx_close(g_win);
    return 0;
}
