// ceniza: a first-person shooter for the KOs desktop. An original game: a
// descent into a burnt-out foundry, two kinds of monsters, two weapons.
//
//   ceniza                  640x480 with a 3D device, else 320x240 (the CPU)
//   ceniza WIDTH HEIGHT     another size, from 160x120 to 640x480
//   --software | --hardware the CPU renderer only, or the 3D device only
//   --nosound, --nomusic    no sound at all, or no music
//   -m FILE                 play another map (see ceniza/cz_level.h)
//   --bench                 draw 200 frames from the start and print the times
//
// Keys (while the window has the focus):
//   W S, Up Down       forward, back        A D          step aside
//   Left Right         turn                 Shift        run
//   Ctrl, Space, click fire                 right drag   look around
//   1 2, Q             pistol, shotgun, the other one
//   M                  music on / off       F            frames per second
//   Enter              play                 Esc          menu, quit
//
// Everything is drawn with <kos/gfx3d.h> (kernel/docs/ceniza.md): the world
// from one texture atlas painted at startup, monsters, items and the weapon
// as coloured boxes, the HUD as rectangles. The sound is synthesized at
// startup and mixed in a worker thread that feeds <kos/audio.h>; the game
// tells it what to play through a small queue. The game logic, the renderer
// and the mixer are plain C modules in ceniza/, tested on the build machine
// (ceniza_tests); this file includes them so the app is one unit.

#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/proc.h>
#include <lib/libc/net.h>
#include <kos/gfx.h>
#include <kos/gfx3d.h>
#include <kos/audio.h>

#include "ceniza/cz_level.c"
#include "ceniza/cz_game.c"
#include "ceniza/cz_atlas.c"
#include "ceniza/cz_light.c"
#include "ceniza/cz_render.c"
#include "ceniza/cz_audio.c"
#include "ceniza/cz_maps.h"

#define MAX_W 640
#define MAX_H 480
#define MAP_BYTES 8192
#define AUDIO_BLOCK 256
#define QUEUE 64


static uint32_t g_color[MAX_W * MAX_H];
static uint32_t g_depth[MAX_W * MAX_H];
static uint32_t g_atlas[CZ_ATLAS_SIZE * CZ_ATLAS_SIZE];
static char g_map_text[MAP_BYTES + 1];
static cz_level g_level;
static cz_game g_game;
static kos_g3d_context_t g_ctx;

// ---- Sound -------------------------------------------------------------------
// The main thread puts effects in the queue; the audio thread takes them,
// mixes and writes to the stream. One writer and one reader: each index is
// written by one side only, and x86 keeps the order of the stores.

static int16_t g_bank[2 * 48000 * 10];
static cz_mixer g_mixer;
static kos_audio_stream_t g_stream;
static int16_t g_block[2 * AUDIO_BLOCK];
static struct { int snd; float gl, gr; } g_queue[QUEUE];
static volatile uint32_t g_q_head, g_q_tail;
static volatile uint32_t g_audio_quit, g_audio_failed, g_music_on = 1;
static uint32_t g_audio_thread;

static void audio_thread(void* arg) {
    (void)arg;
    while (!g_audio_quit) {
        while (g_q_tail != g_q_head) {
            const uint32_t i = g_q_tail % QUEUE;
            cz_mix_play(&g_mixer, g_queue[i].snd, g_queue[i].gl, g_queue[i].gr);
            __asm__ __volatile__("" ::: "memory");
            g_q_tail = g_q_tail + 1;
        }
        g_mixer.music_on = (int)g_music_on;
        cz_mix_render(&g_mixer, g_block, AUDIO_BLOCK);
        uint32_t done = 0;
        while (done < AUDIO_BLOCK && !g_audio_quit) {
            const int32_t r = kos_audio_write(g_stream, g_block + 2 * done, AUDIO_BLOCK - done, 50);
            if (r < 0) { g_audio_failed = 1; return; }
            done += (uint32_t)r;
        }
    }
}

static void play(int snd, float gl, float gr) {
    if (!g_audio_thread) return;
    const uint32_t h = g_q_head;
    if (h - g_q_tail >= QUEUE) return;          // full: this one is not heard
    g_queue[h % QUEUE].snd = snd;
    g_queue[h % QUEUE].gl = gl;
    g_queue[h % QUEUE].gr = gr;
    __asm__ __volatile__("" ::: "memory");
    g_q_head = h + 1;
}

