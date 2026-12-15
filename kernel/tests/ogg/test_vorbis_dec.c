// Host tests of the Ogg Vorbis decoder of playogg (#38), with ASan/UBSan.
//
//   test_vorbis_dec SONG.OGG FRAMES SHORT.OGG FRAMES
//
// Both are valid 48 kHz stereo Vorbis files of FRAMES frames: the test tune
// (disk/usr/share/sounds/faro.ogg) and 2 s of it (tests/ogg/short.ogg, made
// by tools/make_ogg.py song --seconds 2), used where a test decodes the
// file thousands of times. The tests:
//   - the x87 math of kos_math.h against the host's libm, and the heapsort;
//   - decoding page by page, in blocks of any size, gives exactly what
//     stb_vorbis gives for the whole file in memory, and FRAMES frames;
//   - the file cut at every page boundary and at many points inside pages
//     always fails (truncated, or not Ogg when nothing is left);
//   - every single damaged byte (a sample of them) is caught by the page
//     checks before anything from that page is played;
//   - damaged pages with their CRC fixed (stb_vorbis's own checks) never
//     crash or loop, and the decoder can open the next file afterwards;
//   - a page missing, a second stream, a failing reader, an empty file and
//     a file that is not Ogg.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../application/ogg/kos_math.h"
#include "../../application/ogg/vorbis_dec.c"

static int g_fail;
#define EXPECT(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

typedef struct {
    const unsigned char* data;
    unsigned size;
    unsigned fail_at;            // the reader fails at or past this offset
} mem_file;

static int mem_read(void* ctx, unsigned off, unsigned char* buf, unsigned len) {
    mem_file* m = (mem_file*)ctx;
    if (off >= m->fail_at) return -1;
    if (off >= m->size) return 0;
    if (len > m->size - off) len = m->size - off;
    if (len > 3000) len = 3000;                // short reads, as a filesystem may give
    memcpy(buf, m->data + off, len);
    return (int)len;
}

