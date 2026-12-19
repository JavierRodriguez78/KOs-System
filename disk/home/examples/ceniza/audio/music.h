// Ceniza: the music, generated as it plays.
#ifndef CZ_MUSIC_H
#define CZ_MUSIC_H

#include "audio.h"

// x * y for envelopes and gains: 2^30 = 1.0
static inline int32_t cz_q30(int32_t x, int32_t y) { return (int32_t)(((long long)x * y) >> 30); }
#define CZ_Q30(f) ((int32_t)((f) * 1073741824.0))
#define CZ_Q15(f) ((int32_t)((f) * 32768.0))

void cz_music_init(cz_music* mu, uint32_t rate);
// One music sample (32768 = 1.0), made at half the rate (the even samples)
int32_t cz_music_sample(cz_mixer* m);

#endif
