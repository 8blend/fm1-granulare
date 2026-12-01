/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception
 *
 * Aggancio del motore granulare al firmware open M-VAVE FM-1 (fm1_open).
 *
 * STATO: bozza di integrazione. Compila contro gli header dell'SDK in modalità
 * FM1_HOST_TEST, ma non è ancora stata compilata col toolchain JieLi PI32v2
 * né provata sull'hardware.
 *
 * Come si usa:
 * In questa build di prova (già applicato):
 *  - Build.ps1 compila da solo tutti i .c sotto app/, quindi anche app/granular/;
 *  - app/audio_output.c: fm1_output_mix() chiama granular_output_mix();
 *  - app/midi_router.c: note da tastiera e MIDI esterno -> granular_midi_tap(),
 *    granular_init() all'avvio.
 * Gli encoder non sono ancora collegati: i parametri sono quelli di default.
 */
#include "fm1.h"
#include "fm1_audio_io.h"
#include "fm1_engine_control.h"
#include "fm1_device.h"

#include "track.h"
#include "instrument.h"   /* mappa della flash utente di fm1_open */

/* Buffer MOSAIC in BSS interna (non FM1_AUDIO_DATA: è grande e azzerato).
 * 1,25 s a 44,1 kHz = 110 KB. Con 1,5 s l'heap del sistema scendeva a
 * 45 324 byte (minimo richiesto 49 152): con 1,25 s resta ~67 KB. */
/* v0.8: buffer piccolo per lasciare al sistema la RAM che serve all'avvio
 * (con 1,25 s restavano 70 KB di heap e l'FM-1 non partiva; il firmware
 * originale ne lascia 247 KB). Si alza a passi dopo la prova su hardware. */
#ifndef GRANULAR_BUFFER_MS
#define GRANULAR_BUFFER_MS 300
#endif
#define GRANULAR_BUFFER_FRAMES ((uint32_t)FM1_SAMPLE_RATE * GRANULAR_BUFFER_MS / 1000u)
static int16_t mosaic_buffer[GRANULAR_BUFFER_FRAMES] __attribute__((aligned(4)));
static struct track track;
static int32_t usb_in[FM1_BLOCK_WORDS] __attribute__((aligned(32)));
static volatile uint8_t ready; /* l'ISR audio può partire prima dell'init */
/* Avvio sicuro: il motore si accende GRANULAR_START_MS dopo il primo giro del
 * task di controllo. Tenendo premuto un tasto all'accensione resta spento
 * (modalità sicura: interfaccia e USB attivi, si può reinstallare). */
#ifndef GRANULAR_START_MS
#define GRANULAR_START_MS 2500u
#endif
enum { ENGINE_WAIT = 0, ENGINE_ON = 1, ENGINE_SAFE = 2, ENGINE_OVERLOAD = 3 };
static volatile uint8_t engine_state;
static uint32_t boot_at;
/* Guardia CPU: il task di controllo incrementa control_tick a ogni giro. Se
 * l'audio vede lo stesso valore per ~1 s di blocchi, il motore sta rubando
 * tutto il tempo alla CPU: l'ISR lo spegne da sola, così schermo e USB
 * tornano a funzionare (e si può reinstallare). */
#define GUARD_BLOCKS ((uint32_t)FM1_SAMPLE_RATE / FM1_BLOCK_FRAMES)
static volatile uint32_t control_tick;
static uint32_t guard_seen, guard_blocks;

/* ---- coda note: task di controllo (produttore) -> ISR audio (consumatore) ---- */
#define NOTE_QUEUE 32u
static volatile uint8_t q_note[NOTE_QUEUE], q_vel[NOTE_QUEUE];
static volatile unsigned q_head, q_tail;

static volatile uint8_t last_note = 60;   /* ultima nota suonata: nota dei nuovi passi */

/* Produttori: task di controllo (tastiera) e task di routing MIDI.
 * Il breve blocco degli interrupt rende l'inserimento atomico tra i due. */
void granular_note(uint8_t note, uint8_t velocity) /* velocity 0 = note off */
{
#ifndef FM1_HOST_TEST
    uint32_t irq = fm1_device_irq_save();
#endif
    if (velocity) last_note = note;
    unsigned h = q_head, next = (h + 1u) % NOTE_QUEUE;
    if (next != q_tail) {                 /* coda piena: scarta */
        q_note[h] = note;
        q_vel[h] = velocity;
        __asm__ volatile("" ::: "memory");/* dati prima dell'indice */
        q_head = next;
    }
#ifndef FM1_HOST_TEST
    fm1_device_irq_restore(irq);
#endif
}