static void audio_start(int music) {
    if (kos_audio_device_count() <= 0) {
        kos_printf("ceniza: no sound card: playing in silence\n");
        return;
    }
    kos_audio_stream_desc_t d;
    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_AUDIO_ABI_VERSION;
    d.device = KOS_AUDIO_DEFAULT_DEVICE;
    d.format.sample_format = KOS_AUDIO_FORMAT_S16LE;
    d.format.channels = 2;
    d.buffer_frames = 2048;                     // ~43 ms at 48 kHz: short enough for a shot
    d.start_frames = 2 * AUDIO_BLOCK;
    memcpy(d.name, "ceniza", 7);
    int32_t r = kos_audio_open(&d, &g_stream);
    if (r != KOS_AUDIO_OK) {
        kos_printf("ceniza: cannot open the sound (error %d): playing in silence\n", r);
        return;
    }
    kos_audio_stream_info_t info;
    memset(&info, 0, sizeof info);
    info.struct_size = sizeof info;
    kos_audio_stream_info(g_stream, &info);
    const uint32_t rate = info.format.rate ? info.format.rate : 48000;
    if (cz_mix_init(&g_mixer, rate, g_bank, sizeof g_bank / sizeof g_bank[0]) != 0) {
        kos_printf("ceniza: sound rate %u not supported: playing in silence\n", rate);
        kos_audio_close(g_stream);
        return;
    }
    g_music_on = (uint32_t)music;
    g_audio_thread = kos_thread_create(audio_thread, 0, KOS_CPU_ANY);
    if (!g_audio_thread) {
        kos_printf("ceniza: no thread for the sound: playing in silence\n");
        kos_audio_close(g_stream);
        return;
    }
    kos_printf("ceniza: sound %u Hz stereo, %u effects synthesized\n", rate, (uint32_t)CZ_SND_COUNT);
}

static void audio_stop(void) {
    if (!g_audio_thread) return;
    g_audio_quit = 1;
    kos_thread_join(g_audio_thread);
    kos_audio_stop(g_stream);
    kos_audio_close(g_stream);
    g_audio_thread = 0;
}

// What the game asked for this update, placed around the player
static void play_events(const cz_game* g) {
    for (int i = 0; i < g->nevents; ++i) {
        const cz_event* e = &g->events[i];
        float gl = 0.9f, gr = 0.9f;
        if (e->spatial) {
            const int hidden = !cz_level_los(g->lv, g->px, g->pz, e->x, e->z);
            cz_spatial(g->px, g->pz, g->yaw, e->x, e->z, hidden, &gl, &gr);
        }
        play(e->snd, gl, gr);
    }
}

// ---- The program -----------------------------------------------------------------

static uint32_t parse(const char* s) {
    uint32_t v = 0;
    while (s && *s >= '0' && *s <= '9') v = v * 10 + (uint32_t)(*s++ - '0');
    return v;
}

static const char* backend_name(uint32_t b) {
    return b == KOS_G3D_BACKEND_DEVICE ? "GPU" : b == KOS_G3D_BACKEND_CPU ? "CPU" : "none";
}

static int32_t init_renderer(uint32_t w, uint32_t h, const kos_g3d_options_t* opts, kos_g3d_backend_info_t* info) {
    kos_g3d_target_t target = { g_color, w, h, w * 4 };
    memset(info, 0, sizeof *info);
    info->struct_size = sizeof *info;
    return kos_g3d_init_ex(&g_ctx, &target, g_depth, KOS_G3D_DEPTH_BYTES(w, h), opts, info);
}

// --bench: 200 frames looking down the first corridor, turning slowly;
// prints where the time goes
static int32_t run_bench(kos_gfx_window_t win, const kos_g3d_texture_t* atlas, uint32_t w, uint32_t h) {
    uint32_t total = 0, draw = 0, present = 0, quads = 0;
    const uint32_t frames = 200, t_start = kos_uptime_us();
    for (uint32_t i = 0; i < frames; ++i) {
        g_game.yaw = g_level.start_yaw + (float)i * 0.01f;
        cz_view view = { w, h, CZ_SCREEN_PLAY, (float)i / 30.0f, 0, "", 0, kos_uptime_us };
        cz_render_stats st;
        int32_t r = cz_render_frame(&g_ctx, &g_game, atlas, &view, &st);
        const uint32_t t0 = kos_uptime_us();
        if (r == KOS_GFX_OK) r = kos_g3d_present(&g_ctx, win);
        present += kos_uptime_us() - t0;
        if (r != KOS_GFX_OK) { kos_printf("ceniza: bench: error %d\n", r); return 1; }
        total += st.total_us;
        draw += st.draw_us;
        quads += st.world_quads + st.thing_quads + st.hud_quads;
    }
    const uint32_t all = kos_uptime_us() - t_start;
    kos_printf("ceniza: bench %ux%u: %u fps; per frame %u us: render %u us (gfx3d %u, game side %u), present %u us, %u quads\n",
               w, h, frames * 1000000u / all, all / frames, total / frames, draw / frames, (total - draw) / frames,
               present / frames, quads / frames);
    return 0;
}

