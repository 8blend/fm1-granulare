/* SPDX-License-Identifier: GPL-3.0-only
 * Preset: fotografia completa dei parametri di una traccia (knob, modalità,
 * LFO, pattern, tempo). Non contiene audio: il sample resta nel suo slot.
 *
 * Banco: 8 preset in un record con contatore e CRC. Sul dispositivo il banco
 * va scritto alternando due settori flash: si legge il più recente valido,
 * così un salvataggio interrotto non cancella quello precedente. */
#ifndef PRESET_H
#define PRESET_H

#include <stdint.h>
#include "mod.h"
#include "seq.h"

#define PRESET_SLOTS 8
#define PRESET_NAME 12
#define PRESET_MAGIC 0x314E5247u   /* "GRN1" */
#define BANK_MAGIC   0x4B4E4247u   /* "GBNK" */
#define PRESET_VERSION 1

struct ge_preset {
    uint32_t magic;
    uint16_t version, used;
    char name[PRESET_NAME];
    uint16_t base[DEST_COUNT];          /* knob modulabili, 0..65535 */
    uint16_t env[4];
    uint8_t mode[10];                   /* rate scan spray wet scale loop source filter color time */
    uint8_t mod_rate_mode[MOD_COUNT], mod_retrig[MOD_COUNT];
    uint16_t mod_knob[MOD_COUNT][MOD_PARAM_COUNT];
    uint16_t seq_on;                    /* bit i = passo i acceso */
    uint8_t seq_note[SEQ_STEPS], seq_vel[SEQ_STEPS];
    uint16_t seq_knob[SEQ_PARAM_COUNT];
    uint16_t bpm_x10, input_gain, level;
    uint16_t reserved;
};

struct ge_bank {
    uint32_t magic;
    uint32_t sequence;                  /* cresce a ogni salvataggio */
    struct ge_preset slot[PRESET_SLOTS];
    uint32_t crc;                       /* CRC32 di tutto ciò che precede */
};

struct track;

void preset_capture(const struct track *t, struct ge_preset *p, const char *name);
/* Applica dal task di controllo: scrive valori base e modalità, il motore li
 * prende al blocco successivo. Restituisce 0 se il preset non è valido. */
int preset_apply(struct track *t, const struct ge_preset *p);
int preset_valid(const struct ge_preset *p);

uint32_t ge_crc32(const void *data, uint32_t bytes);
void bank_seal(struct ge_bank *b);                 /* aggiorna sequence e crc */
int bank_valid(const struct ge_bank *b);
/* Sceglie il banco valido più recente tra due copie (NULL se nessuno). */
const struct ge_bank *bank_pick(const struct ge_bank *a, const struct ge_bank *b);
/* Riempie il banco con i preset di fabbrica (usa la traccia come appoggio,
 * poi la riporta allo stato iniziale). */
void bank_factory(struct ge_bank *b, struct track *t);

#endif
