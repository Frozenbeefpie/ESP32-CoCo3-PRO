// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// État matériel de l'ESP32 : charge des coeurs, température, mémoires, SD (F12 > SYSTEM > HARDWARE HEALTH).

#pragma once
#include <stdint.h>
#include <stddef.h>

enum { HL_OK = 0, HL_WARN = 1, HL_BAD = 2, HL_INFO = 3 };
#define HEALTH_ROWS 17

void Health_Sample(void);
void Health_RefreshSd(void);
void Health_Row(int i, const char **label, char *val, size_t n, uint8_t *level);
void Health_Json(char *b, size_t n);
void Health_Report(void);
