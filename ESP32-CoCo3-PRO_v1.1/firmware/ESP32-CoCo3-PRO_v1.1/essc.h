// (C) 2026 Luc Dion
// ===========================================================================
// essc.h — cartouche Speech/Sound Pak de Tandy (26-3144), 1.1.68.
// TMS7040 (ROM pic-7040-510.bin) + SP0256-AL2 (sp0256-al2.bin) + AY-3-8913
// + 2 Ko de RAM, en $FF7D/$FF7E. Câblage repris de MAME (coco_ssc.cpp,
// licence BSD-3-Clause, copyright-holders : tim lindner).
// Les deux ROM sont fournies par l'utilisateur dans /ESP-SOUND/ (carte SD).
// Le TMS7040 et le SP0256 tournent sur le coeur CPU (rattrapés à chaque accès
// et à chaque passage de la boucle) ; l'AY et le mélange dans la tâche audio.
// Temps : tics GIME (14,31818 MHz) ; un cycle du TMS7040 = 16 tics.
// ===========================================================================
#pragma once
#include <stdint.h>
#include <stddef.h>

extern volatile bool g_ssc_present;

uint8_t Ssc_Enable(bool on);
void    Ssc_Reset(uint32_t now);
uint8_t Ssc_Read(uint16_t addr, uint32_t now);
void    Ssc_Write(uint16_t addr, uint8_t v, uint32_t now);
void    Ssc_Poll(uint32_t now);
bool    Ssc_Render(int32_t *L, int32_t *R, size_t n, uint32_t t0, uint32_t t1, bool add, bool paused);
uint8_t Ssc_RomState(void);
void    Ssc_Report(char *b, size_t n);
int     Ssc_AldLog(uint8_t *o, int max);
