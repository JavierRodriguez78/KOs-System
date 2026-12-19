/* Faro de Bruma. Open /home/examples/faro.kcc in the protected IDE.
 * kcc builds one translation unit, so this entry point bundles the modules.
 * A compiler with a linker can define FARO_SPLIT_BUILD and compile them separately.
 */
#include "faro-src/app/run.h"

#ifndef FARO_SPLIT_BUILD
#include "faro-src/game/level.c"
#include "faro-src/game/sim.c"
#include "faro-src/gfx/atlas.c"
#include "faro-src/gfx/canvas.c"
#include "faro-src/ui/menu.c"
#include "faro-src/gfx/scene.c"
#ifndef FARO_TEST
#include "faro-src/app/run.c"
#endif
#endif

#ifndef FARO_TEST
int main(void) { return faro_run(); }
#endif
