/* SPDX-License-Identifier: GPL-3.0-only
 * Test su desktop: rende scenari in WAV usando lo stesso percorso Q23 a
 * blocchi da 128 frame del firmware, e misura il tempo per blocco. */
#include "track.h"
#include "ge_util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SR 44100
#define BLOCK 128
#define BUF_FRAMES (SR * 2)          /* buffer MOSAIC: 2 s mono int16 = 176 KB */

static int16_t mosaic_buf[BUF_FRAMES];
static struct track trk;

/* ---------- WAV 24 bit stereo ---------- */
static FILE *wav_open(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    unsigned char hdr[44] = {0};
    fwrite(hdr, 1, 44, f);
    return f;
}
static void put32(unsigned char *p, uint32_t v) { p[0]=v; p[1]=v>>8; p[2]=v>>16; p[3]=v>>24; }
static void put16(unsigned char *p, uint16_t v) { p[0]=v; p[1]=v>>8; }
static void wav_close(FILE *f, uint32_t frames)
{
    unsigned char h[44];
    uint32_t data = frames * 6;
    memcpy(h, "RIFF", 4); put32(h+4, 36 + data); memcpy(h+8, "WAVEfmt ", 8);
    put32(h+16, 16); put16(h+20, 1); put16(h+22, 2); put32(h+24, SR);
    put32(h+28, SR * 6); put16(h+32, 6); put16(h+34, 24);
    memcpy(h+36, "data", 4); put32(h+40, data);
    fseek(f, 0, SEEK_SET); fwrite(h, 1, 44, f); fclose(f);
}
static void wav_write_q23(FILE *f, const int32_t *q, unsigned frames)
{
    unsigned char b[BLOCK * 6];
    for (unsigned i = 0; i < frames * 2; ++i) {
        int32_t v = q[i];
        b[3*i] = v; b[3*i+1] = v >> 8; b[3*i+2] = v >> 16;
    }
    fwrite(b, 1, frames * 6, f);
}

