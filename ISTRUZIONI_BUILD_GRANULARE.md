# Build di prova del firmware granulare (v0.6)

Questa cartella è `fm1_open` ufficiale con il motore granulare già collegato:
- `app/granular/` — motore (MOSAIC-like + sampler/sega + FX filter/color/space + 4 LFO + sequencer 16 passi + 8 preset in flash) e aggancio
- `app/audio_output.c` — l'uscita è il motore granulare (`FM1_GRANULAR 1`; metti 0 per tornare all'originale)
- `app/midi_router.c` — tastiera e MIDI esterno suonano il granulare

Cosa aspettarsi: l'FM-1 si accende con la sua interfaccia granulare (stessa del simulatore).

| Controllo | Funzione |
|---|---|
| KNOB 1–4 | parametri della pagina (con **SEL** acceso: cambiano la modalità) |
| SELECT | pagina successiva/precedente |
| ALGORITHM | sorgente: sega interna / solo ingresso USB |
| PRESETS | BPM |
| MASTER | volume |
| HOME | Granular 1 ↔ 2 · **EDIT** Material · **ENV** · **FX** Filter→Color→Space · **LFO** 1→4 · **SEQ** · **SAVE** · **GLO** |
| PLAY / REC | avvia-ferma il sequencer / LOCK del buffer |
| Tasti | suonano; in SEQ i bianchi 01–16 sono i passi; in SAVE i bianchi 01–08 caricano i preset, SAVE di nuovo salva |

Non ancora presenti: ARP e la lettura dei sample del banco (sono compressi SEA: prossimo passo).
In `app/audio_output.c` e `app/screen.c`, `FM1_GRANULAR 0` riporta al firmware originale.

## 1. Prima di tutto: backup
Apri il workbench ufficiale (open.m-vave.com/fm1-workbench) e salva progetti, sample e voci.
**Importante:** i preset granulari possono usare lo spazio dei banchi DX7 utente: salva le voci DX7 prima di installare.

## 2. Toolchain (una volta sola)
Installa il **JieLi Windows toolchain 2.5.3** dal link nel `README.md` (sezione Build).
Deve finire in `C:\JL\pi32` (deve esistere `C:\JL\pi32\bin\clang.exe`).

## 3. Compilare
Apri PowerShell in questa cartella ed esegui:
```
.\sdk\Build.ps1 -FirmwareOnly -Toolchain 'C:\JL\pi32'
```
Se PowerShell blocca lo script: `powershell -ExecutionPolicy Bypass -File .\sdk\Build.ps1 -FirmwareOnly -Toolchain 'C:\JL\pi32'`

Se va tutto bene vedrai `SRAM/BLE/USB checks passed` e il file `FM1_OFFICIAL_OPEN.fwsc` dentro `build\`.

**Se fallisce per la RAM** (heap sotto 48 KB o SRAM piena), in ordine:
1. in `app\granular\granular_glue.c` cambia `#define GRANULAR_BUFFER_MS 1500` in `1000` (−44 KB);
2. in `app\granular\fx.h` riduci `FX_DELAY_HALF_FRAMES` da `16384` a `8192` (−16 KB).
La v0.6 usa circa 132 KB (buffer) + 44 KB (FX) + 5 KB (traccia e preset).

**Mandami l'output completo** in ogni caso (anche se va bene): mi serve il numero di byte usati.

## 4. Caricare sul dispositivo
Non caricarlo finché non abbiamo letto insieme l'output della build.
Per tornare indietro: il workbench ha "torna alla V15 originale".
