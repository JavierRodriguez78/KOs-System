#pragma once
#include <lib/libc/stdint.h>
#include <kos/graphics_control.h>

/* No coordinates, raw bytes, button state, counters or session identifiers. */
#define KOS_MOUSE_INFO_VERSION 1u
#define KOS_MOUSE_PRESENT 1u
#define KOS_MOUSE_ABSOLUTE 2u
#define KOS_MOUSE_WHEEL 4u
#define KOS_MOUSE_GRAPHICS 8u
#define KOS_MOUSE_QUERY 0u
#define KOS_MOUSE_PREVIEW 1u
#define KOS_MOUSE_AUTO 2u
#define KOS_MOUSE_SET 3u
#define KOS_MOUSE_INVALID 255u
typedef struct {
    uint32_t size, version, flags, framebuffer_w, framebuffer_h;
    uint32_t logical_w, logical_h, suggested_w, suggested_h;
} kos_mouse_info_t;
typedef struct { uint32_t op, w, h; } kos_mouse_request_t;
static inline int kos_mouse_dims(uint32_t w, uint32_t h) {
    return w>=320u&&w<=8192u&&h>=200u&&h<=8192u;
}
static inline int kos_mouse_scale(uint32_t w,uint32_t h,uint32_t fw,uint32_t fh) {
    return kos_mouse_dims(w,h)&&kos_mouse_dims(fw,fh)&&w*2u>=fw&&h*2u>=fh&&w<=fw*4u&&h<=fh*4u;
}
static inline int kos_mouse_number(const char* s,uint32_t* out) {
    if(!s||!*s||!out)return 0;
    uint32_t v=0;
    for(unsigned n=0;*s;++s,++n) {
        if(n>=4||*s<'0'||*s>'9')return 0;
        v=v*10u+(uint32_t)(*s-'0');
    }
    *out=v;return 1;
}
static inline int kos_mouse_mutation(kos_mouse_request_t r) {
    return (r.op==KOS_MOUSE_AUTO&&!r.w&&!r.h)||(r.op==KOS_MOUSE_SET&&kos_mouse_dims(r.w,r.h));
}
static inline kos_mouse_request_t kos_mouse_parse(int argc,const char* a,const char* b,const char* c) {
    kos_mouse_request_t r={KOS_MOUSE_INVALID,0,0};
    if(argc==1)r.op=KOS_MOUSE_QUERY;
    else if(argc==2&&kos_graphics_equal(a,"auto"))r.op=KOS_MOUSE_PREVIEW;
    else if(argc==3&&kos_graphics_equal(a,"auto")&&kos_graphics_equal(b,"--confirm"))r.op=KOS_MOUSE_AUTO;
    else if(argc==4&&kos_graphics_equal(c,"--confirm")&&kos_mouse_number(a,&r.w)&&kos_mouse_number(b,&r.h)&&kos_mouse_dims(r.w,r.h))r.op=KOS_MOUSE_SET;
    return r;
}
