/* SPDX-License-Identifier: GPL-3.0-only
 * API WebAssembly del simulatore: lo stesso motore C del firmware. */
#include "track.h"
#include "ge_util.h"

#define EXPORT __attribute__((visibility("default")))
#define MAX_RENDER 4096
#define SAMPLE_MAX (32000 * 20)
#define WAVE_BINS_MAX 512

static struct track trk;
static int16_t mosaic_buf[66150];          /* come su FM-1: 1,5 s mono int16 a 44,1 kHz */
static int16_t sample_mem[SAMPLE_MAX];
static float out_l[MAX_RENDER], out_r[MAX_RENDER], ext_in[MAX_RENDER];
static float wave[WAVE_BINS_MAX];
static float grains[MOSAIC_MAX_GRAINS * 3];
static float sr_g;

EXPORT void sim_init(float sr, unsigned seed)
{
    sr_g = sr;
    uint32_t frames = (uint32_t)(sr * 1.5f);
    if (frames > sizeof mosaic_buf / sizeof mosaic_buf[0]) frames = sizeof mosaic_buf / sizeof mosaic_buf[0];
    track_init(&trk, mosaic_buf, frames, sr, seed);
    trk.input_gain = 0.0f;
    trk.mosaic.bpm = 110.0f;
    trk.mosaic.knob[MOSAIC_RATE] = 7.0f / 8.0f;
    trk.mosaic.knob[MOSAIC_SIZE] = 0.62f;
    trk.mosaic.knob[MOSAIC_SCAN] = 0.65f;
    trk.mosaic.knob[MOSAIC_SPRAY] = 0.3f;
    trk.mosaic.knob[MOSAIC_WET] = 0.8f;
    trk.material.env_knob[ENV_ATTACK] = 0.3f;
    trk.material.env_knob[ENV_RELEASE] = 0.55f;
    trk.fx.knob[FX_SMIX] = 0.3f;
    track_capture_base(&trk);
}

EXPORT float *sim_out_l(void) { return out_l; }
EXPORT float *sim_out_r(void) { return out_r; }
EXPORT float *sim_ext(void) { return ext_in; }

EXPORT void sim_render(unsigned n, int use_ext)
{
    if (n > MAX_RENDER) n = MAX_RENDER;
    track_render_float(&trk, out_l, out_r, use_ext ? ext_in : 0, n);
}

EXPORT void sim_note(unsigned note, unsigned vel)
{
    track_note(&trk, (uint8_t)note, (uint8_t)vel);
}
EXPORT void sim_all_off(void) { material_all_off(&trk.material); }

/* target: 0 MOSAIC knob, 1 MATERIAL knob, 2 ENV knob, 3 modalità, 4 globale */
EXPORT void sim_set(unsigned target, unsigned idx, float v)
{
    switch (target) {
    case 0: if (idx < MOSAIC_PARAM_COUNT) track_param_set(&trk, DEST_PITCH + idx, v); break;
    case 1: if (idx < MAT_PARAM_COUNT) track_param_set(&trk, DEST_M_PITCH + idx, v); break;
    case 6: if (idx < MOD_COUNT * MOD_PARAM_COUNT) trk.mods.m[idx / MOD_PARAM_COUNT].knob[idx % MOD_PARAM_COUNT] = ge_clampf(v, 0, 1); break;
    case 2: if (idx < ENV_PARAM_COUNT) trk.material.env_knob[idx] = ge_clampf(v, 0, 1); break;
    case 3: {
        uint8_t m = (uint8_t)v;
        switch (idx) {
        case 0: trk.mosaic.rate_mode = m; break;
        case 1: trk.mosaic.scan_mode = m; break;
        case 2: trk.mosaic.spray_mode = m; break;
        case 3: trk.mosaic.wet_mode = m; break;
        case 4: trk.mosaic.scale = m; break;
        case 5: trk.material.loop_mode = m; break;
        case 6: material_all_off(&trk.material); trk.material.source = m; break;
        case 7: trk.fx.filter_mode = m; break;
        case 8: trk.fx.color_mode = m; break;
        case 9: trk.fx.time_mode = m; break;
        case 10: case 11: case 12: case 13: trk.mods.m[idx - 10].rate_mode = m; break;
        case 14: case 15: case 16: case 17: trk.mods.m[idx - 14].retrig = m; break;
        }
        break;
    }
    case 7: if (idx < SEQ_PARAM_COUNT) trk.seq.knob[idx] = ge_clampf(v, 0, 1); break;
    case 5: if (idx < FX_PARAM_COUNT) track_param_set(&trk, DEST_CUTOFF + idx, v); break;
    case 4:
        switch (idx) {
        case 0: trk.mosaic.bpm = v; break;
        case 1: trk.input_gain = v; break;
        case 2: trk.level = v; break;
        case 3: trk.mosaic.locked = v > 0.5f; break;
        }
        break;
    }
}

