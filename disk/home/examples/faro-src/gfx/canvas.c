#include "canvas.h"
#include "atlas.h"

static uint32_t frame[FARO_WIDTH*FARO_HEIGHT];
const uint32_t *faro_pixels(void) { return frame; }

void faro_fill(int x,int y,int w,int h,uint32_t c) {
    int x1=x+w,y1=y+h;
    if(x<0) x=0;
    if(y<0) y=0;
    if(x1>FARO_WIDTH) x1=FARO_WIDTH;
    if(y1>FARO_HEIGHT) y1=FARO_HEIGHT;
    if(x>=x1 || y>=y1) return;
    for(int j=y;j<y1;++j)
        for(int i=x;i<x1;++i) frame[j*FARO_WIDTH+i]=c;
}

/* Tiny 3x5 font: original bitmap lettering, no external assets. */
static const char alphabet[]="0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ:/-";
static const uint16_t glyphs[]={
    0x7b6f,0x2c97,0x73e7,0x73cf,0x5bc9,0x79cf,0x79ef,0x7249,0x7bef,0x7bcf,
    0x2bed,0x6bae,0x7927,0x6b6e,0x79e7,0x79e4,0x796f,0x5bed,0x7497,0x124e,
    0x5bad,0x4927,0x5fed,0x5ffd,0x2b6a,0x7be4,0x2b7b,0x7bed,0x79cf,0x7492,
    0x5b6f,0x5b6a,0x5bfd,0x5aad,0x5a92,0x72a7,0x0410,0x12a4,0x01c0
};
void faro_text(int x,int y,const char *s,int scale,uint32_t col) {
    for(;*s;++s,x+=4*scale) {
        unsigned n=0;
        while(alphabet[n] && alphabet[n]!=*s) ++n;
        if(!alphabet[n]) continue;
        for(int i=0;i<15;++i)
            if(glyphs[n]&(1u<<(14-i))) faro_fill(x+i%3*scale,y+i/3*scale,scale,scale,col);
    }
}
/* Draw an atlas region with clipped writes, optional horizontal mirroring
 * and integer nearest-neighbour scaling. This is pixel art, not filtering. */
void faro_blit(int sx,int sy,int width,int height,int x,int y,int scale,int flip,int mask) {
    int a=x<0?-x:0, b=y<0?-y:0, ex=width*scale, ey=height*scale;
    if(ex>FARO_WIDTH-x) ex=FARO_WIDTH-x;
    if(ey>FARO_HEIGHT-y) ey=FARO_HEIGHT-y;
    const uint32_t *colors=faro_atlas_palette();
    for(int j=b;j<ey;++j) {
        const unsigned char *src=faro_atlas_row(sy+j/scale)+sx;
        int dst=(y+j)*FARO_WIDTH+x;
        for(int i=a;i<ex;++i) {
            int u=i/scale;
            if(flip) u=width-1-u;
            unsigned color=src[u];
            if(!mask || color) frame[dst+i]=colors[color];
        }
    }
}
