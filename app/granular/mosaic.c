/* SPDX-License-Identifier: GPL-3.0-only */
#include "mosaic.h"
#include "ge_util.h"
#include <string.h>

#define ENV_TABLE_SIZE 256
static float env_table[ENV_TABLE_SIZE + 1]; /* sin^2(pi*x), x in [0,1] */

const float mosaic_division_beats[MOSAIC_DIV_COUNT] GE_AUDIO_DATA = {
    16.0f, 8.0f, 4.0f, 2.0f, 1.0f, 0.5f, 0.25f, 0.125f, 0.0625f
};
const char *const mosaic_division_name[MOSAIC_DIV_COUNT] = {
    "4/1", "2/1", "1/1", "1/2", "1/4", "1/8", "1/16", "1/32", "1/64"
};

/* sin(x) per x in [0, pi/2], errore < 2e-4 */
static inline __attribute__((always_inline)) float sin_q(float x)
{
    float x2 = x * x;
    return x * (1.0f - x2 * (1.0f / 6.0f - x2 * (1.0f / 120.0f - x2 * (1.0f / 5040.0f))));
}

static void build_env_table(void)
{
    for (unsigned i = 0; i <= ENV_TABLE_SIZE; ++i) {
        float x = (float)i / ENV_TABLE_SIZE;           /* 0..1 */
        float a = x <= 0.5f ? x : 1.0f - x;             /* simmetria */
        float s = sin_q(a * GE_PI);                     /* a*pi <= pi/2 */
        env_table[i] = s * s;
    }
}

/* Guadagni equal-power per pan in [-1,1]. */
static inline __attribute__((always_inline)) void pan_gains(float pan, float *l, float *r)
{
    float a = (ge_clampf(pan, -1.0f, 1.0f) + 1.0f) * (GE_PI * 0.25f); /* 0..pi/2 */
    *r = sin_q(a);
    *l = sin_q(GE_PI * 0.5f - a);
}

#if MOSAIC_ULAW
int16_t mosaic_ulaw_dec[256];   /* in RAM (bss), riempita in mosaic_init */
#endif

void mosaic_init(struct mosaic *m, mosaic_sample_t *buf, uint32_t len,
                 float sample_rate, uint32_t seed)
{
    static int table_ready;
    if (!table_ready) { build_env_table(); table_ready = 1; }

    memset(m, 0, sizeof *m);
    m->buf = buf;
#if MOSAIC_ULAW
    for (unsigned u = 0; u < 256; ++u) {               /* decodifica G.711 mu-law */
        int x = ~(int)u & 0xff, sign = x & 0x80, e = (x >> 4) & 7, mant = x & 0x0f;
        int v = (((mant << 3) + 0x84) << e) - 0x84;
        mosaic_ulaw_dec[u] = (int16_t)(sign ? -v : v);
    }
#endif
    m->len = len;
    m->capacity = len;
    m->sample_rate = sample_rate;
    memset(buf, 0, len * sizeof *buf);

    m->knob[MOSAIC_PITCH]   = 0.5f;  /* 0 semitoni */
    m->knob[MOSAIC_RATE]    = 0.75f; /* 1/16 */
    m->knob[MOSAIC_SIZE]    = 0.5f;  /* 1/4 di beat */
    m->knob[MOSAIC_CONTOUR] = 0.5f;  /* sinusoidale */
    m->knob[MOSAIC_SCAN]    = 0.75f; /* STRETCH x1: segue la scrittura */
    m->knob[MOSAIC_SPRAY]   = 0.0f;
    m->knob[MOSAIC_PATTERN] = 0.0f;
    m->knob[MOSAIC_WET]     = 1.0f;
    m->rate_mode  = MOSAIC_RATE_SYNC;
    m->scan_mode  = MOSAIC_SCAN_STRETCH;
    m->spray_mode = MOSAIC_SPRAY_RANDOM;
    m->wet_mode   = MOSAIC_WET_MIX;
    m->scale      = GE_SCALE_CHROMATIC;
    m->bpm        = 120.0f;

    m->rng = seed ? seed : 0x9E3779B9u;
    for (unsigned i = 0; i < MOSAIC_PATTERN_STEPS; ++i)
        m->pattern[i] = (int8_t)((int)(ge_rand_u32(&m->rng) % 25u) - 12);
    m->stretch_age = sample_rate * 0.1f;
    m->smooth_gain = 1.0f;
    m->sync_beat = -1.0f;
}

/* ---- mappature knob -> valori ---- */

GE_AUDIO_CODE float mosaic_pitch_semitones(const struct mosaic *m)
{
    return (m->knob[MOSAIC_PITCH] * 2.0f - 1.0f) * 24.0f;
}

