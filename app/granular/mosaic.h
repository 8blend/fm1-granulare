/* SPDX-License-Identifier: GPL-3.0-only
 * MOSAIC-like: processore granulare ritmico su buffer circolare mono.
 *
 * Ispirato al comportamento descritto nel manuale pubblico del Torso S-4
 * (nessun codice originale). L'ingresso viene scritto di continuo nel
 * buffer finché non è attivo LOCK; i grani leggono dal buffer e vengono
 * distribuiti nel campo stereo.
 *
 * Tutti i parametri "knob" sono normalizzati 0..1 e vengono letti una volta
 * per blocco: il task di controllo può scriverli senza lock (float a 32 bit
 * allineati sono scritture atomiche sul PI32v2). */
#ifndef MOSAIC_H
#define MOSAIC_H

#include <stdint.h>

#ifndef MOSAIC_MAX_GRAINS
#define MOSAIC_MAX_GRAINS 64
#endif
#define MOSAIC_PATTERN_STEPS 16

/* Divisioni musicali condivise da RATE e DELAY SYNC (dalla più lenta). */
enum mosaic_division {
    MOSAIC_DIV_4_1, MOSAIC_DIV_2_1, MOSAIC_DIV_1_1, MOSAIC_DIV_1_2,
    MOSAIC_DIV_1_4, MOSAIC_DIV_1_8, MOSAIC_DIV_1_16, MOSAIC_DIV_1_32,
    MOSAIC_DIV_1_64, MOSAIC_DIV_COUNT
};

enum mosaic_rate_mode  { MOSAIC_RATE_SYNC, MOSAIC_RATE_FREE };
enum mosaic_scan_mode  { MOSAIC_SCAN_STRETCH, MOSAIC_SCAN_POSITION,
                         MOSAIC_SCAN_DELAY_SYNC, MOSAIC_SCAN_DELAY_FREE,
                         MOSAIC_SCAN_MODE_COUNT };
enum mosaic_spray_mode { MOSAIC_SPRAY_RANDOM, MOSAIC_SPRAY_RANDOM_MONO,
                         MOSAIC_SPRAY_WARP, MOSAIC_SPRAY_WARP_MONO,
                         MOSAIC_SPRAY_MODE_COUNT };
enum mosaic_wet_mode   { MOSAIC_WET_MIX, MOSAIC_WET_SEND };

/* Pagina 1: PITCH RATE SIZE CONTOUR — Pagina 2: SCAN SPRAY PATTERN WET */
enum mosaic_param {
    MOSAIC_PITCH, MOSAIC_RATE, MOSAIC_SIZE, MOSAIC_CONTOUR,
    MOSAIC_SCAN, MOSAIC_SPRAY, MOSAIC_PATTERN, MOSAIC_WET,
    MOSAIC_PARAM_COUNT
};

/* Campioni del buffer. Sul dispositivo: mu-law a 8 bit (G.711), doppia durata
 * a parità di RAM; su PC (test, simulatore): int16. */
#ifndef MOSAIC_ULAW
#if defined(__has_include)
#if __has_include("fm1.h") && !defined(FM1_HOST_TEST)
#define MOSAIC_ULAW 1
#endif
#endif
#endif
#if MOSAIC_ULAW
/* Il buffer è un'area di byte letta in due modi (QUALITÀ, dal pannello):
 * LO-FI = 1 byte mu-law per campione (durata piena), HI-FI = int16 (metà durata). */
typedef uint8_t mosaic_sample_t;
extern int16_t mosaic_ulaw_dec[256];
static inline __attribute__((always_inline)) uint8_t mosaic_ulaw_enc(int pcm)
{
    int sign = (pcm >> 8) & 0x80, e = 7, mask = 0x4000;
    if (sign) pcm = -pcm;
    if (pcm > 32635) pcm = 32635;
    pcm += 0x84;
    while (e > 0 && !(pcm & mask)) { --e; mask >>= 1; }
    return (uint8_t)~(sign | (e << 4) | ((pcm >> (e + 3)) & 0x0f));
}
#else
typedef int16_t mosaic_sample_t;
#endif