static unsigned char* load(const char* path, unsigned* size) {
    FILE* f = fopen(path, "rb");
    long n;
    unsigned char* p;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    p = (unsigned char*)malloc((size_t)n + 1);
    if (fread(p, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(p); return NULL; }
    fclose(f);
    *size = (unsigned)n;
    return p;
}

// Decodes a whole file with vd_*; returns the last code and fills *frames
// (and out, up to cap samples, when given)
static int decode_all(const unsigned char* data, unsigned size, unsigned fail_at, int block,
                      short* out, unsigned cap, unsigned* frames, const char** why) {
    static short buf[VD_MAX_PACKET_FRAMES * 16];
    mem_file m = { data, size, fail_at };
    vd_info info;
    int r, n, steps = 0;
    *frames = 0;
    r = vd_open(mem_read, &m, size, &info, why);
    if (r != VD_OK) return r;
    if (block > VD_MAX_PACKET_FRAMES) block = VD_MAX_PACKET_FRAMES;
    for (;;) {
        r = vd_decode(buf, block, &n, why);
        if (r != VD_OK) break;
        if (out && (*frames + (unsigned)n) * (unsigned)info.channels <= cap)
            memcpy(out + *frames * (unsigned)info.channels, buf, (size_t)n * (size_t)info.channels * sizeof(short));
        *frames += (unsigned)n;
        if (++steps > 50000000) { r = -100; break; }   // never: a loop
    }
    vd_close();
    return r;
}

// Reference: stb_vorbis given the whole file at once, no page checks
static unsigned reference(const unsigned char* data, unsigned size, short* out, unsigned cap) {
    static char mem[VD_DECODER_BYTES];
    stb_vorbis_alloc a = { mem, (int)sizeof mem };
    int used = 0, err = 0, ch, samples;
    unsigned pos, frames = 0;
    float** pcm;
    stb_vorbis* v = stb_vorbis_open_pushdata(data, (int)size, &used, &err, &a);
    if (!v) return 0;
    pos = (unsigned)used;
    for (;;) {
        int n = stb_vorbis_decode_frame_pushdata(v, data + pos, (int)(size - pos), &ch, &pcm, &samples);
        if (n == 0 && samples == 0) break;
        pos += (unsigned)n;
        for (int i = 0; i < samples; ++i)
            for (int c = 0; c < ch; ++c)
                if ((frames + (unsigned)i) * (unsigned)ch + (unsigned)c < cap)
                    out[(frames + (unsigned)i) * (unsigned)ch + (unsigned)c] = to_s16(pcm[c][i]);
        frames += (unsigned)samples;
    }
    stb_vorbis_close(v);
    return frames;
}

typedef struct { unsigned off, len; } page_t;

static int pages_of(const unsigned char* d, unsigned size, page_t* out, int max) {
    unsigned off = 0;
    int n = 0;
    while (off + 27 <= size && n < max && memcmp(d + off, "OggS", 4) == 0) {
        unsigned nseg = d[off + 26], body = 0;
        for (unsigned i = 0; i < nseg; ++i) body += d[off + 27 + i];
        out[n].off = off;
        out[n].len = 27 + nseg + body;
        off += out[n].len;
        n++;
    }
    return n;
}

static void fix_crc(unsigned char* page, unsigned len) {
    unsigned c;
    crc_init();
    c = page_crc(page, len);
    page[22] = (unsigned char)c;
    page[23] = (unsigned char)(c >> 8);
    page[24] = (unsigned char)(c >> 16);
    page[25] = (unsigned char)(c >> 24);
}

static unsigned g_rng = 12345;
static unsigned rnd(void) {
    g_rng = g_rng * 1103515245u + 12345u;
    return (g_rng >> 8) & 0xFFFFFFu;
}

static int cmp_int(const void* a, const void* b) {
    int x = *(const int*)a, y = *(const int*)b;
    return x < y ? -1 : x > y;
}

static void test_math(void) {
    double worst = 0;
    for (int i = -2000; i <= 2000; ++i) {
        double x = i * 0.0031415926;
        double e1 = fabs(kos_sin(x) - sin(x)), e2 = fabs(kos_cos(x) - cos(x));
        if (e1 > worst) worst = e1;
        if (e2 > worst) worst = e2;
    }
    EXPECT(worst < 1e-14, "sin/cos differ from libm by %g", worst);
    for (int i = 1; i <= 5000; ++i) {
        double x = i * 0.73;
        EXPECT(fabs(kos_log(x) - log(x)) <= 1e-13 * fabs(log(x)) + 1e-15, "log(%g)", x);
        EXPECT(fabs(kos_exp(x / 100) - exp(x / 100)) <= 1e-13 * exp(x / 100), "exp(%g)", x / 100);
        EXPECT(fabs(kos_exp(-x / 100) - exp(-x / 100)) <= 1e-13 * exp(-x / 100), "exp(%g)", -x / 100);
        EXPECT(kos_floor(x - 2000) == floor(x - 2000), "floor(%g)", x - 2000);
        EXPECT(kos_ldexp(x, i % 40 - 20) == ldexp(x, i % 40 - 20), "ldexp(%g)", x);
    }
    EXPECT(kos_floor(-0.5) == -1.0 && kos_floor(2.0) == 2.0 && kos_floor(-3.0) == -3.0, "floor edges");
    // What lookup1_values does: r = floor(exp(log(entries)/dim)), checked with pow
    for (int entries = 1; entries < 20000; entries += 7)
        for (int dim = 1; dim <= 8; ++dim) {
            int r = (int)kos_floor(kos_exp(kos_log((double)entries) / dim));
            int rr = (int)floor(exp(log((double)entries) / dim));
            EXPECT(r == rr || (int)kos_pow(r + 1, dim) <= entries || (int)kos_pow(r, dim) > entries,
                  "lookup1 %d %d", entries, dim);
            EXPECT(fabs(kos_pow(r + 1, dim) - pow(r + 1, dim)) <= 1e-12 * pow(r + 1, dim), "pow %d %d", r + 1, dim);
        }
    // The x87 control word is left as it was (floor changes it for a moment)
    {
        unsigned short cw0, cw1;
        __asm__ __volatile__("fnstcw %0" : "=m"(cw0));
        (void)kos_floor(1.5);
        __asm__ __volatile__("fnstcw %0" : "=m"(cw1));
        EXPECT(cw0 == cw1, "floor changed the control word %04x -> %04x", cw0, cw1);
    }
    // Heapsort
    for (int n = 0; n < 300; n += 7) {
        int a[300], b[300];
        for (int i = 0; i < n; ++i) a[i] = b[i] = (int)(rnd() % 50) - 25;
        kos_ogg_qsort(a, (size_t)n, sizeof a[0], cmp_int);
        qsort(b, (size_t)n, sizeof b[0], cmp_int);
        EXPECT(memcmp(a, b, (size_t)n * sizeof a[0]) == 0, "heapsort of %d", n);
    }
    printf("math: x87 functions match libm (sin/cos within %g), heapsort ok\n", worst);
}

static void test_good(const unsigned char* d, unsigned size, unsigned expect) {
    unsigned cap = expect * 2 + 8, frames, ref_frames;
    short* ref = (short*)calloc(cap, sizeof(short));
    short* got = (short*)calloc(cap, sizeof(short));
    const char* why;
    static const int blocks[] = { VD_MAX_PACKET_FRAMES, 1, 7, 1000 };
    ref_frames = reference(d, size, ref, cap);
    EXPECT(ref_frames == expect, "stb_vorbis decodes %u frames, expected %u", ref_frames, expect);
    for (unsigned b = 0; b < sizeof blocks / sizeof blocks[0]; ++b) {
        memset(got, 0, cap * sizeof(short));
        int r = decode_all(d, size, ~0u, blocks[b], got, cap, &frames, &why);
        EXPECT(r == VD_END, "blocks of %d: ended with %d (%s)", blocks[b], r, why);
        EXPECT(frames == expect, "blocks of %d: %u frames, expected %u", blocks[b], frames, expect);
        EXPECT(memcmp(got, ref, (size_t)expect * 2 * sizeof(short)) == 0, "blocks of %d: samples differ from stb_vorbis", blocks[b]);
    }
    {
        mem_file m = { d, size, ~0u };
        vd_info info;
        EXPECT(vd_open(mem_read, &m, size, &info, &why) == VD_OK, "open");
        EXPECT(info.rate == 48000 && info.channels == 2, "format %u Hz x%d", info.rate, info.channels);
        EXPECT(strcmp(info.title, "Faro") == 0, "title '%s'", info.title);
        printf("good: %u Hz x%d, \"%s\" by \"%s\", vendor \"%s\"\n", info.rate, info.channels, info.title, info.artist, info.vendor);
        printf("good: headers %u bytes, setup %u bytes, temp %u bytes, decoder memory used %u of %u\n",
               info.header_bytes, info.setup_bytes, info.temp_bytes, vd_memory_used(), VD_DECODER_BYTES);
        vd_close();
        int n;
        EXPECT(vd_decode(got, 10, &n, &why) == VD_E_STATE, "decode after close");
    }
    printf("good: %u frames, identical to stb_vorbis on the whole file, in blocks of 4096, 1, 7 and 1000\n", expect);
    free(ref);
    free(got);
}

static void test_truncated(const unsigned char* d, unsigned size, const page_t* pg, int np) {
    unsigned frames, tried = 0;
    const char* why;
    for (int i = 0; i < np; ++i) {
        unsigned cuts[4] = { pg[i].off, pg[i].off + 10, pg[i].off + 27 + 1, pg[i].off + pg[i].len - 1 };
        for (int k = 0; k < 4; ++k) {
            unsigned cut = cuts[k];
            if (cut >= size) continue;
            int r = decode_all(d, cut, ~0u, VD_MAX_PACKET_FRAMES, 0, 0, &frames, &why);
            tried++;
            if (cut < 27) EXPECT(r == VD_E_NOT_OGG, "cut at %u: %d (%s)", cut, r, why);
            else EXPECT(r == VD_E_TRUNCATED, "cut at %u: %d (%s), expected truncated", cut, r, why);
        }
    }
    for (unsigned cut = 0; cut < size; cut += 97) {
        int r = decode_all(d, cut, ~0u, VD_MAX_PACKET_FRAMES, 0, 0, &frames, &why);
        tried++;
        EXPECT(r == VD_E_TRUNCATED || (cut < 27 && r == VD_E_NOT_OGG), "cut at %u: %d (%s)", cut, r, why);
    }
    printf("truncated: %u cuts, every one refused\n", tried);
}

static void test_damage(const unsigned char* d, unsigned size, const page_t* pg, int np) {
    unsigned char* b = (unsigned char*)malloc(size);
    unsigned frames, tried = 0, by_crc = 0;
    const char* why;
    // Single damaged bytes: a page check must catch every one
    for (unsigned i = 0; i < 4000; ++i) {
        unsigned at = i < 200 ? i : rnd() % size;
        unsigned char x = (unsigned char)(1u << (rnd() % 8));
        memcpy(b, d, size);
        b[at] ^= x;
        int r = decode_all(b, size, ~0u, VD_MAX_PACKET_FRAMES, 0, 0, &frames, &why);
        tried++;
        EXPECT(r < 0, "byte %u ^ %02x: not caught (%d)", at, x, r);
        if (r == VD_E_CORRUPT && strstr(why, "CRC")) by_crc++;
    }
    printf("damaged: %u single damaged bytes, all refused (%u by the CRC)\n", tried, by_crc);
    // Damaged pages with a good CRC: stb_vorbis's own checks; it must never
    // crash or loop (ASan/UBSan watch it). Any result is allowed.
    unsigned ends = 0, errors = 0;
    for (unsigned i = 0; i < 3000; ++i) {
        int p = (int)(rnd() % (unsigned)np);
        memcpy(b, d, size);
        for (int k = 0, n = 1 + (int)(rnd() % 8); k < n; ++k) {
            unsigned hdr = 27 + d[pg[p].off + 26];
            if (pg[p].len <= hdr) break;
            unsigned at = pg[p].off + hdr + rnd() % (pg[p].len - hdr);
            b[at] = (unsigned char)rnd();
        }
        fix_crc(b + pg[p].off, pg[p].len);
        int r = decode_all(b, size, ~0u, VD_MAX_PACKET_FRAMES, 0, 0, &frames, &why);
        EXPECT(r != -100, "page %d damaged: the decoder loops", p);
        if (r == VD_END) ends++; else errors++;
    }
    // The decoder still works after all that
    int r = decode_all(d, size, ~0u, VD_MAX_PACKET_FRAMES, 0, 0, &frames, &why);
    EXPECT(r == VD_END, "a good file after damaged ones: %d (%s)", r, why);
    printf("damaged: 3000 damaged pages with a good CRC: %u played to the end, %u refused, no crash\n", ends, errors);
    free(b);
}

static void test_other(const unsigned char* d, unsigned size, const page_t* pg, int np) {
    unsigned char* b = (unsigned char*)malloc(size * 2);
    unsigned frames;
    const char* why;
    int r;
    // A page missing
    memcpy(b, d, pg[np / 2].off);
    memcpy(b + pg[np / 2].off, d + pg[np / 2 + 1].off, size - pg[np / 2 + 1].off);
    r = decode_all(b, size - pg[np / 2].len, ~0u, 4096, 0, 0, &frames, &why);
    EXPECT(r == VD_E_CORRUPT && strstr(why, "missing"), "page removed: %d (%s)", r, why);
    // A page of another stream in the middle
    memcpy(b, d, size);
    b[pg[np / 2].off + 14] ^= 1;
    fix_crc(b + pg[np / 2].off, pg[np / 2].len);
    r = decode_all(b, size, ~0u, 4096, 0, 0, &frames, &why);
    EXPECT(r == VD_E_NOT_VORBIS && strstr(why, "stream"), "second stream: %d (%s)", r, why);
    // The reader fails in the middle, and at the start
    r = decode_all(d, size, size / 2, 4096, 0, 0, &frames, &why);
    EXPECT(r == VD_E_READ, "reader fails: %d (%s)", r, why);
    r = decode_all(d, size, 0, 4096, 0, 0, &frames, &why);
    EXPECT(r == VD_E_READ, "reader fails at once: %d (%s)", r, why);
    // Empty, not Ogg, the headers only
    r = decode_all(d, 0, ~0u, 4096, 0, 0, &frames, &why);
    EXPECT(r == VD_E_NOT_OGG, "empty: %d (%s)", r, why);
    memset(b, 'x', 4096);
    r = decode_all(b, 4096, ~0u, 4096, 0, 0, &frames, &why);
    EXPECT(r == VD_E_NOT_OGG, "not Ogg: %d (%s)", r, why);
    r = decode_all(d, pg[0].len, ~0u, 4096, 0, 0, &frames, &why);
    EXPECT(r == VD_E_TRUNCATED, "first page only: %d (%s)", r, why);
    // Trailing bytes after the last page are ignored (as a chained stream would be)
    memcpy(b, d, size);
    memset(b + size, 0xEE, 1000);
    r = decode_all(b, size + 1000, ~0u, 4096, 0, 0, &frames, &why);
    EXPECT(r == VD_END, "bytes after the last page: %d (%s)", r, why);
    printf("other: missing page, second stream, failing reader, empty, not Ogg, headers only, trailing bytes\n");
    free(b);
}

int main(int argc, char** argv) {
    unsigned size = 0, ssize = 0;
    static page_t pg[4096];
    if (argc != 5) {
        printf("usage: %s SONG.OGG FRAMES SHORT.OGG FRAMES\n", argv[0]);
        return 2;
    }
    unsigned char* d = load(argv[1], &size);
    unsigned char* sd = load(argv[3], &ssize);
    if (!d || !sd) {
        printf("cannot read %s or %s\n", argv[1], argv[3]);
        return 2;
    }
    printf("files: %s, %u bytes; %s, %u bytes\n", argv[1], size, argv[3], ssize);
    test_math();
    test_good(d, size, (unsigned)strtoul(argv[2], 0, 10));
    test_good(sd, ssize, (unsigned)strtoul(argv[4], 0, 10));
    int np = pages_of(sd, ssize, pg, 4096);
    printf("short file: %d pages\n", np);
    test_truncated(sd, ssize, pg, np);
    test_damage(sd, ssize, pg, np);
    test_other(sd, ssize, pg, np);
    free(d);
    free(sd);
    if (g_fail) {
        printf("%d check(s) failed\n", g_fail);
        return 1;
    }
    printf("all Ogg Vorbis decoder tests passed\n");
    return 0;
}
