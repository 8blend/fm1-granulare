/* SPDX-License-Identifier: GPL-3.0-only
 * MATERIAL: sorgente sonora della traccia, suonata dalla tastiera.
 * - SAMPLE: sampler polifonico a 8 voci (stile POLY), legge int16 dalla
 *   flash mappata o dalla RAM, a qualsiasi sample rate (es. 32 kHz).
 * - SAW: oscillatore a dente di sega anti-alias, sorgente di test. */
#ifndef MATERIAL_H
#define MATERIAL_H

#include <stdint.h>

#define MATERIAL_VOICES 8

enum material_source { MATERIAL_SAMPLE, MATERIAL_SAW };
/* Forme d'onda dell'oscillatore (sorgente MATERIAL_SAW). Con PULSE il knob
 * START regola la larghezza d'impulso, con WAVETABLE la posizione nelle 8 tabelle. */
enum material_wave { WAVE_SAW, WAVE_PULSE, WAVE_TRI, WAVE_SINE, WAVE_NOISE, WAVE_TABLE, WAVE_COUNT };
#define WT_TABLES 8
#define WT_SIZE 256
enum material_loop   { MATERIAL_ONESHOT, MATERIAL_LOOP, MATERIAL_PINGPONG };

/* Pagina 1: PITCH START LENGTH LEVEL — Pagina 2: LOOP (XFADE: da fare) */
enum material_param {
    MAT_PITCH, MAT_START, MAT_LENGTH, MAT_LEVEL, MAT_LOOP,
    MAT_PARAM_COUNT
};
/* Pagina ENV (tasto ENV dell'FM-1) */
enum material_env { ENV_ATTACK, ENV_DECAY, ENV_SUSTAIN, ENV_RELEASE, ENV_PARAM_COUNT };

struct material_sample {
    const int16_t *data;
    uint32_t frames;
    float rate;        /* sample rate del file */
    uint8_t root;      /* nota MIDI a cui suona all'altezza originale */
};

struct material_voice {
    float pos, inc;    /* SAMPLE: frame e passo; SAW: fase 0..1 e passo */
    float env;
    int8_t dir;
    uint8_t note, stage, active;
    float vel;
    uint32_t age;
};

struct material {
    float sample_rate;
    volatile uint8_t source, loop_mode, wave;
    uint32_t noise;
    int16_t wt[WT_TABLES][WT_SIZE];   /* wavetable generate all'avvio (4 KB, RAM) */
    volatile float knob[MAT_PARAM_COUNT];
    volatile float env_knob[ENV_PARAM_COUNT];
    struct material_sample sample;
    struct material_voice voice[MATERIAL_VOICES];
    uint32_t clock;
};

void material_init(struct material *m, float sample_rate);
void material_set_sample(struct material *m, const struct material_sample *s);
void material_note_on(struct material *m, uint8_t note, uint8_t velocity);
void material_note_off(struct material *m, uint8_t note);
void material_all_off(struct material *m);
/* Somma mono delle voci in out (sovrascritto). */
void material_process(struct material *m, float *out, unsigned n);

#endif
