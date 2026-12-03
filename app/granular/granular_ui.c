/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception
 *
 * Interfaccia del firmware granulare sull'FM-1: legge tasti ed encoder,
 * gestisce le pagine e disegna lo schermo da 240x240. Stesse pagine e stessa
 * mappatura del simulatore nel browser.
 *
 * Gira nel task di controllo al posto dell'interfaccia originale
 * (groove_screen_control). Il disegno avviene a bande da 16 righe in DMA,
 * con un tetto di ~4 ms per chiamata: le bande uguali alla volta precedente
 * non vengono ritrasmesse.
 *
 * Encoder: 0 SELECT, 1 ALGORITHM, 2..5 KNOB 1–4, 6 PRESETS. MASTER è l'ADC.
 * Pulsanti: 0 OCT−, 1 OCT+, 2 FX, 3 SEL, 4 ENV, 5 LFO, 6 EDIT, 7 GLO,
 *           8 HOME, 9 SAVE, 10 ARP, 11 SEQ, 12 PLAY, 13 REC. LED tasti 14..40. */
#include "fm1.h"
#include "fm1_engine_control.h"
#include "instrument.h"
#include "granular_glue.h"
#include "track.h"
#include "ge_util.h"
#include <string.h>

uint16_t *groove_screen_band_buffer(void);   /* in screen.c: buffer 240x16 riusato */

enum { B_OCT_DN, B_OCT_UP, B_FX, B_SEL, B_ENV, B_LFO, B_EDIT, B_GLO,
       B_HOME, B_SAVE, B_ARP, B_SEQ, B_PLAY, B_REC };
enum { E_SELECT, E_ALGO, E_K1, E_K2, E_K3, E_K4, E_PRESETS };
#define BTN(b) (1u << (b))
#define FIRST_NOTE 53u
#define BAND_ROWS 16u
#define BANDS (FM1_SCREEN_HEIGHT / BAND_ROWS)

/* ---------------------------------------------------------------- pagine */
enum page { PG_G1, PG_G2, PG_MAT, PG_ENV, PG_FIL, PG_COL, PG_SPC,
            PG_LFO1, PG_LFO2, PG_LFO3, PG_LFO4, PG_SEQ, PG_SAVE, PG_GLO, PG_MIDI, PG_ARP, PG_COUNT };
enum kind { K_NONE, K_DEST, K_ENV, K_MOD, K_SEQ, K_SEQNOTE, K_SLOT, K_BPM, K_INPUT, K_VOLUME,
            K_MIDICH, K_SYNC, K_BATT, K_ARP, K_QUALITY };
enum mode { M_NONE, M_SCALE, M_RATE, M_SCAN, M_SPRAY, M_WET, M_LOOP, M_FILTER, M_COLOR,
            M_TIME, M_LFORATE, M_RETRIG };

struct knob { const char *name; uint8_t kind, idx, mode; };
struct page_def { const char *title; struct knob k[4]; };

static const struct page_def pages[PG_COUNT] = {
    [PG_G1]  = { "GRANULAR 1", { {"PITCH",K_DEST,DEST_PITCH,M_SCALE}, {"RATE",K_DEST,DEST_RATE,M_RATE},
                                 {"SIZE",K_DEST,DEST_SIZE,0}, {"CONTOUR",K_DEST,DEST_CONTOUR,0} } },
    [PG_G2]  = { "GRANULAR 2", { {"SCAN",K_DEST,DEST_SCAN,M_SCAN}, {"SPRAY",K_DEST,DEST_SPRAY,M_SPRAY},
                                 {"PATTERN",K_DEST,DEST_PATTERN,0}, {"WET",K_DEST,DEST_WET,M_WET} } },
    [PG_MAT] = { "MATERIAL",   { {"PITCH",K_DEST,DEST_M_PITCH,0}, {"START/WT",K_DEST,DEST_M_START,0},
                                 {"LENGTH",K_DEST,DEST_M_LENGTH,0}, {"LOOP",K_DEST,DEST_M_LOOP,M_LOOP} } },
    [PG_ENV] = { "ENV",        { {"ATTACK",K_ENV,0,0}, {"DECAY",K_ENV,1,0}, {"SUSTAIN",K_ENV,2,0}, {"RELEASE",K_ENV,3,0} } },
    [PG_FIL] = { "FX FILTER",  { {"CUTOFF",K_DEST,DEST_CUTOFF,M_FILTER}, {"RESO",K_DEST,DEST_RESO,0},
                                 {"DRIVE",K_DEST,DEST_F_DRIVE,0}, {"MIX",K_DEST,DEST_F_MIX,0} } },
    [PG_COL] = { "FX COLOR",   { {"DRIVE",K_DEST,DEST_DRIVE,M_COLOR}, {"TONE",K_DEST,DEST_TONE,0},
                                 {"CRUSH",K_DEST,DEST_CRUSH,0}, {"MIX",K_DEST,DEST_C_MIX,0} } },
    [PG_SPC] = { "FX SPACE",   { {"TIME",K_DEST,DEST_TIME,M_TIME}, {"FDBK",K_DEST,DEST_FEEDBACK,0},
                                 {"VERB",K_DEST,DEST_VERB,0}, {"MIX",K_DEST,DEST_S_MIX,0} } },
#define LFO_PAGE(t) { t, { {"SHAPE",K_MOD,MOD_P_SHAPE,M_RETRIG}, {"RATE",K_MOD,MOD_P_RATE,M_LFORATE}, \
                           {"DEPTH",K_MOD,MOD_P_DEPTH,0}, {"DEST",K_MOD,MOD_P_DEST,0} } }
    [PG_LFO1] = LFO_PAGE("LFO 1"), [PG_LFO2] = LFO_PAGE("LFO 2"),
    [PG_LFO3] = LFO_PAGE("LFO 3"), [PG_LFO4] = LFO_PAGE("LFO 4"),
    [PG_SEQ] = { "SEQ",        { {"LENGTH",K_SEQ,SEQ_LENGTH,0}, {"GATE",K_SEQ,SEQ_GATE,0},
                                 {"NOTE",K_SEQNOTE,0,0}, {"SWING",K_SEQ,SEQ_SWING,0} } },
    [PG_SAVE] = { "SAVE",      { {"SLOT",K_SLOT,0,0}, {"",K_NONE,0,0}, {"",K_NONE,0,0}, {"",K_NONE,0,0} } },
    [PG_GLO] = { "GLOBAL",     { {"BPM",K_BPM,0,0}, {"INGR.USB",K_INPUT,0,0},
                                 {"MATERIAL",K_DEST,DEST_M_LEVEL,0}, {"VOLUME",K_VOLUME,0,0} } },
    [PG_MIDI] = { "MIDI E BUFFER", { {"CANALE IN",K_MIDICH,0,0}, {"SYNC",K_SYNC,0,0},
                                 {"QUALITA",K_QUALITY,0,0}, {"BATTERIA",K_BATT,0,0} } },
    [PG_ARP] = { "ARP",        { {"MODO",K_ARP,0,0}, {"RATE",K_ARP,1,0}, {"OTTAVE",K_ARP,2,0}, {"GATE",K_ARP,3,0} } },
};

