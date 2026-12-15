/* Not used: with a static buffer stb_vorbis never calls alloca. */
#ifndef KOS_OGG_SHIM_ALLOCA_H
#define KOS_OGG_SHIM_ALLOCA_H
#define alloca(n) __builtin_alloca(n)
#endif
