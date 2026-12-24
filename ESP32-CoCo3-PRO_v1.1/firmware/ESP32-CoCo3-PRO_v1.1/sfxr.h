// (C) 2026 Luc Dion
// ===========================================================================
// sfxr.h — générateur d'effets sonores paramétrique (carte ESP SOUND)
//
// Algorithme de sfxr (DrPetter) tel que repris par jsfxr (licence MIT) :
// 24 paramètres d'un octet (format de la spécification ESP SOUND v0.1),
// générateurs de préréglages (pièce, laser, explosion, bonus, coup, saut, bip,
// hasard) à partir d'une graine. Le même genre + la même graine donnent
// toujours le même son (identique aux démos HTML).
// Un effet est calculé UNE fois (SFX DEFINE / PRESET) dans un tampon 16 bits ;
// la lecture ne fait ensuite que mélanger ce tampon.
// ===========================================================================
#pragma once
#include <stdint.h>
#include <stddef.h>

struct SfxrParams {
  int   wave;
  float att, sus, punch, dec;
  float freq, limit, ramp, dramp;
  float vibS, vibSp;
  float arpMod, arpSp;
  float duty, dutyRamp;
  float rep;
  float phaOff, phaRamp;
  float lpf, lpfRamp, lpfRes;
  float hpf, hpfRamp;
  float vol;
};

void   Sfxr_Default(SfxrParams &p);
void   Sfxr_Preset(SfxrParams &p, int kind, uint32_t seed);
void   Sfxr_FromBytes(SfxrParams &p, const uint8_t b[24]);
size_t Sfxr_RenderEx(const SfxrParams &p, uint32_t seed, int16_t *out, size_t n, int ss, int decim);
