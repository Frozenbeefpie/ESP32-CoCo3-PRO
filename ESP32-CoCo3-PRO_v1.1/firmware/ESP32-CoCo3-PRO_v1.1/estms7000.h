// Modifications (C) 2026 Luc Dion
// ===========================================================================
// estms7000.h — microcontrôleur TI TMS7040 (1.1.68), sans dépendance.
// Portage du TMS7000 de MAME (src/devices/cpu/tms7000/tms7000.cpp et
// tms7000op.cpp, licence BSD-3-Clause, copyright-holders : hap, Tim Lindner) :
// jeu d'instructions, nombre de cycles, interruptions, minuterie 1, ports.
// Seul le TMS7040 (NMOS) est repris : 128 octets de registres en $0000-$007F,
// fichier périphérique en $0100-$010B, ROM interne de 4 Ko en $F000-$FFFF.
// Un « cycle » = une période d'horloge interne (horloge / 2).
// Un seul exemplaire : les ports passent par Tms_PortIn / Tms_PortOut, fournis
// par l'appelant (la cartouche Speech/Sound, essc.cpp ; le banc PC).
// ===========================================================================
#pragma once
#include <stdint.h>

struct Tms7000
{
  uint32_t magic;                                               // 'T704' (Save State)
  uint16_t pc;
  uint8_t  sp, sr, op;
  uint8_t  idle;                                                // IDLE en cours
  uint8_t  io0;                                                 // IOCNT0 : d0/d2/d4 autorisent INT1/2/3, d1/d3/d5 drapeaux
  uint8_t  irq[2];                                              // lignes externes INT1, INT3
  uint8_t  tdata, tctrl, trun;                                  // minuterie 1 : rechargement, contrôle, marche
  int16_t  tdec;                                                // décompteur
  uint16_t tcap;                                                // capture (sur INT3)
  int32_t  trem;                                                // cycles avant le prochain pas de la minuterie
  uint8_t  latch[4], ddr[4];                                    // ports A-D
  uint8_t  rf[128];                                             // registres (RAM interne)
};

// ports : 0 = A, 1 = B, 2 = C, 3 = D (fournis par l'appelant)
uint8_t Tms_PortIn(int port);
void    Tms_PortOut(int port, uint8_t v);

void Tms_PowerOn(Tms7000 &t);                                   // device_start de MAME (tout à zéro)
int  Tms_Reset(Tms7000 &t, const uint8_t *rom);                 // broche RESET ; rend les cycles (17)
int  Tms_Step(Tms7000 &t, const uint8_t *rom);                  // une instruction ou une interruption ; rend les cycles
void Tms_SetInput(Tms7000 &t, int line, bool state);            // line 0 = INT1, 1 = INT3
inline bool Tms_Pending(const Tms7000 &t) { return (t.sr & 0x10) && (t.io0 & (t.io0 >> 1) & 0x15); }
int  Tms_TimerCycles(const Tms7000 &t);                         // cycles avant le prochain pas de la minuterie (ou 1 << 30)
void Tms_Skip(Tms7000 &t, int cycles);                          // IDLE sans interruption : le temps passe (minuterie)