GE_AUDIO_CODE unsigned mosaic_rate_division(const struct mosaic *m)
{
    unsigned d = (unsigned)(m->knob[MOSAIC_RATE] * (MOSAIC_DIV_COUNT - 1) + 0.5f);
    return d >= MOSAIC_DIV_COUNT ? MOSAIC_DIV_COUNT - 1 : d;
}

GE_AUDIO_CODE float mosaic_rate_free_hz(const struct mosaic *m)
{
    return 0.5f * ge_exp2f(m->knob[MOSAIC_RATE] * 9.0f); /* 0.5 .. 256 Hz */
}

GE_AUDIO_CODE float mosaic_size_beats(const struct mosaic *m)
{
    return ge_exp2f(-6.0f + m->knob[MOSAIC_SIZE] * 8.0f); /* 1/64 .. 4 beat */
}

unsigned mosaic_active_grains(const struct mosaic *m)
{
    unsigned c = 0;
    for (unsigned i = 0; i < MOSAIC_MAX_GRAINS; ++i) c += m->grain[i].active;
    return c;
}

static inline __attribute__((always_inline)) float wrap_pos(float p, float len)
{
    while (p >= len) p -= len;
    while (p < 0.0f) p += len;
    return p;
}

/* Calcola l'età (frame dietro la testina di scrittura) da cui parte il grano. */
GE_AUDIO_CODE static float spawn_age(struct mosaic *m, float age_stretch, float frames_per_beat)
{
    float len = m->filled > 512u ? (float)m->filled : 512.0f; /* parte registrata */
    float k = m->knob[MOSAIC_SCAN];
    switch (m->scan_mode) {
    case MOSAIC_SCAN_POSITION:
        return (1.0f - k) * (len - 1.0f);          /* 1 = materiale più recente */
    case MOSAIC_SCAN_DELAY_SYNC: {
        unsigned d = (unsigned)(k * (MOSAIC_DIV_COUNT - 1) + 0.5f);
        if (d >= MOSAIC_DIV_COUNT) d = MOSAIC_DIV_COUNT - 1;
        return mosaic_division_beats[d] * frames_per_beat;
    }
    case MOSAIC_SCAN_DELAY_FREE:
        return k * (len - 1.0f);
    case MOSAIC_SCAN_STRETCH:
    default:
        return age_stretch;
    }
}

GE_AUDIO_CODE static struct mosaic_grain *spawn_grain(struct mosaic *m, float write_pos, float age,
                                        float grain_frames, float pitch_st, float gain)
{
    struct mosaic_grain *g = NULL;
    for (unsigned i = 0; i < MOSAIC_MAX_GRAINS; ++i)
        if (!m->grain[i].active) { g = &m->grain[i]; break; }
    if (!g) { ++m->grains_dropped; return NULL; }

    const float len = (float)m->len;
    /* lunghezza utile: solo la parte di buffer che contiene audio registrato */
    const float valid = m->filled > 512u ? (float)m->filled : 512.0f;
    const float spray = m->knob[MOSAIC_SPRAY];
    float pan = 0.0f;

    /* SPRAY: offset sulla posizione e spread stereo */
    float span = ge_clampf(m->sample_rate * 0.5f, 0.0f, valid * 0.5f);
    switch (m->spray_mode) {
    case MOSAIC_SPRAY_RANDOM:
        age += ge_rand_bi(&m->rng) * spray * span;
        pan = ge_rand_bi(&m->rng) * spray;
        break;
    case MOSAIC_SPRAY_RANDOM_MONO:
        age += ge_rand_bi(&m->rng) * spray * span;
        break;
    case MOSAIC_SPRAY_WARP:
        age += m->warp_value * spray * span;
        pan = m->warp_pan * spray;
        break;
    case MOSAIC_SPRAY_WARP_MONO:
        age += m->warp_value * spray * span;
        break;
    }

    /* PATTERN: trasposizione pseudo-casuale fissa per passo */
    float pat = m->knob[MOSAIC_PATTERN];
    if (pat > 0.005f) {
        pitch_st += (float)m->pattern[m->pattern_step] * pat;
        m->pattern_step = (uint8_t)((m->pattern_step + 1) % MOSAIC_PATTERN_STEPS);
    }
    int st = ge_scale_quantize(pitch_st, m->scale);
    float inc = ge_semitones_to_ratio((float)st);

    /* Sicurezza: il grano non deve superare la testina (inc > 1) né leggere
     * dati che verranno sovrascritti (inc < 1) mentre il buffer è aperto. */
    if (grain_frames > valid * 0.45f) grain_frames = valid * 0.45f;
    if (!m->locked) {
        float guard = 2.0f + (float)256;           /* 2 blocchi di margine */
        float min_age = guard + (inc > 1.0f ? grain_frames * (inc - 1.0f) : 0.0f);
        float max_age = valid - guard - (inc < 1.0f ? grain_frames * (1.0f - inc) : 0.0f);
        if (max_age < min_age) { /* grano troppo lungo per questo pitch */
            grain_frames *= 0.5f;
            min_age = guard + (inc > 1.0f ? grain_frames * (inc - 1.0f) : 0.0f);
            max_age = valid - guard - (inc < 1.0f ? grain_frames * (1.0f - inc) : 0.0f);
            if (max_age < min_age) { ++m->grains_dropped; return NULL; }
        }
        /* riporta l'età nell'intervallo valido (piegatura, non clip) */
        float range = max_age - min_age;
        float a = age - min_age;
        while (a < 0.0f) a += range;
        while (a > range) a -= range;
        age = min_age + a;
    } else {
        age = wrap_pos(age, valid);
    }

    g->pos = wrap_pos(write_pos - age, len);
    g->inc = inc;
    g->phase = 0.0f;
    g->phase_inc = 1.0f / (grain_frames < 16.0f ? 16.0f : grain_frames);
    float c = m->knob[MOSAIC_CONTOUR] * 2.0f - 1.0f;
    g->peak = 0.5f + 0.48f * c;
    float l, r;
    pan_gains(pan, &l, &r);
    g->gain_l = l * gain;
    g->gain_r = r * gain;
    g->active = 1;
    ++m->grains_spawned;
    return g;
}

