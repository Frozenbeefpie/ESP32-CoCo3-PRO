// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// Port série du CoCo (« bit banger ») : sortie $FF20 bit 1, entrée $FF22 bit 0.

#pragma once
#include <stdint.h>
#include <stddef.h>

#define BB_OFF       0
#define BB_PRINTER   1
#define BB_DRIVEWIRE 2
#define BB_UART      3
#define BB_NETDW     4
#define BB_MODEM     5
#define BB_MODE_COUNT 6

#define BB_SPEED_COUNT 11
extern const uint32_t k_bb_speed[BB_SPEED_COUNT];

extern uint8_t g_bb_mode;
extern uint8_t g_bb_speed;
extern volatile uint64_t g_bb_ticks;

void    Bb_Reset(void);
void    Bb_Write(uint8_t ff20, uint8_t ddr);
uint8_t Bb_InBit(void);
void    Bb_Poll(void);
bool    Bb_UartBlocked(void);
bool    Bb_ModemBlocked(void);
uint32_t Bb_CurrentBaud(void);
void    Bb_Report(char *buf, size_t n);

int     Bb_PrnGet(void);
uint32_t Bb_PrnLastMs(void);

#include "devtrace.h"
#if CC3_DEV_TRACES
extern volatile bool g_bb_trace;
void    Bb_TraceLast(void (*out)(const char *), int n);
void    Bb_TraceCounters(uint32_t *wr, uint32_t *edges, uint32_t *bytes);
#endif
