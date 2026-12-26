#ifndef KOS_HDA_TONE_H
#define KOS_HDA_TONE_H
#include <lib/libc/stdint.h>
#define KOS_HDA_TONE_RATE 48000u
#define KOS_HDA_TONE_MAX_MS 60000u
#define KOS_HDA_TONE_MAX_VOLUME 25u
typedef struct { uint32_t hz, ms, volume; } kos_hda_tone_t;
static inline int kos_hda_number(const char* s, uint32_t min, uint32_t max, uint32_t* out) {
    uint32_t n=0;
    if(!s || !*s) return 0;
    for (; *s; ++s) {
        if (*s<'0' || *s>'9') return 0;
        uint32_t d=(uint32_t)(*s-'0');
        if(n>max/10u || (n==max/10u && d>max%10u)) return 0;
        n=n*10u+d;
    }
    if(n<min) return 0;
    *out=n; return 1;
}
static inline int kos_hda_volume_flag(const char* s) {
    const char* flag="--volume";
    if(!s) return 0;
    while(*flag && *s==*flag){++s;++flag;}
    return !*flag && !*s;
}
static inline int kos_hda_tone_parse(int argc,const char* hz,const char* ms,const char* flag,const char* volume,kos_hda_tone_t* out) {
    if(!out || argc<1 || argc>5 || argc==4) return 0;
    kos_hda_tone_t v={440,2000,10};
    if((argc>=2 && !kos_hda_number(hz,20,20000,&v.hz)) ||
       (argc>=3 && !kos_hda_number(ms,1,KOS_HDA_TONE_MAX_MS,&v.ms)) ||
       (argc==5 && (!kos_hda_volume_flag(flag) || !kos_hda_number(volume,0,KOS_HDA_TONE_MAX_VOLUME,&v.volume)))) return 0;
    *out=v; return 1;
}
/* Integer triangle, stereo duplicated by the caller. Bounded peak and short
 * fade at both edges avoid clicks. No mixer or device-wide gain changes. */
static inline int16_t kos_hda_tone_sample(uint32_t phase,uint32_t index,uint32_t total,uint32_t volume) {
    uint32_t ramp=phase<24000u?phase:48000u-phase;
    int32_t amp=(int32_t)(32767u*volume/100u);
    int32_t sample=(int32_t)(ramp*(uint32_t)(2*amp)/24000u)-amp;
    uint32_t fade=index<total-1u-index?index:total-1u-index;
    if(fade<240u) sample=sample*(int32_t)fade/240;
    return (int16_t)sample;
}
#endif
