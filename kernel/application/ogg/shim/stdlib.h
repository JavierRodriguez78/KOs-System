/* Minimal <stdlib.h> for stb_vorbis. KOs programs have no allocator: the
   decoder is always given a static buffer (stb_vorbis_alloc), so malloc
   and friends are stubs that fail (vorbis_dec.c). qsort is a heapsort
   (kos_ogg_qsort, also in vorbis_dec.c). */
#ifndef KOS_OGG_SHIM_STDLIB_H
#define KOS_OGG_SHIM_STDLIB_H
#include <string.h>
#define NULL ((void*)0)
void* malloc(size_t n);
void* realloc(void* p, size_t n);
void free(void* p);
void kos_ogg_qsort(void* base, size_t n, size_t size, int (*cmp)(const void*, const void*));
#define qsort kos_ogg_qsort
static inline int abs(int x) { return x < 0 ? -x : x; }
#endif