/* ---------- statistiche ---------- */
struct stats { double peak, sumsq; uint64_t n; int bad; unsigned max_grains; double max_block_us, sum_block_us; uint64_t blocks; };
static void stats_block(struct stats *s, const int32_t *q, unsigned frames)
{
    for (unsigned i = 0; i < frames * 2; ++i) {
        double v = q[i] / 8388608.0;
        if (v != v) s->bad = 1;
        if (fabs(v) > s->peak) s->peak = fabs(v);
        s->sumsq += v * v; s->n++;
    }
    unsigned g = mosaic_active_grains(&trk.mosaic);
    if (g > s->max_grains) s->max_grains = g;
}
static double now_us(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

/* ---------- materiale sintetico "registrato" a 32 kHz ---------- */
#define SMP_RATE 32000
#define SMP_FRAMES (SMP_RATE * 3)
static int16_t sample_data[SMP_FRAMES];
static void make_sample(void)
{
    /* frase: plettrata (Karplus-Strong semplificato) + colpi di rumore */
    const int notes[8] = { 57, 60, 64, 67, 69, 67, 64, 62 };
    uint32_t rng = 12345;
    memset(sample_data, 0, sizeof sample_data);
    for (int k = 0; k < 8; ++k) {
        int start = k * SMP_FRAMES / 8;
        float hz = 440.0f * powf(2.0f, (notes[k] - 69) / 12.0f);
        int period = (int)(SMP_RATE / hz);
        float ring[1024];
        for (int i = 0; i < period; ++i) ring[i] = ge_rand_bi(&rng);
        int idx = 0;
        for (int i = 0; i < SMP_FRAMES / 8; ++i) {
            float y = ring[idx];
            int nx = (idx + 1) % period;
            ring[idx] = 0.497f * (ring[idx] + ring[nx]);
            idx = nx;
            float hit = (i < 600) ? ge_rand_bi(&rng) * (1.0f - i / 600.0f) * 0.4f : 0.0f;
            float v = y * 0.6f + hit;
            sample_data[start + i] = (int16_t)(v * 20000.0f);
        }
    }
}

/* loop di batteria sintetica come "ingresso USB" (stereo Q23) */
static void drum_loop_q23(int32_t *dst, uint64_t frame0, unsigned n, float bpm)
{
    static uint32_t rng = 777;
    double beat = SR * 60.0 / (double)bpm;
    for (unsigned i = 0; i < n; ++i) {
        double t = fmod((double)(frame0 + i), beat * 2) ;
        double tb = fmod((double)(frame0 + i), beat);
        float kick = (tb < 6000) ? sinf(2 * GE_PI * 55.0f * powf((float)(tb / SR), 0.7f) * 3.0f) * expf(-(float)tb / 2500.0f) : 0.0f;
        double ts = t - beat; /* rullante sul 2 */
        float snare = (ts >= 0 && ts < 5000) ? ge_rand_bi(&rng) * expf(-(float)ts / 1500.0f) * 0.6f : 0.0f;
        double th = fmod((double)(frame0 + i), beat / 2);
        float hat = (th < 1200) ? ge_rand_bi(&rng) * expf(-(float)th / 300.0f) * 0.2f : 0.0f;
        float v = (kick * 0.8f + snare + hat) * 0.7f;
        int32_t q = (int32_t)(v * 8388607.0f);
        dst[2*i] = q; dst[2*i+1] = q;
    }
}

/* ---------- scenari ---------- */
typedef void (*event_fn)(double t_sec, uint64_t frame);
static double cur_t_prev;

static void run(const char *name, double seconds, event_fn ev, int use_ext, struct stats *st)
{
    char path[256];
    snprintf(path, sizeof path, "out/%s.wav", name);
    FILE *f = wav_open(path);
    int32_t out[BLOCK * 2], ext[BLOCK * 2];
    uint64_t total = (uint64_t)(seconds * SR), frame = 0;
    memset(st, 0, sizeof *st);
    cur_t_prev = -1;
    while (frame < total) {
        ev((double)frame / SR, frame);
        track_capture_base(&trk);   /* i test scrivono i knob del motore */
        if (use_ext) drum_loop_q23(ext, frame, BLOCK, trk.mosaic.bpm);
        double t0 = now_us();
        track_render_q23(&trk, out, use_ext ? ext : NULL, BLOCK);
        double dt = now_us() - t0;
        if (dt > st->max_block_us) st->max_block_us = dt;
        st->sum_block_us += dt; st->blocks++;
        stats_block(st, out, BLOCK);
        wav_write_q23(f, out, BLOCK);
        frame += BLOCK;
    }
    wav_close(f, (uint32_t)frame);
    printf("%-26s picco %.3f  RMS %.3f  grani max %2u  spawn %u  scartati %u  blocco medio %.1f us (max %.1f)  %s\n",
           name, st->peak, sqrt(st->sumsq / st->n), st->max_grains,
           trk.mosaic.grains_spawned, trk.mosaic.grains_dropped,
           st->sum_block_us / st->blocks, st->max_block_us, st->bad ? "NaN!" : "ok");
}

static void run_mod(const char *name, double seconds, event_fn ev, struct stats *st)
{
    char path[256];
    snprintf(path, sizeof path, "out/%s.wav", name);
    FILE *f = wav_open(path);
    int32_t out[BLOCK * 2];
    uint64_t total = (uint64_t)(seconds * SR), frame = 0;
    memset(st, 0, sizeof *st);
    cur_t_prev = -1;
    while (frame < total) {
        ev((double)frame / SR, frame);
        track_render_q23(&trk, out, NULL, BLOCK);
        stats_block(st, out, BLOCK);
        wav_write_q23(f, out, BLOCK);
        frame += BLOCK;
    }
    wav_close(f, (uint32_t)frame);
    printf("%-26s picco %.3f  RMS %.3f  %s\n", name, st->peak, sqrt(st->sumsq / st->n), st->bad ? "NaN!" : "ok");
}

static int crossed(double t, double at) { int r = cur_t_prev < at && t >= at; return r; }
#define AT(x) crossed(t, (x))

/* 1) accordi di sega, granulare che segue la scrittura con spray */
static void ev_saw(double t, uint64_t fr)
{
    (void)fr;
    static const uint8_t ch[4][3] = { {48,55,63}, {46,53,62}, {44,51,60}, {43,50,59} };
    for (int c = 0; c < 4; ++c) {
        if (AT(c * 2.4)) {
            if (c) for (int k = 0; k < 3; ++k) material_note_off(&trk.material, ch[c-1][k]);
            for (int k = 0; k < 3; ++k) material_note_on(&trk.material, ch[c][k], 100);
        }
    }
    cur_t_prev = t;
}

/* 2) sample, LOCK dopo 3 s, poi scansione di POSITION con PATTERN su scala */
static void ev_lock(double t, uint64_t fr)
{
    (void)fr;
    struct mosaic *m = &trk.mosaic;
    static const uint8_t mel[6] = { 57, 60, 57, 64, 62, 60 };
    for (int k = 0; k < 6; ++k)
        if (AT(k * 0.5)) { material_note_off(&trk.material, mel[(k+5)%6]); material_note_on(&trk.material, mel[k], 110); }
    if (AT(3.0)) { m->locked = 1; m->scan_mode = MOSAIC_SCAN_POSITION; }
    if (t >= 3.0) m->knob[MOSAIC_SCAN] = 0.1f + 0.8f * (float)((t - 3.0) / 7.0); /* lenta scansione */
    cur_t_prev = t;
}

/* 3) eco ritmica DELAY SYNC con WARP */
static void ev_delay(double t, uint64_t fr)
{
    (void)fr;
    static const uint8_t mel[8] = { 60, 63, 67, 70, 72, 70, 67, 63 };
    for (int k = 0; k < 16; ++k)
        if (AT(k * 0.3)) { material_note_off(&trk.material, mel[(k+7)%8]); material_note_on(&trk.material, mel[k%8], 100); }
    if (AT(4.8)) material_all_off(&trk.material);
    cur_t_prev = t;
}

/* 4) ingresso USB (loop di batteria) congelato in nuvola ambient */
static void ev_usb(double t, uint64_t fr)
{
    (void)fr;
    struct mosaic *m = &trk.mosaic;
    if (AT(4.0)) { m->locked = 1; trk.input_gain = 0.0f; }
    cur_t_prev = t;
}

/* 6) catena FX: sweep del filtro passa-basso, delay e riverbero */
static void ev_fx(double t, uint64_t fr)
{
    (void)fr;
    static const uint8_t mel[8] = { 57, 60, 64, 67, 69, 67, 64, 60 };
    for (int k = 0; k < 20; ++k)
        if (AT(k * 0.55)) { material_note_off(&trk.material, mel[(k+7)%8]); material_note_on(&trk.material, mel[k%8], 105); }
    if (AT(11.0)) material_all_off(&trk.material);
    float x = (float)(t / 11.0); if (x > 1) x = 1;
    trk.fx.knob[FX_CUTOFF] = 0.45f + 0.5f * (0.5f - 0.5f * cosf(x * 2 * GE_PI));
    cur_t_prev = t;
}

/* 7) LFO: SCAN casuale morbido, CUTOFF sinusoidale, PITCH a gradini S&H */
static void ev_lfo(double t, uint64_t fr)
{
    (void)fr;
    if (AT(0.0)) { material_note_on(&trk.material, 48, 100); material_note_on(&trk.material, 55, 90); material_note_on(&trk.material, 63, 90); }
    if (AT(12.0)) material_all_off(&trk.material);
    cur_t_prev = t;
}

static void ev_none(double t, uint64_t fr) { (void)fr; cur_t_prev = t; }

/* 5) stress: densità massima per il conteggio CPU */
static void ev_stress(double t, uint64_t fr)
{
    (void)fr;
    if (AT(0.0)) for (int k = 0; k < 8; ++k) material_note_on(&trk.material, (uint8_t)(48 + k * 3), 90);
    cur_t_prev = t;
}

static void reset(uint32_t seed)
{
    track_init(&trk, mosaic_buf, BUF_FRAMES, SR, seed);
}

int main(void)
{
    struct stats st;
    make_sample();
    struct material_sample smp = { sample_data, SMP_FRAMES, SMP_RATE, 60 };

    reset(1);
    trk.mosaic.bpm = 100;
    trk.material.env_knob[ENV_ATTACK] = 0.3f;
    trk.material.env_knob[ENV_RELEASE] = 0.5f;
    trk.mosaic.knob[MOSAIC_RATE] = 6.0f / 8.0f;     /* 1/16 */
    trk.mosaic.knob[MOSAIC_SIZE] = 0.45f;           /* ~0.17 beat */
    trk.mosaic.knob[MOSAIC_SPRAY] = 0.35f;
    trk.mosaic.knob[MOSAIC_SCAN] = 0.65f;           /* STRETCH 0.6x */
    run("01_saw_stretch_spray", 10.0, ev_saw, 0, &st);

    reset(2);
    trk.mosaic.bpm = 110;
    trk.material.source = MATERIAL_SAMPLE;
    material_set_sample(&trk.material, &smp);
    trk.material.env_knob[ENV_RELEASE] = 0.45f;
    trk.mosaic.knob[MOSAIC_RATE] = 7.0f / 8.0f;     /* 1/32 */
    trk.mosaic.knob[MOSAIC_SIZE] = 0.5f;            /* 1/4 beat */
    trk.mosaic.knob[MOSAIC_CONTOUR] = 0.1f;         /* rampa discendente: percussivo */
    trk.mosaic.knob[MOSAIC_PATTERN] = 0.6f;
    trk.mosaic.scale = GE_SCALE_PENTA_MINOR;
    trk.mosaic.spray_mode = MOSAIC_SPRAY_RANDOM;
    trk.mosaic.knob[MOSAIC_SPRAY] = 0.15f;
    run("02_sample_lock_pattern", 10.0, ev_lock, 0, &st);

    reset(3);
    trk.mosaic.bpm = 100;
    trk.material.source = MATERIAL_SAMPLE;
    material_set_sample(&trk.material, &smp);
    trk.mosaic.scan_mode = MOSAIC_SCAN_DELAY_SYNC;
    trk.mosaic.knob[MOSAIC_SCAN] = 5.0f / 8.0f;     /* eco a 1/8 */
    trk.mosaic.knob[MOSAIC_RATE] = 6.0f / 8.0f;     /* 1/16 */
    trk.mosaic.knob[MOSAIC_SIZE] = 0.55f;
    trk.mosaic.spray_mode = MOSAIC_SPRAY_WARP;
    trk.mosaic.knob[MOSAIC_SPRAY] = 0.3f;
    trk.mosaic.wet_mode = MOSAIC_WET_SEND;
    trk.mosaic.knob[MOSAIC_WET] = 0.7f;
    run("03_delay_sync_warp", 9.0, ev_delay, 0, &st);

    reset(4);
    trk.mosaic.bpm = 96;
    trk.material.knob[MAT_LEVEL] = 0.0f;            /* solo ingresso esterno */
    trk.input_gain = 1.0f;
    trk.mosaic.rate_mode = MOSAIC_RATE_FREE;
    trk.mosaic.knob[MOSAIC_RATE] = 0.62f;           /* ~25 Hz */
    trk.mosaic.knob[MOSAIC_SIZE] = 0.82f;           /* ~1.5 beat */
    trk.mosaic.knob[MOSAIC_PITCH] = 0.75f;          /* +12 */
    trk.mosaic.scan_mode = MOSAIC_SCAN_STRETCH;
    trk.mosaic.knob[MOSAIC_SCAN] = 0.55f;           /* 0.2x: stiramento lento */
    trk.mosaic.knob[MOSAIC_SPRAY] = 0.8f;
    trk.mosaic.knob[MOSAIC_WET] = 0.85f;
    run("04_usb_freeze_cloud", 12.0, ev_usb, 1, &st);

    reset(6);
    trk.mosaic.bpm = 100;
    trk.material.source = MATERIAL_SAMPLE;
    material_set_sample(&trk.material, &smp);
    trk.mosaic.knob[MOSAIC_RATE] = 7.0f / 8.0f;
    trk.mosaic.knob[MOSAIC_SIZE] = 0.6f;
    trk.mosaic.knob[MOSAIC_SPRAY] = 0.35f;
    trk.mosaic.knob[MOSAIC_PATTERN] = 0.3f;
    trk.mosaic.scale = GE_SCALE_PENTA_MINOR;
    trk.fx.knob[FX_FMIX] = 1.0f; trk.fx.knob[FX_RESO] = 0.55f; trk.fx.knob[FX_FDRIVE] = 0.3f;
    trk.fx.knob[FX_CMIX] = 0.5f; trk.fx.knob[FX_DRIVE] = 0.35f; trk.fx.knob[FX_TONE] = 0.45f;
    trk.fx.knob[FX_SMIX] = 0.45f; trk.fx.knob[FX_VERB] = 0.65f; trk.fx.knob[FX_FEEDBACK] = 0.45f;
    trk.fx.knob[FX_TIME] = 4.0f / 5.0f;             /* 1/8 puntato */
    run("06_fx_filtro_delay_riverbero", 15.0, ev_fx, 0, &st);

    reset(7);
    trk.mosaic.bpm = 96;
    trk.material.env_knob[ENV_ATTACK] = 0.5f; trk.material.env_knob[ENV_RELEASE] = 0.6f;
    trk.mosaic.knob[MOSAIC_RATE] = 7.0f / 8.0f; trk.mosaic.knob[MOSAIC_SIZE] = 0.55f;
    trk.mosaic.knob[MOSAIC_SPRAY] = 0.25f; trk.mosaic.scale = GE_SCALE_PENTA_MINOR;
    trk.fx.knob[FX_FMIX] = 1.0f; trk.fx.knob[FX_RESO] = 0.6f; trk.fx.knob[FX_CUTOFF] = 0.62f;
    trk.fx.knob[FX_SMIX] = 0.4f; trk.fx.knob[FX_VERB] = 0.6f;
    track_capture_base(&trk);
    struct mod *l1 = &trk.mods.m[0], *l2 = &trk.mods.m[1], *l3 = &trk.mods.m[2];
    l1->knob[MOD_P_SHAPE] = 1.0f; l1->knob[MOD_P_RATE] = 4.0f/8; l1->knob[MOD_P_DEPTH] = 0.9f; l1->knob[MOD_P_DEST] = (float)DEST_SCAN/(DEST_COUNT-1);
    l2->knob[MOD_P_SHAPE] = 0.0f; l2->knob[MOD_P_RATE] = 3.0f/8; l2->knob[MOD_P_DEPTH] = 0.85f; l2->knob[MOD_P_DEST] = (float)DEST_CUTOFF/(DEST_COUNT-1);
    l3->knob[MOD_P_SHAPE] = 5.0f/6; l3->knob[MOD_P_RATE] = 5.0f/8; l3->knob[MOD_P_DEPTH] = 0.7f; l3->knob[MOD_P_DEST] = (float)DEST_PITCH/(DEST_COUNT-1);
    run_mod("07_lfo_scan_cutoff_pitch", 15.0, ev_lfo, &st);

    reset(8);   /* 8) sequencer: pattern a 16 passi con swing, grani a tempo, LFO in retrigger */
    trk.mosaic.bpm = 104;
    trk.material.source = MATERIAL_SAMPLE;
    material_set_sample(&trk.material, &smp);
    trk.material.env_knob[ENV_RELEASE] = 0.35f;
    trk.mosaic.knob[MOSAIC_RATE] = 6.0f / 8.0f;     /* 1/16, agganciato */
    trk.mosaic.knob[MOSAIC_SIZE] = 0.5f;
    trk.mosaic.knob[MOSAIC_CONTOUR] = 0.2f;
    trk.mosaic.knob[MOSAIC_PATTERN] = 0.35f;
    trk.mosaic.scale = GE_SCALE_PENTA_MINOR;
    trk.fx.knob[FX_FMIX] = 1.0f; trk.fx.knob[FX_RESO] = 0.5f; trk.fx.knob[FX_CUTOFF] = 0.7f;
    trk.fx.knob[FX_SMIX] = 0.35f; trk.fx.knob[FX_VERB] = 0.5f; trk.fx.knob[FX_FEEDBACK] = 0.4f;
    trk.fx.knob[FX_TIME] = 4.0f / 5.0f;
    track_capture_base(&trk);
    {
        static const int8_t pat[16] = { 57, -1, 60, -1, 64, 57, -1, 67, 69, -1, 67, 64, -1, 62, 60, -1 };
        for (int k = 0; k < 16; ++k) if (pat[k] >= 0) { trk.seq.on[k] = 1; trk.seq.note[k] = (uint8_t)pat[k]; }
        trk.seq.knob[SEQ_GATE] = 0.6f; trk.seq.knob[SEQ_SWING] = 0.35f;
        struct mod *lf = &trk.mods.m[0];
        lf->knob[MOD_P_SHAPE] = 3.0f / 6; lf->knob[MOD_P_RATE] = 6.0f / 8; lf->knob[MOD_P_DEPTH] = 0.85f;
        lf->knob[MOD_P_DEST] = (float)DEST_CUTOFF / (DEST_COUNT - 1); lf->retrig = 1;
        trk.seq.play_request = 1;
    }
    run_mod("08_seq_pattern_swing", 14.0, ev_none, &st);

    reset(5);
    trk.mosaic.bpm = 120;
    trk.mosaic.rate_mode = MOSAIC_RATE_FREE;
    trk.mosaic.knob[MOSAIC_RATE] = 1.0f;            /* 256 grani/s */
    trk.mosaic.knob[MOSAIC_SIZE] = 0.7f;            /* ~0.5 s -> >64 sovrapposti */
    trk.mosaic.knob[MOSAIC_SPRAY] = 1.0f;
    trk.fx.knob[FX_FMIX] = 1.0f; trk.fx.knob[FX_CMIX] = 1.0f; trk.fx.knob[FX_SMIX] = 1.0f; /* caso peggiore CPU */
    run("05_stress_64_grani_fx", 6.0, ev_stress, 0, &st);
    printf("\nbudget per blocco a 44.1 kHz: %.0f us. RAM: buffer %u KB, struct track %zu B\n",
           BLOCK * 1e6 / SR, (unsigned)(sizeof mosaic_buf / 1024), sizeof trk);
    return 0;
}
