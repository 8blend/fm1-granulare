/* SPDX-License-Identifier: GPL-3.0-only
 * Catena effetti dopo MOSAIC: FILTER -> COLOR -> SPACE (stereo).
 * Con MIX a zero ogni stadio viene saltato (nessun costo CPU).
 *
 * RAM: delay 32 KB (mono a metà banda, due prese = ping-pong) +
 *      riverbero ~12 KB (FDN a 4 linee int16). */
#ifndef FX_H
#define FX_H

#include <stdint.h>

#ifndef FX_DELAY_HALF_FRAMES
#if defined(__has_include)
#if __has_include("fm1.h") && !defined(FM1_HOST_TEST)
/* Sul dispositivo: delay corto per lasciare RAM al sistema (test v0.8) */
#define FX_DELAY_HALF_FRAMES 4096    /* ~0.18 s totali (8 KB) */
#endif
#endif
#endif
#ifndef FX_DELAY_HALF_FRAMES
#define FX_DELAY_HALF_FRAMES 16384   /* campioni a metà frequenza: ~0.74 s totali (32 KB) */
#endif
#define FX_VERB_LINES 4
#define FX_VERB_TOTAL 5752           /* somma delle lunghezze delle linee */
#define FX_AP_TOTAL 521

/* Pagina FILTER */
enum { FX_CUTOFF, FX_RESO, FX_FDRIVE, FX_FMIX,
/* Pagina COLOR */
       FX_DRIVE, FX_TONE, FX_CRUSH, FX_CMIX,
/* Pagina SPACE */
       FX_TIME, FX_FEEDBACK, FX_VERB, FX_SMIX,
       FX_PARAM_COUNT };

enum fx_filter_mode { FX_LP, FX_BP, FX_HP, FX_FILTER_MODE_COUNT };
enum fx_color_mode  { FX_SOFT, FX_FOLD, FX_COLOR_MODE_COUNT };
enum fx_time_mode   { FX_TIME_SYNC, FX_TIME_FREE };

#define FX_DELAY_DIVS 6

struct fx {
    float sample_rate;
    volatile float knob[FX_PARAM_COUNT];
    volatile uint8_t filter_mode, color_mode, time_mode;
    volatile float bpm;

    /* FILTER: SVF TPT stereo */
    float ic1[2], ic2[2], cutoff_smooth;
    /* COLOR */
    float tone_lp[2], hold[2];
    uint32_t hold_count;
    /* SPACE: delay */
    int16_t delay[FX_DELAY_HALF_FRAMES];
    uint32_t dw;                 /* testina (metà frequenza) */
    float dpair, dtime_smooth, dlp[2];
    uint8_t dphase;
    /* SPACE: riverbero */
    int16_t verb[FX_VERB_TOTAL];
    int16_t ap[FX_AP_TOTAL];
    uint16_t vpos[FX_VERB_LINES], appos[2];
    float vdamp[FX_VERB_LINES];
};

void fx_init(struct fx *f, float sample_rate);
void fx_process(struct fx *f, float *l, float *r, unsigned n);

/* Per la UI */
float fx_cutoff_hz(const struct fx *f);
float fx_delay_seconds(const struct fx *f);
unsigned fx_delay_division(const struct fx *f);
extern const char *const fx_delay_div_name[FX_DELAY_DIVS];

#endif
