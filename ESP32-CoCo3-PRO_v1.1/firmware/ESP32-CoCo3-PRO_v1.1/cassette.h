// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// Magnétophone virtuel : $FF20 bit 0 suit une bande virtuelle qui n'avance que moteur en marche ($FF21) ;
// ce que le CoCo écrit par son CNA moteur en marche est enregistré en .CAS.

#pragma once
#include <stdint.h>
#include <stddef.h>

enum { CAS_EMPTY = 0, CAS_PLAY = 1, CAS_RECORD = 2 };
enum { CAS_FMT_CAS = 0, CAS_FMT_WAV = 1 };

void    Cas_Motor(bool on, uint32_t t);
uint8_t Cas_InBit(uint32_t t);
void    Cas_DacWrite(uint8_t level8, uint32_t t);
extern bool g_cas_motor;
static inline bool Cas_MotorOn(void) { return g_cas_motor; }
uint8_t Cas_Level(uint32_t t);

void    Cas_Service(void);

bool    Cas_Insert(const char *path);
void    Cas_Eject(void);
void    Cas_Rewind(void);
bool    Cas_RecordNew(void);
uint8_t Cas_Mode(void);
const char *Cas_Name(void);
void    Cas_Position(char *b, size_t n);
bool    Cas_GetFast(void);
void    Cas_SetFast(bool on);
uint8_t Cas_GetFormat(void);
void    Cas_SetFormat(uint8_t f);
void    Cas_Report(char *b, size_t n);
int     Cas_ListTape(const char *path, void (*cb)(const char *name8, uint8_t type, uint8_t ascii, void *u), void *u);