struct track *granular_track(void) { return &track; }

static FM1_AUDIO_CODE void drain_notes(void)
{
    unsigned t = q_tail;
    while (t != q_head) {
        track_note(&track, q_note[t], q_vel[t]);   /* suona e fa ripartire gli LFO in retrigger */
        t = (t + 1u) % NOTE_QUEUE;
    }
    q_tail = t;
}

/* ---- parametri dal task di controllo ---- */
enum granular_page { PAGE_GRANULAR_1, PAGE_GRANULAR_2, PAGE_MATERIAL, PAGE_ENV,
                      PAGE_FILTER, PAGE_COLOR, PAGE_SPACE,
                      PAGE_LFO1, PAGE_LFO2, PAGE_LFO3, PAGE_LFO4, PAGE_SEQ };

static float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

/* knob: 0..3 (KNOB 1–4), delta: scatti dell'encoder (fm1_controls.encoders).
 * I parametri modulabili si scrivono come valore base (track_param_set):
 * il motore aggiunge gli LFO a ogni blocco. */
void granular_knob(unsigned page, unsigned knob, int delta)
{
    static const uint8_t first_dest[] = { DEST_PITCH, DEST_SCAN, DEST_M_PITCH, 0,
                                          DEST_CUTOFF, DEST_DRIVE, DEST_TIME };
    const float step = (float)delta * (1.0f / 128.0f); /* 128 scatti = corsa intera */
    if (knob > 3) return;
    if (page == PAGE_ENV) {
        volatile float *p = &track.material.env_knob[ENV_ATTACK + knob];
        *p = clamp01(*p + step);
    } else if (page >= PAGE_LFO1 && page <= PAGE_LFO4) {
        volatile float *p = &track.mods.m[page - PAGE_LFO1].knob[knob];
        *p = clamp01(*p + step);
    } else if (page == PAGE_SEQ) {
        if (knob == SEQ_NOTE) {                  /* nota del passo selezionato */
            unsigned i = track.seq.selected, n = track.seq.note[i] + (delta > 0 ? 1 : -1);
            if (n >= 24 && n <= 96) track.seq.note[i] = (uint8_t)n;
        } else {
            volatile float *p = &track.seq.knob[knob];
            *p = clamp01(*p + step);
        }
    } else if (page < sizeof first_dest) {
        unsigned d = first_dest[page] + knob;
        if (page == PAGE_MATERIAL && knob == 3) d = DEST_M_LOOP; /* LEVEL sta in GLO */
        track_param_set(&track, d, track_param_get(&track, d) + step);
    }
}

void granular_lock_toggle(void) { track.mosaic.locked = !track.mosaic.locked; }
/* PLAY: avvia/ferma il sequencer (applicato all'inizio del blocco audio) */
void granular_play_toggle(void) { track.seq.play_request = !track.seq.play_request; }
void granular_track_play(int on) { track.seq.play_request = on ? 1 : 0; }
/* Tasto bianco 01–16 in pagina SEQ: accende il passo con l'ultima nota suonata,
 * lo seleziona se è già acceso, lo spegne se era già selezionato. */
void granular_step_key(unsigned step)
{
    if (step >= SEQ_STEPS) return;
    if (!track.seq.on[step]) { track.seq.note[step] = last_note; track.seq.on[step] = 1; }
    else if (track.seq.selected == step) track.seq.on[step] = 0;
    track.seq.selected = (uint8_t)step;
}
void granular_set_tempo(float bpm) { track.mosaic.bpm = bpm; }

/* Sample dalla flash mappata (banco di fm1_open, 32 kHz). Il cambio avviene
 * nell'ISR all'inizio del blocco successivo, per non toccare le voci mentre
 * suonano. */
static struct material_sample pending_sample;
static volatile uint8_t sample_pending;

void granular_set_sample(const int16_t *data, uint32_t frames)
{
    while (sample_pending) { } /* il blocco precedente non l'ha ancora preso */
    pending_sample.data = data;
    pending_sample.frames = frames;
    pending_sample.rate = 32000.0f;
    pending_sample.root = 60;
    __asm__ volatile("" ::: "memory");
    sample_pending = 1;
}

static FM1_AUDIO_CODE void apply_pending_sample(void)
{
    if (!sample_pending) return;
    material_set_sample(&track.material, &pending_sample);
    track.material.source = MATERIAL_SAMPLE;
    sample_pending = 0;
}


