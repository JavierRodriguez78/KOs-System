// Host tests of the WAV parser used by playwav (#37). The files are built
// in memory; the read function serves them like kos_readfile_at.
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../../application/wav_parse.h"

static int g_failed = 0, g_checks = 0;
#define EXPECT(c) do { ++g_checks; if (!(c)) { ++g_failed; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

typedef struct { uint8_t b[16384]; uint32_t n; int fail_reads; uint32_t max_read; } File;

static int32_t mem_read(void* ctx, uint32_t off, uint8_t* buf, uint32_t len) {
    File* f = (File*)ctx;
    if (f->fail_reads) return -1;
    if (len > f->max_read) f->max_read = len;
    if (off >= f->n) return 0;
    if (len > f->n - off) len = f->n - off;
    memcpy(buf, f->b + off, len);
    return (int32_t)len;
}

static void put(File* f, const void* p, uint32_t n) { memcpy(f->b + f->n, p, n); f->n += n; }
static void put32(File* f, uint32_t v) { uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; put(f, b, 4); }
static void put16(File* f, uint32_t v) { uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; put(f, b, 2); }
static void set32(File* f, uint32_t at, uint32_t v) { f->b[at] = (uint8_t)v; f->b[at + 1] = (uint8_t)(v >> 8); f->b[at + 2] = (uint8_t)(v >> 16); f->b[at + 3] = (uint8_t)(v >> 24); }

static void riff(File* f) { f->n = 0; f->fail_reads = 0; f->max_read = 0; put(f, "RIFF", 4); put32(f, 0); put(f, "WAVE", 4); }
static void fmt(File* f, uint32_t tag, uint32_t ch, uint32_t rate, uint32_t bits) {
    put(f, "fmt ", 4); put32(f, 16);
    put16(f, tag); put16(f, ch); put32(f, rate); put32(f, rate * ch * bits / 8); put16(f, ch * bits / 8); put16(f, bits);
}
static void chunk(File* f, const char* id, uint32_t size, int pad) {
    put(f, id, 4); put32(f, size);
    for (uint32_t i = 0; i < size; ++i) f->b[f->n++] = (uint8_t)(i * 7 + 1);
    if (pad && (size & 1)) f->b[f->n++] = 0;
}
static void close_riff(File* f) { set32(f, 4, f->n - 8); }

static int32_t parse(File* f, wav_info_t* w, const char** why) { return wav_parse(mem_read, f, f->n, w, why); }

static File f;
static wav_info_t w;
static const char* why;

static void test_valid() {
    riff(&f); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 4800, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_OK);
    EXPECT(w.channels == 2 && w.rate == 48000 && w.block_align == 4 && w.data_offset == 44 && w.data_bytes == 4800 && w.frames == 1200 && !w.extensible);
    EXPECT(f.max_read <= 40);                           // never reads the sound itself

    // Mono 44.1 kHz; LIST before fmt, an odd chunk with its pad, data before
    // another unknown chunk
    riff(&f); chunk(&f, "LIST", 27, 1); fmt(&f, 1, 1, 44100, 16); chunk(&f, "data", 882, 1); chunk(&f, "id3 ", 5, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_OK);
    EXPECT(w.channels == 1 && w.rate == 44100 && w.block_align == 2 && w.data_offset == 12 + 8 + 28 + 24 + 8 && w.frames == 441);

    // data before fmt
    riff(&f); chunk(&f, "data", 400, 1); fmt(&f, 1, 2, 44100, 16); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_OK && w.data_offset == 20 && w.frames == 100);

    // The last chunk odd-sized without its pad byte
    riff(&f); fmt(&f, 1, 1, 48000, 16); chunk(&f, "data", 200, 0); chunk(&f, "junk", 3, 0); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_OK && w.frames == 100);

    // Bytes after the RIFF size are ignored
    riff(&f); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 40, 1); close_riff(&f); chunk(&f, "tail", 10, 1);
    EXPECT(parse(&f, &w, &why) == WAV_OK && w.frames == 10);

    // Empty data: a valid file with no sound
    riff(&f); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 0, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_OK && w.frames == 0);
}

static void extensible(File* f, uint32_t bits, uint32_t valid, uint16_t sub) {
    static const uint8_t tail[14] = { 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 };
    put(f, "fmt ", 4); put32(f, 40);
    put16(f, 0xFFFE); put16(f, 2); put32(f, 48000); put32(f, 48000 * 2 * bits / 8); put16(f, 2 * bits / 8); put16(f, bits);
    put16(f, 22); put16(f, valid); put32(f, 3); put16(f, sub); put(f, tail, 14);
}

