/* SPDX-License-Identifier: GPL-3.0-only
 * Modulatori: 4 LFO per traccia, calcolati una volta per blocco (128 frame,
 * ~2,9 ms). Ogni LFO sposta un parametro attorno al valore impostato dal
 * knob, senza toccarlo: il knob resta il "centro" della modulazione. */
#ifndef MOD_H
#define MOD_H

#include <stdint.h>

#define MOD_COUNT 4

enum mod_shape { MOD_SINE, MOD_TRIANGLE, MOD_SAW_UP, MOD_SAW_DOWN, MOD_SQUARE,
                 MOD_SAMPLE_HOLD, MOD_SMOOTH_RANDOM, MOD_SHAPE_COUNT };
/* Pagina LFO: SHAPE RATE DEPTH DEST */
enum mod_param { MOD_P_SHAPE, MOD_P_RATE, MOD_P_DEPTH, MOD_P_DEST, MOD_PARAM_COUNT };
enum mod_rate_mode { MOD_SYNC, MOD_FREE };

/* Destinazioni (0 = nessuna). L'ordine è anche l'indice dei valori base
 * della traccia: MOSAIC 8, MATERIAL 5, FX 12. */
enum mod_dest {
    DEST_NONE = 0,
    DEST_PITCH, DEST_RATE, DEST_SIZE, DEST_CONTOUR,
    DEST_SCAN, DEST_SPRAY, DEST_PATTERN, DEST_WET,
    DEST_M_PITCH, DEST_M_START, DEST_M_LENGTH, DEST_M_LEVEL, DEST_M_LOOP,
    DEST_CUTOFF, DEST_RESO, DEST_F_DRIVE, DEST_F_MIX,
    DEST_DRIVE, DEST_TONE, DEST_CRUSH, DEST_C_MIX,
    DEST_TIME, DEST_FEEDBACK, DEST_VERB, DEST_S_MIX,
    DEST_COUNT
};
#define MOD_DIVS 9

struct mod {
    volatile float knob[MOD_PARAM_COUNT];
    volatile uint8_t rate_mode;
    volatile uint8_t retrig;   /* 1 = riparte da capo a ogni nota */
    float phase;           /* 0..1 */
    float value;           /* -1..1, ultimo valore */
    float rnd_a, rnd_b;    /* casuale: valore precedente e successivo */
};

struct mod_bank {
    struct mod m[MOD_COUNT];
    float sample_rate;
    uint32_t rng;
};

void mod_init(struct mod_bank *b, float sample_rate, uint32_t seed);
/* Avanza di n frame e accumula gli spostamenti (-0.5..+0.5 per LFO a
 * profondità piena) in offset[DEST_COUNT], azzerato qui. */
void mod_process(struct mod_bank *b, float bpm, float beat, unsigned n, float *offset);
/* beat >= 0: transport in corsa, gli LFO SYNC senza retrigger seguono la
 * battuta; beat < 0: corrono liberi. */
void mod_note_on(struct mod_bank *b);   /* retrigger degli LFO che lo chiedono */

unsigned mod_shape(const struct mod *m);
unsigned mod_dest(const struct mod *m);
unsigned mod_division(const struct mod *m);
float mod_rate_hz(const struct mod *m, float bpm);
float mod_depth(const struct mod *m);   /* -1..1 */

extern const char *const mod_shape_name[MOD_SHAPE_COUNT];
extern const char *const mod_dest_name[DEST_COUNT];
extern const char *const mod_division_name[MOD_DIVS];

#endif
