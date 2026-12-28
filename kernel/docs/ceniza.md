# Ceniza: a first-person shooter for KOs

`ceniza` is an original first-person shooter, an example program for
[kcc](kcc.md) that runs isolated in Ring 3: a descent
into a burnt-out foundry, with two kinds of monsters, two weapons, lamps that
light the rooms and cast soft shadows, a muzzle flash and fireballs that light
what is around them, sound effects and music. It is built only on the
APIs every program has: [`<kos/gfx.h>`](gfx_api.md) for the window and the
input, [`<kos/gfx3d.h>`](gfx3d.md) for the 3D, and [`<kos/audio.h>`](audio_api.md)
for the sound. There are no image or sound files: the textures are painted and
the sounds synthesized when it starts.

Its sources and its project are in `/home/examples/ceniza`
([`disk/home/examples/ceniza`](../../disk/home/examples/ceniza)). Open
`ceniza.kcc` in the IDE and press **F9**: `kcc-user` compiles the game and
the 3D renderer from source (about half a minute in QEMU), writes
`/home/users/<UID>/ceniza.uelf` and runs it. After updating the sources or libgfx3d, recompile with F9 or the
commands below: an existing `ceniza.uelf` is not automatically replaced.
From a terminal:

```
cd /home/examples/ceniza
kcc-user --project -o /home/users/0/ceniza.uelf ./ceniza.c
run-kcc-user /home/users/0/ceniza.uelf [OPTIONS]
```

```
(no options)             up to 640x480, bounded by the desktop work area
WIDTH HEIGHT             another size, from 160x120 to 640x480
--software, --hardware   only the CPU draws, or only the GPU
--nosound                no sound (--nomusic: effects without music)
-m /home/mapa.txt        another map
--bench                  draw 200 frames and print where the time goes
--log FILE               append size, renderer, presented frames, lost flag and exit code
```

The default opens a bounded maximized client (up to 640×480); the renderer uses the
actual dimensions from the desktop's first resize event. Explicit sizes up to
320×240 keep a normal window; larger ones use the same bounded maximized path.
If the default large window cannot open, the game retries the original 320×240.