static const char *const scale_name[] = { "CROMATICA", "MAGGIORE", "MINORE", "PENTA MAG", "PENTA MIN", "QUINTE", "OTTAVE" };
static const char *const rate_name[] = { "SYNC", "FREE" };
static const char *const scan_name[] = { "STRETCH", "POSITION", "DLY SYNC", "DLY FREE" };
static const char *const spray_name[] = { "RANDOM", "RND MONO", "WARP", "WARP MONO" };
static const char *const wet_name[] = { "MIX", "SEND" };
static const char *const loop_name[] = { "ONE-SHOT", "LOOP", "PINGPONG" };
static const char *const filter_name[] = { "LOW PASS", "BAND PASS", "HIGH PASS" };
static const char *const color_name[] = { "SOFT", "FOLD" };
static const char *const retrig_name[] = { "FREE RUN", "RETRIG" };
static const char *const note_name[12] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
static const char *const fx_time_name[] = { "1/32", "1/16", "1/8T", "1/8", "1/8.", "1/4" };
static const char *const arp_mode_name[] = { "OFF", "SU", "GIU", "SU-GIU", "SU-GIU+", "CASUALE", "COME SUONI", "ACCORDO" };
static const char *const arp_rate_name[] = { "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32" };

/* ---------------------------------------------------------------- stato UI */
static struct track *T;
static unsigned page, sel_on;
static int octave;
static unsigned save_slot, source_saw = 1, preset_cursor = PRESET_SLOTS - 1;
/* Batteria: ADC 0..1023 dal pannello, mediato. La scala in percentuale è una
 * stima da tarare (pagina MIDI, KNOB 4 mostra il valore grezzo). */
#define BATT_EMPTY 560.0f
#define BATT_FULL  660.0f
static float batt_adc;
static unsigned batt_percent(void)
{
    float p = (batt_adc - BATT_EMPTY) / (BATT_FULL - BATT_EMPTY);
    return (unsigned)(ge_clampf(p, 0.0f, 1.0f) * 100.0f + 0.5f);
}
static uint32_t prev_buttons, prev_keys, frame_at, notice_until, splash_until;
#define DEVICE_NAME "SORSO 4"
#define DEVICE_SUBTITLE "GRANULARE V0.9.4"
static const char *notice;
static char notice_buf[24];
static uint64_t led_cache;
static int16_t key_note[27];

/* fotografia per il disegno, presa al massimo ogni 50 ms */
static struct {
    unsigned page, sel_on, locked, playing, current, grains, pending, splash, batt, ext_sync;
    float bpm, fill, buffer_seconds;
    uint8_t wave[112];
    uint8_t gx[MOSAIC_MAX_GRAINS], gy[MOSAIC_MAX_GRAINS], gs[MOSAIC_MAX_GRAINS];
    char title[16], val[4][12], name[4][10];
    uint8_t bar[4], eff[4], modded[4], mode_shown[4];
    int8_t lfo[112];
    unsigned lfo_index;
    uint16_t seq_on; uint8_t seq_note[16]; unsigned seq_sel;
    char slot[8][13];
    char status[32];
    char notice[24];
} snap;
static uint32_t band_hash[BANDS];
static unsigned band_next, band_dirty;     /* bit per banda da (ri)disegnare */

