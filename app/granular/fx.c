/* SPDX-License-Identifier: GPL-3.0-only */
#include "fx.h"
#include "ge_util.h"
#include <string.h>

static const uint16_t verb_len[FX_VERB_LINES] GE_AUDIO_DATA = { 1031, 1327, 1523, 1871 };
static const uint16_t ap_len[2] GE_AUDIO_DATA = { 142, 379 };
static const float div_beats[FX_DELAY_DIVS] GE_AUDIO_DATA = {
    0.125f, 0.25f, 1.0f / 3.0f, 0.5f, 0.75f, 1.0f
};
const char *const fx_delay_div_name[FX_DELAY_DIVS] = {
    "1/32", "1/16", "1/8T", "1/8", "1/8.", "1/4"
};

#define VERB_SCALE 16384.0f   /* int16 con 6 dB di margine */
#define DELAY_SCALE 16384.0f

void fx_init(struct fx *f, float sample_rate)
{
    memset(f, 0, sizeof *f);
    f->sample_rate = sample_rate;
    f->bpm = 120.0f;
    f->knob[FX_CUTOFF] = 1.0f;
    f->knob[FX_RESO] = 0.2f;
    f->knob[FX_FDRIVE] = 0.0f;
    f->knob[FX_FMIX] = 0.0f;
    f->knob[FX_DRIVE] = 0.3f;
    f->knob[FX_TONE] = 0.5f;
    f->knob[FX_CRUSH] = 0.0f;
    f->knob[FX_CMIX] = 0.0f;
    f->knob[FX_TIME] = 3.0f / 5.0f;   /* 1/8 */
    f->knob[FX_FEEDBACK] = 0.35f;
    f->knob[FX_VERB] = 0.5f;
    f->knob[FX_SMIX] = 0.0f;
    f->cutoff_smooth = 10.0f;
}

/* ---- valori per la UI ---- */
GE_AUDIO_CODE float fx_cutoff_hz(const struct fx *f)
{
    return 20.0f * ge_exp2f(f->knob[FX_CUTOFF] * 10.0f);   /* 20 Hz .. 20 kHz */
}

GE_AUDIO_CODE static float delay_max_seconds(const struct fx *f)
{
    return (float)((FX_DELAY_HALF_FRAMES - 8) / 2) * 2.0f / f->sample_rate;
}

GE_AUDIO_CODE unsigned fx_delay_division(const struct fx *f)
{
    unsigned d = (unsigned)(f->knob[FX_TIME] * (FX_DELAY_DIVS - 1) + 0.5f);
    return d >= FX_DELAY_DIVS ? FX_DELAY_DIVS - 1 : d;
}

GE_AUDIO_CODE float fx_delay_seconds(const struct fx *f)
{
    float max = delay_max_seconds(f), s;
    if (f->time_mode == FX_TIME_FREE) {
        s = 0.02f * ge_exp2f(f->knob[FX_TIME] * 5.0f);       /* 20 ms .. 640 ms */
    } else {
        float bpm = ge_clampf(f->bpm, 20.0f, 300.0f);
        s = div_beats[fx_delay_division(f)] * 60.0f / bpm;
        while (s > max) s *= 0.5f;                            /* a tempi lenti dimezza */
    }
    return s > max ? max : s;
}

/* ---- FILTER: SVF a trapezio (TPT), stabile anche modulato ---- */
GE_AUDIO_CODE static void filter_block(struct fx *f, float *l, float *r, unsigned n)
{
    const float mix = f->knob[FX_FMIX];
    float target = f->knob[FX_CUTOFF] * 10.0f;               /* ottave sopra 20 Hz */
    f->cutoff_smooth += (target - f->cutoff_smooth) * 0.3f;
    float fc = 20.0f * ge_exp2f(f->cutoff_smooth);
    float fmax = f->sample_rate * 0.42f;
    if (fc > fmax) fc = fmax;
    float x = GE_PI * fc / f->sample_rate;                    /* <= 1.32 rad */
    float g = ge_sin_q(x) / ge_sin_q(GE_PI * 0.5f - x);       /* tan(x) */
    float k = 2.0f - 1.88f * f->knob[FX_RESO];                /* 1/Q, Q max ~8 */
    float a1 = 1.0f / (1.0f + g * (g + k)), a2 = g * a1, a3 = g * a2;
    float drive = 1.0f + 7.0f * f->knob[FX_FDRIVE] * f->knob[FX_FDRIVE];
    float makeup = 1.0f / (drive > 1.0f ? 0.6f + 0.4f * drive : 1.0f);
    const unsigned mode = f->filter_mode;

    for (unsigned c = 0; c < 2; ++c) {
        float *buf = c ? r : l;
        float ic1 = f->ic1[c], ic2 = f->ic2[c];
        for (unsigned i = 0; i < n; ++i) {
            float in = buf[i];
            float v0 = drive > 1.01f ? ge_soft_clip(in * drive) * makeup : in;
            float v3 = v0 - ic2;
            float v1 = a1 * ic1 + a2 * v3;
            float v2 = ic2 + a2 * ic1 + a3 * v3;
            ic1 = 2.0f * v1 - ic1;
            ic2 = 2.0f * v2 - ic2;
            float y = mode == FX_LP ? v2 : mode == FX_BP ? v1 * k : v0 - k * v1 - v2;
            buf[i] = in + (y - in) * mix;
        }
        f->ic1[c] = ic1; f->ic2[c] = ic2;
    }
}

