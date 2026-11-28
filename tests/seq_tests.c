/* SPDX-License-Identifier: GPL-3.0-only
 * Verifiche di transport e sequencer: tempi al campione, swing, lunghezza,
 * grani e LFO agganciati alla battuta, retrigger, stop. */
#include "track.h"
#include "ge_util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR 44100
#define FPB 22050.0     /* 120 BPM */
static int16_t buf[SR * 2];
static struct track t;
static int failures;
#define CHECK(c, ...) do { if (c) printf("  ok   "); else { printf("  FAIL "); ++failures; } printf(__VA_ARGS__); printf("\n"); } while (0)

static float L[SR * 5], R[SR * 5];

static void setup(void)
{
    track_init(&t, buf, SR * 2, SR, 3);
    t.mosaic.bpm = 120.0f;
    t.material.source = MATERIAL_SAW;
    t.material.env_knob[ENV_ATTACK] = 0.0f;
    t.material.env_knob[ENV_RELEASE] = 0.0f;
    t.material.env_knob[ENV_SUSTAIN] = 1.0f;
    track_param_set(&t, DEST_WET, 0.0f);          /* solo segnale diretto */
    track_param_set(&t, DEST_S_MIX, 0.0f);
    t.seq.knob[SEQ_GATE] = 0.2f;
}

/* rende a blocchi da 128 come il firmware */
static void render(unsigned frames)
{
    for (unsigned i = 0; i < frames; i += 128) track_render_float(&t, L + i, R + i, NULL, 128);
}

/* attacchi: primo campione non nullo dopo almeno 400 campioni di silenzio */
static unsigned onsets(unsigned *out, unsigned max, unsigned frames)
{
    unsigned c = 0, quiet = 1000;
    for (unsigned i = 0; i < frames && c < max; ++i) {
        if (fabsf(L[i]) > 1e-4f) { if (quiet >= 400) out[c++] = i; quiet = 0; }
        else ++quiet;
    }
    return c;
}

