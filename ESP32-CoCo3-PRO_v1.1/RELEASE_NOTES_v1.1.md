# ESP32-CoCo3-PRO v1.1

(C) 2026 Luc Dion — December 2026 — firmware build **1.1.147**

## Before you update: copy your ROM files

The firmware no longer contains the CoCo ROMs. Put your own files in the `/ROMS` folder of the SD card:

| File | Size | Use |
|---|---|---|
| `/ROMS/coco3.rom` | 32768 bytes | CoCo 3 ROM, required |
| `/ROMS/disk11.rom` | 8192 bytes | Disk BASIC, needed for floppy disks |

Without `coco3.rom`, or without an SD card, the emulator only shows a message.

## Accuracy

The corrections come from test programs run on real 1986 and 1987 CoCo 3s. The results are published in
[gime-measurements](https://github.com/Frozenbeefpie/gime-measurements).

- **Timer**: full 1986 and 1987 models. The GIME code, compiled on a PC, matches 752 of the 754 timer cases of
  [GIME Twins](https://github.com/Frozenbeefpie/gime-twins). Version 1.0 matched 463. The two others differ by one
  sample each, on the 1986.
- **Interrupts**: taken at the measured cycle. BASIC's `TIMER` and `FOR` loops now run at the real speed. VBORD, HBORD
  and keyboard interrupts follow the measured levels.
- **Sync signals**: HS and FS edges at their measured place, for each GIME.
- **Video modes**: 50 Hz, unusual row widths and heights, and CRES 11 (a solid color, palette entry 0).
- **Changes in the middle of a picture**: palette, border, `$FF98`, `$FF99`, `$FF9F`, vertical registers and `$FF22`. Video
  RAM is read at display time, as on the real chip.
- **CoCo 1/2 modes** are drawn line by line by the GIME renderer.
- **CPU**: undocumented 6809 opcodes, DAA flags, and I/O accesses on their real bus cycle.
- **Open bus and PIAs**: unused addresses return the value left on the data bus. On a real 1986 that value also depends
  on what is plugged in, which is not emulated.
- `$FFD6` / `$FFD7` no longer change the CPU speed.

## New

- **ESP SOUND** virtual sound card: see [docs/ESP_SOUND.md](docs/ESP_SOUND.md).
- **Tandy Speech/Sound Pak** cartridge (26-3144). You supply its two ROM files.
- **F11** records two pictures' worth of CPU instructions in `/ESP-DEBUG/TRACES`.
- Mouse: **HI-RES RANGE** (100-130 %), and a separate resolution for each port.
- Joystick wizard: gamepads with a "hat" D-pad.
- HARDWARE HEALTH shows the lowest free memory since start-up.

## Faster and more reliable

- GIME video rendering is up to about 40 % faster in the modes measured.
- SHIFT, CTRL or ALT pressed alone now reach the CoCo.
- Disks are written to the SD card before a restart.
- Fixed: a video buffer overflow, keys stuck after unplugging the keyboard, an occasional crash on restart, missing
  characters in long printouts, and noise when BASIC is silent.
- Clear messages when no keyboard is found or when USB memory runs out.

## Changes to know about

- The PIA mirrors at `$FF10-$FF1F` and `$FF30-$FF3F` are gone, as on a real CoCo 3. A few CoCo 1/2 programs may be affected.
- **F11** is no longer sent to the CoCo.
- Install 1.1 like any update. PREVIOUS VERSION goes back to the firmware you had.

## Known issues

Compared with a real CoCo 3:

- Blinking text blinks twice as fast as it should.
- CoCo 3 text characters are drawn one line too low.
- 200-line modes should show 199 lines.
- Some address faults of the real chips are missing: rows of 40 bytes on the 1986, rows of 32 bytes on the 1987.
- 1986 mode: some changes of row width in the middle of a line are only approximate.
- An unplugged joystick reads as centered.
- Cartridge sound is always heard, even when a program turns off the CoCo's sound input.

Other limits:

- Pinball Fantasies: choose the 1987 GIME. The picture can jump in 1986 mode. It was not compared with a real CoCo 3.
- Some programs can create stray files in `/PRINTS`. Set BIT BANGER PORT to OFF if this happens.
- With Wi-Fi, the sound card and several USB devices together, memory is tight. A replugged device may not start until
  the others are unplugged or the board is restarted.
- Video slows down while the sound card is busy, for example with speech or MP3.
- The Speech/Sound Pak is not kept in save states. It is reset when a state is loaded.
- CoCo SDC disk images are limited to 1 MB.

## Install

Copy the `.FLH` or `.BIN` file into the `/FLASHNOW` folder of the SD card and power the board. **Do not cut the power**
while the screen is black (about 20 s).