/* ---------------------------------------------------------------- testo */
static void put_str(char *dst, unsigned cap, const char *s)
{
    unsigned i = 0;
    while (s[i] && i + 1 < cap) { dst[i] = s[i]; ++i; }
    dst[i] = 0;
}
static char *put_int(char *p, int v)
{
    char tmp[12]; unsigned n = 0;
    if (v < 0) { *p++ = '-'; v = -v; }
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < sizeof tmp);
    while (n) *p++ = tmp[--n];
    *p = 0;
    return p;
}
static char *put_fixed(char *p, float v, unsigned decimals)  /* v >= 0 */
{
    unsigned scale = decimals == 2 ? 100u : decimals == 1 ? 10u : 1u;
    unsigned x = (unsigned)(v * (float)scale + 0.5f);
    p = put_int(p, (int)(x / scale));
    if (decimals) {
        *p++ = '.';
        unsigned f = x % scale;
        if (decimals == 2 && f < 10) *p++ = '0';
        p = put_int(p, (int)f);
    }
    return p;
}
static char *put_txt(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static void fmt_percent(char *o, float v) { char *p = put_int(o, (int)(v * 100.0f + 0.5f)); put_txt(p, "%"); }
static void fmt_signed(char *o, int v, const char *unit)
{
    char *p = o;
    if (v > 0) *p++ = '+';
    p = put_int(p, v);
    put_txt(p, unit);
}
static void fmt_note(char *o, unsigned n)
{
    char *p = put_txt(o, note_name[n % 12]);
    put_int(p, (int)(n / 12) - 1);
}
static void fmt_seconds(char *o, float s)
{
    if (s < 1.0f) { char *p = put_int(o, (int)(s * 1000.0f + 0.5f)); put_txt(p, " MS"); }
    else { char *p = put_fixed(o, s, 1); put_txt(p, " S"); }
}

/* ---------------------------------------------------------------- parametri */
static struct mod *page_mod(void) { return &T->mods.m[page - PG_LFO1]; }

static float knob_get(const struct knob *k)
{
    switch (k->kind) {
    case K_DEST:    return track_param_get(T, k->idx);
    case K_ENV:     return T->material.env_knob[k->idx];
    case K_MOD:     return page_mod()->knob[k->idx];
    case K_SEQ:     return T->seq.knob[k->idx];
    case K_SEQNOTE: return (float)(T->seq.note[T->seq.selected] - 36) / 48.0f;
    case K_SLOT:    return (float)save_slot / 7.0f;
    case K_BPM:     return (T->mosaic.bpm - 40.0f) / 160.0f;
    case K_INPUT:   return T->input_gain;
    case K_VOLUME:  return T->level;
    case K_MIDICH:  return (float)granular_midi_channel() / 16.0f;
    case K_SYNC:    return (float)granular_sync_external();
    case K_BATT:    return (float)batt_percent() / 100.0f;
    case K_QUALITY: return T->mosaic.hifi_request ? 1.0f : 0.0f;
    case K_ARP: {
        unsigned m, r, o; float g; granular_arp_get(&m, &r, &o, &g);
        return k->idx == 0 ? (float)m / 7.0f : k->idx == 1 ? (float)r / 5.0f : k->idx == 2 ? (float)(o - 1) / 3.0f : g;
    }
    }
    return 0.0f;
}

/* numero di scatti dell'intera corsa (0 = continuo, 128 scatti con accelerazione) */
static unsigned knob_steps(const struct knob *k)
{
    if (k->kind == K_DEST) {
        switch (k->idx) {
        case DEST_PITCH: case DEST_M_PITCH: return 49;
        case DEST_RATE: return T->mosaic.rate_mode == MOSAIC_RATE_SYNC ? MOSAIC_DIV_COUNT : 0;
        case DEST_SCAN: return T->mosaic.scan_mode == MOSAIC_SCAN_DELAY_SYNC ? MOSAIC_DIV_COUNT : 0;
        case DEST_TIME: return T->fx.time_mode == FX_TIME_SYNC ? FX_DELAY_DIVS : 0;
        }
        return 0;
    }
    if (k->kind == K_MOD) {
        if (k->idx == MOD_P_SHAPE) return MOD_SHAPE_COUNT;
        if (k->idx == MOD_P_DEST) return DEST_COUNT;
        if (k->idx == MOD_P_RATE && page_mod()->rate_mode == MOD_SYNC) return MOD_DIVS;
        return 0;
    }
    if (k->kind == K_SEQ && k->idx == SEQ_LENGTH) return SEQ_STEPS;
    if (k->kind == K_SLOT) return PRESET_SLOTS;
    if (k->kind == K_BPM) return 161;
    if (k->kind == K_MIDICH) return 17;
    if (k->kind == K_SYNC) return 2;
    if (k->kind == K_QUALITY) return 2;
    if (k->kind == K_ARP) return k->idx == 0 ? 8 : k->idx == 1 ? 6 : k->idx == 2 ? 4 : 0;
    return 0;
}

static void knob_turn(const struct knob *k, int detents)
{
    if (k->kind == K_NONE || k->kind == K_BATT || !detents) return;
    if (k->kind == K_SEQNOTE) {
        int n = (int)T->seq.note[T->seq.selected] + detents;
        T->seq.note[T->seq.selected] = (uint8_t)(n < 24 ? 24 : n > 96 ? 96 : n);
        return;
    }
    if (k->kind == K_SLOT) {
        int s = (int)save_slot + detents;
        save_slot = (unsigned)(s < 0 ? 0 : s > 7 ? 7 : s);
        return;
    }
    unsigned steps = knob_steps(k);
    float v = knob_get(k);
    if (steps > 1) {
        int i = (int)(v * (float)(steps - 1) + 0.5f) + detents;
        if (i < 0) i = 0;
        if (i > (int)steps - 1) i = (int)steps - 1;
        v = (float)i / (float)(steps - 1);
    } else {
        int a = detents < 0 ? -detents : detents;
        int gain = a < 2 ? 1 : a < 4 ? 2 : 4;              /* giro veloce = passi più ampi */
        v += (float)(detents * gain) / 128.0f;
    }
    v = ge_clampf(v, 0.0f, 1.0f);
    switch (k->kind) {
    case K_DEST:   track_param_set(T, k->idx, v); break;
    case K_ENV:    T->material.env_knob[k->idx] = v; break;
    case K_MOD:    page_mod()->knob[k->idx] = v; break;
    case K_SEQ:    T->seq.knob[k->idx] = v; break;
    case K_BPM:    T->mosaic.bpm = 40.0f + v * 160.0f; break;
    case K_INPUT:  T->input_gain = v; break;
    case K_VOLUME: T->level = v; break;
    case K_MIDICH: granular_midi_set_channel((unsigned)(v * 16.0f + 0.5f)); break;
    case K_SYNC:   granular_sync_set_external(v > 0.5f); break;
    case K_QUALITY: mosaic_set_hifi(&T->mosaic, v > 0.5f); break;
    case K_ARP: {
        unsigned m, r, o; float g; granular_arp_get(&m, &r, &o, &g);
        if (k->idx == 0) m = (unsigned)(v * 7.0f + 0.5f);
        else if (k->idx == 1) r = (unsigned)(v * 5.0f + 0.5f);
        else if (k->idx == 2) o = 1u + (unsigned)(v * 3.0f + 0.5f);
        else g = v;
        granular_arp_set(m, r, o, g);
        break;
    }
    }
}

/* modalità (SEL acceso + KNOB): puntatore al campo e numero di opzioni */
static volatile uint8_t *mode_field(unsigned m, unsigned *count, const char *const **names)
{
    static const char *const none[] = { "" };
    *names = none; *count = 0;
    switch (m) {
    case M_SCALE:  *count = GE_SCALE_COUNT; *names = scale_name; return &T->mosaic.scale;
    case M_RATE:   *count = 2; *names = rate_name; return &T->mosaic.rate_mode;
    case M_SCAN:   *count = MOSAIC_SCAN_MODE_COUNT; *names = scan_name; return &T->mosaic.scan_mode;
    case M_SPRAY:  *count = MOSAIC_SPRAY_MODE_COUNT; *names = spray_name; return &T->mosaic.spray_mode;
    case M_WET:    *count = 2; *names = wet_name; return &T->mosaic.wet_mode;
    case M_LOOP:   *count = 3; *names = loop_name; return &T->material.loop_mode;
    case M_FILTER: *count = FX_FILTER_MODE_COUNT; *names = filter_name; return &T->fx.filter_mode;
    case M_COLOR:  *count = FX_COLOR_MODE_COUNT; *names = color_name; return &T->fx.color_mode;
    case M_TIME:   *count = 2; *names = rate_name; return &T->fx.time_mode;
    case M_LFORATE:*count = 2; *names = rate_name; return &page_mod()->rate_mode;
    case M_RETRIG: *count = 2; *names = retrig_name; return &page_mod()->retrig;
    }
    return 0;
}

static void knob_value_text(const struct knob *k, char *o)
{
    float v = knob_get(k);
    o[0] = 0;
    switch (k->kind) {
    case K_NONE: return;
    case K_ENV: fmt_seconds(o, 0.001f * ge_exp2f(v * 13.0f)); return;
    case K_SEQNOTE: { char *p = put_txt(o, "#"); p = put_int(p, (int)T->seq.selected + 1); p = put_txt(p, " "); fmt_note(p, T->seq.note[T->seq.selected]); return; }
    case K_SLOT: { char *p = put_txt(o, "#"); put_int(p, (int)save_slot + 1); return; }
    case K_BPM: put_int(o, (int)(T->mosaic.bpm + 0.5f)); return;
    case K_INPUT: case K_VOLUME: fmt_percent(o, v); return;
    case K_MIDICH: { unsigned c = granular_midi_channel(); if (!c) put_txt(o, "OMNI"); else { char *p = put_txt(o, "CH "); put_int(p, (int)c); } return; }
    case K_SYNC: put_txt(o, granular_sync_external() ? "ESTERNO" : "INTERNO"); return;
    case K_QUALITY: {
#if MOSAIC_ULAW
        /* durata del buffer nella qualità scelta, in centesimi di secondo */
        unsigned hifi = T->mosaic.hifi_request;
        unsigned cs = (unsigned)((float)(hifi ? T->mosaic.capacity / 2u : T->mosaic.capacity) * 100.0f / T->mosaic.sample_rate + 0.5f);
        char *p = put_txt(o, hifi ? "HIFI " : "LOFI ");
        p = put_int(p, (int)(cs / 100u)); p = put_txt(p, ",");
        if (cs % 100u < 10u) p = put_txt(p, "0");
        p = put_int(p, (int)(cs % 100u)); put_txt(p, "S");
#else
        put_txt(o, "16 BIT");
#endif
        return;
    }
    case K_BATT: { char *p = put_int(o, (int)batt_percent()); p = put_txt(p, "% "); put_int(p, (int)(batt_adc + 0.5f)); return; }
    case K_ARP: {
        unsigned m, r, oc; float g; granular_arp_get(&m, &r, &oc, &g);
        if (k->idx == 0) put_txt(o, arp_mode_name[m]);
        else if (k->idx == 1) put_txt(o, arp_rate_name[r]);
        else if (k->idx == 2) put_int(o, (int)oc);
        else fmt_percent(o, g);
        return;
    }
    case K_SEQ:
        if (k->idx == SEQ_LENGTH) { char *p = put_int(o, (int)seq_length(&T->seq)); put_txt(p, " PASSI"); }
        else if (k->idx == SEQ_GATE) fmt_percent(o, seq_gate(&T->seq));
        else if (k->idx == SEQ_SWING) fmt_percent(o, 0.5f + seq_swing(&T->seq) * 0.5f);
        return;
    case K_MOD: {
        struct mod *m = page_mod();
        if (k->idx == MOD_P_SHAPE) put_txt(o, mod_shape_name[mod_shape(m)]);
        else if (k->idx == MOD_P_DEST) put_txt(o, mod_dest_name[mod_dest(m)]);
        else if (k->idx == MOD_P_DEPTH) { int d = (int)(mod_depth(m) * 100.0f); fmt_signed(o, d, ""); }
        else if (m->rate_mode == MOD_FREE) { char *p = put_fixed(o, mod_rate_hz(m, T->mosaic.bpm), 2); put_txt(p, " HZ"); }
        else put_txt(o, mod_division_name[mod_division(m)]);
        return;
    }
    case K_DEST: break;
    }
    switch (k->idx) {
    case DEST_PITCH: case DEST_M_PITCH: fmt_signed(o, (int)((v * 2.0f - 1.0f) * 24.0f + (v >= 0.5f ? 0.5f : -0.5f)), " ST"); return;
    case DEST_RATE:
        if (T->mosaic.rate_mode == MOSAIC_RATE_FREE) { char *p = put_fixed(o, 0.5f * ge_exp2f(v * 9.0f), 1); put_txt(p, " HZ"); }
        else put_txt(o, mosaic_division_name[(unsigned)(v * (MOSAIC_DIV_COUNT - 1) + 0.5f)]);
        return;
    case DEST_SIZE: {
        float b = ge_exp2f(-6.0f + v * 8.0f);
        if (b < 1.0f) { char *p = put_txt(o, "1/"); p = put_int(p, (int)(1.0f / b + 0.5f)); put_txt(p, " B"); }
        else { char *p = put_fixed(o, b, 1); put_txt(p, " B"); }
        return;
    }
    case DEST_CONTOUR: {
        int c = (int)((v * 2.0f - 1.0f) * 100.0f);
        if (c > -6 && c < 6) put_txt(o, "SIN");
        else { char *p = put_txt(o, c < 0 ? "DN " : "UP "); put_int(p, c < 0 ? -c : c); }
        return;
    }
    case DEST_SCAN:
        if (T->mosaic.scan_mode == MOSAIC_SCAN_STRETCH) {
            float s = (v * 2.0f - 1.0f) * 2.0f;
            char *p = put_txt(o, s < 0 ? "X-" : "X");
            put_fixed(p, s < 0 ? -s : s, 2);
        } else if (T->mosaic.scan_mode == MOSAIC_SCAN_DELAY_SYNC)
            put_txt(o, mosaic_division_name[(unsigned)(v * (MOSAIC_DIV_COUNT - 1) + 0.5f)]);
        else fmt_percent(o, v);
        return;
    case DEST_CUTOFF: {
        float hz = 20.0f * ge_exp2f(v * 10.0f);
        if (hz < 1000.0f) { char *p = put_int(o, (int)hz); put_txt(p, " HZ"); }
        else { char *p = put_fixed(o, hz / 1000.0f, 1); put_txt(p, " KHZ"); }
        return;
    }
    case DEST_TONE: fmt_signed(o, (int)((v * 2.0f - 1.0f) * 100.0f), ""); return;
    case DEST_TIME:
        if (T->fx.time_mode == FX_TIME_FREE) fmt_seconds(o, fx_delay_seconds(&T->fx));
        else put_txt(o, fx_time_name[(unsigned)(v * (FX_DELAY_DIVS - 1) + 0.5f)]);
        return;
    }
    fmt_percent(o, v);
}

static void show(const char *msg, uint32_t now)
{
    put_str(notice_buf, sizeof notice_buf, msg);
    notice = notice_buf;
    notice_until = now + 1500u;
}

/* ---------------------------------------------------------------- comandi */
static const uint8_t white_keys[16] = { 0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26 };
static int white_index(unsigned key)
{
    for (unsigned i = 0; i < 16; ++i) if (white_keys[i] == key) return (int)i;
    return -1;
}
static const uint8_t lfo_pages[4] = { PG_LFO1, PG_LFO2, PG_LFO3, PG_LFO4 };

static void set_page(unsigned p) { page = p; }

static void buttons_pressed(uint32_t down, uint32_t now)
{
    if (down & BTN(B_HOME)) set_page(page == PG_G1 ? PG_G2 : PG_G1);
    if (down & BTN(B_EDIT)) set_page(PG_MAT);
    if (down & BTN(B_ENV))  set_page(PG_ENV);
    if (down & BTN(B_GLO))  set_page(page == PG_GLO ? PG_MIDI : PG_GLO);
    if (down & BTN(B_ARP)) {
        if (page == PG_ARP) {                              /* ARP di nuovo: HOLD acceso/spento */
            granular_arp_set_hold(!granular_arp_hold());
            show(granular_arp_hold() ? "HOLD ON" : "HOLD OFF", now);
        } else set_page(PG_ARP);
    }
    if (down & BTN(B_SEQ))  set_page(PG_SEQ);
    if (down & BTN(B_FX))   set_page(page == PG_FIL ? PG_COL : page == PG_COL ? PG_SPC : PG_FIL);
    if (down & BTN(B_LFO))  set_page(page >= PG_LFO1 && page <= PG_LFO3 ? page + 1 : PG_LFO1);
    if (down & BTN(B_SEL))  sel_on = !sel_on;
    if (down & BTN(B_PLAY)) granular_play_toggle();
    if (down & BTN(B_REC))  { granular_lock_toggle(); show(T->mosaic.locked ? "LOCK" : "BUFFER APERTO", now); }
    if (down & BTN(B_OCT_DN) && octave > -2) --octave;
    if (down & BTN(B_OCT_UP) && octave < 2) ++octave;
    if (down & BTN(B_SAVE)) {
        if (page != PG_SAVE) set_page(PG_SAVE);
        else {
            int r = granular_preset_save(save_slot);
            char m[24], *p = put_txt(m, r ? "ERRORE FLASH " : "SALVATO IN ");
            put_int(p, r ? r : (int)save_slot + 1);
            show(m, now);
        }
    }
    (void)lfo_pages;
}

static void keys_changed(uint32_t keys, uint32_t now)
{
    uint32_t down = keys & ~prev_keys, up = prev_keys & ~keys;
    for (unsigned k = 0; k < 27; ++k) {
        if (up & (1u << k) && key_note[k] >= 0) { granular_note((uint8_t)key_note[k], 0); key_note[k] = -1; }
        if (!(down & (1u << k))) continue;
        int w = white_index(k);
        if (page == PG_SEQ && w >= 0) { granular_step_key((unsigned)w); continue; }
        if (page == PG_SAVE && w >= 0) {
            if (w < PRESET_SLOTS) {
                save_slot = (unsigned)w;
                if (granular_preset_load((unsigned)w)) {
                    char m[24], *p = put_txt(m, "CARICATO ");
                    put_txt(p, granular_preset_name((unsigned)w));
                    show(m, now);
                } else show("SLOT VUOTO", now);
            }
            continue;
        }
        int n = (int)FIRST_NOTE + (int)k + 12 * octave;
        if (n < 0 || n > 127) continue;
        key_note[k] = (int16_t)n;
        granular_note((uint8_t)n, 100);
    }
}

static void encoders_turned(const int16_t *e, uint32_t now)
{
    if (e[E_SELECT]) {
        /* SELECT scorre solo le sottopagine della sezione aperta col pulsante:
         * HOME 1-2, FX filter/color/space, LFO 1-4. Le sezioni si scelgono coi pulsanti. */
        unsigned first = page, count = 1;
        if (page <= PG_G2) { first = PG_G1; count = 2; }
        else if (page >= PG_FIL && page <= PG_SPC) { first = PG_FIL; count = 3; }
        else if (page >= PG_LFO1 && page <= PG_LFO4) { first = PG_LFO1; count = 4; }
        else if (page == PG_GLO || page == PG_MIDI) { first = PG_GLO; count = 2; }
        if (count > 1) {
            int i = (int)(page - first) + (e[E_SELECT] > 0 ? 1 : -1);
            set_page(first + (unsigned)((i + (int)count) % (int)count));
        }
    }
    if (e[E_PRESETS]) {
        /* PRESETS: sfoglia e carica i preset salvati (slot vuoti saltati). BPM sta in GLO. */
        int dir = e[E_PRESETS] > 0 ? 1 : -1;
        for (unsigned tries = 0; tries < PRESET_SLOTS; ++tries) {
            preset_cursor = (unsigned)(((int)preset_cursor + dir + PRESET_SLOTS) % PRESET_SLOTS);
            if (granular_preset_load(preset_cursor)) {
                char m[24], *q = put_int(m, (int)preset_cursor + 1);
                q = put_txt(q, " ");
                put_txt(q, granular_preset_name(preset_cursor));
                show(m, now);
                save_slot = preset_cursor;
                break;
            }
        }
    }
    if (e[E_ALGO]) {
        /* ALGORITHM: forma d'onda dell'oscillatore interno, oppure SOLO USB
         * (oscillatore muto: nel buffer entra solo l'audio da PC/telefono). */
        static const char *const names[WAVE_COUNT + 1] = {
            "OSC: SEGA", "OSC: QUADRA", "OSC: TRIANGOLO", "OSC: SINUSOIDE",
            "OSC: RUMORE", "OSC: WAVETABLE", "SORGENTE: SOLO USB" };
        unsigned cur = source_saw ? T->material.wave : WAVE_COUNT;
        if (cur > WAVE_COUNT) cur = 0;
        cur = (cur + (e[E_ALGO] > 0 ? 1u : WAVE_COUNT)) % (WAVE_COUNT + 1u);
        T->material.source = MATERIAL_SAW;
        if (cur < WAVE_COUNT) {
            T->material.wave = (uint8_t)cur;
            if (!source_saw || track_param_get(T, DEST_M_LEVEL) < 0.05f) track_param_set(T, DEST_M_LEVEL, 0.8f);
            source_saw = 1;
        } else {
            source_saw = 0;
            track_param_set(T, DEST_M_LEVEL, 0.0f);
        }
        show(names[cur], now);
    }
    for (unsigned i = 0; i < 4; ++i) {
        int d = e[E_K1 + i];
        if (!d) continue;
        const struct knob *k = &pages[page].k[i];
        if (sel_on && k->mode) {
            unsigned count; const char *const *names;
            volatile uint8_t *f = mode_field(k->mode, &count, &names);
            if (f && count) *f = (uint8_t)(((int)*f + (d > 0 ? 1 : -1) + (int)count) % (int)count);
        } else knob_turn(k, d);
    }
}

/* ---------------------------------------------------------------- LED */
static void leds_update(uint32_t now)
{
    uint64_t want = 0;
    const unsigned lit_page[PG_COUNT] = {
        [PG_G1] = B_HOME, [PG_G2] = B_HOME, [PG_MAT] = B_EDIT, [PG_ENV] = B_ENV,
        [PG_FIL] = B_FX, [PG_COL] = B_FX, [PG_SPC] = B_FX,
        [PG_LFO1] = B_LFO, [PG_LFO2] = B_LFO, [PG_LFO3] = B_LFO, [PG_LFO4] = B_LFO,
        [PG_SEQ] = B_SEQ, [PG_SAVE] = B_SAVE, [PG_GLO] = B_GLO, [PG_MIDI] = B_GLO, [PG_ARP] = B_ARP };
    want |= 1ull << lit_page[page];
    if (sel_on) want |= 1ull << B_SEL;
    {   /* ARP acceso fisso, lampeggiante con HOLD */
        unsigned m, r, o; float g; granular_arp_get(&m, &r, &o, &g);
        if (granular_arp_hold() ? (now & 256u) != 0 : m != 0) want |= 1ull << B_ARP;
    }
    if (T->seq.playing) want |= 1ull << B_PLAY;
    if (T->mosaic.locked) want |= 1ull << B_REC;
    if (octave < 0) want |= 1ull << B_OCT_DN;
    if (octave > 0) want |= 1ull << B_OCT_UP;
    for (unsigned w = 0; w < 16; ++w) {
        unsigned key = white_keys[w], on = 0;
        if (page == PG_SEQ) on = T->seq.on[w] ^ (T->seq.playing && T->seq.current == (int)w && (now & 128u));
        else if (page == PG_SAVE) on = w < PRESET_SLOTS && granular_preset_name(w) != 0;
        if (on) want |= 1ull << (14 + key);
    }
    for (unsigned k = 0; k < 27; ++k) if (key_note[k] >= 0) want |= 1ull << (14 + k);
    uint64_t diff = want ^ led_cache;
    for (unsigned i = 0; i < 41; ++i) if (diff & (1ull << i)) fm1_led_set(i, (int)((want >> i) & 1u));
    led_cache = want;
}

/* ---------------------------------------------------------------- disegno */
#define RGB(r, g, b) (uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))
static const uint16_t C_BG = RGB(7, 9, 10), C_PHOS = RGB(125, 242, 192), C_DIM = RGB(141, 150, 155),
    C_TXT = RGB(233, 245, 240), C_BOX = RGB(20, 26, 28), C_BOXSEL = RGB(18, 59, 48), C_WAVE = RGB(47, 90, 76),
    C_WAVEL = RGB(61, 107, 92), C_REC = RGB(226, 64, 46), C_WHITE = RGB(244, 242, 238), C_LINE = RGB(29, 42, 38),
    C_BARBG = RGB(42, 58, 53), C_MOD = RGB(63, 125, 104);

static const uint8_t font[95][9] = {
#include "font5x9.inc"
};

static uint16_t *band;
static unsigned band_y;

static void fill(int x, int y, int w, int h, uint16_t c)
{
    int y0 = y > (int)band_y ? y : (int)band_y;
    int y1 = y + h < (int)(band_y + BAND_ROWS) ? y + h : (int)(band_y + BAND_ROWS);
    if (x < 0) { w += x; x = 0; }
    if (x + w > (int)FM1_SCREEN_WIDTH) w = (int)FM1_SCREEN_WIDTH - x;
    if (w <= 0 || y0 >= y1) return;
    for (int yy = y0; yy < y1; ++yy) {
        uint16_t *row = band + (unsigned)(yy - (int)band_y) * FM1_SCREEN_WIDTH + x;
        for (int i = 0; i < w; ++i) row[i] = c;
    }
}

static int text(int x, int y, const char *s, uint16_t c, int scale)
{
    if (y + 9 * scale <= (int)band_y || y >= (int)(band_y + BAND_ROWS)) {
        while (*s) { x += 6 * scale; ++s; }
        return x;
    }
    for (; *s; ++s, x += 6 * scale) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t *g = font[ch - 32];
        for (int r = 0; r < 9; ++r) {
            uint8_t bits = g[r];
            if (!bits) continue;
            for (int col = 0; col < 5; ++col)
                if (bits & (0x10 >> col)) fill(x + col * scale, y + r * scale, scale, scale, c);
        }
    }
    return x;
}

