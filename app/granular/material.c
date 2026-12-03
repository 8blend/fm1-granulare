/* SPDX-License-Identifier: GPL-3.0-only */
#include "material.h"
#include "ge_util.h"
#include <string.h>

enum { ST_OFF, ST_ATTACK, ST_DECAY, ST_SUSTAIN, ST_RELEASE };
#define END_FADE_FRAMES 64.0f  /* dissolvenza anti-click a fine sample */

/* sin(2*pi*p) per qualsiasi fase p (giri), dalla sinusoide sul quarto di giro */
static inline __attribute__((always_inline)) float sin_turn01(float p)
{
    p -= (float)(int)p; if (p < 0.0f) p += 1.0f;
    int neg = p >= 0.5f; if (neg) p -= 0.5f;
    float x = (p < 0.25f ? p : 0.5f - p) * (2.0f * GE_PI);
    float v = ge_sin_q(x);
    return neg ? -v : v;
}

void material_init(struct material *m, float sample_rate)
{
    memset(m, 0, sizeof *m);
    m->sample_rate = sample_rate;
    m->source = MATERIAL_SAW;
    m->loop_mode = MATERIAL_ONESHOT;
    m->knob[MAT_PITCH] = 0.5f;
    m->knob[MAT_START] = 0.0f;
    m->knob[MAT_LENGTH] = 1.0f;
    m->knob[MAT_LEVEL] = 0.8f;
    m->knob[MAT_LOOP] = 0.0f;
    m->env_knob[ENV_ATTACK] = 0.05f;
    m->env_knob[ENV_DECAY] = 0.4f;
    m->env_knob[ENV_SUSTAIN] = 0.8f;
    m->env_knob[ENV_RELEASE] = 0.3f;
    m->wave = WAVE_SAW;
    m->noise = 0x2545F491u;
    /* 8 tabelle additive, dal morbido al metallico: la morfologia passa da
     * un'armonica sola a spettri via via più ricchi e "digitali". */
    for (unsigned t = 0; t < WT_TABLES; ++t) {
        float tmp[WT_SIZE], peak = 0.0f;
        for (unsigned i = 0; i < WT_SIZE; ++i) {
            float ph = (float)i / (float)WT_SIZE, v = 0.0f;
            for (unsigned h = 1; h <= 24; ++h) {
                float a;
                switch (t) {
                case 0: a = h == 1 ? 1.0f : 0.0f; break;                          /* sinusoide */
                case 1: a = h <= 3 ? 1.0f / (float)(h * h) : 0.0f; break;       /* flauto */
                case 2: a = (h & 1) ? 1.0f / (float)h : 0.0f; break;            /* clarinetto (dispari) */
                case 3: a = (h == 1 || h == 2 || h == 4 || h == 8 || h == 16) ? 0.8f : 0.0f; break; /* organo */
                case 4: a = 1.0f / (float)h; break;                              /* ottone (tutte) */
                case 5: a = (h >= 3 && h <= 7) ? 0.6f : (h == 1 ? 0.5f : 0.0f); break; /* formante "voce" */
                case 6: a = (h % 5 == 1 || h % 7 == 2) ? 0.7f / (float)(1 + (h >> 2)) : 0.0f; break; /* campana */
                default: a = (h * 7u) % 11u < 4u ? 0.9f : 0.0f; break;           /* digitale */
                }
                if (a != 0.0f) v += a * sin_turn01(ph * (float)h);
            }
            tmp[i] = v;
            if (v > peak) peak = v; else if (-v > peak) peak = -v;
        }
        float k = peak > 0.0f ? 30000.0f / peak : 0.0f;
        for (unsigned i = 0; i < WT_SIZE; ++i) m->wt[t][i] = (int16_t)(tmp[i] * k);
    }
}

GE_AUDIO_CODE void material_set_sample(struct material *m, const struct material_sample *s)
{
    material_all_off(m);
    m->sample = *s;
}

GE_AUDIO_CODE static float note_ratio(const struct material *m, uint8_t note)
{
    float st = (float)note - (float)m->sample.root +
               (float)ge_scale_quantize((m->knob[MAT_PITCH] * 2.0f - 1.0f) * 24.0f,
                                        GE_SCALE_CHROMATIC);
    return ge_semitones_to_ratio(st);
}

