/* SPDX-License-Identifier: GPL-3.0-only
 * Verifiche dei preset: andata e ritorno, CRC, scelta del banco valido,
 * preset di fabbrica (validi, non toccano la sorgente, suonano). */
#include "track.h"
#include "ge_util.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define SR 44100
static int16_t buf_a[SR * 2], buf_b[SR * 2];
static struct track a, b;
static struct ge_bank bank, bank2;
static int failures;
#define CHECK(c, ...) do { if (c) printf("  ok   "); else { printf("  FAIL "); ++failures; } printf(__VA_ARGS__); printf("\n"); } while (0)

int main(void)
{
    struct ge_preset p1, p2;
    uint32_t rng = 77;

    printf("Andata e ritorno\n");
    track_init(&a, buf_a, SR * 2, SR, 1);
    track_init(&b, buf_b, SR * 2, SR, 2);
    for (unsigned d = 1; d < DEST_COUNT; ++d) track_param_set(&a, d, ge_rand_uni(&rng));
    for (unsigned m = 0; m < MOD_COUNT; ++m) for (unsigned k = 0; k < MOD_PARAM_COUNT; ++k) a.mods.m[m].knob[k] = ge_rand_uni(&rng);
    a.mods.m[2].retrig = 1; a.mods.m[1].rate_mode = MOD_FREE;
    a.mosaic.scan_mode = MOSAIC_SCAN_DELAY_SYNC; a.mosaic.scale = GE_SCALE_MINOR; a.fx.filter_mode = FX_BP;
    a.material.source = MATERIAL_SAMPLE;
    for (unsigned s = 0; s < SEQ_STEPS; s += 3) { a.seq.on[s] = 1; a.seq.note[s] = (uint8_t)(48 + s); }
    a.seq.knob[SEQ_SWING] = 0.4f; a.mosaic.bpm = 97.5f;
    preset_capture(&a, &p1, "PROVA");
    CHECK(preset_apply(&b, &p1), "preset valido applicato");
    preset_capture(&b, &p2, "PROVA");
    CHECK(memcmp(&p1, &p2, sizeof p1) == 0, "la seconda cattura è identica byte per byte");
    float err = 0;
    for (unsigned d = 1; d < DEST_COUNT; ++d) err = fmaxf(err, fabsf(a.base[d] - b.base[d]));
    CHECK(err <= 1.0f / 65535.0f, "errore di quantizzazione dei knob %.7f", err);
    CHECK(b.mods.m[2].retrig == 1 && b.mods.m[1].rate_mode == MOD_FREE && b.fx.filter_mode == FX_BP &&
          b.seq.on[3] && b.seq.note[3] == 51 && !b.seq.on[4] && fabsf(b.mosaic.bpm - 97.5f) < 0.01f,
          "modalità, LFO, pattern e BPM ripristinati");
    CHECK(sizeof(struct ge_bank) <= 4096, "il banco sta in un settore flash (%u byte)", (unsigned)sizeof(struct ge_bank));

    printf("CRC e scelta del banco\n");
    memset(&bank, 0, sizeof bank);
    bank.slot[0] = p1;
    bank_seal(&bank);
    CHECK(bank_valid(&bank), "banco sigillato valido");
    bank2 = bank;
    bank2.slot[0] = p2; bank2.slot[0].base[3] ^= 1;
    bank_seal(&bank2);                         /* più recente */
    CHECK(bank_pick(&bank, &bank2) == &bank2 && bank_pick(&bank2, &bank) == &bank2, "vince il banco più recente");
    ((uint8_t *)&bank2)[100] ^= 0x40;          /* salvataggio interrotto */
    CHECK(!bank_valid(&bank2) && bank_pick(&bank, &bank2) == &bank, "banco corrotto scartato, resta il precedente");
    bank2 = bank; bank.sequence = 0xFFFFFFFFu; bank_seal(&bank); bank2.sequence = bank.sequence; bank_seal(&bank2);
    CHECK(bank2.sequence == 1 && bank.sequence == 0 && bank_pick(&bank, &bank2) == &bank2, "contatore che si riavvolge gestito");

    printf("Preset di fabbrica\n");
    track_init(&a, buf_a, SR * 2, SR, 5);
    a.material.source = MATERIAL_SAMPLE;
    track_param_set(&a, DEST_CUTOFF, 0.123f);
    preset_capture(&a, &p1, "");
    bank_factory(&bank, &a);
    preset_capture(&a, &p2, "");
    CHECK(memcmp(&p1, &p2, sizeof p1) == 0, "costruire il banco non altera la traccia");
    CHECK(bank_valid(&bank), "banco di fabbrica valido");
    int names = !strcmp(bank.slot[0].name, "NUVOLA") && !strcmp(bank.slot[1].name, "RITMICO") &&
                !strcmp(bank.slot[2].name, "GLITCH") && !strcmp(bank.slot[3].name, "FREEZE PAD");
    int empty = 1; for (int i = 4; i < PRESET_SLOTS; ++i) if (preset_valid(&bank.slot[i])) empty = 0;
    CHECK(names && empty, "4 preset con nome, slot 5–8 vuoti");
    static float l[128], r[128];
    for (int i = 0; i < 4; ++i) {
        track_init(&b, buf_b, SR * 2, SR, 9);
        b.material.source = MATERIAL_SAW;
        preset_apply(&b, &bank.slot[i]);
        int src_ok = b.material.source == MATERIAL_SAW;
        if (!b.seq.on[0] && !b.seq.on[2]) { track_note(&b, 48, 100); track_note(&b, 55, 90); track_note(&b, 63, 90); }
        else b.seq.play_request = 1;
        double e = 0; float pk = 0; int bad = 0;
        for (unsigned k = 0; k < SR * 4 / 128; ++k) {
            track_render_float(&b, l, r, NULL, 128);
            for (int j = 0; j < 128; ++j) { if (l[j] != l[j]) bad = 1; e += (double)l[j] * l[j]; pk = fmaxf(pk, fabsf(l[j])); }
        }
        double rms = sqrt(e / (SR * 4));
        CHECK(src_ok && !bad && rms > 0.01 && pk <= 1.0f, "%-10s suona (RMS %.3f, picco %.2f) e lascia la sorgente", bank.slot[i].name, rms, pk);
    }

    printf(failures ? "\n%d verifiche FALLITE\n" : "\nTutte le verifiche PRESET superate\n", failures);
    return failures != 0;
}