static void draw_band(void)
{
    const int x0 = 8, w = 224, top = 30, h = 120, mid = top + h / 2;
    fill(0, (int)band_y, FM1_SCREEN_WIDTH, BAND_ROWS, C_BG);
    if (snap.splash) {                                  /* schermata di avvio */
        int nw = 6 * 4 * (int)(sizeof DEVICE_NAME - 1) - 4;
        text(120 - nw / 2, 92, DEVICE_NAME, C_PHOS, 4);
        int sw = 6 * (int)(sizeof DEVICE_SUBTITLE - 1);
        text(120 - sw / 2, 140, DEVICE_SUBTITLE, C_DIM, 1);
        fill(60, 156, 120, 1, C_LINE);
        return;
    }
    /* barra superiore */
    text(8, 8, snap.title, C_PHOS, 1);
    {
        char b[16], *p = put_int(b, (int)(snap.bpm + 0.5f)); p = put_txt(p, " BPM");
        if (snap.ext_sync) put_txt(p, snap.ext_sync > 1 ? " EXT" : " EXT?");
        text(206 - 6 * (int)strlen(b), 8, b, C_DIM, 1);
        /* icona batteria: 20x10 in alto a destra */
        const int bx = 210, by = 7;
        uint16_t bc = snap.batt <= 15u ? C_REC : C_PHOS;
        fill(bx, by, 20, 1, C_DIM); fill(bx, by + 9, 20, 1, C_DIM);
        fill(bx, by, 1, 10, C_DIM); fill(bx + 19, by, 1, 10, C_DIM);
        fill(bx + 20, by + 3, 2, 4, C_DIM);
        int lv = (int)(snap.batt * 16u + 50u) / 100; if (lv > 16) lv = 16;
        if (lv > 0) fill(bx + 2, by + 2, lv, 6, bc);
    }
    if (snap.locked) { fill(80, 6, 30, 13, C_REC); text(83, 8, "LOCK", C_WHITE, 1); }
    /* area centrale */
    fill(x0, top, w, 1, C_LINE); fill(x0, top + h - 1, w, 1, C_LINE);
    fill(x0, top, 1, h, C_LINE); fill(x0 + w - 1, top, 1, h, C_LINE);
    if (snap.page == PG_SEQ) {
        const int cw = w / 8, ch = h / 2;
        for (unsigned i = 0; i < 16; ++i) {
            int cx = x0 + (int)(i % 8) * cw, cy = top + (int)(i / 8) * ch;
            int on = (snap.seq_on >> i) & 1u, cur = snap.playing && snap.current == i;
            fill(cx + 2, cy + 2, cw - 4, ch - 4, cur ? C_WHITE : on ? C_WAVE : RGB(17, 24, 26));
            if (snap.seq_sel == i) { fill(cx + 2, cy + 2, cw - 4, 2, C_PHOS); fill(cx + 2, cy + ch - 4, cw - 4, 2, C_PHOS); }
            char n[4]; n[0] = (char)('0' + (i + 1) / 10); n[1] = (char)('0' + (i + 1) % 10); n[2] = 0;
            text(cx + 5, cy + 6, n, cur ? C_BG : C_DIM, 1);
            if (on) { char nn[6]; fmt_note(nn, snap.seq_note[i]); text(cx + 4, cy + ch - 18, nn, cur ? C_BG : C_TXT, 1); }
        }
    } else if (snap.page == PG_SAVE) {
        for (unsigned i = 0; i < 8; ++i) {
            int y = top + 3 + (int)i * 14;
            if (i == save_slot) fill(x0 + 1, y - 2, w - 2, 14, C_BOXSEL);
            char line[20], *p = put_int(line, (int)i + 1); p = put_txt(p, "  ");
            put_txt(p, snap.slot[i][0] ? snap.slot[i] : "- VUOTO -");
            text(x0 + 6, y, line, snap.slot[i][0] ? C_TXT : RGB(75, 85, 89), 1);
        }
    } else if (snap.page >= PG_LFO1 && snap.page <= PG_LFO4) {
        fill(x0, mid, w, 1, C_LINE);
        int prev = 0;
        for (int j = 0; j < 112; ++j) {
            int idx = (int)((snap.lfo_index + 1u + (unsigned)j) % 112u);
            int y = mid - snap.lfo[idx] * 50 / 127;
            if (!j) prev = y;
            int lo = y < prev ? y : prev, hi = y < prev ? prev : y;   /* segmento continuo */
            fill(x0 + j * 2, lo - 1, 2, hi - lo + 3, C_PHOS);
            prev = y;
        }
    } else {
        int fillw = (int)((float)w * snap.fill);
        for (int b = 0; b < 112; ++b) {
            int a = snap.wave[b] * (h / 2) / 255;
            int bx = x0 + b * fillw / 112;
            int bw = (b + 1) * fillw / 112 - b * fillw / 112;
            fill(bx, mid - a, bw > 1 ? bw : 1, a > 0 ? a * 2 : 1, snap.locked ? C_WAVEL : C_WAVE);
        }
        fill(x0 + fillw - 1, top, 2, h, snap.locked ? C_REC : C_WHITE);
        for (unsigned g = 0; g < snap.grains; ++g) {
            int s = 1 + snap.gs[g] / 64;
            fill(x0 + snap.gx[g] * fillw / 255 - s, top + snap.gy[g] * h / 255 - s, 2 * s + 1, 2 * s + 1, C_PHOS);
        }
    }
    text(8, top + h + 6, snap.status, C_DIM, 1);
    /* quattro riquadri dei KNOB */
    for (int i = 0; i < 4; ++i) {
        int bx = 8 + i * 57, by = 176;
        fill(bx, by, 53, 56, snap.mode_shown[i] ? C_BOXSEL : C_BOX);
        text(bx + 4, by + 5, snap.name[i], C_DIM, 1);
        if (snap.modded[i]) text(bx + 46, by + 5, "~", C_PHOS, 1);
        text(bx + 4, by + 22, snap.val[i], C_TXT, 1);
        if (snap.name[i][0]) {
            fill(bx + 4, by + 44, 45, 4, C_BARBG);
            fill(bx + 4, by + 44, 45 * snap.bar[i] / 255, 4, snap.modded[i] ? C_MOD : C_PHOS);
            if (snap.modded[i]) fill(bx + 3 + 45 * snap.eff[i] / 255, by + 41, 2, 10, C_WHITE);
        }
    }
    if (snap.notice[0]) {
        fill(14, 100, 212, 30, C_REC);
        int tw = 6 * (int)strlen(snap.notice);
        text(120 - tw / 2, 110, snap.notice, C_WHITE, 1);
    }
}