/* ---- preset in flash ----------------------------------------------------
 * Due settori alternati con un banco da 8 preset (CRC + contatore).
 * Dove: dopo il banco sample se la partizione utente ha spazio, altrimenti
 * nei primi due settori dei banchi DX7 utente (inutili senza motore FM:
 * fare il backup delle voci DX7 dal workbench prima di installare).
 * Solo dal task di controllo, mai dall'audio: la scrittura silenzia l'audio
 * per un attimo. */
static struct ge_bank bank_ram, bank_tmp;
static uint32_t bank_offset;
static uint8_t bank_sector;   /* settore con la copia più recente */

/* Lettura dei preset: MAI durante l'init (la flash si legge solo dal task di
 * controllo, a interrupt attivi; l'init gira prima). Come groove_project_poll
 * dell'originale: si riprova finché la flash risponde FM1_FLASH_BUSY. */
static volatile uint8_t presets_state;   /* 0 = da leggere, 1 = pronti, 2 = flash non usabile */

static void presets_poll(void)
{
    if (presets_state) return;
    uint32_t size = fm1_flash_size();
    if (!size) { presets_state = 2; return; }
    uint32_t off = size >= (uint32_t)GROOVE_FLASH_BYTES + 2u * FM1_FLASH_SECTOR_BYTES
                 ? (uint32_t)GROOVE_FLASH_BYTES : (uint32_t)GROOVE_LIBRARY_OFFSET;
    int ra = fm1_flash_read(off, &bank_tmp, sizeof bank_tmp);
    if (ra == FM1_FLASH_BUSY) return;
    const int a_ok = !ra && bank_valid(&bank_tmp);
    static struct ge_bank bank_b;
    int rb = fm1_flash_read(off + FM1_FLASH_SECTOR_BYTES, &bank_b, sizeof bank_b);
    if (rb == FM1_FLASH_BUSY) return;
    const struct ge_bank *best = bank_pick(a_ok ? &bank_tmp : 0, rb ? 0 : &bank_b);
    if (best == &bank_b) { bank_ram = bank_b; bank_sector = 1; }
    else if (best == &bank_tmp) { bank_ram = bank_tmp; bank_sector = 0; }
    else bank_sector = 1;                                  /* niente in flash: restano quelli di fabbrica */
    bank_offset = off;
    presets_state = 1;
}

/* SAVE: salva lo stato attuale nello slot (0..7). 0 = ok, <0 errore flash. */
int granular_preset_save(unsigned slot)
{
    static const char names[PRESET_SLOTS][PRESET_NAME] = {
        "USER 1", "USER 2", "USER 3", "USER 4", "USER 5", "USER 6", "USER 7", "USER 8" };
    if (slot >= PRESET_SLOTS || presets_state != 1 || !bank_offset) return -1;
    preset_capture(&track, &bank_ram.slot[slot], names[slot]);
    bank_seal(&bank_ram);
    uint8_t target = (uint8_t)(bank_sector ^ 1u);       /* mai sopra la copia buona */
    uint32_t off = bank_offset + target * FM1_FLASH_SECTOR_BYTES;
    /* motore fermo durante erase/write: l'ISR non deve girare mentre la flash
     * è occupata (stessa regola del codice audio originale) */
    const uint8_t was = ready;
    ready = 0;
    __asm__ volatile("" ::: "memory");
    int r = fm1_flash_erase(off);
    if (!r) r = fm1_flash_write(off, &bank_ram, sizeof bank_ram);
    if (!r) bank_sector = target;
    guard_blocks = 0;
    __asm__ volatile("" ::: "memory");
    ready = was;
    return r;
}

/* Tasti 01–08 in pagina SAVE: richiama il preset. 1 = caricato, 0 = vuoto. */
int granular_preset_load(unsigned slot)
{
    return slot < PRESET_SLOTS && preset_apply(&track, &bank_ram.slot[slot]);
}

const char *granular_preset_name(unsigned slot)
{
    return slot < PRESET_SLOTS && preset_valid(&bank_ram.slot[slot]) ? bank_ram.slot[slot].name : 0;
}

