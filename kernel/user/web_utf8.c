#include "web_runtime.h"

int32_t kos_web_utf8(const uint8_t* bytes, uint32_t size, uint32_t* scalar) {
    if (!size) return 0;
    if (!bytes || !scalar) return KOS_SC_E_ARGUMENT;
    const uint8_t lead = bytes[0];
    uint32_t value, count, minimum;
    if (lead < 0x80) {
        *scalar = lead;
        return 1;
    } else if (lead >= 0xc2 && lead <= 0xdf) {
        value = lead & 0x1fu; count = 2; minimum = 0x80;
    } else if (lead >= 0xe0 && lead <= 0xef) {
        value = lead & 0x0fu; count = 3; minimum = 0x800;
    } else if (lead >= 0xf0 && lead <= 0xf4) {
        value = lead & 0x07u; count = 4; minimum = 0x10000;
    } else {
        return KOS_SC_E_ARGUMENT;
    }
    if (count > size) return KOS_SC_E_ARGUMENT;
    for (uint32_t i = 1; i < count; ++i) {
        if ((bytes[i] & 0xc0u) != 0x80u) return KOS_SC_E_ARGUMENT;
        value = (value << 6) | (bytes[i] & 0x3fu);
    }
    if (value < minimum || (value >= 0xd800 && value <= 0xdfff) || value > 0x10ffff)
        return KOS_SC_E_ARGUMENT;
    *scalar = value;
    return (int32_t)count;
}
