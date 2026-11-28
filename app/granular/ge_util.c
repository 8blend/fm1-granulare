/* SPDX-License-Identifier: GPL-3.0-only */
#include "ge_util.h"

static const uint16_t scale_mask[GE_SCALE_COUNT] GE_AUDIO_DATA = {
    0x0FFF,                                                  /* cromatica   */
    (1u<<0)|(1u<<2)|(1u<<4)|(1u<<5)|(1u<<7)|(1u<<9)|(1u<<11), /* maggiore    */
    (1u<<0)|(1u<<2)|(1u<<3)|(1u<<5)|(1u<<7)|(1u<<8)|(1u<<10), /* minore nat. */
    (1u<<0)|(1u<<2)|(1u<<4)|(1u<<7)|(1u<<9),                  /* penta magg. */
    (1u<<0)|(1u<<3)|(1u<<5)|(1u<<7)|(1u<<10),                 /* penta min.  */
    (1u<<0)|(1u<<7),                                          /* quinte      */
    (1u<<0),                                                  /* ottave      */
};

GE_AUDIO_CODE int ge_scale_quantize(float semitones, unsigned scale)
{
    if (scale >= GE_SCALE_COUNT) scale = GE_SCALE_CHROMATIC;
    int fl = (int)semitones;
    if ((float)fl > semitones) --fl;                 /* floor */
    uint16_t mask = scale_mask[scale];
    int best = fl;
    float best_d = 1e9f;
    /* grado valido più vicino al valore reale (non a quello arrotondato) */
    for (int c = fl - 12; c <= fl + 13; ++c) {
        int deg = ((c % 12) + 12) % 12;
        if (!(mask & (1u << deg))) continue;
        float d = (float)c - semitones;
        if (d < 0.0f) d = -d;
        if (d <= best_d) { best_d = d; best = c; } /* parità: verso l alto */
    }
    return best;
}
