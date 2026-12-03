/* SPDX-License-Identifier: GPL-3.0-only
 * Traccia: MATERIAL (+ ingresso esterno USB/BT) -> MOSAIC -> uscita stereo.
 * Dopo MOSAIC: FILTER -> COLOR -> SPACE (fx.h). */
#ifndef TRACK_H
#define TRACK_H

#include "material.h"
#include "mosaic.h"
#include "fx.h"
#include "mod.h"
#include "seq.h"
#include "preset.h"

#define TRACK_MAX_BLOCK 128

struct track {
    struct material material;
    struct mosaic mosaic;
    struct fx fx;
    struct mod_bank mods;
    struct seq seq;
    struct ge_preset defaults;  /* stato iniziale, base dei preset di fabbrica */
    float base[DEST_COUNT];     /* valori dei knob (centro della modulazione) */
    float offset[DEST_COUNT];   /* spostamenti calcolati dagli LFO nel blocco */
    volatile float input_gain;  /* livello dell'ingresso esterno (0 = spento) */
    volatile float level;       /* volume traccia */
    float scratch_in[TRACK_MAX_BLOCK], scratch_ext[TRACK_MAX_BLOCK];
    float scratch_l[TRACK_MAX_BLOCK], scratch_r[TRACK_MAX_BLOCK];
};

void track_init(struct track *t, mosaic_sample_t *mosaic_buf, uint32_t mosaic_frames,
                float sample_rate, uint32_t seed);

/* Rende n frame (n <= TRACK_MAX_BLOCK) in Q23 stereo interleaved, come vuole
 * fm1_engine_render / fm1_output_mix. ext_q23: ingresso stereo interleaved
 * Q23 (es. da fm1_usb_audio_read) oppure NULL. */
void track_render_q23(struct track *t, int32_t *out, const int32_t *ext_q23, unsigned n);

/* Parametri modulabili (id = enum mod_dest): si scrive il valore base,
 * il motore riceve base + modulazione a ogni blocco. */
void track_param_set(struct track *t, unsigned dest, float v);
float track_param_get(const struct track *t, unsigned dest);
float track_param_effective(const struct track *t, unsigned dest);
/* Copia i knob attuali del motore nei valori base (per chi scrive i knob
 * del motore direttamente, es. i test). */
void track_capture_base(struct track *t);

/* Nota da tastiera o MIDI (velocity 0 = note off): suona il Material e fa
 * ripartire gli LFO in retrigger. Da chiamare nel contesto audio. */
void track_note(struct track *t, uint8_t note, uint8_t velocity);
/* Transport: t->seq.play_request = 1 avvia, 0 ferma (applicato al blocco dopo). */

/* Variante float per i test su desktop. */
void track_render_float(struct track *t, float *out_l, float *out_r,
                        const float *ext_mono, unsigned n);

#endif
