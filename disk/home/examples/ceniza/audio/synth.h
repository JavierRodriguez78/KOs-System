// Ceniza: the effects, made from noise, tones, sweeps and envelopes.
#ifndef CZ_SYNTH_H
#define CZ_SYNTH_H

#include "audio.h"

#define CZ_SINE_SIZE 1024
#define CZ_SINE_BITS 10
extern int16_t g_sine16[CZ_SINE_SIZE];          // a turn of a sine, 32767 = 1.0
void cz_sine_init(void);                        // before anything else here

// Seconds of each effect, and how loud it is against the others
extern const float k_snd_length[CZ_SND_COUNT];
extern const float k_snd_level[CZ_SND_COUNT];

typedef struct cz_syn {
    float* f;
    uint32_t n;
    float rate;
    cz_rng rng;
} cz_syn;

// Adds an effect (CZ_SND_*) to s, which starts silent
void cz_synth(cz_syn* s, int snd);

#endif
