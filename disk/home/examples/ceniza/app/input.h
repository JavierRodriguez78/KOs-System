// Ceniza: the window's events, turned into what the game understands.
#ifndef CZ_INPUT_H
#define CZ_INPUT_H

#include <kos/gfx.h>
#include "../game/game.h"

enum { CZ_KEY_UP = 0, CZ_KEY_DOWN, CZ_KEY_LEFT, CZ_KEY_RIGHT, CZ_KEY_W, CZ_KEY_A, CZ_KEY_S, CZ_KEY_D,
       CZ_KEY_CTRL, CZ_KEY_SPACE, CZ_KEY_SHIFT, CZ_KEY_COUNT };

// What an event asks of the program itself
enum { CZ_ASK_NOTHING = 0, CZ_ASK_CLOSE, CZ_ASK_ESCAPE, CZ_ASK_ENTER, CZ_ASK_CLICK, CZ_ASK_FPS, CZ_ASK_MUSIC };

typedef struct cz_controls {
    int held[CZ_KEY_COUNT];
    int fire;                   // the left button is down
    int dragging;               // the right one: the mouse looks around
    int32_t last_x;
    float look;                 // turned with the mouse since the last cz_controls_take
    int weapon;                 // asked for since then (cz_input.weapon)
} cz_controls;                  // all zero at the start

// Keeps what is held; returns CZ_ASK_*. playing: a left click fires
int cz_controls_event(cz_controls* c, const kos_gfx_event_t* ev, int playing);

// The game's input for this update
void cz_controls_take(cz_controls* c, cz_input* in);

#endif