/* ---- COLOR: saturazione / wavefolder, tono, riduzione bit e frequenza ---- */
static inline __attribute__((always_inline)) float fold(float x)
{
    float t = (x + 1.0f) * 0.25f;
    t -= (float)(int32_t)(t < 0.0f ? t - 1.0f : t);           /* parte frazionaria */
    float d = t - 0.5f;
    return 1.0f - 4.0f * (d < 0.0f ? -d : d);
}

GE_AUDIO_CODE static void color_block(struct fx *f, float *l, float *r, unsigned n)
{
    const float mix = f->knob[FX_CMIX];
    const float dk = f->knob[FX_DRIVE];
    const float gain = ge_exp2f(dk * 3.6f);                  /* 1 .. 12 */
    const float out_g = 0.85f;
    const float tone = f->knob[FX_TONE] * 2.0f - 1.0f;        /* -1 scuro .. +1 brillante */
    const float lp_k = 1.0f - ge_exp2f(-2.0f * GE_PI * 900.0f / f->sample_rate * 1.4427f);
    const float crush = f->knob[FX_CRUSH];
    const unsigned hold_n = crush > 0.01f ? 1u + (unsigned)(crush * 15.0f) : 1u;
    const float bits = 16.0f - crush * 12.0f;
    const float q = ge_exp2f(bits - 1.0f), iq = 1.0f / q;
    const int fold_mode = f->color_mode == FX_FOLD;

    uint32_t hc = f->hold_count;
    for (unsigned i = 0; i < n; ++i) {
        int take = (hc % hold_n) == 0;
        ++hc;
        for (unsigned c = 0; c < 2; ++c) {
            float *buf = c ? r : l;
            float in = buf[i];
            float y = fold_mode ? fold(in * gain) : ge_soft_clip(in * gain);
            y *= out_g;
            float lp = f->tone_lp[c] += (y - f->tone_lp[c]) * lp_k;
            y = tone < 0.0f ? y + (-tone) * (lp - y) : y + tone * (y - lp);
            if (hold_n > 1 || crush > 0.01f) {
                if (take) {
                    float qv = y * q;
                    f->hold[c] = (float)(int32_t)(qv < 0.0f ? qv - 0.5f : qv + 0.5f) * iq;
                }
                y = f->hold[c];
            }
            buf[i] = in + (y - in) * mix;
        }
    }
    f->hold_count = hc;
}

/* ---- SPACE: delay ping-pong + riverbero ---- */
static inline __attribute__((always_inline)) float delay_read(const struct fx *f, float age_half)
{
    float p = (float)f->dw - age_half;
    while (p < 0.0f) p += (float)FX_DELAY_HALF_FRAMES;
    uint32_t i0 = (uint32_t)p;
    float fr = p - (float)i0;
    if (i0 >= FX_DELAY_HALF_FRAMES) i0 -= FX_DELAY_HALF_FRAMES;
    uint32_t i1 = i0 + 1; if (i1 >= FX_DELAY_HALF_FRAMES) i1 = 0;
    float a = (float)f->delay[i0], b = (float)f->delay[i1];
    return (a + (b - a) * fr) * (1.0f / DELAY_SCALE);
}

