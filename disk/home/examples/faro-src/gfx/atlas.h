#ifndef FARO_FARO_GFX_ATLAS_H
#define FARO_FARO_GFX_ATLAS_H

#include "../types.h"

#define FARO_ART_PATH "faro-art.bmp"
#define FARO_ART_FALLBACK "/home/examples/faro-art.bmp"
#define FARO_ATLAS_WIDTH 256
#define FARO_ATLAS_HEIGHT 192

int faro_atlas_load(const char *path);
const unsigned char *faro_atlas_row(int y);
const uint32_t *faro_atlas_palette(void);

#endif
