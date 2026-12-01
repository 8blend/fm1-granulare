/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#ifndef GRANULAR_GLUE_H
#define GRANULAR_GLUE_H
#include <stddef.h>
#include <stdint.h>
struct track;
void granular_init(void);
struct track *granular_track(void);
void granular_ui_init(void);
void granular_ui_control(void);
void granular_output_mix(int32_t *output);
void granular_note(uint8_t note, uint8_t velocity);
void granular_midi_tap(const uint8_t *m, size_t n);
void granular_knob(unsigned page, unsigned knob, int delta);
void granular_lock_toggle(void);
void granular_play_toggle(void);
void granular_track_play(int on);
void granular_step_key(unsigned step);
int granular_preset_save(unsigned slot);
int granular_preset_load(unsigned slot);
const char *granular_preset_name(unsigned slot);
void granular_set_tempo(float bpm);
void granular_set_sample(const int16_t *data, uint32_t frames);
/* task di controllo: avvio ritardato del motore e lettura dei preset */
void granular_poll(uint32_t now, unsigned buttons_held);
int granular_engine_state(void);   /* 0 attesa, 1 acceso, 2 modalità sicura */
#endif
