// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// Modem Hayes par le Wi-Fi : commandes AT, « composer » = connexion TCP (telnet, BBS).

#pragma once
#include <stdint.h>
#include <stddef.h>

void     Modem_Put(uint8_t b);
bool     Modem_Ready(void);
int      Modem_Get(void);
bool     Modem_Carrier(void);
void     Modem_SetDtr(bool on);
void     Modem_Use(void);
void     Modem_Step(void);

void     Modem_StatusLine(char *buf, size_t n);
void     Modem_Report(char *buf, size_t n);
void     Modem_MainPoll(void);