/* Rende un grano dal frame `from` del blocco; lo disattiva quando finisce. */
GE_AUDIO_CODE static inline void render_grain(struct mosaic *m, struct mosaic_grain *g,
                                float *out_l, float *out_r,
                                unsigned from, unsigned n)
{
    const uint32_t len = m->len;
    const float flen = (float)len;
    float pos = g->pos, inc = g->inc, phase = g->phase, pinc = g->phase_inc;
    const float peak = g->peak;
    const float a_up = 0.5f / peak, a_dn = 0.5f / (1.0f - peak);
    const float gl = g->gain_l * (1.0f / 32768.0f);
    const float gr = g->gain_r * (1.0f / 32768.0f);

    for (unsigned j = from; j < n; ++j) {
        uint32_t i0 = (uint32_t)pos;
        float frac = pos - (float)i0;
        uint32_t i1 = i0 + 1; if (i1 >= len) i1 = 0;
        float s0 = (float)mosaic_get(m, i0);
        float s = s0 + ((float)mosaic_get(m, i1) - s0) * frac;

        float x = phase < peak ? phase * a_up : 0.5f + (phase - peak) * a_dn;
        float fi = x * ENV_TABLE_SIZE;
        uint32_t e0 = (uint32_t)fi;
        if (e0 >= ENV_TABLE_SIZE) e0 = ENV_TABLE_SIZE - 1;
        float ef = fi - (float)e0;
        float env = env_table[e0] + (env_table[e0 + 1] - env_table[e0]) * ef;

        s *= env;
        out_l[j] += s * gl;
        out_r[j] += s * gr;

        pos += inc;
        if (pos >= flen) pos -= flen;
        else if (pos < 0.0f) pos += flen;
        phase += pinc;
        if (phase >= 1.0f) { g->active = 0; return; }
    }
    g->pos = pos;
    g->phase = phase;
}

