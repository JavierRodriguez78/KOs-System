// Ceniza: the synthesized effects (see synth.h)
#include "synth.h"

static float g_sine[CZ_SINE_SIZE];
int16_t g_sine16[CZ_SINE_SIZE];     // the same, 32767 = 1.0, for the music
static int g_sine_ready;

// Seconds of each effect, and how loud it is against the others
const float k_snd_length[CZ_SND_COUNT] = {
    0.28f, 0.62f, 0.06f, 0.16f,      // pistol, shotgun, empty, switch
    0.70f, 0.30f, 0.45f, 0.40f,      // rondador alert, attack, centinela alert, fire
    0.18f, 0.90f, 0.45f, 0.25f,      // pain, death, fireball hit, ricochet
    0.25f, 1.30f, 0.35f, 0.20f,      // player hurt, player death, health, ammo
    0.60f, 1.60f,                    // weapon, exit
};
const float k_snd_level[CZ_SND_COUNT] = {
    0.75f, 0.95f, 0.35f, 0.40f,
    0.70f, 0.60f, 0.45f, 0.55f,
    0.55f, 0.75f, 0.70f, 0.30f,
    0.65f, 0.85f, 0.50f, 0.45f,
    0.60f, 0.60f,
};

void cz_sine_init(void) {
    if (g_sine_ready) return;
    for (int i = 0; i < CZ_SINE_SIZE; ++i) {
        g_sine[i] = cz_sinf(CZ_TWO_PI * (float)i / (float)CZ_SINE_SIZE);
        g_sine16[i] = (int16_t)(g_sine[i] * 32767.0f);
    }
    g_sine_ready = 1;
}

// Phase 0..1 (wrapped by the caller)
static inline float cz_sine(float p) { return g_sine[(int)(p * (float)CZ_SINE_SIZE) & (CZ_SINE_SIZE - 1)]; }

static inline float cz_wrap01(float p) { return p - (float)(int)p; }

uint32_t cz_audio_bank_samples(uint32_t rate) {
    uint32_t n = 0;
    for (int i = 0; i < CZ_SND_COUNT; ++i) n += (uint32_t)(k_snd_length[i] * (float)rate) + 1;
    return n;
}

// ---- Synthesis ------------------------------------------------------------------

enum { CZ_SINE = 0, CZ_SQUARE, CZ_SAW, CZ_TRIANGLE };

static float cz_wave(int type, float p) {
    switch (type) {
        case CZ_SQUARE: return p < 0.5f ? 0.8f : -0.8f;
        case CZ_SAW: return 2.0f * p - 1.0f;
        case CZ_TRIANGLE: return 4.0f * cz_absf(p - 0.5f) - 1.0f;
        default: return cz_sine(p);
    }
}

// Per-sample factor of an exponential decay with time constant tau (0: none)
static float cz_decay(float tau, float rate) { return tau > 0.0f ? 1.0f - 1.0f / (tau * rate) : 1.0f; }

typedef struct cz_tone_args {
    float start, dur, f0, f1, amp, attack, tau;
    int type;
    float trem_hz, trem_depth, fm_hz, fm_depth;
} cz_tone_args;

static void cz_tone(cz_syn* s, cz_tone_args a) {
    const uint32_t first = (uint32_t)(a.start * s->rate);
    uint32_t count = (uint32_t)(a.dur * s->rate);
    if (first >= s->n) return;
    if (count > s->n - first) count = s->n - first;
    const float k = cz_decay(a.tau, s->rate);
    float env = 1.0f, phase = 0.0f, trem = 0.0f, fm = 0.0f;
    for (uint32_t i = 0; i < count; ++i) {
        const float t = (float)i / s->rate;
        const float u = count > 1 ? (float)i / (float)(count - 1) : 0.0f;
        float f = a.f0 + (a.f1 - a.f0) * u;
        if (a.fm_depth > 0.0f) {
            f *= 1.0f + a.fm_depth * cz_sine(fm);
            fm = cz_wrap01(fm + a.fm_hz / s->rate);
        }
        phase = cz_wrap01(phase + f / s->rate);
        float v = cz_wave(a.type, phase) * a.amp * env;
        if (a.attack > 0.0f && t < a.attack) v *= t / a.attack;
        if (a.trem_depth > 0.0f) {
            v *= 1.0f - a.trem_depth * (0.5f + 0.5f * cz_sine(trem));
            trem = cz_wrap01(trem + a.trem_hz / s->rate);
        }
        if (t >= a.attack) env *= k;
        s->f[first + i] += v;
    }
}

// Noise through a one-pole low-pass whose coefficient goes from lp0 to lp1
// (1: no filtering, small: dull)
static void cz_noise_burst(cz_syn* s, float start, float dur, float amp, float attack, float tau, float lp0, float lp1) {
    const uint32_t first = (uint32_t)(start * s->rate);
    uint32_t count = (uint32_t)(dur * s->rate);
    if (first >= s->n) return;
    if (count > s->n - first) count = s->n - first;
    const float k = cz_decay(tau, s->rate);
    float env = 1.0f, y = 0.0f;
    for (uint32_t i = 0; i < count; ++i) {
        const float t = (float)i / s->rate;
        const float u = count > 1 ? (float)i / (float)(count - 1) : 0.0f;
        const float lp = lp0 + (lp1 - lp0) * u;
        const float x = cz_randf(&s->rng) * 2.0f - 1.0f;
        y += lp * (x - y);
        float v = y * amp * env;
        if (attack > 0.0f && t < attack) v *= t / attack;
        else env *= k;
        s->f[first + i] += v;
    }
}

