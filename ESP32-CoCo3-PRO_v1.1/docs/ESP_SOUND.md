# ESP SOUND card

(C) 2026 Luc Dion

A virtual sound card that exists only in this emulator. It uses **$FF74-$FF77**, takes no cartridge slot, and works with
or without a Multi-Pak.

- Turn it on: **F12 > CART SLOT & COM > ESP SOUND CARD**. It is OFF by default. When it is OFF, these addresses behave
  as on a real CoCo 3.
- Volume: **F12 > MONITOR > ESP SOUND VOLUME**.
- Sound files go in `/ESP-SOUND/` on the SD card.

## Registers

| Address | Read | Write |
|---|---|---|
| $FF74 | OPL2 status | OPL2 register number |
| $FF75 | $00 | OPL2 register value |
| $FF76 | reply byte ($00 if none) | command and data |
| $FF77 | card status (bits 7-6 = 01: card present) | control |

A program can detect the card with `PEEK(&HFF77) AND 192`, which gives 64.

## Commands (written to $FF76)

| Codes | Use |
|---|---|
| $20-$24 | samples 0-31: upload, play, free, copy from CoCo RAM (8-bit PCM, IMA ADPCM) |
| $30, $31 | load a sample from disk or from the SD card |
| $32-$35 | stream a WAV or MP3 file from the SD card |
| $40-$45 | IMF and ProTracker .MOD music: upload, play, stop, pause, from RAM, free |
| $46-$49 | live .MOD control: channel volume and fade, tempo, transpose, synchronised jump |
| $60-$65 | fade, duck, events (with an interrupt on the CART line), position, marker |
| $66-$69 | echo, reverb, send levels, FM quality |
| $6A, $6B | .MOD settings and jump |
| $6C-$6F | SP0256-AL2 speech: speak, settings, stop, status |
| $70-$73 | SSEE recorded speech: text, say, voice, status |

The BASIC programs in `Test disks/ESP SOUND` show the parameters. `ESLIB.DSK` holds a BASIC library: `MERGE"ESLIB"`.

## Demo disks

| Disk | Shows | File you supply in `/ESP-SOUND/` |
|---|---|---|
| `ESSOUND2.DSK` | samples and effects | |
| `ESSOUND3.DSK` | WAV streaming | `TEST.WAV` |
| `ESSOUND4.DSK` | IMF music | |
| `ESSOUND5.DSK` | MP3 player | `TEST.MP3` |
| `ESSOUND6.DSK` | fades, ducking, events | `TEST.MP3` |
| `ESSOUND7.DSK` | echo and reverb | `TEST.MP3` |
| `ESSOUND8.DSK` | .MOD player | |
| `ESSOUND9.DSK` | SP0256-AL2 speech | `sp0256-al2.bin` (2 KB) |
| `ESSOUND10.DSK` | live .MOD control | |
| `ESLIB.DSK` | BASIC library and example | |

Copy the files of `SD_CARD/ESP-SOUND` to `/ESP-SOUND/` on the SD card first. MP3 files at 22-32 kHz mono, 48-80 kb/s, work
best. SSEE speech needs voice banks (`/ESP-SOUND/SSEE/VOICE0.SSB`), which are not in this repository.

## Speech/Sound Pak

This is a separate cartridge, the Tandy 26-3144: **F12 > CART SLOT & COM > slot > SPEECH/SOUND PAK**. Put your own
`pic-7040-510.bin` (4 KB) and `sp0256-al2.bin` (2 KB) in `/ESP-SOUND/`. The menu line **ROMS (SD /ESP-SOUND/)** shows if
they were found. `SSC1.DSK` is a speech demo.
