#ifndef KOS_WEB_FONT_H
#define KOS_WEB_FONT_H
#include <lib/libc/stdint.h>
const uint8_t *web_font_glyph(uint32_t scalar, const uint8_t ascii[96][8]);
#endif
