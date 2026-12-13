/* Host build of the libgfx3d tests: KOs headers include <lib/libc/stdint.h>;
   on the build machine that is the C library's own <stdint.h>. The library
   only uses fixed-size types, so it computes the same values here as in KOs. */
#include <stdint.h>
#include <stddef.h>