enum { K_UP, K_DOWN, K_LEFT, K_RIGHT, K_W, K_A, K_S, K_D, K_CTRL, K_SPACE, K_SHIFT, K_COUNT };

static int key_slot(uint32_t key) {
    switch (key) {
        case KOS_GFX_KEY_UP: return K_UP;
        case KOS_GFX_KEY_DOWN: return K_DOWN;
        case KOS_GFX_KEY_LEFT: return K_LEFT;
        case KOS_GFX_KEY_RIGHT: return K_RIGHT;
        case 'w': return K_W;
        case 'a': return K_A;
        case 's': return K_S;
        case 'd': return K_D;
        case KOS_GFX_KEY_CTRL: return K_CTRL;
        case KOS_GFX_KEY_SPACE: return K_SPACE;
        case KOS_GFX_KEY_SHIFT: return K_SHIFT;
        default: return -1;
    }
}

int main(void) {
    uint32_t w = 0, h = 0;
    int sound = 1, music = 1, bench = 0;
    const char* map_path = 0;
    const char* sizes[2];
    int nsizes = 0;
    kos_g3d_options_t opts = { sizeof opts, KOS_G3D_MODE_AUTO, KOS_G3D_FLAG_DEVICE_PIXELS };
    for (int i = 1; i < kos_argc(); ++i) {
        const char* a = (const char*)kos_argv(i);
        if (strcmp(a, "--software") == 0) opts.mode = KOS_G3D_MODE_SOFTWARE;
        else if (strcmp(a, "--hardware") == 0) opts.mode = KOS_G3D_MODE_HARDWARE;
        else if (strcmp(a, "--nosound") == 0) sound = 0;
        else if (strcmp(a, "--nomusic") == 0) music = 0;
        else if (strcmp(a, "--bench") == 0) { bench = 1; sound = 0; }
        else if (strcmp(a, "-m") == 0 && i + 1 < kos_argc()) map_path = (const char*)kos_argv(++i);
        else if (nsizes < 2 && a[0] >= '0' && a[0] <= '9') sizes[nsizes++] = a;
        else {
            kos_printf("ceniza: usage: ceniza [WIDTH HEIGHT] [--software | --hardware] [--nosound] [--nomusic] [-m MAP]\n");
            return 1;
        }
    }
    if (nsizes == 1) { kos_printf("ceniza: give both WIDTH and HEIGHT\n"); return 1; }
    if (nsizes == 2) {
        w = parse(sizes[0]);
        h = parse(sizes[1]);
        if (w < 160 || h < 120 || w > MAX_W || h > MAX_H) {
            kos_printf("ceniza: size must be from 160x120 to %ux%u\n", MAX_W, MAX_H);
            return 1;
        }
    }

    const char* text = cz_map_fundicion;
    if (map_path) {
        const int32_t n = kos_readfile((const int8_t*)map_path, (uint8_t*)g_map_text, MAP_BYTES);
        if (n <= 0) { kos_printf("ceniza: cannot read %s\n", map_path); return 1; }
        g_map_text[n] = 0;
        text = g_map_text;
    }
    const char* why;
    int line;
    if (cz_level_parse(&g_level, text, &why, &line) != 0) {
        if (line) kos_printf("ceniza: %s: line %d: %s\n", map_path ? map_path : "map", line, why);
        else kos_printf("ceniza: %s: %s\n", map_path ? map_path : "map", why);
        return 1;
    }

    // The renderer: 640x480 when a 3D device draws, 320x240 for the CPU
    kos_g3d_backend_info_t info;
    int32_t r = init_renderer(w ? w : MAX_W, h ? h : MAX_H, &opts, &info);
    if (r == KOS_GFX_OK && !w && info.backend != KOS_G3D_BACKEND_DEVICE) {
        kos_g3d_destroy(&g_ctx);
        r = init_renderer(320, 240, &opts, &info);
        w = 320;
        h = 240;
    }
    if (!w) { w = MAX_W; h = MAX_H; }
    if (r != KOS_GFX_OK) {
        kos_printf("ceniza: no renderer: %s%s%s\n", kos_g3d_reason_text(info.reason),
                   info.device_name[0] ? ", device " : "", info.device_name);
        return 1;
    }
    kos_printf("ceniza: %ux%u, drawn by the %s (%s)\n", w, h, backend_name(info.backend), kos_g3d_reason_text(info.reason));

    kos_gfx_window_desc_t d;
    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_GFX_ABI_VERSION;
    d.width = w;
    d.height = h;
    d.format = KOS_GFX_FORMAT_XRGB8888;
    snprintf(d.title, sizeof d.title, "Ceniza");
    kos_gfx_window_t win;
    r = kos_gfx_open(&d, &win);
    if (r != KOS_GFX_OK) {
        kos_printf(r == KOS_GFX_E_UNAVAILABLE ? "ceniza: needs the graphical desktop\n"
                                              : "ceniza: cannot open a window\n");
        kos_g3d_destroy(&g_ctx);
        return 1;
    }

    cz_atlas_build(g_atlas);
    // The level's light and shadows, once (cz_light.h)
    const uint32_t t_light = kos_uptime_us();
    cz_render_prepare(&g_level);
    kos_printf("ceniza: light worked out in %u ms (%u rays)\n", (kos_uptime_us() - t_light) / 1000u,
               cz_render_lightmap()->rays);
    const kos_g3d_texture_t atlas = { g_atlas, CZ_ATLAS_SIZE, CZ_ATLAS_SIZE, CZ_ATLAS_SIZE * 4 };
    if (sound) audio_start(music);
    kos_printf("ceniza: WASD/arrows move, Ctrl/Space/click fire, right drag looks, 1 2 Q weapons, M music, Esc menu\n");

    cz_game_start(&g_game, &g_level, kos_uptime_ms());
    if (bench) {
        const int32_t br = run_bench(win, &atlas, w, h);
        kos_g3d_destroy(&g_ctx);
        kos_gfx_close(win);
        return br;
    }
    int screen = CZ_SCREEN_TITLE, quit = 0, show_fps = 0, lost = 0;
    int held[K_COUNT] = { 0 };
    int mouse_fire = 0, dragging = 0, weapon_request = 0;
    int32_t last_mouse_x = 0;
    float look = 0.0f;
    const uint32_t start = kos_uptime_ms();
    uint32_t last = start, fps_start = start, frames = 0, all_frames = 0;
    int fps = 0;

    while (!quit) {
        kos_gfx_event_t ev;
        while ((r = kos_gfx_next_event(win, &ev, 0)) > 0) {
            if (ev.type == KOS_GFX_EVENT_CLOSE) { quit = 1; break; }
            if (ev.type == KOS_GFX_EVENT_FOCUS_OUT) {
                memset(held, 0, sizeof held);
                mouse_fire = dragging = 0;
                continue;
            }
            if (ev.type == KOS_GFX_EVENT_MOUSE_DOWN || ev.type == KOS_GFX_EVENT_MOUSE_UP) {
                const int down = ev.type == KOS_GFX_EVENT_MOUSE_DOWN;
                if (KOS_GFX_MOUSE_BUTTON(ev) == KOS_GFX_BUTTON_LEFT) {
                    mouse_fire = down && screen == CZ_SCREEN_PLAY;
                    if (down && screen == CZ_SCREEN_TITLE) {
                        cz_game_start(&g_game, &g_level, kos_uptime_ms());
                        screen = CZ_SCREEN_PLAY;
                    }
                } else if (KOS_GFX_MOUSE_BUTTON(ev) == KOS_GFX_BUTTON_RIGHT) {
                    dragging = down;
                    last_mouse_x = KOS_GFX_MOUSE_X(ev);
                }
                continue;
            }
            if (ev.type == KOS_GFX_EVENT_MOUSE_MOVE) {
                if (dragging) {
                    look += (float)(KOS_GFX_MOUSE_X(ev) - last_mouse_x) * 0.0065f;
                    last_mouse_x = KOS_GFX_MOUSE_X(ev);
                }
                continue;
            }
            if (ev.type != KOS_GFX_EVENT_KEY_DOWN && ev.type != KOS_GFX_EVENT_KEY_UP) continue;
            const int down = ev.type == KOS_GFX_EVENT_KEY_DOWN;
            const int slot = key_slot(ev.key);
            if (slot >= 0) held[slot] = down;
            if (!down || (ev.flags & KOS_GFX_EVF_REPEAT)) continue;
            switch (ev.key) {
                case KOS_GFX_KEY_ESCAPE:
                    if (screen == CZ_SCREEN_TITLE) quit = 1;
                    else {
                        cz_game_start(&g_game, &g_level, kos_uptime_ms());
                        screen = CZ_SCREEN_TITLE;
                    }
                    break;
                case KOS_GFX_KEY_ENTER:
                    if (screen == CZ_SCREEN_TITLE || g_game.state_t > 1.0f) {
                        cz_game_start(&g_game, &g_level, kos_uptime_ms());
                        screen = CZ_SCREEN_PLAY;
                    }
                    break;
                case '1': weapon_request = 1; break;
                case '2': weapon_request = 2; break;
                case 'q': weapon_request = 3; break;
                case 'f': show_fps = !show_fps; break;
                case 'm':
                    g_music_on = !g_music_on;
                    cz_message(&g_game, g_music_on ? "MUSICA: SI" : "MUSICA: NO");
                    break;
                default: break;
            }
        }
        if (r < 0) { kos_printf("ceniza: event error %d\n", r); break; }
        if (quit) break;

        const uint32_t now = kos_uptime_ms();
        const float dt = (float)(now - last) / 1000.0f;
        last = now;
        if (screen == CZ_SCREEN_TITLE) {
            cz_game_idle(&g_game, dt);
        } else {
            cz_input in;
            in.forward = (float)((held[K_W] || held[K_UP]) - (held[K_S] || held[K_DOWN]));
            in.strafe = (float)(held[K_D] - held[K_A]);
            in.turn = (float)(held[K_RIGHT] - held[K_LEFT]);
            in.look = look;
            in.fire = held[K_CTRL] || held[K_SPACE] || mouse_fire;
            in.run = held[K_SHIFT];
            in.weapon = weapon_request;
            look = 0.0f;
            weapon_request = 0;
            cz_game_update(&g_game, &in, dt);
            play_events(&g_game);
            screen = g_game.state == CZ_STATE_DEAD ? CZ_SCREEN_DEAD
                   : g_game.state == CZ_STATE_WON ? CZ_SCREEN_WON : CZ_SCREEN_PLAY;
        }

        cz_view view = { w, h, screen, (float)(now - start) / 1000.0f, show_fps ? fps : 0,
                         backend_name(info.backend), (int)g_music_on, 0 };
        int32_t fr = cz_render_frame(&g_ctx, &g_game, &atlas, &view, 0);
        if (fr == KOS_GFX_OK) fr = kos_g3d_present(&g_ctx, win);
        if (fr == KOS_GFX_E_DEVICE_LOST) {
            kos_g3d_backend_info(&g_ctx, &info);
            if (info.backend != KOS_G3D_BACKEND_CPU) {
                kos_printf("ceniza: stopped: %s\n", kos_g3d_reason_text(info.reason));
                lost = 1;
                break;
            }
            kos_printf("ceniza: 3D device lost, the CPU draws from now on\n");
        } else if (fr != KOS_GFX_OK) {
            kos_printf("ceniza: drawing failed (error %d)\n", fr);
            lost = 1;
            break;
        }
        ++frames;
        ++all_frames;
        if (now - fps_start >= 1000) {
            fps = (int)(frames * 1000u / (now - fps_start));
            frames = 0;
            fps_start = now;
        }
        if (g_audio_failed && g_audio_thread) {
            kos_printf("ceniza: the sound stopped (the card failed)\n");
            g_audio_quit = 1;
            kos_thread_join(g_audio_thread);
            kos_audio_close(g_stream);
            g_audio_thread = 0;
        }
    }

    audio_stop();
    const uint32_t ms = kos_uptime_ms() - start;
    kos_g3d_destroy(&g_ctx);
    kos_gfx_close(win);
    if (ms) kos_printf("ceniza: %u frames in %u s (%u fps)\n", all_frames, ms / 1000u, all_frames * 1000u / ms);
    return lost;
}
