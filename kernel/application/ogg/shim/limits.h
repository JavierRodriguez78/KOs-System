/* Minimal <limits.h> for stb_vorbis inside KOs programs. */
#ifndef KOS_OGG_SHIM_LIMITS_H
#define KOS_OGG_SHIM_LIMITS_H
#define CHAR_BIT 8
#define INT_MAX  __INT_MAX__
#define INT_MIN  (-__INT_MAX__ - 1)
#define UINT_MAX (__INT_MAX__ * 2U + 1U)
#endif
