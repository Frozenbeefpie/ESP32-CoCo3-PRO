// (C) 2026 Luc Dion
// ESP32-CoCo3 1.1.64 (commandes 1.1.93) — lecteur de modules ProTracker (.MOD) de la carte ESP SOUND.
// Modules 31 échantillons, 4 à 8 voies (M.K., M!K!, FLT4, FLT8, 4CHN..8CHN, CD81, OKTA, 2CHN..8CHN, 10CH.. refusés).
// L'état (EsMod) ne contient aucun pointeur : il se sauve tel quel (Save State) ; les données restent dans
// le fichier chargé par la carte (mémoire des échantillons, PSRAM).
#pragma once
#include <stdint.h>
#include <stddef.h>

#define ESMOD_CH 8

struct EsModSmp { uint32_t off, len, ls, ll; uint8_t vol; int8_t fine; uint8_t pad[2]; };
struct EsModCh
{
  uint32_t pos, frac, step;
  uint8_t  smp, ins, on, vol;
  int8_t   fine; uint8_t note, eff, par;
  int16_t  per, tper, oper; uint8_t ovol, pan;
  uint8_t  pspd, vspd, vdep, vwav, vpos, tspd, tdep, twav, tpos, lrow, lcnt, offm;
  uint8_t  dnote_smp, dtick; int16_t dper;
};
struct EsMod
{
  uint32_t magic, size;
  uint32_t nbytes, patoff;
  uint8_t  nch, len, restart, npat;
  uint8_t  order[128];
  EsModSmp smp[32];
  uint8_t  on, pause, loop, ord, row, tick, speed, bpm;
  uint8_t  pd, pdrep, jmp, jord, jrow, sep, mute, pad;
  uint32_t loops, spt, w, rate;
  EsModCh  ch[ESMOD_CH];
};

// 1.1.93 : commandes du programme CoCo sur le module (gardées d'un module à l'autre, remises par RESET) :
// volume par voie avec fondu, tempo en %, transposition, saut synchronisé (fin de motif ou grille de lignes).
struct EsModCtl
{
  uint32_t magic;
  uint32_t left[ESMOD_CH];   // fondu : µs restantes
  uint16_t cur[ESMOD_CH];    // volume courant x 256 (255 x 256 = normal)
  uint8_t  tgt[ESMOD_CH];    // volume visé (255 = normal)
  uint8_t  tempo;            // % du tempo (25-255, 100 = normal)
  int8_t   semi, cents;      // transposition
  uint8_t  qon, qgrid, qord, qrow, pad;
  uint32_t pfac;             // facteur de hauteur 16.16
};

typedef void (*EsModEv)(uint8_t code, uint8_t a);

bool Mod_Detect(const uint8_t *d, uint32_t n);
bool Mod_Load(EsMod &m, const uint8_t *d, uint32_t n);
void Mod_Start(EsMod &m, const uint8_t *d, bool loop, int rate);
void Mod_Jump(EsMod &m, uint8_t ord, uint8_t row);
bool Mod_Render(EsMod &m, EsModCtl &k, const uint8_t *d, int32_t *L, int32_t *R, size_t n, EsModEv ev);
bool Mod_Valid(const EsMod &m, uint32_t n);
void Mod_CtlReset(EsModCtl &k);
bool Mod_CtlValid(const EsModCtl &k);
void Mod_SetVol(EsModCtl &k, uint8_t ch, uint8_t vol, uint16_t ms);   // ch $FF = toutes
void Mod_SetPitch(EsModCtl &k, int8_t semi, int8_t cents);