static void take_snapshot(uint32_t now)
{
    const struct page_def *pd = &pages[page];
    struct mosaic *m = &T->mosaic;
    snap.splash = (int32_t)(splash_until - now) > 0;
    snap.page = page; snap.sel_on = sel_on; snap.locked = m->locked;
    snap.playing = T->seq.playing; snap.current = (unsigned)(T->seq.current < 0 ? 99 : T->seq.current);
    snap.bpm = m->bpm;
    snap.batt = batt_percent();
    snap.ext_sync = granular_sync_external() ? 1u + granular_sync_receiving(now) : 0u;
    put_str(snap.title, sizeof snap.title, page == PG_ARP && granular_arp_hold() ? "ARP - HOLD" : pd->title);
    if (!m->buf || !m->len) { band_dirty = (1u << BANDS) - 1u; return; }  /* motore non ancora pronto */
    /* forma d'onda del buffer: dal più vecchio (sinistra) al più recente */
    uint32_t valid = m->filled ? m->filled : 1, per = valid / 112u ? valid / 112u : 1u;
    uint32_t start = (m->write + m->len - valid) % m->len;
    for (unsigned b = 0; b < 112; ++b) {
        int peak = 0;
        uint32_t p = (start + b * per) % m->len;
        for (uint32_t k = 0; k < per; k += 16) {
            int v = mosaic_get(m, (p + k) % m->len); if (v < 0) v = -v; if (v > peak) peak = v;
        }
        snap.wave[b] = (uint8_t)(peak >> 7);
    }
    snap.fill = (float)m->filled / (float)m->len;
    snap.buffer_seconds = (float)m->len / m->sample_rate;
    unsigned c = 0;
    for (unsigned i = 0; i < MOSAIC_MAX_GRAINS; ++i) {
        const struct mosaic_grain *g = &m->grain[i];
        if (!g->active) continue;
        float age = (float)m->write - g->pos;
        while (age < 0) age += (float)m->len;
        float x = 1.0f - age / (float)valid, e = g->phase < g->peak ? g->phase / g->peak : (1.0f - g->phase) / (1.0f - g->peak);
        snap.gx[c] = (uint8_t)(ge_clampf(x, 0, 1) * 255.0f);
        snap.gy[c] = (uint8_t)(ge_clampf(0.5f - (g->gain_r - g->gain_l) * 0.4f, 0, 1) * 255.0f);
        snap.gs[c] = (uint8_t)(ge_clampf(e, 0, 1) * 255.0f);
        ++c;
    }
    snap.grains = c;
    /* LFO della pagina */
    if (page >= PG_LFO1 && page <= PG_LFO4) {
        snap.lfo_index = (snap.lfo_index + 1u) % 112u;
        snap.lfo[snap.lfo_index] = (int8_t)(ge_clampf(page_mod()->value, -1, 1) * 127.0f);
    }
    /* SEQ e SAVE */
    snap.seq_on = 0;
    for (unsigned s = 0; s < 16; ++s) { if (T->seq.on[s]) snap.seq_on |= (uint16_t)(1u << s); snap.seq_note[s] = T->seq.note[s]; }
    snap.seq_sel = T->seq.selected;
    for (unsigned s = 0; s < 8; ++s) { const char *n = granular_preset_name(s); put_str(snap.slot[s], 13, n ? n : ""); }
    /* riga di stato */
    char *p = snap.status;
    if (page == PG_SEQ) {
        p = put_txt(p, snap.playing ? "> IN CORSA  PASSO " : "  FERMO  PLAY PER AVVIARE");
        if (snap.playing) put_int(p, (int)snap.current + 1);
    } else if (page == PG_SAVE) {
        p = put_txt(p, "01-08 CARICA  SAVE SALVA #"); put_int(p, (int)save_slot + 1);
    } else if (page >= PG_LFO1 && page <= PG_LFO4) {
        p = put_fixed(p, mod_rate_hz(page_mod(), m->bpm), 2); p = put_txt(p, " HZ > ");
        put_txt(p, mod_dest_name[mod_dest(page_mod())]);
    } else {
        p = put_int(p, (int)c); p = put_txt(p, " GRANI  BUFFER "); p = put_fixed(p, snap.buffer_seconds, 2); put_txt(p, " S");
    }
    /* riquadri */
    for (unsigned i = 0; i < 4; ++i) {
        const struct knob *k = &pd->k[i];
        put_str(snap.name[i], sizeof snap.name[i], k->name);
        snap.mode_shown[i] = sel_on && k->mode;
        if (snap.mode_shown[i]) {
            unsigned count; const char *const *names;
            volatile uint8_t *f = mode_field(k->mode, &count, &names);
            put_str(snap.val[i], sizeof snap.val[i], f && *f < count ? names[*f] : "");
        } else knob_value_text(k, snap.val[i]);
        float v = knob_get(k);
        snap.bar[i] = (uint8_t)(ge_clampf(v, 0, 1) * 255.0f);
        snap.modded[i] = 0;
        if (k->kind == K_DEST) {
            float e = track_param_effective(T, k->idx);
            snap.eff[i] = (uint8_t)(ge_clampf(e, 0, 1) * 255.0f);
            snap.modded[i] = e - v > 0.004f || v - e > 0.004f;
        }
    }
    if (notice && (int32_t)(notice_until - now) > 0) put_str(snap.notice, sizeof snap.notice, notice);
    else { snap.notice[0] = 0; notice = 0; }
    band_dirty = (1u << BANDS) - 1u;
}