static void cz_lowpass(cz_syn* s, float a) {
    float y = 0.0f;
    for (uint32_t i = 0; i < s->n; ++i) {
        y += a * (s->f[i] - y);
        s->f[i] = y;
    }
}

static cz_tone_args cz_t(float start, float dur, float f0, float f1, float amp, float attack, float tau, int type) {
    cz_tone_args a;
    a.start = start; a.dur = dur; a.f0 = f0; a.f1 = f1; a.amp = amp;
    a.attack = attack; a.tau = tau; a.type = type;
    a.trem_hz = a.trem_depth = a.fm_hz = a.fm_depth = 0.0f;
    return a;
}
#define CZ_T(start, dur, f0, f1, amp, attack, tau, type) cz_t(start, dur, f0, f1, amp, attack, tau, type)

static void cz_click(cz_syn* s, float at, float amp, float hz) {
    cz_noise_burst(s, at, 0.03f, amp, 0.0f, 0.004f, 0.9f, 0.9f);
    cz_tone(s, CZ_T(at, 0.03f, hz, hz * 0.8f, amp * 0.5f, 0.0f, 0.006f, CZ_SQUARE));
}

void cz_synth(cz_syn* s, int snd) {
    cz_tone_args a;
    switch (snd) {
        case CZ_SND_PISTOL:
            cz_noise_burst(s, 0.0f, 0.28f, 1.0f, 0.0f, 0.035f, 0.6f, 0.3f);
            cz_tone(s, CZ_T(0.0f, 0.2f, 150.0f, 55.0f, 0.9f, 0.002f, 0.05f, CZ_SINE));
            cz_noise_burst(s, 0.01f, 0.26f, 0.25f, 0.0f, 0.1f, 0.15f, 0.05f);
            break;
        case CZ_SND_SHOTGUN:
            cz_noise_burst(s, 0.0f, 0.45f, 1.0f, 0.0f, 0.06f, 0.45f, 0.15f);
            cz_tone(s, CZ_T(0.0f, 0.3f, 95.0f, 38.0f, 1.0f, 0.002f, 0.09f, CZ_SINE));
            cz_noise_burst(s, 0.02f, 0.4f, 0.35f, 0.0f, 0.2f, 0.1f, 0.03f);
            cz_click(s, 0.42f, 0.35f, 700.0f);       // the pump
            cz_click(s, 0.52f, 0.4f, 520.0f);
            break;
        case CZ_SND_EMPTY:
            cz_click(s, 0.0f, 0.8f, 1800.0f);
            break;
        case CZ_SND_SWITCH:
            cz_click(s, 0.0f, 0.6f, 900.0f);
            cz_click(s, 0.09f, 0.7f, 650.0f);
            break;
        case CZ_SND_RONDADOR_ALERT:
            a = CZ_T(0.0f, 0.7f, 70.0f, 115.0f, 0.9f, 0.06f, 0.35f, CZ_SAW);
            a.trem_hz = 17.0f;
            a.trem_depth = 0.6f;
            cz_tone(s, a);
            cz_tone(s, CZ_T(0.0f, 0.7f, 141.0f, 228.0f, 0.3f, 0.06f, 0.3f, CZ_SAW));
            cz_noise_burst(s, 0.0f, 0.7f, 0.35f, 0.08f, 0.3f, 0.12f, 0.06f);
            cz_lowpass(s, 0.25f);
            break;
        case CZ_SND_RONDADOR_ATTACK:
            cz_noise_burst(s, 0.0f, 0.3f, 1.0f, 0.06f, 0.08f, 0.05f, 0.6f);
            cz_tone(s, CZ_T(0.0f, 0.25f, 170.0f, 90.0f, 0.4f, 0.02f, 0.08f, CZ_SAW));
            break;
        case CZ_SND_CENTINELA_ALERT:
            cz_tone(s, CZ_T(0.00f, 0.12f, 880.0f, 880.0f, 0.5f, 0.005f, 0.1f, CZ_SQUARE));
            cz_tone(s, CZ_T(0.15f, 0.12f, 660.0f, 660.0f, 0.5f, 0.005f, 0.1f, CZ_SQUARE));
            cz_tone(s, CZ_T(0.30f, 0.14f, 990.0f, 990.0f, 0.5f, 0.005f, 0.1f, CZ_SQUARE));
            cz_lowpass(s, 0.35f);
            break;
        case CZ_SND_CENTINELA_FIRE:
            a = CZ_T(0.0f, 0.4f, 300.0f, 1200.0f, 0.8f, 0.01f, 0.15f, CZ_SINE);
            a.fm_hz = 55.0f;
            a.fm_depth = 0.3f;
            cz_tone(s, a);
            cz_noise_burst(s, 0.0f, 0.4f, 0.25f, 0.02f, 0.15f, 0.3f, 0.5f);
            break;
        case CZ_SND_ENEMY_PAIN:
            cz_tone(s, CZ_T(0.0f, 0.18f, 330.0f, 170.0f, 0.6f, 0.005f, 0.08f, CZ_SQUARE));
            cz_noise_burst(s, 0.0f, 0.15f, 0.25f, 0.0f, 0.06f, 0.2f, 0.2f);
            cz_lowpass(s, 0.3f);
            break;
        case CZ_SND_ENEMY_DEATH:
            a = CZ_T(0.0f, 0.9f, 170.0f, 38.0f, 0.9f, 0.02f, 0.4f, CZ_SAW);
            a.trem_hz = 9.0f;
            a.trem_depth = 0.5f;
            cz_tone(s, a);
            cz_noise_burst(s, 0.0f, 0.9f, 0.5f, 0.02f, 0.3f, 0.1f, 0.04f);
            cz_lowpass(s, 0.3f);
            break;
        case CZ_SND_FIREBALL_HIT:
            cz_noise_burst(s, 0.0f, 0.45f, 1.0f, 0.0f, 0.12f, 0.2f, 0.05f);
            cz_tone(s, CZ_T(0.0f, 0.3f, 75.0f, 32.0f, 0.8f, 0.002f, 0.12f, CZ_SINE));
            break;
        case CZ_SND_RICOCHET:
            cz_tone(s, CZ_T(0.0f, 0.25f, 2600.0f, 1700.0f, 0.4f, 0.002f, 0.07f, CZ_SINE));
            cz_click(s, 0.0f, 0.5f, 3000.0f);
            break;
        case CZ_SND_PLAYER_HURT:
            cz_tone(s, CZ_T(0.0f, 0.25f, 210.0f, 125.0f, 0.7f, 0.01f, 0.1f, CZ_SAW));
            cz_noise_burst(s, 0.0f, 0.2f, 0.25f, 0.0f, 0.06f, 0.3f, 0.1f);
            cz_lowpass(s, 0.22f);
            break;
        case CZ_SND_PLAYER_DEATH:
            cz_tone(s, CZ_T(0.0f, 1.3f, 230.0f, 52.0f, 0.8f, 0.02f, 0.6f, CZ_SAW));
            cz_tone(s, CZ_T(0.0f, 1.3f, 233.0f, 53.0f, 0.5f, 0.02f, 0.6f, CZ_SAW));
            cz_noise_burst(s, 0.0f, 1.3f, 0.3f, 0.05f, 0.5f, 0.06f, 0.02f);
            cz_lowpass(s, 0.18f);
            break;
        case CZ_SND_PICKUP_HEALTH:
            cz_tone(s, CZ_T(0.00f, 0.25f, 523.25f, 523.25f, 0.5f, 0.004f, 0.08f, CZ_SINE));
            cz_tone(s, CZ_T(0.08f, 0.25f, 659.25f, 659.25f, 0.5f, 0.004f, 0.08f, CZ_SINE));
            cz_tone(s, CZ_T(0.16f, 0.19f, 783.99f, 783.99f, 0.5f, 0.004f, 0.08f, CZ_SINE));
            cz_tone(s, CZ_T(0.16f, 0.19f, 1567.98f, 1567.98f, 0.15f, 0.004f, 0.06f, CZ_TRIANGLE));
            break;
        case CZ_SND_PICKUP_AMMO:
            cz_click(s, 0.0f, 0.7f, 1300.0f);
            cz_click(s, 0.07f, 0.6f, 1100.0f);
            cz_click(s, 0.12f, 0.5f, 1500.0f);
            break;
        case CZ_SND_PICKUP_WEAPON:
            cz_click(s, 0.0f, 0.7f, 700.0f);
            cz_click(s, 0.1f, 0.8f, 520.0f);
            cz_tone(s, CZ_T(0.15f, 0.45f, 392.0f, 392.0f, 0.3f, 0.01f, 0.3f, CZ_TRIANGLE));
            cz_tone(s, CZ_T(0.15f, 0.45f, 493.88f, 493.88f, 0.3f, 0.01f, 0.3f, CZ_TRIANGLE));
            cz_tone(s, CZ_T(0.15f, 0.45f, 587.33f, 587.33f, 0.3f, 0.01f, 0.3f, CZ_TRIANGLE));
            break;
        case CZ_SND_EXIT: {
            static const float notes[6] = { 293.66f, 369.99f, 440.0f, 587.33f, 739.99f, 880.0f };
            for (int i = 0; i < 6; ++i) {
                cz_tone(s, CZ_T(0.16f * (float)i, 1.6f - 0.16f * (float)i, notes[i], notes[i], 0.35f, 0.01f, 0.45f, CZ_SINE));
                cz_tone(s, CZ_T(0.16f * (float)i, 1.6f - 0.16f * (float)i, notes[i] * 2.0f, notes[i] * 2.0f, 0.1f, 0.01f, 0.3f, CZ_TRIANGLE));
            }
            break;
        }
        default: break;
    }
}