/* valori leggibili per lo schermo */
EXPORT float sim_info(unsigned idx)
{
    switch (idx) {
    case 0: return mosaic_pitch_semitones(&trk.mosaic);
    case 1: return (float)mosaic_rate_division(&trk.mosaic);
    case 2: return mosaic_rate_free_hz(&trk.mosaic);
    case 3: return mosaic_size_beats(&trk.mosaic);
    case 4: return (float)mosaic_active_grains(&trk.mosaic);
    case 5: return (float)trk.mosaic.filled / (float)trk.mosaic.len;
    case 6: return (float)trk.mosaic.len / sr_g;
    case 7: return fx_cutoff_hz(&trk.fx);
    case 8: return fx_delay_seconds(&trk.fx);
    case 9: return (float)fx_delay_division(&trk.fx);
    }
    return 0;
}

EXPORT int16_t *sim_sample_mem(void) { return sample_mem; }
EXPORT unsigned sim_sample_max(void) { return SAMPLE_MAX; }
EXPORT void sim_sample_commit(unsigned frames, float rate, unsigned root)
{
    if (frames > SAMPLE_MAX) frames = SAMPLE_MAX;
    struct material_sample s = { sample_mem, frames, rate, (uint8_t)root };
    material_set_sample(&trk.material, &s);
    trk.material.source = MATERIAL_SAMPLE;
}

/* Forma d'onda del buffer: picchi in `bins` colonne, dal più vecchio (0)
 * al più recente (bins-1), solo la parte registrata. */
EXPORT float *sim_wave(unsigned bins)
{
    if (bins > WAVE_BINS_MAX) bins = WAVE_BINS_MAX;
    const struct mosaic *m = &trk.mosaic;
    uint32_t valid = m->filled ? m->filled : 1;
    uint32_t per = valid / bins; if (!per) per = 1;
    uint32_t start = (m->write + m->len - valid) % m->len;
    for (unsigned b = 0; b < bins; ++b) {
        int peak = 0;
        uint32_t p = (start + b * per) % m->len;
        for (uint32_t k = 0; k < per; k += 8) {
            int v = m->buf[(p + k) % m->len];
            if (v < 0) v = -v;
            if (v > peak) peak = v;
        }
        wave[b] = (float)peak / 32768.0f;
    }
    return wave;
}

/* Grani attivi: [x 0..1 (1 = recente), inviluppo 0..1, pan -1..1] */
EXPORT unsigned sim_grains(void)
{
    const struct mosaic *m = &trk.mosaic;
    unsigned c = 0;
    float valid = m->filled ? (float)m->filled : 1.0f;
    for (unsigned i = 0; i < MOSAIC_MAX_GRAINS; ++i) {
        const struct mosaic_grain *g = &m->grain[i];
        if (!g->active) continue;
        float age = (float)m->write - g->pos;
        while (age < 0) age += (float)m->len;
        float x = 1.0f - age / valid;
        float ph = g->phase, pk = g->peak;
        float e = ph < pk ? ph / pk : (1.0f - ph) / (1.0f - pk);
        grains[c * 3] = x;
        grains[c * 3 + 1] = e;
        grains[c * 3 + 2] = (g->gain_r - g->gain_l);
        ++c;
    }
    return c;
}
EXPORT float *sim_grain_data(void) { return grains; }