static uint32_t hash_band(void)
{
    uint32_t h = 2166136261u;
    const uint32_t *w = (const uint32_t *)band;
    for (unsigned i = 0; i < FM1_SCREEN_WIDTH * BAND_ROWS / 2; ++i) h = (h ^ w[i]) * 16777619u;
    return h;
}

static void paint(void)
{
    uint32_t started = fm1_millis();
    for (unsigned n = 0; n < BANDS && band_dirty; ++n) {
        if (fm1_screen_pending()) return;               /* DMA ancora occupato */
        unsigned b = band_next;
        band_next = (band_next + 1u) % BANDS;
        if (!(band_dirty & (1u << b))) continue;
        band_dirty &= ~(1u << b);
        band_y = b * BAND_ROWS;
        draw_band();
        uint32_t h = hash_band();
        if (h == band_hash[b]) continue;                /* invariata: niente trasferimento */
        if (fm1_screen_submit(0, band_y, FM1_SCREEN_WIDTH, BAND_ROWS, band, FM1_SCREEN_WIDTH * BAND_ROWS)) {
            band_hash[b] = 0; band_dirty |= 1u << b; return;
        }
        band_hash[b] = h;
        if (fm1_millis() - started >= 4u) return;
    }
}

/* ---------------------------------------------------------------- ingresso */
void granular_ui_init(void)
{
    T = granular_track();
    band = groove_screen_band_buffer();
    page = PG_G1; sel_on = 0; octave = 0; save_slot = 0; source_saw = 1;
    for (unsigned k = 0; k < 27; ++k) key_note[k] = -1;
    memset(band_hash, 0, sizeof band_hash);
    led_cache = ~0ull;                                  /* forza il primo aggiornamento */
    struct fm1_controls c;
    fm1_controls_read(&c);                              /* scarta i movimenti accumulati */
    prev_buttons = c.buttons; prev_keys = c.keys;
    notice = 0; frame_at = fm1_millis() - 1000u;
    splash_until = fm1_millis() + 1800u;                /* nome del dispositivo all'accensione */
}

