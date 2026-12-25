#include "graphics_preview.h"
#include "presentation_logo_generated.h"
#define W (KOS_PRESENT_LOGO_W+24u)
#define H (KOS_PRESENT_LOGO_H+24u)
_Static_assert(W<=KOS_USER_GFX_WIDTH&&H<=KOS_USER_GFX_HEIGHT,"bounded preview");
static uint32_t pixels[W*H];
int main(void) {
    if(!graphics_ring3())return 2;
    if(kos_argc()!=1){kos_puts("Usage: gfxinit\n");return 1;}
    for(uint32_t i=0;i<W*H;++i)pixels[i]=KOS_PRESENT_LOGO_BG;
    for(uint32_t y=0;y<KOS_PRESENT_LOGO_H;++y)
        for(uint32_t x=0;x<KOS_PRESENT_LOGO_W;++x)
            pixels[(y+12u)*W+x+12u]=kos_present_logo_pixels[y*KOS_PRESENT_LOGO_W+x];
    return graphics_preview("gfxinit","KOs Graphics Preview",W,H,pixels);
}