static void test_extensible() {
    riff(&f); extensible(&f, 16, 16, 1); chunk(&f, "data", 400, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_OK && w.extensible && w.frames == 100);
    riff(&f); extensible(&f, 16, 16, 3); chunk(&f, "data", 400, 1); close_riff(&f);   // float subformat
    EXPECT(parse(&f, &w, &why) == WAV_E_FORMAT);
    riff(&f); extensible(&f, 32, 24, 1); chunk(&f, "data", 400, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_FORMAT);
    riff(&f); extensible(&f, 16, 12, 1); chunk(&f, "data", 400, 1); close_riff(&f);   // 12 valid bits in 16: plays
    EXPECT(parse(&f, &w, &why) == WAV_OK && w.frames == 100);
    // An extensible tag in a plain 16-byte fmt chunk: its extension is missing
    riff(&f); fmt(&f, 0xFFFE, 2, 48000, 16); chunk(&f, "data", 400, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);
    riff(&f); extensible(&f, 16, 16, 1); f.b[12 + 8 + 26 + 13] ^= 1; chunk(&f, "data", 400, 1); close_riff(&f);   // a GUID byte wrong
    EXPECT(parse(&f, &w, &why) == WAV_E_FORMAT);
}

static void test_not_wav() {
    f.n = 0; f.fail_reads = 0;
    EXPECT(parse(&f, &w, &why) == WAV_E_NOT_WAV);
    put(&f, "hello world, not a wav file at all", 34);
    EXPECT(parse(&f, &w, &why) == WAV_E_NOT_WAV);
    riff(&f); memcpy(f.b + 8, "AVI ", 4); fmt(&f, 1, 2, 48000, 16); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_NOT_WAV);
    riff(&f); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 40, 1); close_riff(&f);
    f.fail_reads = 1;
    EXPECT(parse(&f, &w, &why) == WAV_E_READ);
    // The file is shorter than the size it was said to have (it shrank)
    riff(&f); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 40, 1); close_riff(&f);
    const uint32_t real = f.n;
    f.n = 8;
    EXPECT(wav_parse(mem_read, &f, real, &w, &why) == WAV_E_READ);
    f.n = 30;
    EXPECT(wav_parse(mem_read, &f, real, &w, &why) == WAV_E_READ);
    f.n = 16;                                   // inside the first chunk header
    EXPECT(wav_parse(mem_read, &f, real, &w, &why) == WAV_E_READ);
}

static void test_truncated() {
    // A good file cut anywhere is refused: as not a WAV only before "RIFF"
    // is whole, else as truncated
    File good;
    riff(&good); fmt(&good, 1, 2, 48000, 16); chunk(&good, "LIST", 9, 1); chunk(&good, "data", 400, 1); close_riff(&good);
    int all = 1;
    for (uint32_t n = 0; n < good.n; ++n) {
        f = good; f.n = n;
        const int32_t r = parse(&f, &w, &why);
        if (!(r == WAV_E_TRUNCATED || (n < 4 && r == WAV_E_NOT_WAV))) { all = 0; printf("  cut at %u: %d (%s)\n", n, r, why); }
    }
    EXPECT(all);
    // A data size past the end with a RIFF size that agrees with the file
    riff(&f); fmt(&f, 1, 2, 48000, 16); put(&f, "data", 4); put32(&f, 100000); chunk(&f, "xxxx", 100, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_TRUNCATED);
}

static void test_malformed() {
    riff(&f); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 400, 1); close_riff(&f); set32(&f, 4, 2);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);                                       // RIFF size < 4
    riff(&f); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 400, 1); chunk(&f, "abcd", 10, 1); set32(&f, 4, f.n - 8 - 15);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);                                       // a chunk past the RIFF size
    riff(&f); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 400, 1); set32(&f, 4, 100);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);                                       // the data in the file, past the RIFF size
    riff(&f); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 400, 1); put(&f, "abc", 3); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);                                       // half a chunk header
    riff(&f); put(&f, "fmt ", 4); put32(&f, 14); put16(&f, 1); put16(&f, 2); put32(&f, 48000); put32(&f, 192000); put16(&f, 4); chunk(&f, "data", 40, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);                                       // fmt too short
    riff(&f); fmt(&f, 1, 2, 48000, 16); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 40, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);
    riff(&f); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 40, 1); chunk(&f, "data", 40, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);
    riff(&f); chunk(&f, "data", 40, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);                                       // no fmt
    riff(&f); fmt(&f, 1, 2, 48000, 16); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);                                       // no data
    riff(&f); fmt(&f, 1, 2, 48000, 16); chunk(&f, "data", 402, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);                                       // half a frame
    riff(&f); fmt(&f, 1, 2, 48000, 16); f.b[12 + 8 + 12] = 2; chunk(&f, "data", 40, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);                                       // block align
    riff(&f); fmt(&f, 1, 2, 48000, 16); set32(&f, 12 + 8 + 8, 176400); chunk(&f, "data", 40, 1); close_riff(&f);
    EXPECT(parse(&f, &w, &why) == WAV_E_MALFORMED);                                       // byte rate
}

