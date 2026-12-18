// Ceniza: synthesized effects, generated music and the mixer (see cz_audio.h)
#include "cz_audio.h"

#define CZ_SINE_SIZE 1024
static float g_sine[CZ_SINE_SIZE];
static int g_sine_ready;

// Seconds of each effect, and how loud it is against the others
static const float k_snd_length[CZ_SND_COUNT] = {
    0.28f, 0.62f, 0.06f, 0.16f,      // pistol, shotgun, empty, switch
    0.70f, 0.30f, 0.45f, 0.40f,      // rondador alert, attack, centinela alert, fire
    0.18f, 0.90f, 0.45f, 0.25f,      // pain, death, fireball hit, ricochet
    0.25f, 1.30f, 0.35f, 0.20f,      // player hurt, player death, health, ammo
    0.60f, 1.60f,                    // weapon, exit
};
static const float k_snd_level[CZ_SND_COUNT] = {
    0.75f, 0.95f, 0.35f, 0.40f,
    0.70f, 0.60f, 0.45f, 0.55f,
    0.55f, 0.75f, 0.70f, 0.30f,
    0.65f, 0.85f, 0.50f, 0.45f,
    0.60f, 0.60f,
};

static void cz_sine_init(void) {
    if (g_sine_ready) return;
    for (int i = 0; i < CZ_SINE_SIZE; ++i) g_sine[i] = cz_sinf(CZ_TWO_PI * (float)i / (float)CZ_SINE_SIZE);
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

typedef struct cz_syn {
    float* f;
    uint32_t n;
    float rate;
    cz_rng rng;
} cz_syn;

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

#define CZ_T(start, dur, f0, f1, amp, attack, tau, type) \
    ((cz_tone_args){ (start), (dur), (f0), (f1), (amp), (attack), (tau), (type), 0.0f, 0.0f, 0.0f, 0.0f })

static void cz_click(cz_syn* s, float at, float amp, float hz) {
    cz_noise_burst(s, at, 0.03f, amp, 0.0f, 0.004f, 0.9f, 0.9f);
    cz_tone(s, CZ_T(at, 0.03f, hz, hz * 0.8f, amp * 0.5f, 0.0f, 0.006f, CZ_SQUARE));
}

static void cz_synth(cz_syn* s, int snd) {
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

// ---- Music ------------------------------------------------------------------------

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

static void cz_music_init(cz_music* mu, uint32_t rate) {
    uint8_t* b = (uint8_t*)mu;
    for (uint32_t i = 0; i < sizeof *mu; ++i) b[i] = 0;
    mu->step_len = (uint32_t)((float)rate * 60.0f / 84.0f / 4.0f);   // a 16th at 84 BPM
    mu->rng.s = 0x51A7E;
    mu->sample = mu->step_len - 1;
    mu->step = (uint32_t)-1;
}

static void cz_music_step(cz_music* mu) {
    ++mu->step;
    const int chord = (int)((mu->step / 32u) % 4u), s16 = (int)(mu->step % 16u);
    if (mu->step % 32u == 0) {
        for (int i = 0; i < 3; ++i) mu->pad_freq[i] = k_pad[chord][i];
        mu->pad_env = 0.0f;
    }
    if (k_bass_steps[s16]) {
        mu->bass_freq = k_bass[chord] * (k_bass_steps[s16] == 2 ? 2.0f : 1.0f);
        mu->bass_env = 1.0f;
    }
    if (s16 == 0 || s16 == 8) { mu->kick_t = 0.0f; mu->kick_phase = 0.0f; }
    if (s16 == 4 || s16 == 12) mu->hat_env = 1.0f;
    // Bells: now and then, a chord note two octaves up
    if ((s16 == 0 || s16 == 6 || s16 == 11) && cz_randf(&mu->rng) < 0.6f) {
        mu->bell_freq = k_pad[chord][cz_rand(&mu->rng) % 3u] * 4.0f;
        mu->bell_env = 1.0f;
    }
}

// One music sample, made at half the rate (the even samples)
static float cz_music_sample(cz_mixer* m) {
    cz_music* mu = &m->music;
    if (++mu->sample >= mu->step_len) {
        mu->sample = 0;
        cz_music_step(mu);
    }
    if (mu->sample & 1u) return mu->hold;
    const float r = (float)m->rate * 0.5f;
    float out = 0.0f;
    // Bass: saw and square, dulled
    mu->bass_phase = cz_wrap01(mu->bass_phase + mu->bass_freq / r);
    const float bass = (2.0f * mu->bass_phase - 1.0f) * 0.6f + (mu->bass_phase < 0.5f ? 0.4f : -0.4f);
    mu->bass_lp += 0.12f * (bass - mu->bass_lp);
    out += mu->bass_lp * mu->bass_env * 0.55f;
    mu->bass_env *= 0.99985f;
    // Pad: three triangles that swell
    if (mu->pad_env < 1.0f) mu->pad_env += 1.0f / (r * 1.5f);
    float pad = 0.0f;
    for (int i = 0; i < 3; ++i) {
        mu->pad_phase[i] = cz_wrap01(mu->pad_phase[i] + mu->pad_freq[i] / r);
        pad += 4.0f * cz_absf(mu->pad_phase[i] - 0.5f) - 1.0f;
    }
    out += pad * mu->pad_env * 0.07f;
    // Bell
    if (mu->bell_env > 0.001f) {
        mu->bell_phase = cz_wrap01(mu->bell_phase + mu->bell_freq / r);
        out += cz_sine(mu->bell_phase) * mu->bell_env * 0.12f;
        mu->bell_env *= 0.99975f;
    }
    // Kick: a falling sine; hat: bright noise
    if (mu->kick_t < 0.15f) {
        const float f = 95.0f - 300.0f * mu->kick_t;
        mu->kick_phase = cz_wrap01(mu->kick_phase + (f > 40.0f ? f : 40.0f) / r);
        out += cz_sine(mu->kick_phase) * (1.0f - mu->kick_t / 0.15f) * 0.5f;
        mu->kick_t += 1.0f / r;
    }
    if (mu->hat_env > 0.01f) {
        const float x = cz_randf(&mu->rng) * 2.0f - 1.0f;
        mu->hat_lp += 0.5f * (x - mu->hat_lp);
        out += (x - mu->hat_lp) * mu->hat_env * 0.08f;
        mu->hat_env *= 0.996f;
    }
    mu->hold = out;
    return out;
}

// ---- The mixer ------------------------------------------------------------------------

int cz_mix_init(cz_mixer* m, uint32_t rate, int16_t* storage, uint32_t storage_samples) {
    static float scratch[2 * 96000];
    cz_sine_init();
    uint8_t* b = (uint8_t*)m;
    for (uint32_t i = 0; i < sizeof *m; ++i) b[i] = 0;
    if (rate < 8000 || rate > 96000 || storage_samples < cz_audio_bank_samples(rate)) return -1;
    m->rate = rate;
    m->music_gain = 0.55f;
    m->sfx_gain = 0.8f;
    m->music_on = 1;
    for (int i = 0; i < CZ_MIX_VOICES; ++i) m->voices[i].snd = -1;
    cz_music_init(&m->music, rate);

    uint32_t at = 0;
    for (int snd = 0; snd < CZ_SND_COUNT; ++snd) {
        const uint32_t n = (uint32_t)(k_snd_length[snd] * (float)rate) + 1;
        cz_syn s = { scratch, n, (float)rate, { 0x1234u + (uint32_t)snd * 7919u } };
        for (uint32_t i = 0; i < n; ++i) scratch[i] = 0.0f;
        cz_synth(&s, snd);
        float peak = 0.0f;
        for (uint32_t i = 0; i < n; ++i) peak = cz_maxf(peak, cz_absf(scratch[i]));
        const float k = peak > 0.0f ? k_snd_level[snd] * 32000.0f / peak : 0.0f;
        // A short fade at the end so nothing clicks when it stops
        const uint32_t fade = rate / 200;
        for (uint32_t i = 0; i < n; ++i) {
            float v = scratch[i] * k;
            if (i + fade > n) v *= (float)(n - i) / (float)fade;
            storage[at + i] = (int16_t)cz_clampf(v, -32767.0f, 32767.0f);
        }
        m->bank[snd].data = storage + at;
        m->bank[snd].frames = n;
        at += n;
    }
    return 0;
}

void cz_mix_play(cz_mixer* m, int snd, float gl, float gr) {
    if (snd < 0 || snd >= CZ_SND_COUNT || !m->bank[snd].data) return;
    int pick = -1;
    uint32_t oldest = 0;
    for (int i = 0; i < CZ_MIX_VOICES; ++i) {
        if (m->voices[i].snd < 0) { pick = i; break; }
        if (m->voices[i].pos >= oldest) { oldest = m->voices[i].pos; pick = i; }
    }
    cz_voice* v = &m->voices[pick];
    v->snd = snd;
    v->pos = 0;
    v->gl = cz_clampf(gl, 0.0f, 1.0f);
    v->gr = cz_clampf(gr, 0.0f, 1.0f);
}

// Gentle saturation instead of hard clipping: x - x^3/3 up to |x| = 1
static inline float cz_soft(float x) {
    x = cz_clampf(x, -1.0f, 1.0f);
    return 1.5f * (x - x * x * x / 3.0f);
}

void cz_mix_render(cz_mixer* m, int16_t* out, uint32_t frames) {
    for (uint32_t f = 0; f < frames; ++f) {
        float l = 0.0f, r = 0.0f;
        for (int i = 0; i < CZ_MIX_VOICES; ++i) {
            cz_voice* v = &m->voices[i];
            if (v->snd < 0) continue;
            const cz_sound* s = &m->bank[v->snd];
            const float x = (float)s->data[v->pos] * (1.0f / 32768.0f);
            l += x * v->gl;
            r += x * v->gr;
            if (++v->pos >= s->frames) v->snd = -1;
        }
        l *= m->sfx_gain;
        r *= m->sfx_gain;
        if (m->music_on) {
            const float mu = cz_music_sample(m) * m->music_gain;
            l += mu;
            r += mu;
        }
        out[2 * f] = (int16_t)(cz_soft(l * 0.66f) * 32000.0f);
        out[2 * f + 1] = (int16_t)(cz_soft(r * 0.66f) * 32000.0f);
    }
}

void cz_spatial(float lx, float lz, float yaw, float sx, float sz, int occluded, float* gl, float* gr) {
    const float dx = sx - lx, dz = sz - lz;
    const float d2 = dx * dx + dz * dz, d = cz_sqrtf(d2);
    float gain = 1.0f / (1.0f + d2 * 0.035f);
    if (occluded) gain *= 0.55f;
    // Right of the listener is (-sin yaw, cos yaw)
    const float pan = d > 0.3f ? (dx * -cz_sinf(yaw) + dz * cz_cosf(yaw)) / d * 0.8f : 0.0f;
    *gl = gain * 1.4142f * cz_sqrtf(0.5f * (1.0f - pan));
    *gr = gain * 1.4142f * cz_sqrtf(0.5f * (1.0f + pan));
}
