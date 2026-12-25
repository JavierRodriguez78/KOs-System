#pragma once
#include <lib/libc/stdint.h>
#define KOS_CURSOR_QUERY 0u
#define KOS_CURSOR_CROSSHAIR 1u
#define KOS_CURSOR_TRIANGLE 2u
#define KOS_CURSOR_INVALID 255u
static inline int kos_graphics_equal(const char* a,const char* b) {
    if(!a||!b)return 0;
    while(*a&&*b&&*a==*b){++a;++b;}
    return !*a&&!*b;
}
static inline uint32_t kos_cursor_parse(int argc,const char* a,const char* confirm) {
    if(argc==1)return KOS_CURSOR_QUERY;
    if(argc!=3||!kos_graphics_equal(confirm,"--confirm"))return KOS_CURSOR_INVALID;
    if(kos_graphics_equal(a,"crosshair"))return KOS_CURSOR_CROSSHAIR;
    if(kos_graphics_equal(a,"triangle"))return KOS_CURSOR_TRIANGLE;
    return KOS_CURSOR_INVALID;
}
static inline int kos_cursor_mutation(uint32_t op) {
    return op==KOS_CURSOR_CROSSHAIR||op==KOS_CURSOR_TRIANGLE;
}
static inline int kos_graphics_color(const char* s,uint32_t* color) {
    if(!s||!color)return 0;
    if(s[0]=='0'&&(s[1]=='x'||s[1]=='X'))s+=2;
    uint32_t value=0;
    for(unsigned i=0;i<6;++i) {
        char c=*s++; unsigned d;
        if(c>='0'&&c<='9')d=(unsigned)(c-'0');
        else if(c>='a'&&c<='f')d=(unsigned)(c-'a'+10);
        else if(c>='A'&&c<='F')d=(unsigned)(c-'A'+10);
        else return 0;
        value=(value<<4)|d;
    }
    if(*s)return 0;
    *color=0xff000000u|value;return 1;
}
