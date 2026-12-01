/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod.h"
#include "ge_util.h"
#include <string.h>

/* durata di un ciclo in beat, dal più lento */
static const float div_beats[MOD_DIVS] GE_AUDIO_DATA = {
    32.0f, 16.0f, 8.0f, 4.0f, 2.0f, 1.0f, 0.5f, 0.25f, 0.125f
};
const char *const mod_division_name[MOD_DIVS] = {
    "8 bar", "4 bar", "2 bar", "1 bar", "1/2", "1/4", "1/8", "1/16", "1/32"
};
const char *const mod_shape_name[MOD_SHAPE_COUNT] = {
    "SINE", "TRIANGLE", "SAW UP", "SAW DOWN", "SQUARE", "S&H", "SMOOTH RND"
};
const char *const mod_dest_name[DEST_COUNT] = {
    "---",
    "PITCH", "RATE", "SIZE", "CONTOUR", "SCAN", "SPRAY", "PATTERN", "WET",
    "M.PITCH", "M.START", "M.LENGTH", "M.LEVEL", "M.LOOP",
    "CUTOFF", "RESO", "F.DRIVE", "F.MIX",
    "DRIVE", "TONE", "CRUSH", "C.MIX",
    "TIME", "FEEDBACK", "VERB", "S.MIX"
};

void mod_init(struct mod_bank *b, float sample_rate, uint32_t seed)
{
    memset(b, 0, sizeof *b);
    b->sample_rate = sample_rate;
    b->rng = seed ? seed * 2654435761u + 1u : 12345u;
    for (unsigned i = 0; i < MOD_COUNT; ++i) {
        struct mod *m = &b->m[i];
        m->knob[MOD_P_SHAPE] = 0.0f;
        m->knob[MOD_P_RATE] = 0.375f;     /* 1 bar */
        m->knob[MOD_P_DEPTH] = 0.5f;      /* centro = nessuna modulazione */
        m->knob[MOD_P_DEST] = 0.0f;       /* nessuna destinazione */
        m->phase = 0.25f * (float)i;      /* fasi sfalsate */
        m->rnd_a = ge_rand_bi(&b->rng);
        m->rnd_b = ge_rand_bi(&b->rng);
    }
}

GE_AUDIO_CODE unsigned mod_shape(const struct mod *m)
{
    unsigned s = (unsigned)(m->knob[MOD_P_SHAPE] * (MOD_SHAPE_COUNT - 1) + 0.5f);
    return s >= MOD_SHAPE_COUNT ? MOD_SHAPE_COUNT - 1 : s;
}

GE_AUDIO_CODE unsigned mod_dest(const struct mod *m)
{
    unsigned d = (unsigned)(m->knob[MOD_P_DEST] * (DEST_COUNT - 1) + 0.5f);
    return d >= DEST_COUNT ? DEST_COUNT - 1 : d;
}

GE_AUDIO_CODE unsigned mod_division(const struct mod *m)
{
    unsigned d = (unsigned)(m->knob[MOD_P_RATE] * (MOD_DIVS - 1) + 0.5f);
    return d >= MOD_DIVS ? MOD_DIVS - 1 : d;
}

GE_AUDIO_CODE float mod_rate_hz(const struct mod *m, float bpm)
{
    if (m->rate_mode == MOD_FREE)
        return 0.02f * ge_exp2f(m->knob[MOD_P_RATE] * 10.0f);   /* 0.02 .. 20 Hz */
    bpm = ge_clampf(bpm, 20.0f, 300.0f);
    return bpm / (60.0f * div_beats[mod_division(m)]);
}

GE_AUDIO_CODE float mod_depth(const struct mod *m)
{
    float d = m->knob[MOD_P_DEPTH] * 2.0f - 1.0f;
    if (d > -0.02f && d < 0.02f) d = 0.0f;                    /* zona morta al centro */
    return d;
}

/* sin(2*pi*p) per p in [0,1) usando la sinusoide a quarto d'onda */
static inline __attribute__((always_inline)) float sin_turn(float p)
{
    float q = p * 4.0f;
    if (q < 1.0f) return ge_sin_q(q * GE_PI * 0.5f);
    if (q < 2.0f) return ge_sin_q((2.0f - q) * GE_PI * 0.5f);
    if (q < 3.0f) return -ge_sin_q((q - 2.0f) * GE_PI * 0.5f);
    return -ge_sin_q((4.0f - q) * GE_PI * 0.5f);
}

GE_AUDIO_CODE void mod_note_on(struct mod_bank *b)
{
    for (unsigned i = 0; i < MOD_COUNT; ++i) {
        struct mod *m = &b->m[i];
        if (!m->retrig) continue;
        m->phase = 0.0f;
        m->rnd_a = m->rnd_b;
        m->rnd_b = ge_rand_bi(&b->rng);
    }
}

GE_AUDIO_CODE void mod_process(struct mod_bank *b, float bpm, float beat, unsigned n, float *offset)
{
    for (unsigned d = 0; d < DEST_COUNT; ++d) offset[d] = 0.0f;
    const float dt = (float)n / b->sample_rate;
    for (unsigned i = 0; i < MOD_COUNT; ++i) {
        struct mod *m = &b->m[i];
        float p;
        int wrapped;
        if (beat >= 0.0f && m->rate_mode == MOD_SYNC && !m->retrig) {
            float div = div_beats[mod_division(m)];
            p = ge_fmodf(beat, div) / div;          /* agganciato alla battuta */
            wrapped = p < m->phase;
        } else {
            p = m->phase + mod_rate_hz(m, bpm) * dt;
            wrapped = p >= 1.0f;
            while (p >= 1.0f) p -= 1.0f;
        }
        m->phase = p;
        if (wrapped) { m->rnd_a = m->rnd_b; m->rnd_b = ge_rand_bi(&b->rng); }

        float v;
        switch (mod_shape(m)) {
        case MOD_TRIANGLE:  v = p < 0.5f ? 4.0f * p - 1.0f : 3.0f - 4.0f * p; break;
        case MOD_SAW_UP:    v = 2.0f * p - 1.0f; break;
        case MOD_SAW_DOWN:  v = 1.0f - 2.0f * p; break;
        case MOD_SQUARE:    v = p < 0.5f ? 1.0f : -1.0f; break;
        case MOD_SAMPLE_HOLD: v = m->rnd_b; break;
        case MOD_SMOOTH_RANDOM: {
            float s = p * p * (3.0f - 2.0f * p);              /* smoothstep */
            v = m->rnd_a + (m->rnd_b - m->rnd_a) * s;
            break;
        }
        case MOD_SINE: default: v = sin_turn(p); break;
        }
        m->value = v;
        unsigned dest = mod_dest(m);
        if (dest != DEST_NONE) offset[dest] += v * mod_depth(m) * 0.5f;
    }
}