/* valore effettivo (base + LFO) per le barre dello schermo */
EXPORT float sim_eff(unsigned target, unsigned idx)
{
    unsigned d = target == 0 ? DEST_PITCH + idx : target == 1 ? DEST_M_PITCH + idx :
                 target == 5 ? DEST_CUTOFF + idx : 0;
    return d ? track_param_effective(&trk, d) : -1.0f;
}
EXPORT float sim_mod_value(unsigned i) { return i < MOD_COUNT ? trk.mods.m[i].value : 0.0f; }
EXPORT float sim_mod_hz(unsigned i) { return i < MOD_COUNT ? mod_rate_hz(&trk.mods.m[i], trk.mosaic.bpm) : 0.0f; }

EXPORT void sim_play(int on) { trk.seq.play_request = on ? 1 : 0; }
EXPORT int sim_playing(void) { return trk.seq.playing; }
EXPORT int sim_seq_current(void) { return trk.seq.current; }
EXPORT void sim_seq_set(unsigned i, int on, unsigned note)
{
    if (i >= SEQ_STEPS) return;
    trk.seq.note[i] = (uint8_t)note;
    trk.seq.on[i] = on ? 1 : 0;
}

/* ---- preset ---- */
static struct ge_bank bank;
static char name_buf[PRESET_NAME];
EXPORT uint8_t *sim_bank_ptr(void) { return (uint8_t *)&bank; }
EXPORT unsigned sim_bank_size(void) { return sizeof bank; }
EXPORT int sim_bank_valid(void) { return bank_valid(&bank); }
EXPORT void sim_bank_factory(void) { bank_factory(&bank, &trk); }
EXPORT char *sim_name_buf(void) { return name_buf; }
EXPORT int sim_preset_used(unsigned i) { return i < PRESET_SLOTS && preset_valid(&bank.slot[i]); }
EXPORT const char *sim_preset_name(unsigned i) { return i < PRESET_SLOTS ? bank.slot[i].name : ""; }
EXPORT void sim_preset_save(unsigned i)
{
    if (i >= PRESET_SLOTS) return;
    name_buf[PRESET_NAME - 1] = 0;
    preset_capture(&trk, &bank.slot[i], name_buf);
    bank_seal(&bank);
}
EXPORT int sim_preset_load(unsigned i) { return i < PRESET_SLOTS && preset_apply(&trk, &bank.slot[i]); }

EXPORT float sim_get(unsigned target, unsigned idx)
{
    switch (target) {
    case 0: return track_param_get(&trk, DEST_PITCH + idx);
    case 1: return track_param_get(&trk, DEST_M_PITCH + idx);
    case 2: return idx < ENV_PARAM_COUNT ? trk.material.env_knob[idx] : 0;
    case 3:
        switch (idx) {
        case 0: return trk.mosaic.rate_mode; case 1: return trk.mosaic.scan_mode;
        case 2: return trk.mosaic.spray_mode; case 3: return trk.mosaic.wet_mode;
        case 4: return trk.mosaic.scale; case 5: return trk.material.loop_mode;
        case 6: return trk.material.source; case 7: return trk.fx.filter_mode;
        case 8: return trk.fx.color_mode; case 9: return trk.fx.time_mode;
        default:
            if (idx >= 10 && idx < 14) return trk.mods.m[idx - 10].rate_mode;
            if (idx >= 14 && idx < 18) return trk.mods.m[idx - 14].retrig;
        }
        return 0;
    case 4:
        switch (idx) { case 0: return trk.mosaic.bpm; case 1: return trk.input_gain;
                       case 2: return trk.level; case 3: return trk.mosaic.locked; }
        return 0;
    case 5: return track_param_get(&trk, DEST_CUTOFF + idx);
    case 6: return idx < MOD_COUNT * MOD_PARAM_COUNT ? trk.mods.m[idx / MOD_PARAM_COUNT].knob[idx % MOD_PARAM_COUNT] : 0;
    case 7: return idx < SEQ_PARAM_COUNT ? trk.seq.knob[idx] : 0;
    }
    return 0;
}
EXPORT int sim_seq_on(unsigned i) { return i < SEQ_STEPS ? trk.seq.on[i] : 0; }
EXPORT int sim_seq_note(unsigned i) { return i < SEQ_STEPS ? trk.seq.note[i] : 60; }