/* Tempo di un segmento d'inviluppo: 1 ms .. ~8 s, esponenziale. */
GE_AUDIO_CODE static float env_seconds(float k) { return 0.001f * ge_exp2f(k * 13.0f); }

GE_AUDIO_CODE void material_note_on(struct material *m, uint8_t note, uint8_t velocity)
{
    struct material_voice *v = NULL;
    /* 1) voce libera, 2) stessa nota, 3) la più vecchia */
    for (unsigned i = 0; i < MATERIAL_VOICES && !v; ++i)
        if (!m->voice[i].active) v = &m->voice[i];
    for (unsigned i = 0; i < MATERIAL_VOICES && !v; ++i)
        if (m->voice[i].note == note) v = &m->voice[i];
    if (!v) {
        v = &m->voice[0];
        for (unsigned i = 1; i < MATERIAL_VOICES; ++i)
            if (m->voice[i].age < v->age) v = &m->voice[i];
    }
    float keep_env = v->active ? v->env : 0.0f; /* niente click sul furto */

    v->note = note;
    v->vel = (float)velocity * (1.0f / 127.0f);
    v->dir = 1;
    v->env = keep_env;
    v->stage = ST_ATTACK;
    v->age = ++m->clock;
    if (m->source == MATERIAL_SAMPLE && m->sample.data && m->sample.frames > 1) {
        float frames = (float)m->sample.frames;
        v->pos = m->knob[MAT_START] * (frames - 2.0f);
        v->inc = note_ratio(m, note) * (m->sample.rate / m->sample_rate);
    } else {
        v->pos = 0.0f;
        float hz = 440.0f * ge_semitones_to_ratio((float)note - 69.0f +
                   (float)ge_scale_quantize((m->knob[MAT_PITCH] * 2.0f - 1.0f) * 24.0f,
                                            GE_SCALE_CHROMATIC));
        v->inc = hz / m->sample_rate;
    }
    v->active = 1;
}

GE_AUDIO_CODE void material_note_off(struct material *m, uint8_t note)
{
    for (unsigned i = 0; i < MATERIAL_VOICES; ++i) {
        struct material_voice *v = &m->voice[i];
        if (v->active && v->note == note && v->stage != ST_RELEASE)
            v->stage = ST_RELEASE;
    }
}

GE_AUDIO_CODE void material_all_off(struct material *m)
{
    for (unsigned i = 0; i < MATERIAL_VOICES; ++i) m->voice[i].active = 0;
}

/* polyBLEP: correzione delle discontinuità del dente di sega */
static inline __attribute__((always_inline)) float poly_blep(float t, float dt)
{
    if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
    if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
    return 0.0f;
}

