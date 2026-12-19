#include "atlas.h"

#if (defined(__KOS__) && !defined(__KOS_RING3__)) || defined(FARO_TEST) || defined(FARO_HOST_TEST)
#include <stdio.h>
#elif !defined(__KOS__)
#include <lib/libc/net.h>
#endif

/* Fixed, top-down 8-bit BMP atlas. Palette index 0 is transparent on sprites.
 * Refuse other dimensions/strides instead of trusting arbitrary bitmap offsets. */
#define ART_OFFSET 1078
#define ART_SIZE (ART_OFFSET+FARO_ATLAS_WIDTH*FARO_ATLAS_HEIGHT)
static unsigned char atlas[ART_SIZE+1];
static uint32_t palette[256];

static uint32_t read_le(int at,int n) {
    uint32_t value=0;
    for(int i=0;i<n;++i) value|=(uint32_t)atlas[at+i]<<(8*i);
    return value;
}
static int prepare_atlas(int size) {
    if(size!=ART_SIZE || atlas[0]!='B' || atlas[1]!='M' ||
       read_le(2,4)!=ART_SIZE || read_le(10,4)!=ART_OFFSET ||
       read_le(14,4)!=40 || read_le(18,4)!=FARO_ATLAS_WIDTH ||
       read_le(22,4)!=(uint32_t)(-FARO_ATLAS_HEIGHT) || read_le(26,2)!=1 ||
       read_le(28,2)!=8 || read_le(30,4)!=0 || read_le(46,4)!=256)
        return 0;
    for(int i=0;i<256;++i) palette[i]=read_le(54+4*i,4)&0xffffffu;
    return 1;
}
#if (defined(__KOS__) && !defined(__KOS_RING3__)) || defined(FARO_TEST) || defined(FARO_HOST_TEST)
int faro_atlas_load(const char *path) {
    FILE *f=fopen(path,"rb");
    if(!f) return 0;
    int n=(int)fread(atlas,1,sizeof atlas,f);
    int ok=!ferror(f);
    fclose(f);
    return ok && prepare_atlas(n);
}
#else
int faro_atlas_load(const char *path) {
    /* Read at most one byte past the valid size to detect trailing data.
     * kcc-user uses protected file handles here without buffering the file. */
    return prepare_atlas(kos_readfile((const int8_t*)path,atlas,sizeof atlas));
}
#endif

const unsigned char *faro_atlas_row(int y) {
    return atlas+ART_OFFSET+y*FARO_ATLAS_WIDTH;
}
const uint32_t *faro_atlas_palette(void) { return palette; }