GE_AUDIO_CODE void mosaic_process(struct mosaic *m, const float *in,
                                  float *out_l, float *out_r, unsigned n)
{
#if MOSAIC_ULAW
    if (m->hifi_request != m->hifi) {                   /* cambio QUALITÀ: buffer vuoto, nuova durata */
        for (unsigned i = 0; i < MOSAIC_MAX_GRAINS; ++i) m->grain[i].active = 0;
        m->hifi = m->hifi_request;
        m->len = m->hifi ? m->capacity / 2u : m->capacity;
        m->write = 0; m->filled = 0;
    }
#endif
    const float sr = m->sample_rate;
    const float flen = (float)m->len;
    const float bpm = ge_clampf(m->bpm, 20.0f, 300.0f);
    const float frames_per_beat = sr * 60.0f / bpm;
    const int locked = m->locked;
    const uint32_t write_start = m->write;

    /* 1) scrittura dell'ingresso nel buffer (se non bloccato) */
    if (!locked) {
        uint32_t w = m->write;
        for (unsigned i = 0; i < n; ++i) {
            float v = in[i] * 32767.0f;
            v = v > 32767.0f ? 32767.0f : (v < -32768.0f ? -32768.0f : v);
            mosaic_put(m, w, (int)v);
            if (++w >= m->len) w = 0;
        }
        m->write = w;
        m->filled = m->filled + n >= m->len ? m->len : m->filled + n;
    }

    /* 2) parametri di blocco */
    float interval;
    if (m->rate_mode == MOSAIC_RATE_FREE)
        interval = sr / mosaic_rate_free_hz(m);
    else
        interval = mosaic_division_beats[mosaic_rate_division(m)] * frames_per_beat;
    if (interval < 32.0f) interval = 32.0f;

    float grain_frames = mosaic_size_beats(m) * frames_per_beat;
    if (grain_frames > sr * 2.0f) grain_frames = sr * 2.0f;
    if (grain_frames < 64.0f) grain_frames = 64.0f;

    /* compensazione di volume: grani da posizioni diverse si sommano in modo
     * per lo più incoerente -> 1/sqrt(sovrapposizione). Il soft clip della
     * traccia gestisce i picchi dei casi coerenti. 1.6 = recupero della
     * potenza persa dall'inviluppo sin^2. */
    float overlap = grain_frames / interval;
    float target_gain = overlap > 1.0f ? ge_rsqrtf(overlap) : 1.0f;
    m->smooth_gain += (target_gain - m->smooth_gain) * 0.2f;
    const float gain = m->smooth_gain * 1.6f;

    const float pitch = mosaic_pitch_semitones(m);
    const float speed = (m->knob[MOSAIC_SCAN] * 2.0f - 1.0f) * 2.0f; /* -2..+2 */
    const float age_rate = (locked ? 0.0f : 1.0f) - speed;

    /* WARP: deriva casuale morbida, nuovo obiettivo ogni ~0.4 s */
    m->warp_timer -= (float)n;
    if (m->warp_timer <= 0.0f) {
        m->warp_target = ge_rand_bi(&m->rng);
        m->warp_pan_target = ge_rand_bi(&m->rng);
        m->warp_timer += sr * 0.4f;
    }
    float wk = (float)n / (sr * 0.25f);
    if (wk > 1.0f) wk = 1.0f;
    m->warp_value += (m->warp_target - m->warp_value) * wk;
    m->warp_pan += (m->warp_pan_target - m->warp_pan) * wk;

    /* 3) uscita: dry */
    float wet_k = ge_clampf(m->knob[MOSAIC_WET], 0.0f, 1.0f);
    float dry_g, wet_g;
    if (m->wet_mode == MOSAIC_WET_SEND) { dry_g = 1.0f; wet_g = wet_k; }
    else { wet_g = sin_q(wet_k * GE_PI * 0.5f); dry_g = sin_q((1.0f - wet_k) * GE_PI * 0.5f); }

    for (unsigned i = 0; i < n; ++i) out_l[i] = out_r[i] = 0.0f;

    /* 4) grani già attivi */
    for (unsigned k = 0; k < MOSAIC_MAX_GRAINS; ++k)
        if (m->grain[k].active)
            render_grain(m, &m->grain[k], out_l, out_r, 0, n);

    /* 5) nuovi grani nel blocco, ciascuno reso dal suo frame di nascita */
    float age = m->stretch_age;
    float timer = m->spawn_timer;
    if (timer > interval) timer = interval; /* cambio di RATE: niente attese di battute */
    if (m->sync_beat >= 0.0f && m->rate_mode == MOSAIC_RATE_SYNC) {
        /* transport in corsa: i grani cadono sui multipli della divisione */
        float div = mosaic_division_beats[mosaic_rate_division(m)];
        timer = (div - ge_fmodf(m->sync_beat, div)) * frames_per_beat;
        if (timer >= interval - 0.5f || timer < 0.5f) timer = 0.0f;
    }
    for (unsigned i = 0; i < n; ++i) {
        if (timer <= 0.0f) {
            timer += interval;
            if (timer <= 0.0f) timer = interval;
            /* posizione della testina all'istante i */
            float wpos = locked ? (float)write_start
                                : wrap_pos((float)write_start + (float)i, flen);
            float a = spawn_age(m, age, frames_per_beat);
            struct mosaic_grain *g = spawn_grain(m, wpos, a, grain_frames, pitch, gain);
            if (g) render_grain(m, g, out_l, out_r, i, n);
        }
        timer -= 1.0f;
        age += age_rate;
    }
    m->spawn_timer = timer;
    age = wrap_pos(age, m->filled > 512u ? (float)m->filled : flen);
    m->stretch_age = age;

    /* 6) mix dry/wet */
    for (unsigned i = 0; i < n; ++i) {
        float d = in[i] * dry_g;
        out_l[i] = out_l[i] * wet_g + d;
        out_r[i] = out_r[i] * wet_g + d;
    }
}

void mosaic_set_hifi(struct mosaic *m, unsigned on)
{
#if MOSAIC_ULAW
    m->hifi_request = on ? 1u : 0u;
#else
    (void)m; (void)on;
#endif
}
