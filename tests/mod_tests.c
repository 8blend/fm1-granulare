/* SPDX-License-Identifier: GPL-3.0-only
 * Verifiche dei modulatori LFO attraverso la traccia completa. */
#include "track.h"
#include "ge_util.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define SR 44100
static int16_t buf[SR * 2];
static struct track t;
static int failures;
#define CHECK(c, ...) do { if (c) printf("  ok   "); else { printf("  FAIL "); ++failures; } printf(__VA_ARGS__); printf("\n"); } while (0)

static float trace[4000];
static unsigned run_blocks(unsigned blocks, unsigned dest)
{
    static float l[128], r[128];
    for (unsigned b = 0; b < blocks && b < 4000; ++b) {
        track_render_float(&t, l, r, NULL, 128);
        trace[b] = track_param_effective(&t, dest);
    }
    return blocks;
}

static void setup(void)
{
    track_init(&t, buf, SR * 2, SR, 9);
    t.mosaic.bpm = 120.0f;
}

static void lfo(unsigned i, unsigned shape, float rate_knob, float depth_knob, unsigned dest)
{
    struct mod *m = &t.mods.m[i];
    m->knob[MOD_P_SHAPE] = (float)shape / (MOD_SHAPE_COUNT - 1);
    m->knob[MOD_P_RATE] = rate_knob;
    m->knob[MOD_P_DEPTH] = depth_knob;
    m->knob[MOD_P_DEST] = (float)dest / (DEST_COUNT - 1);
}

int main(void)
{
    const unsigned blocks = (unsigned)(4.0 * SR / 128);   /* 4 s */

    printf("Sinusoide sincronizzata\n");
    setup();
    track_param_set(&t, DEST_PITCH, 0.5f);
    lfo(0, MOD_SINE, 5.0f / 8.0f, 1.0f, DEST_PITCH);       /* 1/4 a 120 BPM = 2 Hz */
    CHECK(mod_dest(&t.mods.m[0]) == DEST_PITCH && mod_shape(&t.mods.m[0]) == MOD_SINE, "destinazione e forma lette dai knob");
    CHECK(fabsf(mod_rate_hz(&t.mods.m[0], 120.0f) - 2.0f) < 1e-4f, "1/4 a 120 BPM = 2 Hz");
    run_blocks(blocks, DEST_PITCH);
    unsigned zc = 0; float mn = 1, mx = 0;
    for (unsigned b = 1; b < blocks; ++b) {
        if ((trace[b - 1] - 0.5f < 0) != (trace[b] - 0.5f < 0)) ++zc;
        mn = fminf(mn, trace[b]); mx = fmaxf(mx, trace[b]);
    }
    CHECK(zc >= 15 && zc <= 17, "8 cicli in 4 s (%u attraversamenti, attesi 16)", zc);
    CHECK(mn < 0.02f && mx > 0.98f, "profondità piena: da %.2f a %.2f attorno a 0.5", mn, mx);
    CHECK(fabsf(track_param_get(&t, DEST_PITCH) - 0.5f) < 1e-6f, "il valore del knob resta 0.5");

    printf("Profondità\n");
    setup();
    track_param_set(&t, DEST_CUTOFF, 0.7f);
    lfo(0, MOD_SINE, 0.5f, 0.5f, DEST_CUTOFF);              /* profondità al centro */
    run_blocks(200, DEST_CUTOFF);
    int still = 1; for (unsigned b = 0; b < 200; ++b) if (fabsf(trace[b] - 0.7f) > 1e-6f) still = 0;
    CHECK(still, "DEPTH al centro: nessuna modulazione");
    setup();
    track_param_set(&t, DEST_CUTOFF, 0.5f);
    lfo(0, MOD_SAW_UP, 0.5f, 0.75f, DEST_CUTOFF);
    run_blocks(1, DEST_CUTOFF); float pos = trace[0] - 0.5f;
    setup();
    track_param_set(&t, DEST_CUTOFF, 0.5f);
    lfo(0, MOD_SAW_UP, 0.5f, 0.25f, DEST_CUTOFF);
    run_blocks(1, DEST_CUTOFF); float neg = trace[0] - 0.5f;
    CHECK(fabsf(pos + neg) < 1e-4f && fabsf(pos) > 0.05f, "DEPTH negativa inverte la modulazione (%.3f / %.3f)", pos, neg);

    printf("Sample & hold e casuale morbido\n");
    setup();
    track_param_set(&t, DEST_SCAN, 0.5f);
    lfo(0, MOD_SAMPLE_HOLD, 5.0f / 8.0f, 1.0f, DEST_SCAN);  /* 2 Hz */
    run_blocks(blocks, DEST_SCAN);
    unsigned changes = 0; for (unsigned b = 1; b < blocks; ++b) if (trace[b] != trace[b - 1]) ++changes;
    CHECK(changes >= 7 && changes <= 9, "S&H: un nuovo valore per ciclo (%u cambi in 8 cicli)", changes);
    setup();
    track_param_set(&t, DEST_SCAN, 0.5f);
    lfo(0, MOD_SMOOTH_RANDOM, 5.0f / 8.0f, 1.0f, DEST_SCAN);
    run_blocks(blocks, DEST_SCAN);
    float jump = 0; for (unsigned b = 1; b < blocks; ++b) jump = fmaxf(jump, fabsf(trace[b] - trace[b - 1]));
    CHECK(jump < 0.03f, "casuale morbido senza salti (passo max %.4f per blocco)", jump);

    printf("Tempo libero e somma di più LFO\n");
    setup();
    t.mods.m[0].rate_mode = MOD_FREE; t.mods.m[0].knob[MOD_P_RATE] = 0.5f;
    CHECK(fabsf(mod_rate_hz(&t.mods.m[0], 120.0f) - 0.64f) < 1e-3f, "FREE a metà corsa = 0.64 Hz");
    setup();
    track_param_set(&t, DEST_VERB, 0.9f);
    lfo(0, MOD_SQUARE, 0.5f, 1.0f, DEST_VERB);
    lfo(1, MOD_SQUARE, 0.5f, 1.0f, DEST_VERB);
    run_blocks(blocks, DEST_VERB);
    float vmx = 0, vmn = 1; for (unsigned b = 0; b < blocks; ++b) { vmx = fmaxf(vmx, trace[b]); vmn = fminf(vmn, trace[b]); }
    CHECK(vmx <= 1.0f && vmn >= 0.0f, "due LFO sulla stessa destinazione restano in 0..1 (%.2f..%.2f)", vmn, vmx);

    printf(failures ? "\n%d verifiche FALLITE\n" : "\nTutte le verifiche LFO superate\n", failures);
    return failures != 0;
}
