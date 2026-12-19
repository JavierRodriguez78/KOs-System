// Ceniza: which screen a frame shows, and what it reports.
#ifndef CZ_VIEW_H
#define CZ_VIEW_H

#include <stdint.h>

enum { CZ_SCREEN_TITLE = 0, CZ_SCREEN_PLAY, CZ_SCREEN_DEAD, CZ_SCREEN_WON };

typedef struct cz_view {
    uint32_t width, height;
    int screen;             // CZ_SCREEN_*
    float time;             // seconds since the program started: animations
    int fps;                // shown when > 0
    const char* renderer;   // "GPU" or "CPU", shown on the title screen
    int music;              // music on: shown on the title screen
    uint32_t (*clock_us)(void);   // optional: to time the frame (stats)
} cz_view;

typedef struct cz_render_stats {
    uint32_t cells, world_quads, thing_quads, hud_quads;
    uint32_t total_us, draw_us;   // with view->clock_us: the whole call, and the gfx3d calls in it
} cz_render_stats;

#endif
