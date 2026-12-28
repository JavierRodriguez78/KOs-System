// ceniza: a first-person shooter, an example program for kcc. An original
// game: a descent into a burnt-out foundry, two kinds of monsters, two
// weapons. It runs isolated in Ring 3: open ceniza.kcc in the IDE and press
// F9, or from the terminal
//
//   cd /home/examples/ceniza
//   kcc-user --project -o /home/users/<UID>/ceniza.uelf ./ceniza.c
//   run-kcc-user /home/users/<UID>/ceniza.uelf
//
//   ceniza                  up to 640x480, bounded by the desktop work area
//   ceniza WIDTH HEIGHT     another size, from 160x120 to 640x480
//   --software, --hardware  only the CPU draws, or only the GPU. Without
//                           them: the GPU when there is one, else the CPU
//   --nosound, --nomusic    no sound at all, or no music
//   -m FILE                 play another map (see game/level.h)
//   --bench                 draw 200 frames from the start and print the times
//   --log FILE              append a frame summary (only if explicitly requested)
//
// Keys (while the window has the focus):
//   W S, Up Down       forward, back        A D          step aside
//   Left Right         turn                 Shift        run
//   Ctrl, Space, click fire                 right drag   look around
//   1 2, Q             pistol, shotgun, the other one
//   M                  music on / off       F            frames per second
//   Enter              play                 Esc          menu, quit
//
// The folders (kernel/docs/ceniza.md):
//   core/   maths shared by all             game/   the level and the rules
//   gfx/    the frame, for <kos/gfx3d.h>    audio/  effects, music, mixer
//   app/    the KOs program: window, keys, sound card, main loop
//
// Only app/ calls KOs; the rest is plain C, also tested with gcc on the build
// machine (kernel/tests/ceniza). A project compiles one file, so this one
// includes the modules. Each of them includes what it needs.

#include "game/level.c"
#include "game/game.c"

#include "gfx/atlas.c"
#include "gfx/light.c"
#include "gfx/mesh.c"
#include "gfx/camera.c"
#include "gfx/lighting.c"
#include "gfx/world.c"
#include "gfx/shapes.c"
#include "gfx/things.c"
#include "gfx/weapon.c"
#include "gfx/hud.c"
#include "gfx/render.c"

#include "audio/synth.c"
#include "audio/music.c"
#include "audio/mixer.c"

#include "app/options.c"
#include "app/screen.c"
#include "app/sound.c"
#include "app/input.c"
#include "app/bench.c"
#include "app/run.c"

int main(int argc, char** argv) { return cz_run(argc, argv); }
