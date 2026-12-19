// Ceniza: the mixer (see audio.h)
#include "audio.h"
#include "music.h"
#include "synth.h"

int cz_mix_init(cz_mixer* m, uint32_t rate, int16_t* storage, uint32_t storage_samples) {
    static float scratch[2 * 96000];
    cz_sine_init();
    uint8_t* b = (uint8_t*)m;
    for (uint32_t i = 0; i < sizeof *m; ++i) b[i] = 0;
    if (rate < 8000 || rate > 96000 || storage_samples < cz_audio_bank_samples(rate)) return -1;
    m->rate = rate;
    m->music_gain = CZ_Q15(0.55);
    m->sfx_gain = CZ_Q15(0.8);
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
    v->gl = (int32_t)(cz_clampf(gl, 0.0f, 1.0f) * 32768.0f);
    v->gr = (int32_t)(cz_clampf(gr, 0.0f, 1.0f) * 32768.0f);
}

// Gentle saturation instead of hard clipping: 1.5 (x - x^3/3) up to |x| = 1,
// on 32768 = 1.0
static inline int32_t cz_soft(int32_t x) {
    if (x > 32768) x = 32768;
    if (x < -32768) x = -32768;
    const int32_t x3 = (((x * x) >> 15) * x) >> 15;
    return ((x - x3 / 3) * 3) >> 1;
}

// A mixed channel (32768 = 1.0) to the card: soft-saturated at 0.66 of it,
// then at most 32000 (32000 / 32768 = 1000 / 1024, rounded towards zero)
static inline int16_t cz_out16(int32_t v) {
    if (v > 65536) v = 65536;                  // saturated already
    if (v < -65536) v = -65536;
    const int32_t y = cz_soft((v * CZ_Q15(0.66)) >> 15) * 1000;
    return (int16_t)((y + (y < 0 ? 1023 : 0)) >> 10);
}

void cz_mix_render(cz_mixer* m, int16_t* out, uint32_t frames) {
    for (uint32_t f = 0; f < frames; ++f) {
        int32_t l = 0, r = 0;                  // 32768 = 1.0
        for (int i = 0; i < CZ_MIX_VOICES; ++i) {
            cz_voice* v = &m->voices[i];
            if (v->snd < 0) continue;
            const cz_sound* s = &m->bank[v->snd];
            const int32_t x = s->data[v->pos];
            l += (x * v->gl) >> 15;
            r += (x * v->gr) >> 15;
            if (++v->pos >= s->frames) v->snd = -1;
        }
        l = (int32_t)(((long long)l * m->sfx_gain) >> 15);
        r = (int32_t)(((long long)r * m->sfx_gain) >> 15);
        if (m->music_on) {
            const int32_t mu = (cz_music_sample(m) * m->music_gain) >> 15;
            l += mu;
            r += mu;
        }
        out[2 * f] = cz_out16(l);
        out[2 * f + 1] = cz_out16(r);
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
