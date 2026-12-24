# ESP32-CoCo3-PRO

**A Tandy Color Computer 3 emulator running bare-metal on an ESP32-S3** (module ESP32-S3-WROOM-1 N8R8),
with VGA output, USB keyboard / mouse / gamepads, SD card storage and Wi-Fi.

Version **1.1** (build 1.1.147) — December 2026 — by **Luc Dion**.

*Version française : [docs/GUIDE_FR.md](docs/GUIDE_FR.md).*

## Features

- **CoCo 3 hardware**: MC6809 or HD6309 CPU (0.89 / 1.79 MHz, overclock), GIME 1986 / 1987 (MMU,
  timer, interrupts, all text and graphics modes, 64-color palette, RGB or composite monitor with
  artifact colors), 512 KB, 2 MB or 4 MB RAM, PIAs, 6-bit DAC and 1-bit sound.
- **Floppy disks**: FD-502 controller, Disk BASIC, 4 drives (.DSK images on the SD card).
- **DriveWire 4** built in (Becker port) and **virtual hard disks** (.VHD): NitrOS-9, EOU.
- **Cassette**: plays .CAS and .WAV tapes, records .CAS (CLOAD, CLOADM, CSAVE, CSAVEM), fast load.
- **Cartridge slot and Multi-Pak**: ROM cartridges (.ROM / .CCC, bank switching), Orchestra-90,
  Game Master Cartridge (SN76489), CoCo PSG (YM2149), RS-232 Pak (6551), CoCo SDC.
- **ESP SOUND virtual sound card** ($FF74-$FF77, OFF by default): OPL2 FM, sfxr effects, samples, WAV / MP3
  streaming from the SD card, IMF and ProTracker .MOD music, echo, reverb and speech.
  See [docs/ESP_SOUND.md](docs/ESP_SOUND.md).
- **Tandy Speech/Sound Pak** cartridge (your own ROM files are needed).
- **USB**: keyboard, mouse (low-res or Hi-Res interface), USB and Xbox-type gamepads, hubs.
- **Wi-Fi**: NTP clock, DriveWire server on a PC, Hayes modem (telnet / BBS), web page to manage the
  SD card, disk images shared from a PC folder.
- **Save states** (4 slots per software), boot screen, screen saver, AUTORUN, hardware health page.
- **Problem reports**: F9 saves a dated log and a screenshot to the SD card.

## What is new in 1.1

- **Closer to a real CoCo 3.** The timer, interrupts, sync signals, video modes and register changes in the
  middle of a picture were corrected from measurements on real 1986 and 1987 machines, published in
  [gime-measurements](https://github.com/Frozenbeefpie/gime-measurements).
- **Checked against [GIME Twins](https://github.com/Frozenbeefpie/gime-twins).** The emulator's GIME code, compiled
  on a PC, matches 752 of the 754 timer cases recorded on real machines. Version 1.0 matched 463.
- **New sound card and Speech/Sound Pak**, faster video, and many fixes.

Full list and known issues: [RELEASE_NOTES_v1.1.md](RELEASE_NOTES_v1.1.md).

## Installing the firmware

**Copy your ROM files to the SD card first** (see Quick start). Then download `ESP32-CoCo3-PRO_v1.1.FLH` from the [Releases](https://github.com/Frozenbeefpie/ESP32-CoCo3-PRO/releases) page, copy it into
the `/FLASHNOW` folder of the SD card and power the board: it is installed at start-up (black screen
for about 20 s — do not cut the power). The previous version stays in the other flash slot
(F12 > SYSTEM > PREVIOUS VERSION).

## Quick start

1. Format a 4-32 GB SD card in **FAT32**. Make a `/ROMS` folder on it with **your own ROM files**: `coco3.rom` (32 KB,
   required) and `disk11.rom` (8 KB, for Disk BASIC). They are not supplied. Then copy your disk images (.DSK), tapes (.CAS / .WAV) and
   cartridges (.ROM / .CCC) into any folders.
2. Insert the card, connect a VGA monitor and a USB keyboard, then power the board.
3. Press **F12** for the settings menu and **F10** for help.

The emulator creates its own folders on the card: `/ESP-CONFIG` (settings — never delete it),
`/ESP-DEBUG` (logs and screenshots), `/ESP-STATES` (save states), `/ESP-BOOT` (boot screen,
AUTORUN), `/CASSETTE` (recorded tapes), `/FLASHNOW` (firmware updates).

## Documentation

| File | Contents |
|---|---|
| [docs/GUIDE_EN.md](docs/GUIDE_EN.md) | User guide (keys, menu, disks, cassette, cartridges, USB, network, updates) |
| [docs/GUIDE_FR.md](docs/GUIDE_FR.md) | Guide de l'utilisateur en français |
| [tools/](tools/) | `ESP32-CoCo3-PRO_tools.zip`: PC utilities (shared folder, disk tools, boot screen maker, .FLH maker) |
| [docs/ESP_SOUND.md](docs/ESP_SOUND.md) | ESP SOUND card: registers and commands |
| [docs/BUILDING.md](docs/BUILDING.md) | Building the firmware from source |
| [Test disks/](Test%20disks/) | Test disks, sound demos and an example tape |

## Building from source

See [docs/BUILDING.md](docs/BUILDING.md). No ROM is needed to build: the firmware reads the CoCo ROMs from
the SD card.

Serial port: 921 600 baud. Commands **W** (full status), **U** (USB details), **J** (joysticks).

## Reporting a problem

Press **F9** while the problem is on screen (**Shift+F9** lets you type a short note). Send the
`LOGnnnn.TXT` and `LOGnnnn.BMP` files from `/ESP-DEBUG/LOGS`, the name of the disk or program, and
what you did. After a crash, a log is saved automatically at the next start.

## Credits and licenses

ESP32-CoCo3-PRO is released under the [MIT license](LICENSE).

- ESP32-CoCo3 Emulator: Luc Dion.
- MC6809 core: elmerucr (MIT license).
- Parts ported from **MAME** (BSD-3-Clause), **EspUsbHost** (MIT), VGA output based on **bitluni**'s ESP32-S3 VGA
  library, **sfxr** algorithm, **Helix** MP3 decoder (RPSL).
- Authors and license texts: [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
- Tandy, Color Computer and CoCo are trademarks of their respective owners. This project is not
  affiliated with them.
