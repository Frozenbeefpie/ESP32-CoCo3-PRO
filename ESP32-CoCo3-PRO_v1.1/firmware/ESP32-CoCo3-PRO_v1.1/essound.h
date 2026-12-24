// (C) 2026 Luc Dion
// ===========================================================================
// essound.h — carte de son émulée ESP SOUND (spécification v0.1).
//
// Registres (hors zone SCS, répondent avec n'importe quel emplacement) :
//   $FF74  écriture : numéro de registre OPL2 ; lecture : état OPL2 (minuteries)
//   $FF75  écriture : valeur du registre OPL2   ; lecture : $00
//   $FF76  écriture : commande / données        ; lecture : octet de réponse ($00 si vide)
//   $FF77  écriture : contrôle                  ; lecture : état de la carte (bits 7-6 = 01)
// Côté CPU (coeur 1) : décodage des commandes, réponses, minuteries OPL2 ;
// chaque action sonore part horodatée (temps émulé) vers la tâche audio
// (coeur 0) qui l'applique à son heure, comme le CNA du CoCo.
// Effets sfxr calculés une fois par une tâche de fond (coeur 0, priorité 1),
// à 22 050 Hz, rangés en PSRAM (1 Mo au plus). FM : moteur esfm à 48 kHz.
// Étape A : effets (sfxr) + OPL2. Échantillons, musique IMF et lecture
// depuis la disquette : plus tard (erreur 7 « capacité absente »).
// ===========================================================================
#pragma once
#include <stdint.h>
#include <stddef.h>

bool    Es_Present(void);
void    Es_SetPresent(bool on);
void    Es_Write(uint16_t addr, uint8_t v, uint32_t t);
uint8_t Es_Read(uint16_t addr, uint32_t t);
void    Es_AudioHouse(void);
void    Es_ApplyUntil(uint32_t t, bool all);
bool    Es_Render(int32_t *L, int32_t *R, size_t n, uint32_t t0, uint32_t t1, bool stereo, bool paused);
void    Es_Report(char *b, size_t n);
bool    Es_IrqWanted(void);
void    Es_SetOutVolume(uint8_t pct);
uint8_t Es_GetOutVolume(void);
typedef bool (*EsPut)(void *ctx, const void *p, size_t n);
typedef bool (*EsGet)(void *ctx, void *p, size_t n);
bool    Es_StateSave(EsPut put, void *ctx);
bool    Es_StateLoad(EsGet get, void *ctx);
void    Es_StateNone(void);
void    Es_StatePrepare(void);
