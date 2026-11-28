# Sorso 4

**Sorso 4** è un firmware di sintesi granulare per M-VAVE FM-1, ispirato al comportamento del Torso S-4
(nessun codice originale Torso). Basato sul firmware open ufficiale `m-vave/fm1_open`.

**Stato: v0.6, prima prova su hardware.** Usare a proprio rischio; fare il backup dal
workbench ufficiale prima di installare (progetti, sample, voci DX7).

## Cosa c'è
- Granulare ritmico: PITCH su scala, RATE sync/free, SIZE, CONTOUR, SCAN (4 modalità),
  SPRAY (4), PATTERN, WET, LOCK del buffer (1,5 s), fino a 64 grani, uscita stereo.
- Sorgenti: sega interna, ingresso audio USB.
- Effetti: FILTER (LP/BP/HP), COLOR (soft/fold/crush), SPACE (delay ping-pong + riverbero).
- 4 LFO su 25 destinazioni, sequencer a 16 passi con swing, 8 preset in flash (4 di fabbrica).
- Interfaccia sul pannello dell'FM-1 e simulatore nel browser con lo stesso codice.

## Dove
- `app/granular/` motore, interfaccia, aggancio al firmware (`granular_glue.c`, `granular_ui.c`)
- `app/audio_output.c`, `app/midi_router.c`, `app/screen.c`: punti d'aggancio (`FM1_GRANULAR 0` = firmware originale)
- `tests/` test del motore su PC (`make -C tests test`)
- `tools/simulatore/` simulatore WebAssembly (`sh tools/simulatore/build.sh`)

## Compilazione
Ogni push compila tutto su GitHub Actions (scheda **Actions** → ultima esecuzione → **Artifacts**):
- `firmware-fm1-granulare`: `FM1-Official-Open-Source.html` (workbench offline con il firmware e il V15 di recupero) e `build_log.txt`
- `simulatore`: pagina HTML del simulatore
- `demo-wav`: scenari audio del motore

In locale su Windows: toolchain JieLi 2.5.3 in `C:\JL\pi32`, poi `COMPILA_FIRMWARE.bat`.

## Installazione
Aprire `FM1-Official-Open-Source.html` in Chrome o Edge, collegare l'FM-1 via USB e aggiornare.
Per tornare indietro: stessa pagina o workbench ufficiale → V15 originale.

Licenza: codice app GPL-3.0 con l'eccezione di linking dell'SDK FM1 (vedi `LICENSE.md`, `THIRD_PARTY.md`).
