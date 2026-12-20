#ifndef KOS_WEB_IMAGE_H
#define KOS_WEB_IMAGE_H
#if defined(WEB_IMAGE_LIBC_TYPES)
#include <stdint.h>
#else
#include <lib/libc/stdint.h>
#endif

#define WEB_IMAGE_MAX_WIDTH 128u
#define WEB_IMAGE_MAX_HEIGHT 96u
#define WEB_IMAGE_MAX_BYTES 24576u
#define WEB_IMAGE_SCRATCH 262144u

struct web_image {
    uint16_t width, height;
    /* ARGB8888, straight alpha. Valid only while width and height are nonzero. */
    uint32_t pixels[WEB_IMAGE_MAX_WIDTH * WEB_IMAGE_MAX_HEIGHT];
};

/* Offline assets only; calls are serialized in the UI process. Input must
 * not overlap output. Errors clear dimensions and never publish pixels. */
int web_image_decode(const uint8_t *input, uint32_t length, struct web_image *out);
#endif
