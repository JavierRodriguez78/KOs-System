// Ceniza: the generated music (see music.h)
#include "music.h"
#include "synth.h"

// Four chords of two bars each: D minor, B flat, G minor, A
static const float k_bass[4] = { 73.42f, 58.27f, 49.00f, 55.00f };
static const float k_pad[4][3] = {
    { 146.83f, 174.61f, 220.00f },
    { 233.08f, 146.83f, 174.61f },
    { 196.00f, 233.08f, 146.83f },
    { 220.00f, 277.18f, 164.81f },
};
// Bass hits in a bar of 16 steps: 1 the root, 2 an octave up
static const uint8_t k_bass_steps[16] = { 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 1, 0, 1, 0, 2, 0 };

// A frequency as a phase step per music sample (half the rate)
static uint32_t cz_phase_inc(const cz_music* mu, float hz) { return (uint32_t)(long long)(hz / mu->half_rate * 4294967296.0f); }

void cz_music_init(cz_music* mu, uint32_t rate) {
    uint8_t* b = (uint8_t*)mu;
    for (uint32_t i = 0; i < sizeof *mu; ++i) b[i] = 0;
    mu->step_len = (uint32_t)((float)rate * 60.0f / 84.0f / 4.0f);   // a 16th at 84 BPM
    mu->half_rate = (float)rate * 0.5f;
    mu->rng.s = 0x51A7E;
    mu->sample = mu->step_len - 1;
    mu->step = (uint32_t)-1;
    mu->pad_rise = (int32_t)(1073741824.0f / (mu->half_rate * 1.5f));   // full in 1.5 s
    // Kick: a sine falling from 95 Hz by 300 Hz a second, not under 40, for 0.15 s
    mu->kick_len = (uint32_t)(0.15f * mu->half_rate);
    mu->kick_k = mu->kick_len;                                           // silent until the first beat
    mu->kick_inc0 = cz_phase_inc(mu, 95.0f);
    mu->kick_dinc = (uint32_t)(long long)(300.0f / mu->half_rate / mu->half_rate * 4294967296.0f);
    mu->kick_inc_min = cz_phase_inc(mu, 40.0f);
}

static void cz_music_step(cz_music* mu) {
    ++mu->step;
    const int chord = (int)((mu->step / 32u) % 4u), s16 = (int)(mu->step % 16u);
    if (mu->step % 32u == 0) {
        for (int i = 0; i < 3; ++i) mu->pad_inc[i] = cz_phase_inc(mu, k_pad[chord][i]);
        mu->pad_env = 0;
    }
    if (k_bass_steps[s16]) {
        mu->bass_inc = cz_phase_inc(mu, k_bass[chord] * (k_bass_steps[s16] == 2 ? 2.0f : 1.0f));
        mu->bass_env = CZ_Q30(1.0);
    }
    if (s16 == 0 || s16 == 8) { mu->kick_k = 0; mu->kick_phase = 0; }
    if (s16 == 4 || s16 == 12) mu->hat_env = CZ_Q30(1.0);
    // Bells: now and then, a chord note two octaves up
    if ((s16 == 0 || s16 == 6 || s16 == 11) && cz_randf(&mu->rng) < 0.6f) {
        mu->bell_inc = cz_phase_inc(mu, k_pad[chord][cz_rand(&mu->rng) % 3u] * 4.0f);
        mu->bell_env = CZ_Q30(1.0);
    }
}

static inline int32_t cz_sine16(uint32_t phase) { return g_sine16[phase >> (32 - CZ_SINE_BITS)]; }

// One music sample (32768 = 1.0), made at half the rate (the even samples)
int32_t cz_music_sample(cz_mixer* m) {
    cz_music* mu = &m->music;
    if (++mu->sample >= mu->step_len) {
        mu->sample = 0;
        cz_music_step(mu);
    }
    if (mu->sample & 1u) return mu->hold;
    int32_t out = 0;
    // Bass: saw and square, dulled
    mu->bass_phase += mu->bass_inc;
    const int32_t saw = (int32_t)(mu->bass_phase >> 16) - 32768;                 // -1..1
    const int32_t bass = ((saw * CZ_Q15(0.6)) >> 15) + (mu->bass_phase < 0x80000000u ? CZ_Q15(0.4) : -CZ_Q15(0.4));
    mu->bass_lp += ((bass - mu->bass_lp) * CZ_Q15(0.12)) >> 15;
    out += cz_q30(mu->bass_lp, cz_q30(mu->bass_env, CZ_Q30(0.55)));
    mu->bass_env = cz_q30(mu->bass_env, CZ_Q30(0.99985));
    // Pad: three triangles that swell
    if (mu->pad_env < CZ_Q30(1.0)) mu->pad_env += mu->pad_rise;
    int32_t pad = 0;
    for (int i = 0; i < 3; ++i) {
        mu->pad_phase[i] += mu->pad_inc[i];
        const int32_t d = (int32_t)(mu->pad_phase[i] >> 16) - 32768;
        pad += 2 * (d < 0 ? -d : d) - 32768;                                     // 4 |p - 0.5| - 1
    }
    out += cz_q30(pad, cz_q30(mu->pad_env, CZ_Q30(0.07)));
    // Bell
    if (mu->bell_env > CZ_Q30(0.001)) {
        mu->bell_phase += mu->bell_inc;
        out += cz_q30(cz_sine16(mu->bell_phase), cz_q30(mu->bell_env, CZ_Q30(0.12)));
        mu->bell_env = cz_q30(mu->bell_env, CZ_Q30(0.99975));
    }
    // Kick: a falling sine; hat: bright noise
    if (mu->kick_k < mu->kick_len) {
        const uint32_t fall = mu->kick_dinc * mu->kick_k;
        const uint32_t inc = mu->kick_inc0 > mu->kick_inc_min + fall ? mu->kick_inc0 - fall : mu->kick_inc_min;
        mu->kick_phase += inc;
        const int32_t left = (int32_t)(((long long)(mu->kick_len - mu->kick_k) << 14) / mu->kick_len);   // (1 - t / 0.15) / 2
        out += (cz_sine16(mu->kick_phase) * left) >> 15;
        ++mu->kick_k;
    }
    if (mu->hat_env > CZ_Q30(0.01)) {
        const int32_t x = (int32_t)(cz_rand(&mu->rng) >> 16) - 32768;          // -1..1
        mu->hat_lp += (x - mu->hat_lp) >> 1;
        out += cz_q30(x - mu->hat_lp, cz_q30(mu->hat_env, CZ_Q30(0.08)));
        mu->hat_env = cz_q30(mu->hat_env, CZ_Q30(0.996));
    }
    mu->hold = out;
    return out;
}