void granular_ui_control(void)
{
    struct fm1_controls c;
    fm1_controls_read(&c);
    uint32_t now = fm1_millis();
    granular_poll(now, c.buttons | c.keys);             /* avvio ritardato del motore, preset */
    batt_adc = batt_adc <= 0.0f ? (float)c.battery : batt_adc + ((float)c.battery - batt_adc) * 0.01f;
    if (granular_engine_state() >= 2 && (int32_t)(notice_until - now) < 300) {
        notice = 0;                                      /* motore spento: lo dice sempre */
        show(granular_engine_state() == 2 ? "SAFE MODE - AUDIO OFF" : "CPU OVERLOAD - AUDIO OFF", now);
        splash_until = now;
    }
    if (groove_master_update(c.knob)) {
        unsigned level = fm1_engine_output_level();
        char m[24], *p = put_txt(m, "MASTER ");
        put_int(p, (int)((level * 100u + 63u) / 127u));
        show(m, now);
    }
    unsigned input = c.buttons != prev_buttons || c.keys != prev_keys;
    for (unsigned i = 0; i < 7; ++i) input |= c.encoders[i] != 0;
    buttons_pressed(c.buttons & ~prev_buttons, now);
    keys_changed(c.keys, now);
    encoders_turned(c.encoders, now);
    prev_buttons = c.buttons; prev_keys = c.keys;
    leds_update(now);
    if (input) splash_until = now;
    if (input || now - frame_at >= 50u) { frame_at = now; take_snapshot(now); }
    paint();
}