static inline __attribute__((always_inline)) int16_t to_i16(float v, float scale)
{
    v *= scale;
    return (int16_t)(v > 32767.0f ? 32767.0f : (v < -32768.0f ? -32768.0f : v));
}

GE_AUDIO_CODE static void space_block(struct fx *f, float *l, float *r, unsigned n)
{
    const float mix = f->knob[FX_SMIX];
    const float sr = f->sample_rate;
    const float fb = f->knob[FX_FEEDBACK] * 0.95f;
    const float send = f->knob[FX_VERB];
    const float target = fx_delay_seconds(f) * sr * 0.5f;    /* in campioni a metà frequenza */
    if (f->dtime_smooth <= 0.0f) f->dtime_smooth = target;
    const float tk = 1.0f - ge_exp2f(-1.0f / (0.08f * sr));  /* ~80 ms: glissato "a nastro" */

    /* decadimento riverbero: RT60 0.4 .. 6 s */
    const float rt = 0.4f + 5.6f * send * send;
    const float g = ge_exp2f(-3.0f * 3.3219f * 1438.0f / (rt * sr));
    const float damp = 0.35f;
    const float dry_g = 1.0f - 0.35f * mix;

    for (unsigned i = 0; i < n; ++i) {
        float in_l = l[i], in_r = r[i];
        float mono = (in_l + in_r) * 0.5f;

        /* delay: una linea, prese a T (sinistra) e 2T (destra) */
        f->dtime_smooth += (target - f->dtime_smooth) * tk;
        float t1 = f->dtime_smooth;
        /* a metà frequenza il tempo avanza di mezzo campione per frame */
        float half = f->dphase ? 0.5f : 0.0f;
        float tap_a = delay_read(f, t1 - half);
        float tap_b = delay_read(f, 2.0f * t1 - half);
        f->dlp[0] += (tap_b - f->dlp[0]) * 0.45f;            /* ripetizioni più scure */
        float w = mono + ge_soft_clip(f->dlp[0] * fb);
        f->dpair += w;
        if (f->dphase) {
            f->delay[f->dw] = to_i16(f->dpair * 0.5f, DELAY_SCALE);
            if (++f->dw >= FX_DELAY_HALF_FRAMES) f->dw = 0;
            f->dpair = 0.0f;
        }
        f->dphase ^= 1u;

        /* riverbero: 2 allpass di diffusione + FDN 4 linee (Householder) */
        float v = (mono * 0.7f + (tap_a + tap_b) * 0.25f) * send;
        for (unsigned a = 0; a < 2; ++a) {
            int16_t *apb = f->ap + (a ? ap_len[0] : 0);
            uint16_t p = f->appos[a];
            float del = (float)apb[p] * (1.0f / VERB_SCALE);
            float u = v + 0.6f * del;
            apb[p] = to_i16(u, VERB_SCALE);
            v = del - 0.6f * u;
            if (++p >= ap_len[a]) p = 0;
            f->appos[a] = (uint16_t)p;
        }
        float o[FX_VERB_LINES], s = 0.0f;
        unsigned base = 0;
        for (unsigned k = 0; k < FX_VERB_LINES; ++k) {
            o[k] = (float)f->verb[base + f->vpos[k]] * (1.0f / VERB_SCALE);
            s += o[k];
            base += verb_len[k];
        }
        s *= 0.5f;
        base = 0;
        for (unsigned k = 0; k < FX_VERB_LINES; ++k) {
            float fbk = o[k] - s;
            f->vdamp[k] += (fbk - f->vdamp[k]) * (1.0f - damp);
            f->verb[base + f->vpos[k]] = to_i16(v + g * f->vdamp[k], VERB_SCALE);
            if (++f->vpos[k] >= verb_len[k]) f->vpos[k] = 0;
            base += verb_len[k];
        }
        float vl = (o[0] + o[2]) * 0.35f, vr = (o[1] + o[3]) * 0.35f;

        l[i] = in_l * dry_g + mix * (tap_a * 0.8f + vl);
        r[i] = in_r * dry_g + mix * (tap_b * 0.8f + vr);
    }
}

GE_AUDIO_CODE void fx_process(struct fx *f, float *l, float *r, unsigned n)
{
    if (f->knob[FX_FMIX] > 0.001f) filter_block(f, l, r, n);
    if (f->knob[FX_CMIX] > 0.001f) color_block(f, l, r, n);
    if (f->knob[FX_SMIX] > 0.001f) space_block(f, l, r, n);
}