GE_AUDIO_CODE void material_process(struct material *m, float *out, unsigned n)
{
    for (unsigned i = 0; i < n; ++i) out[i] = 0.0f;

    const float sr = m->sample_rate;
    /* coefficienti per campione */
    const float att_inc = 1.0f / (env_seconds(m->env_knob[ENV_ATTACK]) * sr);
    const float dec_k = 1.0f - ge_exp2f(-1.0f / (env_seconds(m->env_knob[ENV_DECAY]) * sr * 0.2f));
    const float rel_k = 1.0f - ge_exp2f(-1.0f / (env_seconds(m->env_knob[ENV_RELEASE]) * sr * 0.2f));
    const float sustain = m->env_knob[ENV_SUSTAIN];
    const float level = m->knob[MAT_LEVEL];

    const int is_sample = m->source == MATERIAL_SAMPLE && m->sample.data && m->sample.frames > 1;
    /* oscillatore: forma, larghezza d'impulso (START) e posizione nella wavetable (START) */
    const unsigned wave = m->wave < WAVE_COUNT ? m->wave : WAVE_SAW;
    const float pw = 0.05f + 0.9f * ge_clampf(1.0f - m->knob[MAT_START] * 0.9f, 0.0f, 1.0f) * 0.5f;
    const float wtp = ge_clampf(m->knob[MAT_START], 0.0f, 1.0f) * (float)(WT_TABLES - 1);
    const unsigned wt0 = (unsigned)wtp < WT_TABLES - 1u ? (unsigned)wtp : WT_TABLES - 1u;
    const unsigned wt1 = wt0 + 1u < WT_TABLES ? wt0 + 1u : wt0;
    const float wtf = wtp - (float)wt0;
    float start = 0, end = 0, loop_start = 0;
    if (is_sample) {
        float frames = (float)m->sample.frames - 2.0f;
        start = m->knob[MAT_START] * frames;
        end = start + m->knob[MAT_LENGTH] * (frames - start);
        if (end < start + 64.0f) end = start + 64.0f;
        if (end > frames) end = frames;
        loop_start = start + m->knob[MAT_LOOP] * (end - start);
        if (loop_start > end - 32.0f) loop_start = end - 32.0f;
    }

    for (unsigned k = 0; k < MATERIAL_VOICES; ++k) {
        struct material_voice *v = &m->voice[k];
        if (!v->active) continue;
        float pos = v->pos, inc = v->inc, env = v->env;
        int dir = v->dir;
        const float g = v->vel * level;

        for (unsigned i = 0; i < n; ++i) {
            /* inviluppo ADSR */
            switch (v->stage) {
            case ST_ATTACK:
                env += att_inc;
                if (env >= 1.0f) { env = 1.0f; v->stage = ST_DECAY; }
                break;
            case ST_DECAY:
                env += (sustain - env) * dec_k;
                if (env - sustain < 0.0005f) v->stage = ST_SUSTAIN;
                break;
            case ST_SUSTAIN:
                env = sustain;
                break;
            case ST_RELEASE:
                env -= env * rel_k;
                if (env < 0.0001f) { v->active = 0; }
                break;
            }
            if (!v->active) break;

            float s;
            if (is_sample) {
                uint32_t i0 = (uint32_t)pos;
                float frac = pos - (float)i0;
                float a = (float)m->sample.data[i0], b = (float)m->sample.data[i0 + 1];
                s = (a + (b - a) * frac) * (1.0f / 32768.0f);
                pos += inc * (float)dir;
                if (m->loop_mode == MATERIAL_ONESHOT) {
                    float left = end - pos;
                    if (left < END_FADE_FRAMES * inc) s *= left / (END_FADE_FRAMES * inc);
                    if (pos >= end) { v->active = 0; break; }
                } else if (m->loop_mode == MATERIAL_LOOP) {
                    if (pos >= end) pos = loop_start + (pos - end);
                } else { /* ping-pong */
                    if (pos >= end) { pos = end - (pos - end); dir = -1; }
                    else if (pos < loop_start && dir < 0) { pos = loop_start + (loop_start - pos); dir = 1; }
                }
                if (pos < 0.0f) pos = 0.0f;
            } else {
                switch (wave) {
                case WAVE_PULSE: {
                    float q = pos + pw; if (q >= 1.0f) q -= 1.0f;
                    s = (pos < pw ? 1.0f : -1.0f) + poly_blep(pos, inc) - poly_blep(q, inc);
                    s *= 0.45f;
                    break;
                }
                case WAVE_TRI:
                    s = pos < 0.5f ? 4.0f * pos - 1.0f : 3.0f - 4.0f * pos;
                    s *= 0.6f;
                    break;
                case WAVE_SINE:
                    s = 0.6f * sin_turn01(pos);
                    break;
                case WAVE_NOISE:
                    m->noise = m->noise * 1664525u + 1013904223u;
                    s = 0.4f * ((float)(int32_t)m->noise * (1.0f / 2147483648.0f));
                    break;
                case WAVE_TABLE: {
                    float fp = pos * (float)WT_SIZE;
                    unsigned i0 = (unsigned)fp & (WT_SIZE - 1u), i1 = (i0 + 1u) & (WT_SIZE - 1u);
                    float fr = fp - (float)(unsigned)fp;
                    float a = (float)m->wt[wt0][i0] + ((float)m->wt[wt0][i1] - (float)m->wt[wt0][i0]) * fr;
                    float b = (float)m->wt[wt1][i0] + ((float)m->wt[wt1][i1] - (float)m->wt[wt1][i0]) * fr;
                    s = (a + (b - a) * wtf) * (0.6f / 32768.0f);
                    break;
                }
                default:
                    s = 2.0f * pos - 1.0f - poly_blep(pos, inc);
                    s *= 0.5f;
                    break;
                }
                pos += inc;
                if (pos >= 1.0f) pos -= 1.0f;
            }
            out[i] += s * env * g;
        }
        v->pos = pos; v->env = env; v->dir = (int8_t)dir;
    }
}
