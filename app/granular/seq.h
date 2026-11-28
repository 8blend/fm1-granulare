/* SPDX-License-Identifier: GPL-3.0-only
 * Transport e sequencer a 16 passi (1/16) della traccia.
 * I tasti bianchi 01–16 dell'FM-1 sono i passi. Gli eventi cadono al
 * campione esatto: la traccia spezza il blocco audio sui confini dei passi. */
#ifndef SEQ_H
#define SEQ_H

#include <stdint.h>

#define SEQ_STEPS 16
#define SEQ_WRAP_BEATS 64.0f   /* la posizione si riavvolge ogni 16 battute */

/* Pagina SEQ: LENGTH GATE NOTE SWING */
enum seq_param { SEQ_LENGTH, SEQ_GATE, SEQ_NOTE, SEQ_SWING, SEQ_PARAM_COUNT };

struct seq {
    volatile uint8_t on[SEQ_STEPS];
    volatile uint8_t note[SEQ_STEPS];
    volatile uint8_t vel[SEQ_STEPS];
    volatile float knob[SEQ_PARAM_COUNT];
    volatile uint8_t selected;      /* passo in modifica (UI) */
    volatile uint8_t play_request;  /* 1 = avvia, 0 = ferma (scritto dalla UI) */

    /* stato del transport (solo ISR audio) */
    uint8_t playing;
    float beat;                     /* posizione in beat, 0..SEQ_WRAP_BEATS */
    uint32_t step_count;            /* passi suonati dall'avvio */
    int8_t current;                 /* passo corrente, -1 = fermo */
    float nominal_beat;             /* inizio del passo senza swing */
    float next_step_beat;
    float gate_off_beat;
    int16_t sounding;               /* nota accesa dal sequencer, -1 = nessuna */
};

void seq_init(struct seq *s);
unsigned seq_length(const struct seq *s);
float seq_gate(const struct seq *s);     /* 0.1 .. 1 della durata del passo */
float seq_swing(const struct seq *s);    /* 0 .. 0.5 di passo (50%..75%) */

#endif
