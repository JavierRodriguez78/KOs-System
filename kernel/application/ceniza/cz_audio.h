// Ceniza: sound without sound files. At startup every effect is synthesized
// (noise, tones, sweeps and envelopes) at the sound card's rate; the music
// is generated as it plays (a bass line, a pad, bells and a little
// percussion in D minor). The mixer adds up to CZ_MIX_VOICES effects with
// their own left and right gains and the music. Pure logic: the program runs
// it in a worker thread and feeds the audio stream with it.
#ifndef CZ_AUDIO_H
#define CZ_AUDIO_H

#include "cz_common.h"
#include "cz_game.h"

#define CZ_MIX_VOICES 16

// int16 samples (mono) the effects take at a rate: the storage
// cz_mix_init needs
uint32_t cz_audio_bank_samples(uint32_t rate);

typedef struct cz_sound {
    const int16_t* data;
    uint32_t frames;
} cz_sound;

typedef struct cz_voice {
    int snd;                 // -1: free
    uint32_t pos;
    float gl, gr;
} cz_voice;

typedef struct cz_music {
    uint32_t sample, step_len, step;
    float bass_phase, bass_freq, bass_env, bass_lp;
    float pad_phase[3], pad_freq[3], pad_env;
    float bell_phase, bell_freq, bell_env;
    float kick_phase, kick_t, hat_env, hat_lp;
    float hold;              // the last sample: the music is made at half the rate
    cz_rng rng;
} cz_music;

typedef struct cz_mixer {
    uint32_t rate;
    cz_sound bank[CZ_SND_COUNT];
    cz_voice voices[CZ_MIX_VOICES];
    cz_music music;
    int music_on;
    float music_gain, sfx_gain;
} cz_mixer;

// Synthesizes the bank into storage (cz_audio_bank_samples(rate) samples).
// rate: 8000..96000. Returns 0, or -1 when storage is too small
int cz_mix_init(cz_mixer* m, uint32_t rate, int16_t* storage, uint32_t storage_samples);

// Starts an effect with these gains (0..1 each). With every voice busy, the
// one that has played longest stops for it
void cz_mix_play(cz_mixer* m, int snd, float gl, float gr);

// Mixes frames of stereo int16 (left, right) into out
void cz_mix_render(cz_mixer* m, int16_t* out, uint32_t frames);

// Gains of a sound at (sx, sz) heard by a listener at (lx, lz) facing yaw:
// quieter with distance and behind walls (occluded), panned to its side
void cz_spatial(float lx, float lz, float yaw, float sx, float sz, int occluded, float* gl, float* gr);

#endif
