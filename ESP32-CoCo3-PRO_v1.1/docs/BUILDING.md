# Building ESP32-CoCo3-PRO 1.1

(C) 2026 Luc Dion

## Board settings

- **Arduino IDE** with the **esp32 core 3.2.1** (Espressif). Other core versions are not tested. The MP3 decoder comes
  with this core.
- Board **ESP32S3 Dev Module**: CPU 240 MHz, Flash 8 MB **QIO 120 MHz**, **PSRAM OPI**, USB Mode *Hardware CDC and
  JTAG*, USB CDC On Boot *Disabled*, Arduino and events on core 1, partition scheme from the sketch's `partitions.csv`
  (two 3.2 MB application slots).
- Open `firmware/ESP32-CoCo3-PRO_v1.1/ESP32-CoCo3-PRO_v1.1.ino`. The program itself is in `main.cpp`.

## Libraries

None to install. `VGA.cpp` and `VGA.h` come from bitluni's [ESP32-S3 VGA](https://github.com/bitluni/ESP32-S3-VGA)
library, modified. The library itself is not needed.

The USB host library (EspUsbHost 2.7.0, MIT) is already in `src/EspUsbHost`, with the changes described in
`LISEZMOI_CoCo3.txt`.

## CoCo ROMs

None is needed to build, and the compiled firmware contains none. The emulator reads them from `/ROMS` on the SD card.

## Making a .FLH file

`make_flh.py`, in `tools/ESP32-CoCo3-PRO_tools.zip`, turns the compiled `.bin` into a `.FLH` file. Its checksum is
checked before flashing. A `.bin` also works as is in `/FLASHNOW`.
