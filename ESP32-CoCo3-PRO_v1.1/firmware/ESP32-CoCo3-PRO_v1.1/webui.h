// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// Page web (port 80) : fichiers de la carte SD, état de l'ESP32.

#pragma once
#include <stdint.h>
#include <stddef.h>

void        Web_Init(void);
void        Web_Poll(void);
void        Web_SetEnabled(bool on);
bool        Web_Enabled(void);
const char *Web_Pin(void);
void        Web_NewPin(void);
void        Web_StatusLine(char *buf, size_t n);
void        Web_Report(void);