void granular_init(void)
{
    ready = 0;
    track_init(&track, mosaic_buffer, GRANULAR_BUFFER_FRAMES, (float)FM1_SAMPLE_RATE, 0x5EED1234u);
    track.input_gain = 1.0f; /* audio USB -> buffer */
    /* impostazioni della build di prova: tessitura ritmica morbida */
    track.mosaic.bpm = 110.0f;
    track.mosaic.knob[MOSAIC_RATE] = 7.0f / 8.0f;   /* 1/32 */
    track.mosaic.knob[MOSAIC_SIZE] = 0.62f;         /* ~0.5 beat */
    track.mosaic.knob[MOSAIC_SCAN] = 0.65f;         /* STRETCH 0.6x */
    track.mosaic.knob[MOSAIC_SPRAY] = 0.3f;
    track.mosaic.knob[MOSAIC_WET] = 0.8f;
    track.material.env_knob[ENV_ATTACK] = 0.3f;
    track.material.env_knob[ENV_RELEASE] = 0.55f;
    track.fx.knob[FX_SMIX] = 0.3f;               /* un po' di delay/riverbero */
    track_capture_base(&track);                  /* i valori sopra diventano i knob */
    bank_factory(&bank_ram, &track);             /* preset di fabbrica in RAM, niente flash qui */
    bank_offset = 0; bank_sector = 1; presets_state = 0;
    /* Il motore audio NON parte qui: lo accende granular_poll() dal task di
     * controllo dopo l'avvio (USB e schermo già attivi). Così un problema del
     * motore non può più bloccare l'FM-1 prima che sia raggiungibile via USB. */
    engine_state = ENGINE_WAIT;
}

/* Task di controllo, a ogni giro (da granular_ui_control). */
void granular_poll(uint32_t now, unsigned buttons_held)
{
    ++control_tick;
    if (!boot_at) boot_at = now ? now : 1u;
    uint32_t age = now - boot_at;
    if (engine_state == ENGINE_WAIT) {
        if (buttons_held && age < 1200u) { engine_state = ENGINE_SAFE; return; } /* tasto tenuto all'accensione */
        if (!presets_state && age >= 8000u) presets_state = 2;   /* flash muta: preset di fabbrica */
        /* parte a flash ferma: preset letti e banco sample del sistema caricato */
        const int flash_idle = presets_state && (groove_samples_status() != 1 || age >= 12000u);
        if (age >= GRANULAR_START_MS && flash_idle) {
            __asm__ volatile("" ::: "memory");
            ready = 1;
            engine_state = ENGINE_ON;
        }
    }
    if (age >= 500u) presets_poll();                       /* flash: solo a motore spento */
}
int granular_engine_state(void) { return engine_state; }

/* Da chiamare al posto del mix originale, nell'ISR audio, una volta per blocco.
 * output: FM1_BLOCK_WORDS campioni Q23 interleaved (contiene l'uscita FM,
 * che viene ignorata). */
FM1_AUDIO_CODE void granular_output_mix(int32_t *output)
{
    if (ready) {
        uint32_t tick = control_tick;
        if (tick != guard_seen) { guard_seen = tick; guard_blocks = 0; }
        else if (++guard_blocks > GUARD_BLOCKS) { ready = 0; engine_state = ENGINE_OVERLOAD; }
    }
    if (!ready) {
        for (unsigned i = 0; i < FM1_BLOCK_WORDS; ++i) output[i] = 0;
        return;
    }
    uint16_t gains[2] = { 0, 0 };
    int usb = fm1_usb_audio_read(usb_in, FM1_BLOCK_FRAMES, gains);
    if (usb == FM1_BLOCK_FRAMES) {
        /* applica il volume host (128 = unità) */
        for (unsigned i = 0; i < FM1_BLOCK_WORDS; i += 2) {
            usb_in[i]     = (int32_t)(((int64_t)usb_in[i] * gains[0]) >> 7);
            usb_in[i + 1] = (int32_t)(((int64_t)usb_in[i + 1] * gains[1]) >> 7);
        }
    }
    apply_pending_sample();
    drain_notes();
    track_render_q23(&track, output, usb == FM1_BLOCK_FRAMES ? usb_in : 0, FM1_BLOCK_FRAMES);
    /* volume MASTER: fm1_engine_output_level() resta valido come nel mix originale */
    unsigned level = fm1_engine_output_level();
    if (level > 127u) level = 127u;
    for (unsigned i = 0; i < FM1_BLOCK_WORDS; ++i)
        output[i] = (int32_t)(((int64_t)output[i] * level) >> 7);
    (void)fm1_usb_audio_write(output, FM1_BLOCK_FRAMES); /* registrazione su computer */
}

/* Note da tastiera locale o MIDI esterno (task di controllo/routing). */
void granular_midi_tap(const uint8_t *m, size_t n)
{
    if (!m || n < 3) return;
    uint8_t st = m[0] & 0xf0u;
    if (st == 0x90u) granular_note(m[1], m[2]);   /* velocity 0 = note off */
    else if (st == 0x80u) granular_note(m[1], 0);
}
