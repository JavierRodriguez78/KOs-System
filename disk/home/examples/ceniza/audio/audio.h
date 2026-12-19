// Ceniza: sound without sound files. At startup every effect is synthesized
// (noise, tones, sweeps and envelopes) at the sound card's rate; the music
// is generated as it plays (a bass line, a pad, bells and a little
// percussion in D minor). The mixer adds up to CZ_MIX_VOICES effects with
// their own left and right gains and the music, in integers (cheap even
// where floating point is slow). Pure logic: the program calls it between
// frames to keep the audio stream fed.
#ifndef CZ_AUDIO_H
#define CZ_AUDIO_H

#include "../core/common.h"
#include "../game/game.h"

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
    int32_t gl, gr;          // gains, 0..32768 (1.0)
} cz_voice;

// The music is worked out in integers, at half the rate: phases are 32-bit
// fractions of a turn (they wrap by themselves), envelopes 2^30 = 1.0 and
// samples 32768 = 1.0. Floating point only when a step starts.
typedef struct cz_music {
    uint32_t sample, step_len, step;
    float half_rate;
    uint32_t bass_phase, bass_inc; int32_t bass_env, bass_lp;
    uint32_t pad_phase[3], pad_inc[3]; int32_t pad_env, pad_rise;
    uint32_t bell_phase, bell_inc; int32_t bell_env;
    uint32_t kick_phase, kick_k, kick_len;   // kick_k: samples since it started
    uint32_t kick_inc0, kick_dinc, kick_inc_min;
    int32_t hat_env, hat_lp;
    int32_t hold;            // the last sample: the music is made at half the rate
    cz_rng rng;
} cz_music;

typedef struct cz_mixer {
    uint32_t rate;
    cz_sound bank[CZ_SND_COUNT];
    cz_voice voices[CZ_MIX_VOICES];
    cz_music music;
    int music_on;
    int32_t music_gain, sfx_gain;   // 32768 = 1.0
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