struct mosaic_grain {
    float pos;        /* posizione di lettura assoluta nel buffer (frame) */
    float inc;        /* passo di lettura (rapporto di pitch, segno = verso) */
    float phase;      /* 0..1 avanzamento nell'inviluppo */
    float phase_inc;
    float peak;       /* punto di picco dell'inviluppo (da CONTOUR) */
    float gain_l, gain_r;
    uint8_t active;
};

struct mosaic {
    /* buffer circolare (allocato dal chiamante: RAM interna su FM-1) */
    mosaic_sample_t *buf;
    uint32_t len;     /* frame */
    uint32_t write;   /* testina di scrittura */
    uint32_t filled;  /* frame validi scritti (satura a len) */
    uint32_t capacity;          /* elementi mosaic_sample_t del buffer */
    volatile uint8_t hifi, hifi_request;   /* QUALITÀ: 1 = 16 bit (solo con MOSAIC_ULAW) */
    float sample_rate;

    /* parametri utente 0..1 */
    volatile float knob[MOSAIC_PARAM_COUNT];
    volatile uint8_t rate_mode, scan_mode, spray_mode, wet_mode, scale;
    volatile uint8_t locked;
    volatile float bpm;
    float sync_beat;            /* >= 0: transport in corsa, RATE agganciato alla battuta */

    /* stato interno */
    struct mosaic_grain grain[MOSAIC_MAX_GRAINS];
    float spawn_timer;          /* frame al prossimo grano */
    float stretch_age;          /* età (frame dietro la testina) per STRETCH */
    float warp_value, warp_target, warp_timer;
    float warp_pan, warp_pan_target;
    float smooth_gain;          /* compensazione di sovrapposizione */
    uint32_t rng;
    uint8_t pattern_step;
    int8_t pattern[MOSAIC_PATTERN_STEPS]; /* semitoni pseudo-casuali */
    uint32_t grains_spawned, grains_dropped; /* diagnostica */
};

/* lettura/scrittura di un campione del buffer, nella qualità attuale */
static inline __attribute__((always_inline)) int mosaic_get(const struct mosaic *m, uint32_t i)
{
#if MOSAIC_ULAW
    return m->hifi ? ((const int16_t *)(const void *)m->buf)[i] : mosaic_ulaw_dec[m->buf[i]];
#else
    return m->buf[i];
#endif
}
static inline __attribute__((always_inline)) void mosaic_put(struct mosaic *m, uint32_t i, int pcm)
{
#if MOSAIC_ULAW
    if (m->hifi) ((int16_t *)(void *)m->buf)[i] = (int16_t)pcm;
    else m->buf[i] = mosaic_ulaw_enc(pcm);
#else
    m->buf[i] = (mosaic_sample_t)pcm;
#endif
}
/* QUALITÀ (task di controllo): 1 = HI-FI 16 bit, metà durata. Il cambio svuota il buffer. */
void mosaic_set_hifi(struct mosaic *m, unsigned on);

/* buf/len: memoria del buffer (int16). seed: rende PATTERN unico per istanza. */
void mosaic_init(struct mosaic *m, mosaic_sample_t *buf, uint32_t len,
                 float sample_rate, uint32_t seed);

/* Elabora n frame. in: mono. out_l/out_r: stereo (sovrascritti).
 * Il dry viene preso dall'ingresso secondo la modalità WET. */
void mosaic_process(struct mosaic *m, const float *in,
                    float *out_l, float *out_r, unsigned n);

/* Valori leggibili per la UI (etichette a schermo). */
float mosaic_pitch_semitones(const struct mosaic *m);
float mosaic_size_beats(const struct mosaic *m);
unsigned mosaic_rate_division(const struct mosaic *m);
float mosaic_rate_free_hz(const struct mosaic *m);
unsigned mosaic_active_grains(const struct mosaic *m);

/* Durata in beat di ogni divisione (1 beat = 1/4). */
extern const float mosaic_division_beats[MOSAIC_DIV_COUNT];
extern const char *const mosaic_division_name[MOSAIC_DIV_COUNT];

#endif
