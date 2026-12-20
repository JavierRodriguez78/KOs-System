#define WEB_IMAGE_LIBC_TYPES 1
#include "web_image.h"
typedef __SIZE_TYPE__ media_size;
#ifndef SHRT_MAX
#define SHRT_MAX __SHRT_MAX__
#define SHRT_MIN (-__SHRT_MAX__ - 1)
#endif

static _Alignas(16) unsigned char storage[WEB_IMAGE_SCRATCH];
static media_size used;

static void *bounded_malloc(media_size size) {
    if (!size) size = 1;
    const media_size base = (used + 15u) & ~(media_size)15u;
    if (base > sizeof(storage) - 16u || size > sizeof(storage) - base - 16u) return 0;
    unsigned char *p = storage + base + 16u;
    __builtin_memcpy(p - sizeof(size), &size, sizeof(size));
    used = base + 16u + size;
    return p;
}
static void bounded_free(void *p) { (void)p; } /* discard entire arena after the call */
static void *bounded_realloc(void *ptr, media_size size) {
    if (!ptr) return bounded_malloc(size);
    unsigned char *old = ptr;
    media_size previous;
    __builtin_memcpy(&previous, old - sizeof(previous), sizeof(previous));
    if (size <= previous) return ptr;
    unsigned char *p = bounded_malloc(size);
    if (!p) return 0;
    for (media_size i = 0; i < previous; ++i) p[i] = old[i];
    return p;
}
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS WEB_IMAGE_MAX_WIDTH
#define STBI_MALLOC(n) bounded_malloc(n)
#define STBI_REALLOC(p,n) bounded_realloc(p,n)
#define STBI_FREE(p) bounded_free(p)
#define STBI_ASSERT(x) ((void)0)
#include "web_vendor/stb_image.h"

static uint32_t big32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static int png_intact(const uint8_t *p, uint32_t n) {
    uint32_t at = 8;
    int data = 0;
    while (n - at >= 12) {
        const uint32_t count = big32(p + at);
        if (count > n - at - 12) return 0;
        const uint32_t kind = big32(p + at + 4);
        if (at == 8 && (kind != 0x49484452u || count != 13)) return 0; /* IHDR */
        uint32_t crc = 0xffffffffu;
        for (uint32_t i = at + 4; i < at + 8 + count; ++i) {
            crc ^= p[i];
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ ((0u - (crc & 1u)) & 0xedb88320u);
        }
        if (~crc != big32(p + at + 8 + count)) return 0;
        at += count + 12;
        if (kind == 0x49444154u) data = 1; /* IDAT */
        if (kind == 0x49454e44u) return !count && at == n && data; /* IEND */
    }
    return 0;
}

int web_image_decode(const uint8_t *input, uint32_t length, struct web_image *out) {
    static const uint8_t png[] = {137,80,78,71,13,10,26,10};
    if (!out) return 0;
    out->width = out->height = 0;
    if (!input || length < 8 || length > WEB_IMAGE_MAX_BYTES) return 0;
    unsigned sig = 0;
    while (sig < sizeof(png) && input[sig] == png[sig]) ++sig;
    if (sig == sizeof(png)) {
        if (!png_intact(input, length)) return 0;
    } else if (input[0] != 255 || input[1] != 216 || input[2] != 255 ||
               input[length-2] != 255 || input[length-1] != 217) return 0;
    int w, h, channels;
    used = 0;
    if (!stbi_info_from_memory(input, (int)length, &w, &h, &channels) || w < 1 || h < 1 ||
        (unsigned)w > WEB_IMAGE_MAX_WIDTH || (unsigned)h > WEB_IMAGE_MAX_HEIGHT) return 0;
    used = 0;
    int decoded_w, decoded_h;
    unsigned char *rgba = stbi_load_from_memory(input, (int)length, &decoded_w, &decoded_h, &channels, 4);
    if (!rgba || decoded_w != w || decoded_h != h) { used = 0; return 0; }
    for (unsigned i = 0; i < (unsigned)(w * h); ++i) {
        const unsigned char *p = rgba + i * 4;
        out->pixels[i] = ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16) |
                         ((uint32_t)p[1] << 8) | p[2];
    }
    out->width = (uint16_t)w; out->height = (uint16_t)h;
    used = 0;
    return 1;
}
