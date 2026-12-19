// Ceniza: the sound card. A Ring 3 program has no threads: the main loop
// mixes between frames and keeps the stream's queue full (cz_sound_pump),
// well ahead of slow frames. Without a card everything here does nothing.
#ifndef CZ_SOUND_H
#define CZ_SOUND_H

#include "../game/game.h"

void cz_sound_start(int music);
void cz_sound_stop(void);
void cz_sound_pump(void);
void cz_sound_events(const cz_game* g);     // what the last update asked for, placed around the player

int cz_sound_music(void);
void cz_sound_set_music(int on);

#endif
