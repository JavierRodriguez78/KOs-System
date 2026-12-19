// Ceniza: --bench.
#ifndef CZ_BENCH_H
#define CZ_BENCH_H

#include "screen.h"

// 200 frames looking down the first corridor, turning slowly; prints where
// the time goes. Returns the program's exit code
int cz_bench(cz_screen* s, cz_game* g);

#endif
