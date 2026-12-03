/* SPDX-License-Identifier: GPL-3.0-only */
#include "track.h"
#include "ge_util.h"

GE_AUDIO_CODE static volatile float *dest_ptr(struct track *t, unsigned d)
{
    if (d >= DEST_PITCH && d <= DEST_WET) return &t->mosaic.knob[d - DEST_PITCH];
    if (d >= DEST_M_PITCH && d <= DEST_M_LOOP) return &t->material.knob[d - DEST_M_PITCH];
    if (d >= DEST_CUTOFF && d <= DEST_S_MIX) return &t->fx.knob[d - DEST_CUTOFF];
    return 0;
}

void track_param_set(struct track *t, unsigned dest, float v)
{
    if (dest > DEST_NONE && dest < DEST_COUNT) t->base[dest] = ge_clampf(v, 0.0f, 1.0f);
}

float track_param_get(const struct track *t, unsigned dest)
{
    return dest < DEST_COUNT ? t->base[dest] : 0.0f;
}

float track_param_effective(const struct track *t, unsigned dest)
{
    volatile float *p = dest_ptr((struct track *)t, dest);
    return p ? *p : 0.0f;
}

void track_capture_base(struct track *t)
{
    for (unsigned d = 1; d < DEST_COUNT; ++d) t->base[d] = *dest_ptr(t, d);
}

void track_init(struct track *t, mosaic_sample_t *mosaic_buf, uint32_t mosaic_frames,
                float sample_rate, uint32_t seed)
{
    material_init(&t->material, sample_rate);
    mosaic_init(&t->mosaic, mosaic_buf, mosaic_frames, sample_rate, seed);
    fx_init(&t->fx, sample_rate);
    mod_init(&t->mods, sample_rate, seed);
    seq_init(&t->seq);
    t->input_gain = 0.0f;
    t->level = 0.8f;
    track_capture_base(t);
    preset_capture(t, &t->defaults, "INIT");
}

#define soft_clip ge_soft_clip

GE_AUDIO_CODE void track_note(struct track *t, uint8_t note, uint8_t velocity)
{
    if (velocity) { material_note_on(&t->material, note, velocity); mod_note_on(&t->mods); }
    else material_note_off(&t->material, note);
}

/* Rende n frame a partire da `off` nei buffer di lavoro, senza eventi in mezzo. */
GE_AUDIO_CODE static void render_chunk(struct track *t, const float *ext, unsigned off, unsigned n)
{
    struct seq *s = &t->seq;
    const float beat = s->playing ? s->beat : -1.0f;
    /* modulazione: base + LFO -> knob del motore */
    mod_process(&t->mods, t->mosaic.bpm, beat, n, t->offset);
    for (unsigned d = 1; d < DEST_COUNT; ++d)
        *dest_ptr(t, d) = ge_clampf(t->base[d] + t->offset[d], 0.0f, 1.0f);

    float *in = t->scratch_in + off;
    material_process(&t->material, in, n);
    if (ext) {
        float g = t->input_gain;
        for (unsigned i = 0; i < n; ++i) in[i] += ext[off + i] * g;
    }
    t->mosaic.sync_beat = beat;
    mosaic_process(&t->mosaic, in, t->scratch_l + off, t->scratch_r + off, n);
    t->fx.bpm = t->mosaic.bpm;
    fx_process(&t->fx, t->scratch_l + off, t->scratch_r + off, n);
}

/* Esegue gli eventi del sequencer già dovuti alla posizione corrente. */
GE_AUDIO_CODE static void seq_fire(struct track *t, float eps)
{
    struct seq *s = &t->seq;
    if (s->sounding >= 0 && s->beat >= s->gate_off_beat - eps) {
        track_note(t, (uint8_t)s->sounding, 0);
        s->sounding = -1;
    }
    if (s->beat >= s->next_step_beat - eps) {
        unsigned len = seq_length(s);
        unsigned step = s->step_count % len;
        ++s->step_count;
        s->current = (int8_t)step;
        if (s->sounding >= 0) { track_note(t, (uint8_t)s->sounding, 0); s->sounding = -1; }
        if (s->on[step]) {
            uint8_t note = s->note[step];
            track_note(t, note, s->vel[step]);
            s->sounding = note;
            s->gate_off_beat = s->next_step_beat + 0.25f * seq_gate(s) * 0.98f;
        }
        s->nominal_beat += 0.25f;                       /* passo da 1/16 */
        s->next_step_beat = s->nominal_beat + ((s->step_count & 1u) ? 0.25f * seq_swing(s) : 0.0f);
    }
}

