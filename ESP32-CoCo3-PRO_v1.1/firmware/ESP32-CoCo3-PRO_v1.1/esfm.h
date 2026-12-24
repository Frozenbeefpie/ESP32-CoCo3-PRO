// (C) 2026 Luc Dion
// ===========================================================================
// esfm.h — moteur FM léger compatible avec les registres de l'OPL2
// (YM3812, AdLib) pour la carte ESP SOUND. Écrit pour l'ESP32-CoCo3-Pro.
//
// Mêmes registres que l'OPL2 ($01, $08, $20-$F5, $A0-$C8, $BD) : les musiques
// AdLib / IMF s'y jouent telles quelles. Le son est proche de la vraie puce,
// pas identique au cycle près (ymfm sert de référence sur le banc PC).
// Calcul en entiers à tables (sinus logarithmique + exponentielle, comme la
// puce), voies silencieuses sautées. cadence interne réglable
// (48 000 ou 24 000 Hz) ; Esfm_Render48 rend toujours du 48 kHz (à 24 kHz :
// calcul à 24 kHz puis interpolation linéaire x 2, environ deux fois moins cher).
// Non géré pour l'instant : mode rythme ($BD bit 5 : voies 6-8 restent
// mélodiques), mode CSM, minuteries (lecture de l'état = 0).
// ===========================================================================
#pragma once
#include <stdint.h>
#include <stddef.h>

struct EsfmOp {
  uint32_t phase, inc;
  int32_t  env;
  uint8_t  state;
  uint8_t  r20, r40, r60, r80, rE0;
  int32_t  att_k, dec_inc, rel_inc, sus_lvl;
  int32_t  tl_ksl;
  int16_t  out, prev;
};
struct EsfmCh {
  uint16_t fnum; uint8_t block, key, rC0;
  EsfmOp   op[2];
};
struct Esfm {
  EsfmCh   ch[9];
  uint8_t  reg01, regBD;
  uint32_t lfo_am, lfo_vib;
  int32_t  rate;
  int16_t  up_last;
};

void    Esfm_Init(Esfm &c, int rate = 48000);
void    Esfm_Write(Esfm &c, uint8_t reg, uint8_t val);
void    Esfm_SetRate(Esfm &c, int rate);
int     Esfm_Render(Esfm &c, int16_t *out, size_t n);