static void test_formats() {
    const struct { uint32_t tag, ch, rate, bits; } bad[] = {
        { 1, 2, 48000, 8 }, { 1, 2, 48000, 24 }, { 1, 2, 48000, 32 }, { 3, 2, 48000, 32 },   // 8/24/32-bit, float
        { 3, 2, 48000, 16 },                                                                 // float tag, even at 16 bits
        { 2, 2, 48000, 16 }, { 0x55, 2, 44100, 16 },                                         // ADPCM, MP3
        { 1, 3, 48000, 16 }, { 1, 6, 48000, 16 }, { 1, 0, 48000, 16 },                        // channels
        { 1, 2, 22050, 16 }, { 1, 2, 32000, 16 }, { 1, 1, 96000, 16 }, { 1, 2, 0, 16 },       // rates
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        riff(&f); fmt(&f, bad[i].tag, bad[i].ch, bad[i].rate, bad[i].bits); chunk(&f, "data", 48, 1); close_riff(&f);
        const int32_t r = parse(&f, &w, &why);
        if (r != WAV_E_FORMAT) printf("  format %u: %d (%s)\n", i, r, why);
        EXPECT(r == WAV_E_FORMAT && why[0]);
    }
}

// Random damage: never a crash (ASan), and anything accepted is coherent
static void test_fuzz() {
    File good;
    riff(&good); chunk(&good, "LIST", 13, 1); fmt(&good, 1, 2, 44100, 16); chunk(&good, "data", 800, 1); close_riff(&good);
    uint32_t seed = 12345, ok = 0, bad = 0;
    for (int k = 0; k < 200000; ++k) {
        f = good;
        const int hits = 1 + k % 4;
        for (int j = 0; j < hits; ++j) {
            seed = seed * 1103515245u + 12345u;
            const uint32_t at = (seed >> 8) % 80;                         // the headers
            seed = seed * 1103515245u + 12345u;
            f.b[at] = (uint8_t)(seed >> 16);
        }
        if (k % 7 == 0) { seed = seed * 1103515245u + 12345u; f.n = (seed >> 8) % (good.n + 1); }
        const int32_t r = parse(&f, &w, &why);
        if (r == WAV_OK) {
            ++ok;
            if (!(w.data_offset <= f.n && w.data_bytes <= f.n - w.data_offset && w.frames * w.block_align == w.data_bytes &&
                  (w.channels == 1 || w.channels == 2) && (w.rate == 44100 || w.rate == 48000) && w.block_align == w.channels * 2)) {
                ++bad;
            }
        } else if (!why[0]) {
            ++bad;                                                        // an error always says why
        }
    }
    printf("  fuzz: 200000 damaged files, %u accepted, %u incoherent\n", ok, bad);
    EXPECT(bad == 0 && ok > 0);
}

int main(void) {
    struct { const char* name; void (*fn)(void); } tests[] = {
        { "valid files: stereo, mono, chunk order, padding, trailing bytes", test_valid },
        { "WAVE_FORMAT_EXTENSIBLE: PCM only", test_extensible },
        { "not a WAV, read errors", test_not_wav },
        { "truncated anywhere", test_truncated },
        { "sizes and chunks that do not agree", test_malformed },
        { "formats it does not play", test_formats },
        { "random damage", test_fuzz },
    };
    for (unsigned i = 0; i < sizeof tests / sizeof tests[0]; ++i) {
        const int before = g_failed;
        tests[i].fn();
        printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", tests[i].name);
    }
    if (g_failed) { printf("wav parser: %d of %d checks failed\n", g_failed, g_checks); return 1; }
    printf("wav parser: all %u tests passed (%d checks)\n", (unsigned)(sizeof tests / sizeof tests[0]), g_checks);
    return 0;
}