GE_AUDIO_CODE static void transport_update(struct track *t)
{
    struct seq *s = &t->seq;
    if (s->play_request && !s->playing) {
        s->playing = 1; s->beat = 0.0f; s->step_count = 0; s->current = -1;
        s->nominal_beat = 0.0f; s->next_step_beat = 0.0f; s->gate_off_beat = 0.0f;
    } else if (!s->play_request && s->playing) {
        s->playing = 0; s->current = -1;
        if (s->sounding >= 0) { track_note(t, (uint8_t)s->sounding, 0); s->sounding = -1; }
    }
}

/* Rende un blocco spezzandolo sui confini degli eventi (precisione al campione). */
GE_AUDIO_CODE static void render_block(struct track *t, const float *ext, unsigned n)
{
    struct seq *s = &t->seq;
    transport_update(t);
    const float fpb = t->mosaic.sample_rate * 60.0f / ge_clampf(t->mosaic.bpm, 20.0f, 300.0f);
    const float eps = 0.5f / fpb;                       /* mezzo campione in beat */
    unsigned pos = 0;
    while (pos < n) {
        unsigned chunk = n - pos;
        if (s->playing) {
            seq_fire(t, eps);
            float next = s->next_step_beat;
            if (s->sounding >= 0 && s->gate_off_beat < next) next = s->gate_off_beat;
            float frames = (next - s->beat) * fpb;
            if (frames < (float)chunk) {
                unsigned f = (unsigned)(frames + 0.5f);
                chunk = f ? f : 1;
            }
        }
        render_chunk(t, ext, pos, chunk);
        if (s->playing) {
            s->beat += (float)chunk / fpb;
            if (s->beat >= SEQ_WRAP_BEATS) {
                s->beat -= SEQ_WRAP_BEATS; s->nominal_beat -= SEQ_WRAP_BEATS;
                s->next_step_beat -= SEQ_WRAP_BEATS; s->gate_off_beat -= SEQ_WRAP_BEATS;
            }
        }
        pos += chunk;
    }
}

GE_AUDIO_CODE void track_render_q23(struct track *t, int32_t *out,
                                    const int32_t *ext_q23, unsigned n)
{
    if (n > TRACK_MAX_BLOCK) n = TRACK_MAX_BLOCK;
    const float *ext = 0;
    if (ext_q23 && t->input_gain > 0.0f) {
        /* ingresso stereo Q23 -> mono float */
        for (unsigned i = 0; i < n; ++i)
            t->scratch_ext[i] = ((float)ext_q23[2 * i] + (float)ext_q23[2 * i + 1]) *
                                (0.5f / 8388608.0f);
        ext = t->scratch_ext;
    }
    render_block(t, ext, n);

    const float lv = t->level;
    for (unsigned i = 0; i < n; ++i) {
        out[2 * i]     = (int32_t)(soft_clip(t->scratch_l[i] * lv) * 8388607.0f);
        out[2 * i + 1] = (int32_t)(soft_clip(t->scratch_r[i] * lv) * 8388607.0f);
    }
}

void track_render_float(struct track *t, float *out_l, float *out_r,
                        const float *ext_mono, unsigned n)
{
    while (n) {
        unsigned b = n > TRACK_MAX_BLOCK ? TRACK_MAX_BLOCK : n;
        render_block(t, ext_mono, b);
        const float lv = t->level;
        for (unsigned i = 0; i < b; ++i) {
            out_l[i] = soft_clip(t->scratch_l[i] * lv);
            out_r[i] = soft_clip(t->scratch_r[i] * lv);
        }
        out_l += b; out_r += b; if (ext_mono) ext_mono += b; n -= b;
    }
}
