#ifndef FARO_FARO_GFX_CANVAS_H
#define FARO_FARO_GFX_CANVAS_H

#include "../types.h"
#include "../config.h"

const uint32_t *faro_pixels(void);
void faro_fill(int x,int y,int w,int h,uint32_t color);
void faro_text(int x,int y,const char *label,int scale,uint32_t color);
void faro_blit(int sx,int sy,int width,int height,int x,int y,int scale,int flip,int mask);

#endif
