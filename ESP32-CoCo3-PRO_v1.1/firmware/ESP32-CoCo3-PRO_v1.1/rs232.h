// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// RS-232 Pak (26-2226) : ACIA 6551 en $FF68-$FF6B.
// D'après MAME mos6551.cpp / coco_rs232.cpp (license:BSD-3-Clause, copyright-holders:smf, Nathan Woods).

#pragma once
#include <stdint.h>
#include <stddef.h>

#define RS_LINK_NONE  0
#define RS_LINK_UART  1
#define RS_LINK_LOOP  2
#define RS_LINK_MODEM 3
#define RS_LINK_COUNT 4

#define RS_SPEED_COUNT 9
extern const uint32_t k_rs_speed[RS_SPEED_COUNT];

extern volatile bool g_rs_present;
extern uint8_t g_rs_slot;
extern uint8_t g_rs_link;
extern uint8_t g_rs_speed;

void     Rs_Reset(void);
uint8_t  Rs_Read(uint16_t a);
void     Rs_Write(uint16_t a, uint8_t v);
void     Rs_Poll(void);
void     Rs_ApplyLink(void);
uint32_t Rs_ProgrammedBaud(void);
void     Rs_Report(char *buf, size_t n);

void     Rs_IrqChanged(bool active);
