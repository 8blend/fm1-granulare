/* SPDX-License-Identifier: GPL-3.0-only */
#include "preset.h"
#include "track.h"
#include "ge_util.h"
#include <string.h>

#define KEEP_SOURCE 0xFFu

static uint16_t q16(float v) { return (uint16_t)(ge_clampf(v, 0.0f, 1.0f) * 65535.0f + 0.5f); }
static float uq16(uint16_t v) { return (float)v * (1.0f / 65535.0f); }

uint32_t ge_crc32(const void *data, uint32_t bytes)
{
    const uint8_t *p = data;
    uint32_t c = 0xFFFFFFFFu;
    while (bytes--) {
        c ^= *p++;
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

void preset_capture(const struct track *t, struct ge_preset *p, const char *name)
{
    memset(p, 0, sizeof *p);
    p->magic = PRESET_MAGIC;
    p->version = PRESET_VERSION;
    p->used = 1;
    for (unsigned i = 0; name && name[i] && i < PRESET_NAME - 1; ++i) p->name[i] = name[i];
    for (unsigned d = 1; d < DEST_COUNT; ++d) p->base[d] = q16(t->base[d]);
    for (unsigned i = 0; i < 4; ++i) p->env[i] = q16(t->material.env_knob[i]);
    const uint8_t modes[10] = {
        t->mosaic.rate_mode, t->mosaic.scan_mode, t->mosaic.spray_mode, t->mosaic.wet_mode,
        t->mosaic.scale, t->material.loop_mode, t->material.source,
        t->fx.filter_mode, t->fx.color_mode, t->fx.time_mode
    };
    memcpy(p->mode, modes, sizeof modes);
    for (unsigned m = 0; m < MOD_COUNT; ++m) {
        p->mod_rate_mode[m] = t->mods.m[m].rate_mode;
        p->mod_retrig[m] = t->mods.m[m].retrig;
        for (unsigned k = 0; k < MOD_PARAM_COUNT; ++k) p->mod_knob[m][k] = q16(t->mods.m[m].knob[k]);
    }
    for (unsigned s = 0; s < SEQ_STEPS; ++s) {
        if (t->seq.on[s]) p->seq_on |= (uint16_t)(1u << s);
        p->seq_note[s] = t->seq.note[s];
        p->seq_vel[s] = t->seq.vel[s];
    }
    for (unsigned k = 0; k < SEQ_PARAM_COUNT; ++k) p->seq_knob[k] = q16(t->seq.knob[k]);
    p->bpm_x10 = (uint16_t)(ge_clampf(t->mosaic.bpm, 20.0f, 300.0f) * 10.0f + 0.5f);
    p->input_gain = q16(t->input_gain);
    p->level = q16(t->level);
    p->reserved = (uint16_t)(0x5700u | t->material.wave);   /* forma d'onda (0x57 = presente) */
}

int preset_valid(const struct ge_preset *p)
{
    return p->magic == PRESET_MAGIC && p->version == PRESET_VERSION && p->used;
}

int preset_apply(struct track *t, const struct ge_preset *p)
{
    if (!preset_valid(p)) return 0;
    for (unsigned d = 1; d < DEST_COUNT; ++d) track_param_set(t, d, uq16(p->base[d]));
    for (unsigned i = 0; i < 4; ++i) t->material.env_knob[i] = uq16(p->env[i]);
    t->mosaic.rate_mode = p->mode[0] & 1u;
    t->mosaic.scan_mode = p->mode[1] < MOSAIC_SCAN_MODE_COUNT ? p->mode[1] : 0;
    t->mosaic.spray_mode = p->mode[2] < MOSAIC_SPRAY_MODE_COUNT ? p->mode[2] : 0;
    t->mosaic.wet_mode = p->mode[3] & 1u;
    t->mosaic.scale = p->mode[4] < GE_SCALE_COUNT ? p->mode[4] : 0;
    t->material.loop_mode = p->mode[5] <= MATERIAL_PINGPONG ? p->mode[5] : 0;
    if (p->mode[6] != KEEP_SOURCE && p->mode[6] <= MATERIAL_SAW) t->material.source = p->mode[6];
    t->fx.filter_mode = p->mode[7] < FX_FILTER_MODE_COUNT ? p->mode[7] : 0;
    t->fx.color_mode = p->mode[8] < FX_COLOR_MODE_COUNT ? p->mode[8] : 0;
    t->fx.time_mode = p->mode[9] & 1u;
    for (unsigned m = 0; m < MOD_COUNT; ++m) {
        t->mods.m[m].rate_mode = p->mod_rate_mode[m] & 1u;
        t->mods.m[m].retrig = p->mod_retrig[m] & 1u;
        for (unsigned k = 0; k < MOD_PARAM_COUNT; ++k) t->mods.m[m].knob[k] = uq16(p->mod_knob[m][k]);
    }
    for (unsigned s = 0; s < SEQ_STEPS; ++s) {
        t->seq.note[s] = p->seq_note[s];
        t->seq.vel[s] = p->seq_vel[s] ? p->seq_vel[s] : 100;
        t->seq.on[s] = (uint8_t)((p->seq_on >> s) & 1u);
    }
    for (unsigned k = 0; k < SEQ_PARAM_COUNT; ++k) t->seq.knob[k] = uq16(p->seq_knob[k]);
    t->mosaic.bpm = (float)p->bpm_x10 * 0.1f;
    if ((p->reserved >> 8) == 0x57u && (p->reserved & 0xffu) < WAVE_COUNT) t->material.wave = (uint8_t)(p->reserved & 0xffu);
    /* input_gain e level non si applicano: l'ingresso USB (GLO > INGR.USB) e il
     * volume (MASTER) sono impostazioni dello strumento, non del suono. Prima i
     * preset di fabbrica avevano ingresso 0 e caricarli zittiva l'audio USB. */
    return 1;
}

void bank_seal(struct ge_bank *b)
{
    b->magic = BANK_MAGIC;
    b->sequence++;
    b->crc = ge_crc32(b, (uint32_t)((const uint8_t *)&b->crc - (const uint8_t *)b));
}

int bank_valid(const struct ge_bank *b)
{
    return b && b->magic == BANK_MAGIC &&
           b->crc == ge_crc32(b, (uint32_t)((const uint8_t *)&b->crc - (const uint8_t *)b));
}

const struct ge_bank *bank_pick(const struct ge_bank *a, const struct ge_bank *b)
{
    int va = bank_valid(a), vb = bank_valid(b);
    if (va && vb) return (int32_t)(a->sequence - b->sequence) >= 0 ? a : b;
    return va ? a : vb ? b : 0;
}

/* ---- preset di fabbrica ---- */
static void lfo(struct track *t, unsigned i, unsigned shape, float rate, float depth, unsigned dest, int retrig)
{
    struct mod *m = &t->mods.m[i];
    m->knob[MOD_P_SHAPE] = (float)shape / (MOD_SHAPE_COUNT - 1);
    m->knob[MOD_P_RATE] = rate;
    m->knob[MOD_P_DEPTH] = depth;
    m->knob[MOD_P_DEST] = (float)dest / (DEST_COUNT - 1);
    m->retrig = (uint8_t)retrig;
}
#define P(d, v) track_param_set(t, (d), (v))

void bank_factory(struct ge_bank *b, struct track *t)
{
    struct ge_preset start;
    preset_capture(t, &start, "");
    memset(b, 0, sizeof *b);

    /* 1. NUVOLA: grani lunghi e densi, deriva casuale nel buffer, riverbero ampio */
    preset_apply(t, &t->defaults);
    t->mosaic.rate_mode = MOSAIC_RATE_FREE;
    P(DEST_RATE, 0.62f); P(DEST_SIZE, 0.85f); P(DEST_SCAN, 0.55f); P(DEST_SPRAY, 0.7f); P(DEST_WET, 0.9f);
    P(DEST_CUTOFF, 0.8f); P(DEST_RESO, 0.2f); P(DEST_F_MIX, 0.6f);
    P(DEST_S_MIX, 0.55f); P(DEST_VERB, 0.85f); P(DEST_FEEDBACK, 0.3f);
    t->material.env_knob[ENV_ATTACK] = 0.55f; t->material.env_knob[ENV_RELEASE] = 0.7f;
    lfo(t, 0, MOD_SMOOTH_RANDOM, 3.0f / 8, 0.9f, DEST_SCAN, 0);
    lfo(t, 1, MOD_SINE, 1.0f / 8, 0.85f, DEST_CUTOFF, 0);
    t->mosaic.bpm = 90.0f;
    preset_capture(t, &b->slot[0], "NUVOLA");

    /* 2. RITMICO: grani a 1/16 su scala, pattern con swing, filtro che riparte */
    preset_apply(t, &t->defaults);
    P(DEST_RATE, 6.0f / 8); P(DEST_SIZE, 0.45f); P(DEST_CONTOUR, 0.15f); P(DEST_PATTERN, 0.5f); P(DEST_SPRAY, 0.15f);
    t->mosaic.scale = GE_SCALE_PENTA_MINOR;
    P(DEST_CUTOFF, 0.62f); P(DEST_RESO, 0.5f); P(DEST_F_MIX, 1.0f);
    P(DEST_S_MIX, 0.35f); P(DEST_TIME, 4.0f / 5); P(DEST_FEEDBACK, 0.45f); P(DEST_VERB, 0.4f);
    lfo(t, 0, MOD_SAW_DOWN, 6.0f / 8, 0.85f, DEST_CUTOFF, 1);
    {
        static const int8_t pat[16] = { 57, -1, 60, 64, -1, -1, 57, -1, 67, -1, 64, 62, -1, -1, 60, -1 };
        for (unsigned s = 0; s < SEQ_STEPS; ++s) { t->seq.on[s] = pat[s] >= 0; if (pat[s] >= 0) t->seq.note[s] = (uint8_t)pat[s]; }
        t->seq.knob[SEQ_GATE] = 0.4f; t->seq.knob[SEQ_SWING] = 0.3f;
    }
    t->mosaic.bpm = 108.0f;
    preset_capture(t, &b->slot[1], "RITMICO");

    /* 3. GLITCH: grani corti al contrario, pitch a gradini, fold e crush */
    preset_apply(t, &t->defaults);
    P(DEST_RATE, 7.0f / 8); P(DEST_SIZE, 0.3f); P(DEST_CONTOUR, 0.8f); P(DEST_SCAN, 0.35f); P(DEST_SPRAY, 0.5f);
    t->mosaic.scale = GE_SCALE_FIFTHS;
    t->fx.color_mode = FX_FOLD; P(DEST_DRIVE, 0.6f); P(DEST_CRUSH, 0.45f); P(DEST_C_MIX, 0.7f);
    t->fx.filter_mode = FX_HP; P(DEST_CUTOFF, 0.35f); P(DEST_F_MIX, 0.5f);
    P(DEST_S_MIX, 0.25f); P(DEST_TIME, 1.0f / 5); P(DEST_FEEDBACK, 0.5f); P(DEST_VERB, 0.2f);
    lfo(t, 0, MOD_SAMPLE_HOLD, 7.0f / 8, 0.95f, DEST_PITCH, 0);
    lfo(t, 1, MOD_SQUARE, 6.0f / 8, 0.8f, DEST_SIZE, 0);
    t->mosaic.bpm = 126.0f;
    preset_capture(t, &b->slot[2], "GLITCH");

    /* 4. FREEZE PAD: stiramento lentissimo, spray morbido, riverbero lungo */
    preset_apply(t, &t->defaults);
    t->mosaic.rate_mode = MOSAIC_RATE_FREE; t->mosaic.spray_mode = MOSAIC_SPRAY_WARP;
    P(DEST_RATE, 0.55f); P(DEST_SIZE, 0.9f); P(DEST_SCAN, 0.52f); P(DEST_SPRAY, 0.4f); P(DEST_WET, 1.0f);
    P(DEST_CUTOFF, 0.6f); P(DEST_RESO, 0.35f); P(DEST_F_MIX, 1.0f);
    P(DEST_DRIVE, 0.25f); P(DEST_TONE, 0.35f); P(DEST_C_MIX, 0.4f);
    P(DEST_S_MIX, 0.6f); P(DEST_VERB, 1.0f); P(DEST_FEEDBACK, 0.2f);
    t->material.env_knob[ENV_ATTACK] = 0.7f; t->material.env_knob[ENV_RELEASE] = 0.8f;
    lfo(t, 0, MOD_SINE, 2.0f / 8, 0.8f, DEST_CUTOFF, 0);
    lfo(t, 1, MOD_TRIANGLE, 1.0f / 8, 0.85f, DEST_SPRAY, 0);
    t->mosaic.bpm = 80.0f;
    preset_capture(t, &b->slot[3], "FREEZE PAD");

    for (unsigned i = 0; i < 4; ++i) b->slot[i].mode[6] = KEEP_SOURCE; /* non cambiano sorgente */
    preset_apply(t, &start);
    bank_seal(b);
}
