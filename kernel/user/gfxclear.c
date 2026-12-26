#include "graphics_preview.h"
#include <kos/graphics_control.h>
#define W 240u
#define H 160u
static uint32_t pixels[W*H];
int main(void) {
    if(!graphics_ring3())return 2;
    uint32_t color=0xff000000u;
    if(kos_argc()>2||(kos_argc()==2&&!kos_graphics_color(kos_argv(1),&color))) {
        kos_puts("Usage: gfxclear [RRGGBB]\n");return 1;
    }
    for(uint32_t i=0;i<W*H;++i)pixels[i]=color;
    return graphics_preview("gfxclear","KOs Color Preview",W,H,pixels);
}
