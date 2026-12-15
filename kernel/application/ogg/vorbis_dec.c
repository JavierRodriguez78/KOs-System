/* Ogg Vorbis decoding for KOs programs (#38): see vorbis_dec.h.
 *
 * Built for KOs with -DKOS_OGG_SHIM -nostdinc -I application/ogg/shim: the
 * shim headers give stb_vorbis the little libc it uses, and this file
 * gives malloc stubs and qsort. The host tests (tests/ogg) build it against
 * the host's libc instead. */

#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PULLDATA_API
#define STB_VORBIS_NO_INTEGER_CONVERSION
#include "stb_vorbis.c"

#include "vorbis_dec.h"

#ifdef KOS_OGG_SHIM
/* No allocator in KOs programs: stb_vorbis is always given a buffer, so it
   never calls these; they fail if it ever did. */
void* malloc(size_t n) { (void)n; return NULL; }
void* realloc(void* p, size_t n) { (void)p; (void)n; return NULL; }
void free(void* p) { (void)p; }
#endif

/* qsort for the shim (shim/stdlib.h maps qsort to it): a heapsort, with no
   recursion and no memory. stb_vorbis sorts codewords once per codebook
   while it reads the setup header. Built on the host too, for the tests. */
static void swap_bytes(unsigned char* a, unsigned char* b, size_t size) {
    while (size--) {
        unsigned char t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

static void sift_down(unsigned char* base, size_t root, size_t n, size_t size,
                      int (*cmp)(const void*, const void*)) {
    for (;;) {
        size_t child = root * 2 + 1, top = root;
        if (child < n && cmp(base + child * size, base + top * size) > 0) top = child;
        if (child + 1 < n && cmp(base + (child + 1) * size, base + top * size) > 0) top = child + 1;
        if (top == root) return;
        swap_bytes(base + root * size, base + top * size, size);
        root = top;
    }
}

void kos_ogg_qsort(void* base_, size_t n, size_t size, int (*cmp)(const void*, const void*)) {
    unsigned char* base = (unsigned char*)base_;
    size_t i;
    if (n < 2 || size == 0) return;
    for (i = n / 2; i-- > 0;) sift_down(base, i, n, size, cmp);
    for (i = n - 1; i > 0; --i) {
        swap_bytes(base, base + i * size, size);
        sift_down(base, 0, i, size, cmp);
    }
}

/* ------------------------------------------------------------ state */

#define PAGE_HEADER 27

static unsigned char g_win[VD_WINDOW_BYTES];      /* checked pages, in order */
static char g_mem[VD_DECODER_BYTES] __attribute__((aligned(16)));

static struct {
    int open;                    /* 1 open, 0 closed, -1 ended or failed */
    vd_read_fn read;
    void* ctx;
    unsigned file_size;
    unsigned file_off;           /* next page in the file */
    unsigned win_pos, win_len;   /* g_win[win_pos..win_len) not decoded yet */
    unsigned serial, next_seq;
    int pages;                   /* pages read */
    int eos;                     /* the last page is in the window */
    stb_vorbis* v;
    int channels;
    float** pcm;                 /* the last packet decoded */
    int pcm_frames, pcm_done;
} g;

static unsigned g_crc_table[256];

static void crc_init(void) {
    unsigned i, k;
    if (g_crc_table[1]) return;
    for (i = 0; i < 256; ++i) {
        unsigned r = i << 24;
        for (k = 0; k < 8; ++k) r = (r & 0x80000000u) ? (r << 1) ^ 0x04C11DB7u : r << 1;
        g_crc_table[i] = r;
    }
}

/* The Ogg CRC: polynomial 0x04C11DB7, not reflected, starting at 0 */
static unsigned page_crc(const unsigned char* p, unsigned len) {
    unsigned crc = 0, i;
    for (i = 0; i < len; ++i) {
        unsigned char b = (i >= 22 && i < 26) ? 0 : p[i];    /* the CRC field counts as zero */
        crc = (crc << 8) ^ g_crc_table[((crc >> 24) ^ b) & 0xFFu];
    }
    return crc;
}

static unsigned le32(const unsigned char* p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

/* Reads exactly len bytes at off; 0 ok, VD_E_TRUNCATED if the file is
   shorter, VD_E_READ if the reader failed */
static int read_exact(unsigned off, unsigned char* buf, unsigned len) {
    while (len) {
        int got = g.read(g.ctx, off, buf, len);
        if (got < 0) return VD_E_READ;
        if (got == 0 || (unsigned)got > len) return VD_E_TRUNCATED;
        off += (unsigned)got;
        buf += got;
        len -= (unsigned)got;
    }
    return 0;
}

static void compact(void) {
    if (g.win_pos == 0) return;
    memmove(g_win, g_win + g.win_pos, g.win_len - g.win_pos);
    g.win_len -= g.win_pos;
    g.win_pos = 0;
}

/* Reads the next page, checks it and appends it to the window. Returns 0,
   VD_END after the last page, or an error. */
static int next_page(const char** why) {
    unsigned char* h;
    unsigned nseg, body = 0, total, i;
    int r;
    if (g.eos) return VD_END;
    if (g.file_off >= g.file_size) {
        *why = g.pages ? "the file ends before the stream's last page" : "the file is empty";
        return g.pages ? VD_E_TRUNCATED : VD_E_NOT_OGG;
    }
    if (g.file_off + PAGE_HEADER > g.file_size) {
        *why = g.pages ? "the file ends inside a page header" : "too short for an Ogg page";
        return g.pages ? VD_E_TRUNCATED : VD_E_NOT_OGG;
    }
    if (g.win_len + PAGE_HEADER + 255 > VD_WINDOW_BYTES) compact();
    if (g.win_len + PAGE_HEADER + 255 > VD_WINDOW_BYTES) {
        *why = "a packet is larger than the decoder's window";
        return VD_E_TOO_BIG;
    }
    h = g_win + g.win_len;
    r = read_exact(g.file_off, h, PAGE_HEADER);
    if (r) { *why = r == VD_E_READ ? "read error" : "the file ends inside a page header"; return r; }
    if (h[0] != 'O' || h[1] != 'g' || h[2] != 'g' || h[3] != 'S') {
        *why = g.pages ? "a page does not start with OggS (damaged or cut)" : "no Ogg page at the start";
        return g.pages ? VD_E_CORRUPT : VD_E_NOT_OGG;
    }
    if (h[4] != 0) { *why = "unknown Ogg version"; return VD_E_CORRUPT; }
    nseg = h[26];
    r = read_exact(g.file_off + PAGE_HEADER, h + PAGE_HEADER, nseg);
    if (r) { *why = r == VD_E_READ ? "read error" : "the file ends inside a page header"; return r; }
    for (i = 0; i < nseg; ++i) body += h[PAGE_HEADER + i];
    total = PAGE_HEADER + nseg + body;
    if (g.win_len + total > VD_WINDOW_BYTES) {
        compact();
        h = g_win + g.win_len;
        if (g.win_len + total > VD_WINDOW_BYTES) {
            *why = g.v ? "a packet is larger than the decoder's window"
                       : "the headers are larger than the decoder's window (embedded cover art?)";
            return VD_E_TOO_BIG;
        }
        /* the header moved with the window: read it again */
        r = read_exact(g.file_off, h, PAGE_HEADER + nseg);
        if (r) { *why = "read error"; return r; }
    }
    if (g.file_off + total > g.file_size) { *why = "the file ends inside a page"; return VD_E_TRUNCATED; }
    r = read_exact(g.file_off + PAGE_HEADER + nseg, h + PAGE_HEADER + nseg, body);
    if (r) { *why = r == VD_E_READ ? "read error" : "the file ends inside a page"; return r; }
    if (page_crc(h, total) != le32(h + 22)) {
        *why = "a page's CRC does not match (damaged data)";
        return VD_E_CORRUPT;
    }
    if (g.pages == 0) {
        if (!(h[5] & 0x02)) { *why = "the first page does not start a stream"; return VD_E_NOT_OGG; }
        g.serial = le32(h + 14);
        g.next_seq = le32(h + 18);
    } else {
        if (le32(h + 14) != g.serial) {
            *why = "more than one stream in the file (multiplexed Ogg is not played)";
            return VD_E_NOT_VORBIS;
        }
        if (h[5] & 0x02) { *why = "a page starts the stream again"; return VD_E_CORRUPT; }
    }
    if (le32(h + 18) != g.next_seq) { *why = "a page is missing (sequence number jumps)"; return VD_E_CORRUPT; }
    g.next_seq++;
    g.pages++;
    if (h[5] & 0x04) g.eos = 1;
    g.file_off += total;
    g.win_len += total;
    return 0;
}

static int stb_error(int e, const char** why) {
    switch (e) {
        case VORBIS_outofmem:              *why = "the decoder's memory is too small for this file"; return VD_E_NO_MEMORY;
        case VORBIS_feature_not_supported: *why = "uses floor type 0 (not supported)"; return VD_E_NOT_VORBIS;
        case VORBIS_too_many_channels:     *why = "too many channels"; return VD_E_NOT_VORBIS;
        case VORBIS_invalid_first_page:
        case VORBIS_ogg_skeleton_not_supported:
                                           *why = "the stream is not Vorbis (Opus, FLAC, video...?)"; return VD_E_NOT_VORBIS;
        case VORBIS_invalid_setup:         *why = "invalid Vorbis setup header"; return VD_E_CORRUPT;
        case VORBIS_invalid_stream:        *why = "invalid Vorbis audio packet"; return VD_E_CORRUPT;
        case VORBIS_unexpected_eof:        *why = "a packet ends early"; return VD_E_CORRUPT;
        default:                           *why = "invalid Vorbis stream"; return VD_E_CORRUPT;
    }
}

static int fail(int r) {
    vd_close();
    g.open = -1;
    return r;
}

static void copy_comment(char* dst, const char* src, unsigned skip) {
    unsigned i = 0;
    src += skip;
    for (; src[i] && i < 63; ++i) dst[i] = (src[i] >= 32 && src[i] < 127) ? src[i] : '?';
    dst[i] = 0;
}

static int key_is(const char* c, const char* key) {
    for (; *key; ++c, ++key) {
        char a = *c;
        if (a >= 'a' && a <= 'z') a = (char)(a - 32);
        if (a != *key) return 0;
    }
    return *c == '=';
}

int vd_open(vd_read_fn read, void* ctx, unsigned file_size, vd_info* info, const char** why) {
    static const char* none = "";
    stb_vorbis_alloc alloc;
    int r, err = 0, used = 0;
    if (!why) why = &none;
    *why = "";
    vd_close();
    memset(&g, 0, sizeof g);
    memset(info, 0, sizeof *info);
    crc_init();
    g.read = read;
    g.ctx = ctx;
    g.file_size = file_size;
    alloc.alloc_buffer = g_mem;
    alloc.alloc_buffer_length_in_bytes = (int)sizeof g_mem;
    /* The three headers: give stb_vorbis every page read so far until they
       are all there */
    for (;;) {
        r = next_page(why);
        if (r == VD_END) { *why = "the stream ends inside its headers"; return fail(VD_E_TRUNCATED); }
        if (r) return fail(r);
        g.v = stb_vorbis_open_pushdata(g_win, (int)g.win_len, &used, &err, &alloc);
        if (g.v) break;
        if (err != VORBIS_need_more_data) return fail(stb_error(err, why));
    }
    g.win_pos = (unsigned)used;
    g.open = 1;
    {
        stb_vorbis_info vi = stb_vorbis_get_info(g.v);
        stb_vorbis_comment vc = stb_vorbis_get_comment(g.v);
        int i;
        info->rate = vi.sample_rate;
        info->channels = vi.channels;
        info->setup_bytes = vi.setup_memory_required;
        info->temp_bytes = vi.temp_memory_required;
        info->header_bytes = (unsigned)used;
        g.channels = vi.channels;
        if (vc.vendor) copy_comment(info->vendor, vc.vendor, 0);
        for (i = 0; i < vc.comment_list_length; ++i) {
            const char* c = vc.comment_list[i];
            if (!c) continue;
            if (key_is(c, "TITLE") && !info->title[0]) copy_comment(info->title, c, 6);
            else if (key_is(c, "ARTIST") && !info->artist[0]) copy_comment(info->artist, c, 7);
        }
        if (vi.channels < 1 || vi.sample_rate == 0) {
            *why = "no channels or no rate";
            return fail(VD_E_CORRUPT);
        }
    }
    return VD_OK;
}

/* 1.0 is 32768: rounds to nearest (half away from zero) and clamps to
   16 bits */
static short to_s16(float v) {
    float s = v * 32768.0f;
    int i;
    if (s >= 32767.0f) return 32767;
    if (s <= -32768.0f) return -32768;
    i = (int)(s < 0 ? s - 0.5f : s + 0.5f);    /* C casts truncate toward zero */
    return (short)i;
}

int vd_decode(short* out, int max_frames, int* frames, const char** why) {
    static const char* none = "";
    if (!why) why = &none;
    *why = "";
    *frames = 0;
    if (g.open != 1 || max_frames < 1) { *why = "the decoder is not open"; return VD_E_STATE; }
    while (g.pcm_done >= g.pcm_frames) {
        int ch = 0, samples = 0, used, e;
        float** pcm = 0;
        used = stb_vorbis_decode_frame_pushdata(g.v, g_win + g.win_pos, (int)(g.win_len - g.win_pos),
                                                &ch, &pcm, &samples);
        e = stb_vorbis_get_error(g.v);
        if (e && e != VORBIS_need_more_data) return fail(stb_error(e, why));
        if (used == 0 && samples == 0) {
            /* the next packet is not all there: one more page */
            int r = next_page(why);
            if (r == VD_END) {
                if (g.win_pos < g.win_len) {
                    *why = "the last page ends inside a packet";
                    return fail(VD_E_CORRUPT);
                }
                g.open = -1;
                return VD_END;
            }
            if (r) return fail(r);
            continue;
        }
        g.win_pos += (unsigned)used;
        if (g.win_pos > g.win_len) { *why = "decoder overran its data"; return fail(VD_E_CORRUPT); }
        if (samples > 0) {
            g.pcm = pcm;
            g.pcm_frames = samples;
            g.pcm_done = 0;
        }
    }
    {
        int n = g.pcm_frames - g.pcm_done, i, c, k = 0;
        if (n > max_frames) n = max_frames;
        for (i = 0; i < n; ++i)
            for (c = 0; c < g.channels; ++c)
                out[k++] = to_s16(g.pcm[c][g.pcm_done + i]);
        g.pcm_done += n;
        *frames = n;
    }
    return VD_OK;
}

unsigned vd_file_offset(void) { return g.file_off; }

/* The setup's tables (the decoder's own state included) and the scratch
   memory a packet needs at most */
unsigned vd_memory_used(void) {
    if (!g.v) return 0;
    return (unsigned)g.v->setup_offset + (unsigned)g.v->temp_memory_required;
}

void vd_close(void) {
    if (g.v) stb_vorbis_close(g.v);
    g.v = 0;
    g.open = 0;
    g.pcm_frames = g.pcm_done = 0;
}
