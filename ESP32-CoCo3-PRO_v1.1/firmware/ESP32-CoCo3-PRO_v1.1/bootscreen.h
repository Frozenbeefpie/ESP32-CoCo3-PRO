// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// Écran d'accueil (logo + musique, ou film / images de la carte SD) et écran de veille.

#pragma once
#include <stdint.h>
#include <stddef.h>

enum { BS_OFF = 0, BS_LOGO = 1, BS_SD = 2, BS_MODES };
enum { BS_END_KEY = 0, BS_END_5, BS_END_10, BS_END_30, BS_ENDS };

void    BootScreen_Init(void);
bool    BootScreen_Wanted(void);
void    BootScreen_Run(void);
uint8_t BootScreen_Mode(void);
void    BootScreen_SetMode(uint8_t m);
uint8_t BootScreen_End(void);
void    BootScreen_SetEnd(uint8_t e);
void    BootScreen_Describe(char *b, size_t n);

enum { SV_OFF = 0, SV_5, SV_10, SV_20, SV_30, SV_COUNT };
enum { SVK_BLANK = 0, SVK_LOGO, SVK_SD, SVK_COUNT };
uint8_t Saver_Delay(void);   void Saver_SetDelay(uint8_t d);
uint8_t Saver_Kind(void);    void Saver_SetKind(uint8_t k);
bool    Saver_Sound(void);   void Saver_SetSound(bool on);
bool    Saver_Due(bool emu_running);
void    Saver_Run(void);
void    Saver_Touch(void);
