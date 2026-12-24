// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// Sortie son horodatée : les changements du CNA sont datés en temps émulé puis rendus à cadence fixe.

#pragma once
#include <stdint.h>
#include <stddef.h>

#define AUDIO_RATE        48000u
#define AUDIO_TICKS_HZ    14318180u

bool   Audio_Init(int gpio);
bool   Audio_UsingI2S(void);
bool    Audio_UsingPWM(void);
void    Audio_PwmWrite(uint8_t v);
void   Audio_Push(uint32_t t_ticks, uint8_t level);
#define AUDIO_R_GPIO 12
void   Audio_PushLR(uint32_t t_ticks, uint8_t left, uint8_t right);
void   Audio_SetStereo(bool on);
bool   Audio_GetStereo(void);
bool   Audio_IsStereo(void);
void   Audio_Render(int16_t *out, size_t n, uint32_t now_ticks);
void   Audio_Flush(void);
void   Audio_Resync(void);
struct audio_stats_t { uint32_t pushed, dropped, late, resyncs, flushes, gap_max_us, gap_n; };
const audio_stats_t *Audio_GetStats(void);
void    Audio_PsgEnable(bool on);
void    Audio_PsgWrite(uint32_t t_ticks, uint8_t v);
// YM2149 de la carte CoCo PSG (registre r 0-15 ; r = 0x10 : contrôle de la carte, bit 0 = horloge /
// 2). Porté de MAME ay8910.cpp (BSD-3-Clause).
void    Audio_AyEnable(bool on);
void    Audio_AyWrite(uint32_t t_ticks, uint8_t r, uint8_t v);
void    Audio_SetPaused(bool on);
void    Audio_SetTestTone(uint8_t mode);
void    Audio_SetSilence(uint8_t m);
bool     Audio_StreamBegin(void);
void     Audio_StreamEnd(void);
uint32_t Audio_StreamRoom(void);
void     Audio_StreamWrite(const int16_t *p, uint32_t n);
uint8_t Audio_GetTestTone(void);
