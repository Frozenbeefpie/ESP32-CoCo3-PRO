# Third-party licenses

ESP32-CoCo3-PRO is (C) 2026 Luc Dion, under the [MIT License](LICENSE). The parts below keep their own license.

## MAME (BSD-3-Clause)

Some files contain code ported from [MAME](https://github.com/mamedev/mame), or code written after its behaviour:

| File in this project | Part | MAME source | Copyright holders |
|---|---|---|---|
| `gime.cpp`, `gime_video.cpp` | memory mapping (`update_slot`), row layout by video mode | `gime.cpp` | Nathan Woods |
| `hd6309.cpp`, `hd6309_cycles.h` | HD6309 instructions | `hd6309.cpp` | John Butler, Nathan Woods, Tim Lindner |
| `audio.cpp`, `audio.h` | SN76489A sound chip | `sn76496.cpp` | Nicola Salmoria |
| `audio.cpp`, `audio.h` | AY-3-8910 sound chip | `ay8910.cpp` | Couriersud |
| `rs232.cpp`, `rs232.h` | 6551 ACIA, RS-232 Pak | `mos6551.cpp`, `coco_rs232.cpp` | smf, Nathan Woods |
| `main.cpp` | virtual hard disk registers, Hi-Res joystick timing | `coco_vhd.cpp`, `coco.cpp` | Nathan Woods |

Copyright (c) the holders named above.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS
IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT
HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED
TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

## MC6809 core (MIT)

By elmerucr. The notice is in the source files.

## EspUsbHost (MIT)

By Tanaka Masayuki, modified. See `src/EspUsbHost/LICENSE` in the firmware folder.
