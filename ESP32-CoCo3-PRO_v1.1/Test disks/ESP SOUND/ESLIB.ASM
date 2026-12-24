* ESLIB.ASM - ESP SOUND card library for 6809 / 6309 (lwasm, EDTASM-style syntax)
* ESP32-CoCo3 PRO firmware 1.1.43 or later. Include it in your program:
*          INCLUDE ESLIB.ASM
* Card registers: $FF74 OPL2 register, $FF75 OPL2 data, $FF76 commands and
* replies, $FF77 status (read) / control (write).
* All routines keep U and Y. Each routine's comment says which registers it uses.

ES_OPLA  EQU  $FF74
ES_OPLD  EQU  $FF75
ES_CMD   EQU  $FF76
ES_STAT  EQU  $FF77

* ES_DETECT : is the card there?  out: CC.Z=1 present (A=0), Z=0 absent (A<>0)
*             ES_CAPS = capability word, ES_MEM = free sample memory (16 KB blocks)
*             uses A, B, X
ES_DETECT
         LDA  ES_STAT
         ANDA #$C0
         CMPA #$40
         BNE  ESDT9
         LDA  #$0E          empty the queue and the replies, clear the error
         STA  ES_STAT
         LDA  #$01          IDENT
         STA  ES_CMD
         LDA  ES_CMD
         CMPA #'E
         BNE  ESDT9
         LDA  ES_CMD
         CMPA #'S
         BNE  ESDT9
         LDA  ES_CMD        version major, minor
         LDA  ES_CMD
         LDA  ES_CMD        capability word, high then low
         LDB  ES_CMD
         STD  ES_CAPS
         LDA  ES_CMD        voices
         LDA  ES_CMD
         STA  ES_MEM
         CLRA
         RTS
ESDT9    LDA  #$FF          Z=0
         RTS
ES_CAPS  FDB  0
ES_MEM   FCB  0

* ES_SEND : send B bytes from X (command code first)   uses A, B, X
ES_SEND  TSTB
         BEQ  ESSN9
ESSN1    LDA  ,X+
         STA  ES_CMD
         DECB
         BNE  ESSN1
ESSN9    RTS

* ES_RESULT : wait for the end of a load, read its result   out: A = 0 OK or error code, CC.Z
ES_RESULT
ESRS1    LDA  ES_STAT
         BITA #$10
         BNE  ESRS1
         LDA  ES_CMD
         RTS

* ES_RESET : card reset (sounds stopped, effects / samples / music freed)   uses A
ES_RESET LDA  #$02
         STA  ES_CMD
         RTS

* ES_VOLUME : A = group (0 effects, 1 samples, 2 music / OPL2, $FF = master), B = volume 0-255   uses A
ES_VOLUME
         CMPA #$FF
         BEQ  ESVL1
         PSHS A
         LDA  #$04          GROUP VOLUME
         STA  ES_CMD
         PULS A
         STA  ES_CMD
         STB  ES_CMD
         RTS
ESVL1    LDA  #$03          MASTER VOLUME
         STA  ES_CMD
         STB  ES_CMD
         RTS

* ES_PRESET : A = effect 0-63, B = kind 0-7 (coin, laser, explosion, bonus, hit, jump, beep, random)
*             X = seed (low byte used)   uses A
ES_PRESET
         PSHS A
         LDA  #$11          SFX PRESET
         STA  ES_CMD
         PULS A
         STA  ES_CMD
         STB  ES_CMD
         TFR  X,D
         STB  ES_CMD
         RTS

* ES_SFX : play effect A on the first free voice, volume B, centre   uses A
ES_SFX   PSHS A
         LDA  #$12          SFX PLAY
ESPL1    STA  ES_CMD
         PULS A
         STA  ES_CMD
         LDA  #$FF          first free voice
         STA  ES_CMD
         STB  ES_CMD
         LDA  #128          centre
         STA  ES_CMD
         RTS

* ES_SAMPLE : play sample A (0-31) on the first free voice, volume B, centre   uses A
ES_SAMPLE
         PSHS A
         LDA  #$21          SAMPLE PLAY
         BRA  ESPL1

* ES_STOP : stop voice A ($FF = all voices)   uses B
ES_STOP  LDB  #$13
         STB  ES_CMD
         STA  ES_CMD
         RTS

* ES_LOADDISK : load a file from a mounted RS-DOS disk
*   X -> 11 characters (name 8 + extension 3, padded with spaces), A = kind
*   (0 effect bank, 1 sample, 2 music), B = destination (first effect / sample number)
*   drive = ES_DRIVE.   out: A = 0 OK or error code, CC.Z   uses A, B, X
ES_LOADDISK
         PSHS B,A
         LDA  #$30          LOAD FROM DISK
         STA  ES_CMD
         LDA  ES_DRIVE
         STA  ES_CMD
         PULS A,B
         STA  ES_CMD
         STB  ES_CMD
         LDB  #11
         LBSR ES_SEND
         LBRA ES_RESULT
ES_DRIVE FCB  0

* ES_LOADSD : load a file from /ESP-SOUND/ on the SD card
*   X -> name, first byte = length (1-40), A = kind, B = destination
*   out: A = 0 OK or error code, CC.Z   uses A, B, X
ES_LOADSD
         PSHS B,A
         LDA  #$31          LOAD FROM SD
         STA  ES_CMD
         PULS A,B
         STA  ES_CMD
         STB  ES_CMD
         LDB  ,X
         INCB               the length byte is sent too
         LBSR ES_SEND
         LBRA ES_RESULT

* ES_MUSIC : play the loaded music.  A = 1 looped / 0 once, X = rate in Hz (560, 700, 280; 0 = 560)
*            uses A, B
ES_MUSIC LDB  #$41          MUSIC PLAY
         STB  ES_CMD
         STA  ES_CMD
         TFR  X,D
         STA  ES_CMD
         STB  ES_CMD
         RTS

* ES_MSTOP : stop the music   uses A
ES_MSTOP LDA  #$42
         STA  ES_CMD
         RTS

* ES_MPAUSE : A = 1 pause, 0 resume   uses B
ES_MPAUSE
         LDB  #$43
         STB  ES_CMD
         STA  ES_CMD
         RTS

* ES_STREAM : stream a WAV file from /ESP-SOUND/ on the SD card
*   X -> name, first byte = length, A = 1 looped / 0 once, B = volume (centre)
*   out: A = 0 OK or error code, CC.Z   uses A, B, X
ES_STREAM
         PSHS B,A
         LDA  #$32          STREAM FROM SD
         STA  ES_CMD
         PULS A,B
         STA  ES_CMD
         STB  ES_CMD
         LDA  #128
         STA  ES_CMD
         LDB  ,X
         INCB
         LBSR ES_SEND
         LBRA ES_RESULT

* ES_SSTOP : stop the stream   uses A
ES_SSTOP LDA  #$33
         STA  ES_CMD
         RTS

* ES_OPL : write B into OPL2 register A
ES_OPL   STA  ES_OPLA
         STB  ES_OPLD
         RTS

* ES_BUSY : CC.Z=0 while music or a stream is playing (status bit 3)   uses A
ES_BUSY  LDA  ES_STAT
         BITA #$08
         RTS
