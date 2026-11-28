/* SPDX-License-Identifier: GPL-3.0-only */
#include "seq.h"
#include "ge_util.h"
#include <string.h>

void seq_init(struct seq *s)
{
    memset((void *)s, 0, sizeof *s);
    for (unsigned i = 0; i < SEQ_STEPS; ++i) { s->note[i] = 60; s->vel[i] = 100; }
    s->knob[SEQ_LENGTH] = 1.0f;     /* 16 passi */
    s->knob[SEQ_GATE] = 0.5f;
    s->knob[SEQ_NOTE] = 0.5f;
    s->knob[SEQ_SWING] = 0.0f;
    s->current = -1;
    s->sounding = -1;
}

GE_AUDIO_CODE unsigned seq_length(const struct seq *s)
{
    unsigned l = 1u + (unsigned)(s->knob[SEQ_LENGTH] * (SEQ_STEPS - 1) + 0.5f);
    return l > SEQ_STEPS ? SEQ_STEPS : l;
}

GE_AUDIO_CODE float seq_gate(const struct seq *s)
{
    return 0.1f + 0.9f * ge_clampf(s->knob[SEQ_GATE], 0.0f, 1.0f);
}

GE_AUDIO_CODE float seq_swing(const struct seq *s)
{
    return 0.5f * ge_clampf(s->knob[SEQ_SWING], 0.0f, 1.0f);
}
