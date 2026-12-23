#ifndef KOS_GPUTRI_COMMAND_H
#define KOS_GPUTRI_COMMAND_H
#include <kos/gfx3d.h>
typedef struct kos_gputri_args {uint32_t mode, seconds;} kos_gputri_args_t;
static inline int kos_gputri_eq(const char* a,const char* b) {
    while(*a&&*b&&*a==*b){++a;++b;}return *a==*b;
}
static inline int kos_gputri_parse(int argc,const char* const* argv,kos_gputri_args_t* out) {
    out->mode=KOS_G3D_MODE_AUTO;out->seconds=0;
    int mode=0;
    for(int i=1;i<argc;++i) {
        const char* a=argv[i];
        if(!mode&&kos_gputri_eq(a,"--software")){mode=1;out->mode=KOS_G3D_MODE_SOFTWARE;}
        else if(!mode&&kos_gputri_eq(a,"--hardware")){mode=1;out->mode=KOS_G3D_MODE_HARDWARE;}
        else if(!out->seconds&&kos_gputri_eq(a,"--seconds")&&i+1<argc){
            const char* p=argv[++i];uint32_t v=0;
            if(!*p)return 0;
            for(;*p;++p){if(*p<'0'||*p>'9'||v>6)return 0;v=v*10+(unsigned)(*p-'0');}
            if(!v||v>60)return 0;
            out->seconds=v;
        } else return 0;
    }
    return 1;
}
#endif
