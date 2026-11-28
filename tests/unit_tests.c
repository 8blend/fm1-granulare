/* SPDX-License-Identifier: GPL-3.0-only
 * Verifiche automatiche: pitch dei grani, LOCK, quantizzazione su scala,
 * RATE sincronizzato al tempo, nessun NaN/limite superato. */
#include "mosaic.h"
#include "ge_util.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define SR 44100
#define LEN (SR * 2)
static int16_t buf[LEN];
static struct mosaic m;
static int failures;

#define CHECK(cond, ...) do { if (cond) printf("  ok   "); else { printf("  FAIL "); ++failures; } \
    printf(__VA_ARGS__); printf("\n"); } while (0)

/* frequenza dominante stimata con gli attraversamenti dello zero */
static double zc_freq(const float *x, unsigned n)
{
    unsigned zc = 0;
    for (unsigned i = 1; i < n; ++i) if ((x[i-1] < 0) != (x[i] < 0)) ++zc;
    return zc * 0.5 * SR / n;
}

static void run_sine(float hz, unsigned frames, float *outl, float *outr)
{
    float in[128], l[128], r[128];
    static double ph;
    for (unsigned done = 0; done < frames; done += 128) {
        for (int i = 0; i < 128; ++i) { in[i] = 0.5f * (float)sin(ph); ph += 2 * M_PI * hz / SR; }
        mosaic_process(&m, in, l, r, 128);
        if (outl) { memcpy(outl + done, l, sizeof l); memcpy(outr + done, r, sizeof r); }
    }
}

int main(void)
{
    static float L[SR * 4], R[SR * 4];

    printf("Scale\n");
    CHECK(ge_scale_quantize(1.4f, GE_SCALE_MAJOR) == 2, "1.4 st su maggiore -> 2");
    CHECK(ge_scale_quantize(6.0f, GE_SCALE_PENTA_MINOR) == 7, "6 st su penta minore -> 7");
    CHECK(ge_scale_quantize(-1.4f, GE_SCALE_MINOR) == -2, "-1.4 st su minore -> -2");
    CHECK(fabsf(ge_semitones_to_ratio(12.0f) - 2.0f) < 1e-4f, "exp2: +12 st = 2.0");
    CHECK(fabsf(ge_rsqrtf(16.0f) - 0.25f) < 1e-5f, "rsqrt(16) = 0.25");

    printf("Pitch dei grani (sinusoide 220 Hz, grani lunghi e densi)\n");
    const float shifts[3] = { 0.0f, 12.0f, -12.0f };
    for (int k = 0; k < 3; ++k) {
        mosaic_init(&m, buf, LEN, SR, 7);
        m.rate_mode = MOSAIC_RATE_FREE;
        m.knob[MOSAIC_RATE] = 0.55f;   /* ~16 Hz */
        m.knob[MOSAIC_SIZE] = 0.55f;   /* ~0.3 beat */
        m.knob[MOSAIC_PITCH] = 0.5f + shifts[k] / 48.0f;
        run_sine(220.0f, SR * 3, L, R);
        double f = zc_freq(L + SR * 2, SR);
        double expect = 220.0 * pow(2.0, shifts[k] / 12.0);
        CHECK(fabs(f - expect) / expect < 0.03, "pitch %+3.0f st: %.1f Hz (atteso %.1f)", shifts[k], f, expect);
    }

    printf("LOCK\n");
    mosaic_init(&m, buf, LEN, SR, 7);
    run_sine(330.0f, SR, NULL, NULL);
    m.locked = 1;
    static int16_t snap[LEN];
    memcpy(snap, buf, sizeof buf);
    uint32_t w = m.write;
    run_sine(1000.0f, SR, L, R);
    CHECK(memcmp(snap, buf, sizeof buf) == 0 && w == m.write, "buffer invariato dopo LOCK");
    double fl = zc_freq(L + SR / 2, SR / 2);
    CHECK(fabs(fl - 330.0) < 15.0, "dopo LOCK suona il materiale congelato: %.1f Hz", fl);

    printf("RATE sincronizzato\n");
    mosaic_init(&m, buf, LEN, SR, 7);
    m.bpm = 120.0f;
    m.knob[MOSAIC_RATE] = 6.0f / 8.0f; /* 1/16 = 0.25 beat = 0.125 s a 120 bpm */
    run_sine(440.0f, SR * 4, NULL, NULL);
    CHECK(m.grains_spawned >= 31 && m.grains_spawned <= 33, "1/16 a 120 bpm: %u grani in 4 s (attesi 32)", m.grains_spawned);

    printf("Limiti\n");
    mosaic_init(&m, buf, LEN, SR, 7);
    m.rate_mode = MOSAIC_RATE_FREE; m.knob[MOSAIC_RATE] = 1.0f; m.knob[MOSAIC_SIZE] = 1.0f;
    m.knob[MOSAIC_SPRAY] = 1.0f; m.knob[MOSAIC_PITCH] = 1.0f; m.knob[MOSAIC_PATTERN] = 1.0f;
    run_sine(100.0f, SR * 3, L, R);
    int bad = 0; float pk = 0;
    for (unsigned i = 0; i < SR * 3; ++i) { if (L[i] != L[i] || R[i] != R[i]) bad = 1; if (fabsf(L[i]) > pk) pk = fabsf(L[i]); }
    CHECK(!bad, "nessun NaN con tutti i parametri al massimo (picco pre-clip %.2f)", pk);
    CHECK(mosaic_active_grains(&m) <= MOSAIC_MAX_GRAINS, "grani attivi <= %d", MOSAIC_MAX_GRAINS);

    printf(failures ? "\n%d verifiche FALLITE\n" : "\nTutte le verifiche superate\n", failures);
    return failures != 0;
}
