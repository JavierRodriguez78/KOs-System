// Ceniza: the sound card (see sound.h)
#include <stdio.h>
#include <string.h>
#include <kos/audio.h>
#include "sound.h"
#include "../audio/audio.h"

#define AUDIO_BLOCK 256
#define AUDIO_QUEUE 8192            // frames queued ahead: 170 ms, for slow frames

static int16_t g_bank[2 * 48000 * 10];
static cz_mixer g_mixer;
static kos_audio_stream_t g_stream;
static int g_audio_on;
static int g_music_on = 1;
static int16_t g_block[2 * AUDIO_BLOCK];
static uint32_t g_block_at = AUDIO_BLOCK;      // frames of g_block already written

void cz_sound_pump(void) {
    if (!g_audio_on) return;
    g_mixer.music_on = g_music_on;
    for (int i = 0; i < AUDIO_QUEUE / AUDIO_BLOCK; ++i) {
        if (g_block_at == AUDIO_BLOCK) {
            cz_mix_render(&g_mixer, g_block, AUDIO_BLOCK);
            g_block_at = 0;
        }
        const int32_t r = kos_audio_write(g_stream, g_block + 2 * g_block_at, AUDIO_BLOCK - g_block_at, 0);
        if (r < 0) {
            printf("ceniza: the sound stopped (error %d)\n", r);
            kos_audio_close(g_stream);
            g_audio_on = 0;
            return;
        }
        if (r == 0) return;                     // the queue is full
        g_block_at += (uint32_t)r;
    }
}

static void play(int snd, float gl, float gr) {
    if (g_audio_on) cz_mix_play(&g_mixer, snd, gl, gr);
}

void cz_sound_start(int music) {
    if (kos_audio_device_count() <= 0) {
        printf("ceniza: no sound card: playing in silence\n");
        return;
    }
    kos_audio_stream_desc_t d;
    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_AUDIO_ABI_VERSION;
    d.device = KOS_AUDIO_DEFAULT_DEVICE;
    d.format.sample_format = KOS_AUDIO_FORMAT_S16LE;
    d.format.channels = 2;
    d.format.rate = 48000;
    d.buffer_frames = AUDIO_QUEUE;
    d.start_frames = 4 * AUDIO_BLOCK;
    memcpy(d.name, "ceniza", 7);
    int32_t r = kos_audio_open(&d, &g_stream);
    if (r != KOS_AUDIO_OK) {
        printf("ceniza: cannot open the sound (error %d): playing in silence\n", r);
        return;
    }
    if (cz_mix_init(&g_mixer, 48000, g_bank, sizeof g_bank / sizeof g_bank[0]) != 0) {
        printf("ceniza: the sound could not be made: playing in silence\n");
        kos_audio_close(g_stream);
        return;
    }
    g_music_on = music;
    g_audio_on = 1;
    printf("ceniza: sound 48000 Hz stereo, %u effects synthesized\n", (uint32_t)CZ_SND_COUNT);
}

void cz_sound_stop(void) {
    if (!g_audio_on) return;
    kos_audio_close(g_stream);
    g_audio_on = 0;
}

// What the game asked for this update, placed around the player
void cz_sound_events(const cz_game* g) {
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

int cz_sound_music(void) { return g_music_on; }
void cz_sound_set_music(int on) { g_music_on = on; }
