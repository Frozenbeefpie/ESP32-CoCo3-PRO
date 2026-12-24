// Modifications (C) 2026 Luc Dion
// ===========================================================================
// essp0256.h — synthèse vocale GI SP0256 (1.1.66), sans dépendance.
// Portage du code de MAME (sp0256.cpp, licence BSD-3-Clause,
// copyright-holders : Joseph Zbiciak, Tim Lindner ; « By Joe Zbiciak. Ported
// to MAME by tim lindner. »). Sans la FIFO SPB640 (inutile pour le SP0256-AL2).
// ROM interne du SP0256-AL2 (2 Ko, sp0256-al2.bin, fournie par l'utilisateur)
// vue à $1000-$17FF ; horloge 3,12 MHz / 312 = 10 000 échantillons par seconde.
// État en POD (Save State) ; la ROM est passée à chaque appel.
// ===========================================================================
#pragma once
#include <stdint.h>

#define SP0256_RATE 10000                                       // échantillons / s à 3,12 MHz

struct Sp0256
{
  uint32_t magic;                                               // 'S256' (Save State)
  // filtre LPC à 12 pôles (lpc12_t de MAME)
  int32_t  rpt, cnt;
  uint32_t per, rng;
  int32_t  amp;
  int16_t  f_coef[6], b_coef[6];
  int16_t  z_data[6][2];
  uint8_t  r[16];
  int32_t  interp;
  // microséquenceur
  int32_t  silent, lrq, ald, pc, stack, halted;
  uint32_t mode, page;
  int32_t  sby;                                                 // 1 = au repos, rien en attente (broche SBY)
};

void Sp_Reset(Sp0256 &s);
void Sp_Ald(Sp0256 &s, uint8_t a);                              // adresse d'allophone (ignorée si LRQ = 0, comme la puce)
inline bool Sp_Lrq(const Sp0256 &s) { return s.lrq != 0; }      // 1 = prête à recevoir une adresse
inline bool Sp_Sby(const Sp0256 &s) { return s.sby != 0; }
// n échantillons à 10 kHz (int16, ±32 767) ; rom = 2 Ko du SP0256-AL2
void Sp_Render(Sp0256 &s, const uint8_t *rom, int16_t *out, int n);
bool Sp_Valid(const Sp0256 &s);                                 // état lu d'un Save State plausible
