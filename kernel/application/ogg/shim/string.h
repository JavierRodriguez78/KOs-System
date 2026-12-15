/* Minimal <string.h> for stb_vorbis: the functions come from KOs's libc
   (src/lib/libc/string.c, linked into every program). */
#ifndef KOS_OGG_SHIM_STRING_H
#define KOS_OGG_SHIM_STRING_H
typedef __SIZE_TYPE__ size_t;
void* memcpy(void* dest, const void* src, size_t n);
void* memmove(void* dest, const void* src, size_t n);
void* memset(void* s, int c, size_t n);
int memcmp(const void* a, const void* b, size_t n);
#endif