int main(void)
{
    unsigned on[64], n;

    printf("Tempi dei passi\n");
    setup();
    for (int k = 0; k < 16; k += 4) t.seq.on[k] = 1;
    t.seq.play_request = 1;
    render(SR * 4);
    n = onsets(on, 64, SR * 4);
    int ok = n >= 7;
    for (unsigned k = 0; k < n && k < 8; ++k) {
        double exp = k * FPB;                       /* passi 0,4,8,12 = un beat ciascuno */
        if (fabs(on[k] - exp) > 2.0) { ok = 0; printf("     attacco %u a %u, atteso %.0f\n", k, on[k], exp); }
    }
    CHECK(ok, "note sui beat al campione (%u attacchi, primo a %u, secondo a %u)", n, on[0], n > 1 ? on[1] : 0);

    printf("Swing\n");
    setup();
    t.seq.on[0] = t.seq.on[1] = 1;
    t.seq.knob[SEQ_GATE] = 0.0f;
    t.seq.knob[SEQ_LENGTH] = 1.0f / 15.0f;          /* 2 passi */
    t.seq.knob[SEQ_SWING] = 1.0f;                   /* passo dispari spostato di mezzo passo */
    t.seq.play_request = 1;
    render(SR * 2);
    n = onsets(on, 64, SR * 2);
    double e1 = 0.25 * FPB + 0.125 * FPB;
    CHECK(n >= 3 && fabs(on[1] - e1) <= 2.0 && fabs(on[2] - 0.5 * FPB) <= 2.0,
          "passo pari a tempo, dispari in ritardo (%u, atteso %.0f; poi %u, atteso %.0f)", on[1], e1, on[2], 0.5 * FPB);

    printf("Lunghezza\n");
    setup();
    t.seq.on[0] = 1;
    t.seq.knob[SEQ_LENGTH] = 3.0f / 15.0f;          /* 4 passi = 1 beat */
    t.seq.play_request = 1;
    render(SR * 2);
    n = onsets(on, 64, SR * 2);
    CHECK(n >= 4 && fabs((double)on[1] - on[0] - FPB) <= 2.0 && fabs((double)on[3] - on[2] - FPB) <= 2.0,
          "4 passi: il passo 1 si ripete ogni beat (%u attacchi)", n);

    printf("Grani agganciati alla battuta\n");
    setup();
    track_param_set(&t, DEST_WET, 1.0f);
    track_param_set(&t, DEST_RATE, 4.0f / 8.0f);    /* 1/4 */
    track_note(&t, 60, 100);
    render(SR);                                     /* riempie il buffer prima del play */
    t.seq.play_request = 1;
    unsigned spawn_block[16], ns = 0, last = t.mosaic.grains_spawned;
    static float l[128], r[128];
    for (unsigned b = 0; b < (unsigned)(SR * 4 / 128) && ns < 16; ++b) {
        track_render_float(&t, l, r, NULL, 128);
        if (t.mosaic.grains_spawned != last) { spawn_block[ns++] = b; last = t.mosaic.grains_spawned; }
    }
    ok = ns >= 7;
    for (unsigned k = 0; k < ns && k < 8; ++k) {
        unsigned expb = (unsigned)(k * FPB / 128.0);
        if (spawn_block[k] != expb) { ok = 0; printf("     grano %u nel blocco %u, atteso %u\n", k, spawn_block[k], expb); }
    }
    CHECK(ok, "RATE 1/4: un grano su ogni beat (%u grani in 4 s)", ns);

    printf("LFO sincronizzati e retrigger\n");
    setup();
    struct mod *m = &t.mods.m[0];
    m->knob[MOD_P_SHAPE] = (float)MOD_SQUARE / (MOD_SHAPE_COUNT - 1);
    m->knob[MOD_P_RATE] = 3.0f / 8.0f;              /* 1 bar */
    m->knob[MOD_P_DEPTH] = 1.0f;
    m->knob[MOD_P_DEST] = (float)DEST_CUTOFF / (DEST_COUNT - 1);
    m->phase = 0.73f;                               /* fase qualsiasi prima del play */
    track_param_set(&t, DEST_CUTOFF, 0.5f);
    t.seq.play_request = 1;
    render(128);
    float first = track_param_effective(&t, DEST_CUTOFF);
    render((unsigned)(FPB * 2.2));                  /* oltre metà battuta */
    float later = track_param_effective(&t, DEST_CUTOFF);
    CHECK(first > 0.95f && later < 0.05f, "quadra a 1 bar: alta all'inizio della battuta, bassa dopo 2 beat (%.2f / %.2f)", first, later);
    setup();
    m = &t.mods.m[0];
    m->knob[MOD_P_SHAPE] = (float)MOD_SAW_UP / (MOD_SHAPE_COUNT - 1);
    m->knob[MOD_P_RATE] = 3.0f / 8.0f; m->knob[MOD_P_DEPTH] = 1.0f;
    m->knob[MOD_P_DEST] = (float)DEST_CUTOFF / (DEST_COUNT - 1);
    m->retrig = 1;
    track_param_set(&t, DEST_CUTOFF, 0.5f);
    render(SR);
    track_note(&t, 60, 100);
    render(128);
    CHECK(track_param_effective(&t, DEST_CUTOFF) < 0.03f, "retrigger: la sega riparte dal basso alla nota (%.3f)", track_param_effective(&t, DEST_CUTOFF));

    printf("Stop\n");
    setup();
    t.seq.on[0] = 1; t.seq.knob[SEQ_GATE] = 1.0f;
    t.seq.play_request = 1;
    render(1024);
    int sounding = t.seq.sounding >= 0;
    t.seq.play_request = 0;
    render(SR / 2);
    float tail = 0; for (unsigned i = SR / 4; i < SR / 2; ++i) tail = fmaxf(tail, fabsf(L[i]));
    CHECK(sounding && !t.seq.playing && t.seq.sounding < 0 && tail < 1e-3f, "stop: transport fermo e nota spenta (coda %.5f)", tail);

    printf(failures ? "\n%d verifiche FALLITE\n" : "\nTutte le verifiche SEQ superate\n", failures);
    return failures != 0;
}
