/* SPDX-License-Identifier: GPL-3.0-only
 * Verifiche della catena FX: filtro, tempi del delay, riverbero, stabilità. */
#include "fx.h"
#include "ge_util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR 44100
static struct fx f;
static int failures;
#define CHECK(c, ...) do { if (c) printf("  ok   "); else { printf("  FAIL "); ++failures; } printf(__VA_ARGS__); printf("\n"); } while (0)

static float L[SR * 6 + 128], R[SR * 6 + 128];

static double sine_gain(float hz)
{
    unsigned n = SR;
    for (unsigned i = 0; i < n; ++i) L[i] = R[i] = 0.25f * (float)sin(2 * M_PI * hz * i / SR);
    for (unsigned i = 0; i < n; i += 128) fx_process(&f, L + i, R + i, 128);
    double e = 0;
    for (unsigned i = n / 2; i < n; ++i) e += (double)L[i] * L[i];
    double rms = sqrt(e / (n / 2));
    return 20 * log10(rms / (0.25 / sqrt(2.0)));
}

static void process_all(unsigned n)
{
    for (unsigned i = 0; i < n; i += 128) fx_process(&f, L + i, R + i, 128);
}

static unsigned argmax(const float *x, unsigned from, unsigned to)
{
    unsigned best = from;
    for (unsigned i = from; i < to; ++i) if (fabsf(x[i]) > fabsf(x[best])) best = i;
    return best;
}

int main(void)
{
    printf("FILTER\n");
    fx_init(&f, SR);
    f.knob[FX_FMIX] = 1.0f; f.knob[FX_RESO] = 0.0f;
    f.knob[FX_CUTOFF] = (float)(log2(500.0 / 20.0) / 10.0);   /* 500 Hz */
    f.cutoff_smooth = f.knob[FX_CUTOFF] * 10.0f;
    double lo = sine_gain(100.0f), hi = sine_gain(5000.0f);
    CHECK(lo > -1.5, "LP 500 Hz: 100 Hz passa (%.1f dB)", lo);
    CHECK(hi < -30.0, "LP 500 Hz: 5 kHz attenuato (%.1f dB)", hi);
    fx_init(&f, SR);
    f.knob[FX_FMIX] = 1.0f; f.knob[FX_RESO] = 0.0f; f.filter_mode = FX_HP;
    f.knob[FX_CUTOFF] = (float)(log2(2000.0 / 20.0) / 10.0);
    f.cutoff_smooth = f.knob[FX_CUTOFF] * 10.0f;
    lo = sine_gain(100.0f); hi = sine_gain(10000.0f);
    CHECK(lo < -40.0, "HP 2 kHz: 100 Hz attenuato (%.1f dB)", lo);
    CHECK(hi > -1.5, "HP 2 kHz: 10 kHz passa (%.1f dB)", hi);

    printf("SPACE: delay\n");
    fx_init(&f, SR);
    f.bpm = 120.0f; f.knob[FX_SMIX] = 1.0f; f.knob[FX_VERB] = 0.0f; f.knob[FX_FEEDBACK] = 0.0f;
    f.knob[FX_TIME] = 3.0f / 5.0f;                              /* 1/8 = 0.25 s */
    memset(L, 0, sizeof L); memset(R, 0, sizeof R);
    L[100] = R[100] = 1.0f;
    process_all(SR);
    unsigned el = argmax(L, 1000, SR), er = argmax(R, 1000, SR);
    CHECK(abs((int)el - (100 + 11025)) <= 4, "eco sinistra a 1/8 (%u, atteso %u)", el, 100 + 11025);
    CHECK(abs((int)er - (100 + 22050)) <= 4, "eco destra a 2/8 (%u, atteso %u)", er, 100 + 22050);
    CHECK(fabs(fx_delay_seconds(&f) - 0.25) < 1e-4, "tempo sincronizzato 0.25 s");
    f.bpm = 40.0f; f.knob[FX_TIME] = 1.0f;                     /* 1/4 a 40 BPM = 1.5 s -> dimezzato */
    CHECK(fx_delay_seconds(&f) <= 0.56f, "tempi lunghi dimezzati entro il buffer (%.3f s)", fx_delay_seconds(&f));

    printf("SPACE: riverbero\n");
    fx_init(&f, SR);
    f.knob[FX_SMIX] = 1.0f; f.knob[FX_VERB] = 0.6f; f.knob[FX_FEEDBACK] = 0.0f;
    memset(L, 0, sizeof L); memset(R, 0, sizeof R);
    for (int i = 0; i < 64; ++i) L[i] = R[i] = 0.8f;
    process_all(SR * 4);
    double e1 = 0, e2 = 0, ce = 0;
    for (unsigned i = SR / 10; i < SR * 6 / 10; ++i) { e1 += (double)L[i] * L[i]; ce += (double)L[i] * R[i]; }
    for (unsigned i = SR * 3; i < SR * 35 / 10; ++i) e2 += (double)L[i] * L[i];
    CHECK(e1 > 1e-4, "coda presente (energia %.4f)", e1);
    CHECK(e2 < e1 * 0.05, "la coda decade (%.1f dB in ~3 s)", 10 * log10(e2 / e1 + 1e-20));
    CHECK(fabs(ce) < e1 * 0.6, "uscita stereo decorrelata (corr %.2f)", ce / e1);

    printf("Stabilità a parametri estremi\n");
    fx_init(&f, SR);
    for (int k = 0; k < FX_PARAM_COUNT; ++k) f.knob[k] = 1.0f;
    f.color_mode = FX_FOLD;
    uint32_t rng = 1;
    for (unsigned i = 0; i < SR * 6; ++i) L[i] = R[i] = ge_rand_bi(&rng) * 0.9f;
    process_all(SR * 6);
    int bad = 0; float pk = 0; double ea = 0, eb = 0;
    for (unsigned i = 0; i < SR * 6; ++i) { if (L[i] != L[i] || R[i] != R[i]) bad = 1; pk = fmaxf(pk, fmaxf(fabsf(L[i]), fabsf(R[i]))); }
    for (unsigned i = SR; i < SR * 2; ++i) ea += (double)L[i] * L[i];
    for (unsigned i = SR * 5; i < SR * 6; ++i) eb += (double)L[i] * L[i];
    CHECK(!bad, "niente NaN con tutto al massimo");
    CHECK(eb < ea * 2.0 && pk < 32.0f, "nessuna crescita incontrollata (picco pre-clip %.1f, energia 5-6 s / 1-2 s = %.2f)", pk, eb / ea);

    printf(failures ? "\n%d verifiche FALLITE\n" : "\nTutte le verifiche FX superate\n", failures);
    return failures != 0;
}