It draws with the GPU when KOs has one that works (a virtio-gpu with VirGL:
`make docker-run`, or QEMU with `-vga none -device virtio-vga-gl`), and with
the CPU otherwise; it prints which and why when it starts, and the title
screen shows it. See [who draws](#who-draws). In QEMU the game is silent unless the machine has a
sound card: configure with `-DKOS_AUDIO=pa` (or `pipewire`, `alsa`, `sdl`);
without one it prints `ceniza: no sound card: playing in silence`.

The protected 3D service caps each target at 640×480 (separate from the 2D
ordinary-window size), retaining the two-context and existing system-wide
GPU/window memory budgets. An optional log is written only through the user's
normal file API, at the explicit path. A frame counts only after successful
presentation; loss of the device is recorded even if automatic mode resumes
on the CPU.

For development, `cmake --build build --target ceniza_tests` runs the host
sanitizer tests; `ring3-ceniza-test` compiles the game inside a disposable
protected QEMU guest and verifies the default CPU fallback and explicit
renderer/size choices. On a VirGL-capable host, the optional test
`python3 tools/ring3_ceniza_gpu_test.py ISO SEED cpu virgl scanout` also
exercises GPU copy-back and direct presentation with the same KCC-produced
ELF. The reported host renderer name does not itself prove physical GPU use.

## Playing

| Keys | |
|---|---|
| W S, Up Down | forward, back |
| A D | step aside |
| Left Right | turn |
| Shift | run |
| Ctrl, Space, left click | fire |
| right button held, move the mouse | look around |
| 1 2, Q | pistol, shotgun, the other one |
| M | music on and off |
| F | frames per second |
| Enter | play (also again after dying or winning) |
| Esc | back to the menu; in the menu, quit |

Reach the glowing exit in the south-east corner. On the way:

- **Rondador**: a hunched creature with yellow eyes. It wakes when it sees you
  or hears a shot, runs at you, raises its arms and claws. 40 health.
- **Centinela**: a floating sentinel. It keeps its distance, steps aside and
  shoots fireballs; its orange core glows brighter before each shot. 70 health.
- **Pistol** (40 bullets to start): one shot every 0.32 s, 12-18 damage.
  **Shotgun** (in the mossy cave): 7 pellets of 6-10, one shot every 0.85 s.
- **Items**: health (+25, only when hurt), bullets (+20), shells (+8).

The HUD shows health, ammunition, monsters killed and the time. The screen
edge flashes red when you are hit (more on the side the hit came from) and
yellow when you pick something up. The end screen shows the time, the
monsters killed and the items taken.

The mouse cannot be captured yet: the pointer stays free, so looking around
is a drag with the right button. The program receives every move while a
button is held, even outside its window.

## Maps

A map is text: one character per cell, one line per row, at most 64 × 64.
Row 0 is the north edge; outside the map everything is wall. `;` starts a
comment.

| | | | |
|---|---|---|---|
| `#` brick wall | `=` metal wall | `%` mossy stone | `.` floor |
| `> < ^ v` start, facing E W N S | `X` exit | `*` lamp | |
| `r` rondador | `c` centinela | `h` health | `b` bullets |
| `s` shells | `S` shotgun | | |

```
#########
#>..r..X#     a corridor: start, a monster, the exit
#########
```

There must be exactly one start. A bad map is refused with the line and the
reason (`ceniza: mapa.txt: line 3: unknown character`). The built-in level
is in [`game/maps.h`](../../disk/home/examples/ceniza/game/maps.h); its
tests check that every open cell can be reached from the start.

## How it is made

A project compiles one file, [`ceniza.c`](../../disk/home/examples/ceniza/ceniza.c),
so it includes the game's modules, which are in folders. Each module includes
the headers it needs and also compiles on its own. Only `app/` calls KOs: the
host tests build the rest as it is with gcc.

| File | |
|---|---|
| `core/common.h` | `float` maths without libm (square root with `fsqrt`, sine, atan2) and a random generator |
| `game/level.c` | map parsing, collisions that slide along walls, rays through the grid (DDA), line of sight, the cells the camera can see |
| `game/game.c` | the rules: the player, weapons (hitscan), monsters' AI, fireballs, items, particles; it lists the sounds to play |
| `game/maps.h` | the built-in level |
| `gfx/render.c` | the frame: puts the parts below together and draws them with gfx3d |
| `gfx/atlas.c` | the textures, painted by code |
| `gfx/light.c` | the level's light: lamps, exit lights, soft shadows of the walls, darker corners |
| `gfx/lighting.c` | the light of a frame: that one, the lights that move and the fog |
| `gfx/camera.c`, `gfx/world.c` | where the frame is seen from; walls, floors, ceilings and shadows under things |
| `gfx/mesh.c`, `gfx/shapes.c` | quads and boxes; the solid shapes of the models |
| `gfx/things.c`, `gfx/weapon.c`, `gfx/hud.c` | monsters and items; the weapon in the hand; text and the HUD |
| `audio/synth.c`, `audio/music.c`, `audio/mixer.c` | the synthesized effects, the generated music, the mixer |
| `app/run.c` | loads the level, the main loop |
| `app/screen.c` | the window and who draws in it |
| `app/input.c`, `app/sound.c` | keys and mouse; feeding the sound stream |
| `app/options.c`, `app/bench.c` | the command line; `--bench` |

The game logic uses `float` on the x87 (KOs saves each program's x87 state,
[processes](processes.md#floating-point)). Coordinates are converted to the
16.16 fixed point of gfx3d only when the vertices are made.

### Who draws

`app/screen.c` asks gfx3d for `KOS_G3D_MODE_AUTO` with
`KOS_G3D_FLAG_DEVICE_PIXELS`: the game never writes a pixel by hand and clears
every frame, so its frames can stay in the GPU. The game runs in Ring 3 and
does not touch the GPU: its copy of libgfx3d makes the
[`G3D_*` system calls](user_syscall_abi.md#dispositivo-3d), and the kernel
checks them and draws. When the virtio-gpu is also the display, the desktop
shows each frame without copying it to memory. If the GPU is lost while
playing, the CPU goes on from the next frame.

### The picture

Every frame is four gfx3d draw calls; no pixel is written by the program.

1. **The world.** About 190 rays from the camera through the grid mark the
   cells that can be seen (and their neighbours, so nothing pops in at the
   edges). Each one gets a floor and a ceiling quad, and a wall quad on every
   side that touches a wall and faces the camera, with soft shadows under
   monsters and items. Every vertex carries its light (see below), which
   tints the texture (`KOS_G3D_TEXTURE_MODULATE`). Quads are sorted nearest
   first in steps of 2.5 cells, so the depth test rejects what is hidden
   before it is shaded.
2. **The things**: monsters, items, lamps, fireballs, sparks and blood, and
   the cubes over the exit, with vertex colours, lit as the floor under them.
   gfx3d textures are opaque, so these are models rather than flat sprites
   (see *Models* below).
3. **The weapon**, after clearing the depth buffer, in view space, held in
   a hand: it bobs as you walk, kicks back when it fires, the pistol's slide
   moves back and the shotgun's pump goes back and forth, and a muzzle flash
   of glowing spikes shows.
4. **The HUD**, after clearing depth again, with identity matrices:
   rectangles in screen coordinates. The text comes from a 5×7 font, each
   glyph turned once into a few rectangles (rows merged sideways and down).

**Light and shadows.** When a level is loaded, `gfx/light.c` works out its
light at every half cell of the floor and the ceiling and at 3×3 points of
each wall face:

- a cold ambient light, so no corner is black;
- every lamp, warm and strong, fading with distance and with the angle the
  surface makes with it (a little reaches surfaces turned away, as light
  bounces);
- every exit cell, a weak green light;
- only as much of each lamp as gets past the walls: rays to five points
  around the lamp, so shadows have soft edges;
- darker inner corners and wall feet.

That is about 78,000 line-of-sight rays for the built-in level, about
0.6 s in QEMU at start. Each frame adds the lights that move (the muzzle flash, warm
and wide, and each fireball, orange) and the fog, which fades to the fog
colour from 3.5 to 23 cells. A quad where the light inside differs from
what its corners give (more than 11 of 255, at a shadow's edge) is split in
four, within 5 cells of the camera. These sums are done in integers with a
fog table: under QEMU the x87 is emulated, and in floats they cost 9 ms a
frame.

**Models.** Monsters and weapons are built in code from a few solid shapes:
boxes that may taper and lean, bevelled boxes (26 faces, for heads, hands,
the sentry's body), and tubes and cones of 4 to 8 sides (limbs, barrels,
claws). They are placed in frames that turn at the joints:

- the **rondador** swings its legs at the hips and bends its knees as it
  walks, hunches, reaches with clawed arms, slashes and opens its jaw when it
  attacks, and falls on its back when it dies;
- the **centinela** hovers on a flickering flame, its core glows brighter as
  the next shot charges, its cannons kick back, its antenna blinks, and dead
  it drops and tips over;
- the **pistol** and the **shotgun** are held by a hand with fingers round
  the grip and a sleeve; the shotgun's other hand holds the pump.

Each face finds its winding from the centre of its shape and is left out
when it faces away from the eye, so gfx3d does not transform faces it would
drop. It is shaded by its normal, lighter facing up and facing the eye, so
rounded shapes look round. Up close a rondador is about 120 faces drawn and
a centinela 95; beyond 8 cells they go back to a few boxes (about 45).
Turning floats into integers avoids a C cast: on the x87 a cast switches the
rounding mode and back, slow when QEMU emulates it, so `cz_round` adds
1.5 × 2^52 in a double and keeps the low bits.

**One texture for the whole world.** The virtio-gpu backend keeps only four
textures on the device, so the six surfaces (brick, metal, mossy stone,
floor, ceiling and exit) are painted into one 512×512 atlas, as they look in
full light; the vertex colours darken and tint them. Texture coordinates stay
half a texel inside each 64×64 tile, so neighbours never bleed in. The floor
is painted 3×3 times around its own tile, so a shadow under a monster can
cross into the next cell with the floor's texture continuing under it.

### The sound

At start, with the rate the sound card gives (44.1 or 48 kHz), the 18 effects
are synthesized from noise, tones, sweeps, tremolo, FM and envelopes, through
one-pole filters, and stored as 16-bit samples (about 9 s, 0.9 MB). The music
is generated as it plays: a bass line, a pad and bells in D minor over four
chords, with a kick and a hi-hat, at 84 beats per minute, at half the rate to
save CPU.

The mixer adds up to 16 effects, each with its own left and right gain, and
the music, through a soft saturation instead of hard clipping. A Ring 3
program has no threads, so the main loop mixes between frames and keeps the
stream's queue full, well ahead of slow frames. The mixer and the music work
in integers (phases as 32-bit fractions of a turn, envelopes and gains in
fixed point): under QEMU the x87 is emulated and in floats they took about
3.5 million x87 operations a frame. A sound placed in the world is quieter
with distance, quieter behind walls (no line of sight), and panned to its
side. Without a sound card the game plays in silence.

## Speed

Built with kcc-user and run in Ring 3, `--bench` (200 frames at the start,
about 900 quads each) gives about 250 frames a second on the build machine
(an Intel Core i7-9700F, with `tests/kcc/uelf_run`) and 9 to 10 in QEMU 8.2
with TCG (no KVM): about 70 ms a frame in gfx3d, 20 ms on the game side and
8 ms to show it. QEMU emulates every instruction, and the x87 ones through
software floating point, so the game side costs there about 40 times what
it does on the CPU. How kcc got there is in
[its code generation](kcc.md#code-generation): the first build ran at
65 frames a second on the build machine and 4 in QEMU.

With the GPU, in Ring 3 (`--bench`, 320x240, QEMU 8.2 with TCG and 4 CPUs, all
measured one after another on 2026-12-19, host GTX 1660 Ti):

| Renderer | Frames per second | gfx3d per frame | Game per frame | Show it |
|---|---|---|---|---|
| CPU (`-vga std`) | 7 | 95 ms | 26 ms | 12 ms |
| virtio-gpu, shown without a copy, host GPU through D3D12 | 17 | 42 ms | 15 ms | 0.5 ms |
| virtio-gpu, shown without a copy, llvmpipe on the host | 27 | 25 ms | 11 ms | 0.3 ms |
| virtio-gpu next to `-vga std`, each frame copied back, host GPU | 7 | 73 ms | 33 ms | 24 ms |

So the GPU doubles the frame rate only when it is also the display: copying
each frame back takes what it saves. The frames are so small that llvmpipe
is faster than the real GPU, whose commands cross from WSL to Windows. The
game's own part, building the triangles, stays on the CPU.

Before it was an example, Ceniza was a Ring 0 program built with gcc.
Those measurements, in the same QEMU with
4 CPUs:

| Renderer | Window | Frames per second | gfx3d per frame | Game per frame |
|---|---|---|---|---|
| CPU (`-vga std`) | 320x240 | 35 | 22.9 ms | 4.5 ms |
| CPU (`ceniza 640 480`) | 640x480 | 16 | 50.4 ms | 6.4 ms |
| virtio-gpu, frames shown without a copy (`-vga none -device virtio-vga-gl`, host GTX 1660 Ti through D3D12) | 640x480 | 23 | 32.5 ms | 8.5 ms |
| virtio-gpu, frame copied back (`-vga std -device virtio-gpu-gl-pci`) | 640x480 | 13 (in play) | | |

The desktop shows at most 30 frames a second, so on the CPU at 320x240 the
game reaches it. The bench draws as fast as it can.

Light and shadows cost about a quarter of that: before them it was 46 frames
a second on the CPU at 320x240 (17.5 ms in gfx3d, 770 quads) and 28 with the
GPU. Tinting the textures takes about 3 ms of gfx3d on the CPU, the quads
split at shadows' edges and the shadows under things about 2 ms more. The
monsters and weapons made of many shapes add about 1.4 ms on the game side.

The first measurement, before changing anything, was 13 frames a second
with the CPU (70 ms in gfx3d). What brought it to 46, before the light:

- **The HUD** was a quad per run of pixels in each glyph row (about 400 a
  frame); with each glyph merged into rectangles it is half of that.
- **libgfx3d itself** (see [the rasterizer](gfx3d.md#rasterizer)):
  `g3d_div64` uses `divl` instead of 64 rounds bit by bit; textured
  triangles skip the colour planes; rows are drawn as spans, without
  testing every pixel of the bounding box; and the texel coordinates are
  divided only at the ends of stretches of up to 16 pixels, linear in
  between within 1/8 of a texel. Every gfx3d program gains.

## Tests

`cmake --build build --target ceniza_tests` builds the modules and libgfx3d
for the build machine with AddressSanitizer and UndefinedBehaviorSanitizer
and checks (about 2200 checks):

- the maths against libm;
- parsing (good maps, every error), rays, line of sight, sliding collisions
  (never through a wall, not past a door's edge), and what the camera sees;
- the built-in level: every cell reachable, the exit too;
- the rules: shooting kills a monster ahead and not one behind, an empty gun
  clicks, a rondador wakes, bites and kills a player who stands still, a
  centinela keeps away and its fireballs hurt, items are taken only when
  useful, weapons switch, the exit ends the level;
- every box face is counter-clockwise from outside at any angle; floats round
  to integers as `lrintf` does;
- each monster up close in 12 poses (walking, attacking, hurt, dying) with
  either weapon: the picture is the same pixel for pixel when the faces the
  models leave out are kept, so they only leave out what gfx3d would drop;
  far away they take less than half the faces;
- the atlas: the surfaces different, the floor's copies around it, the tile
  coordinates inside their tile, the floor's coordinates continuous;
- the light: bright under a lamp, dim far from it, darker behind a pillar
  than in the same room without it, with a soft edge in between, never black;
  every wall face lit; packing and interpolation;
- whole frames drawn on the CPU: title, playing, a monster hall, hurt with the
  shotgun, dead and won, by their colours; the muzzle flash lights the hall; and a frame from every open cell
  in four directions within the buffers;
- the mixer: each effect present and fading out, one channel only when asked,
  voices stolen when all are busy, no wrap-around when many play at once,
  music, and spatial gains (side, distance, walls).

`CZ_TEST_PPM=<dir>` also writes the frames drawn, as PPM images.

The kcc build runs on the build machine too, with
[`tests/kcc/uelf_run`](kcc.md#testing-kcc-on-the-build-machine):
`uelf_run --frames DIR ceniza.uelf --bench` saves the 200 frames of the
bench, which a change to kcc's code generator must leave the same pixel for
pixel. The bench always starts the same game (seed 1; play seeds it from the
clock), so its frames do not change from run to run.

As a Ring 0 program, in QEMU it was played with `-vga std` and an Intel HDA writing to a WAV
(walking, shooting, a monster coming at the shots, the menu, quitting; music
and shots in the capture), and with the virtio-gpu both as the display and
next to `-vga std`.
