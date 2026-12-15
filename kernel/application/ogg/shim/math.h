/* <math.h> for stb_vorbis inside KOs programs: the x87 versions of
   kos_math.h (KOs saves each thread's FPU state since #84). */
#ifndef KOS_OGG_SHIM_MATH_H
#define KOS_OGG_SHIM_MATH_H
#include "../kos_math.h"
#define sin   kos_sin
#define cos   kos_cos
#define exp   kos_exp
#define log   kos_log
#define pow   kos_pow
#define floor kos_floor
#define ldexp kos_ldexp
#ifndef M_PI
#define M_PI 3.14159265358979323846264f
#endif
#endif
