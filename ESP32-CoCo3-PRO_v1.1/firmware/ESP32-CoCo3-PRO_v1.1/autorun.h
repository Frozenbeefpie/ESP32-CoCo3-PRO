// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// AUTORUN : l'ESP32 tape une ou plusieurs lignes dans le BASIC au démarrage (F12 > SYSTEM > AUTORUN).

#pragma once
#include <stdint.h>
#include <stddef.h>

enum { AR_OFF = 0, AR_COMMAND = 1, AR_FILE = 2, AR_MODES };

void        Autorun_Init(void);
void        Autorun_Poll(void);
uint8_t     Autorun_Mode(void);
void        Autorun_SetMode(uint8_t m);
const char *Autorun_Command(void);
void        Autorun_SetCommand(const char *c);
void        Autorun_StatusLine(char *b, size_t n);
bool        Autorun_FileExists(void);
void        Autorun_UserKey(void);
