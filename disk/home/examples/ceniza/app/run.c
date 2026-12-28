// Ceniza: the main loop (see run.h)
#include <stdio.h>
#include <string.h>
#include "run.h"
#include "bench.h"
#include "input.h"
#include "options.h"
#include "screen.h"
#include "sound.h"
#include "../game/maps.h"

#define MAP_BYTES 8192

static char g_map_text[MAP_BYTES + 1];
static cz_level g_level;
static cz_game g_game;
static cz_screen g_screen;

static int cz_load_level(const char* file) {
    const char* text = cz_map_fundicion;
    const char* name = file ? file : "map";
    if (file) {
        const int32_t n = kos_readfile(file, g_map_text, MAP_BYTES);
        if (n <= 0) { printf("ceniza: cannot read %s\n", file); return -1; }
        g_map_text[n] = 0;
        text = g_map_text;
    }
    const char* why;
    int line;
    if (cz_level_parse(&g_level, text, &why, &line) == 0) return 0;
    if (line) printf("ceniza: %s: line %d: %s\n", name, line, why);
    else printf("ceniza: %s: %s\n", name, why);
    return -1;
}

static int cz_start(int screen) {
    cz_game_start(&g_game, &g_level, kos_uptime_ms());
    return screen;
}

static int cz_play(void) {
    cz_controls controls;
    memset(&controls, 0, sizeof controls);
    int screen = CZ_SCREEN_TITLE, show_fps = 0, quit = 0, failed = 0, fps = 0;
    const uint32_t start = kos_uptime_ms();
    uint32_t last = start, fps_start = start, frames = 0, all_frames = 0;

    while (!quit) {
        kos_gfx_event_t ev;
        int32_t r;
        while (!quit && (r = kos_gfx_next_event(g_screen.window, &ev, 0)) > 0) {
            switch (cz_controls_event(&controls, &ev, screen == CZ_SCREEN_PLAY)) {
                case CZ_ASK_CLOSE: quit = 1; break;
                case CZ_ASK_ESCAPE:
                    if (screen == CZ_SCREEN_TITLE) quit = 1;
                    else screen = cz_start(CZ_SCREEN_TITLE);
                    break;
                case CZ_ASK_ENTER:
                    if (screen == CZ_SCREEN_TITLE || g_game.state_t > 1.0f) screen = cz_start(CZ_SCREEN_PLAY);
                    break;
                case CZ_ASK_CLICK:
                    if (screen == CZ_SCREEN_TITLE) screen = cz_start(CZ_SCREEN_PLAY);
                    break;
                case CZ_ASK_FPS: show_fps = !show_fps; break;
                case CZ_ASK_MUSIC:
                    cz_sound_set_music(!cz_sound_music());
                    cz_message(&g_game, cz_sound_music() ? "MUSICA: SI" : "MUSICA: NO");
                    break;
                default: break;
            }
        }
        if (quit) break;
        if (r < 0) { printf("ceniza: event error %d\n", r); failed = 1; break; }

        const uint32_t now = kos_uptime_ms();
        const float dt = (float)(now - last) / 1000.0f;
        last = now;
        if (screen == CZ_SCREEN_TITLE) {
            cz_game_idle(&g_game, dt);
        } else {
            cz_input in;
            cz_controls_take(&controls, &in);
            cz_game_update(&g_game, &in, dt);
            cz_sound_events(&g_game);
            screen = g_game.state == CZ_STATE_DEAD ? CZ_SCREEN_DEAD
                   : g_game.state == CZ_STATE_WON ? CZ_SCREEN_WON : CZ_SCREEN_PLAY;
        }

        const cz_view view = { g_screen.width, g_screen.height, screen, (float)(now - start) / 1000.0f,
                               show_fps ? fps : 0, g_screen.renderer, cz_sound_music(), 0 };
        cz_sound_pump();
        const int32_t drawn = cz_render_frame(&g_screen.ctx, &g_game, &g_screen.atlas, &view, 0);
        cz_sound_pump();
        const int32_t shown = cz_screen_show(&g_screen, drawn);
        if (shown == CZ_SCREEN_RETRY) continue;
        if (shown != KOS_GFX_OK) { failed = 1; break; }
        ++frames;
        ++all_frames;
        if (now - fps_start >= 1000) {
            fps = (int)(frames * 1000u / (now - fps_start));
            frames = 0;
            fps_start = now;
        }
    }
    const uint32_t ms = kos_uptime_ms() - start;
    if (ms) printf("ceniza: %u frames in %u s (%u fps)\n", all_frames, ms / 1000u, all_frames * 1000u / ms);
    return failed;
}

int cz_run(int argc, char** argv) {
    cz_options o;
    if (cz_options_read(&o, argc, argv) != 0 || cz_load_level(o.map) != 0 || cz_screen_open(&g_screen, &o) != 0)
        return 1;
    // The level's light and shadows, once (gfx/light.h)
    const uint32_t t_light = kos_uptime_us();
    cz_render_prepare(&g_level);
    printf("ceniza: light worked out in %u ms (%u rays)\n", (kos_uptime_us() - t_light) / 1000u,
           cz_render_lightmap()->rays);
    if (o.sound) cz_sound_start(o.music);
    printf("ceniza: WASD/arrows move, Ctrl/Space/click fire, right drag looks, 1 2 Q weapons, M music, Esc menu\n");

    // The bench always plays the same game, so its frames can be compared
    cz_game_start(&g_game, &g_level, o.bench ? 1u : kos_uptime_ms());
    const int code = o.bench ? cz_bench(&g_screen, &g_game) : cz_play();
    cz_sound_stop();
    cz_screen_close(&g_screen);
    if (o.log) {
        char line[128];
        const int n = snprintf(line, sizeof line, "ceniza size=%ux%u renderer=%s frames=%u lost=%u code=%d\n",
                               g_screen.width, g_screen.height, g_screen.renderer, g_screen.presented,
                               g_screen.device_lost, code);
        FILE* file = n > 0 && (uint32_t)n < sizeof line ? fopen(o.log, "a") : (FILE*)0;
        int written = file && fwrite(line, 1, (uint32_t)n, file) == (uint32_t)n;
        if (file) fclose(file);
        if (!written) {
            printf("ceniza: cannot write summary to %s\n", o.log);
            return 1;
        }
    }
    return code;
}
