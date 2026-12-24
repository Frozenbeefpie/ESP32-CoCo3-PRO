// (C) 2026 Luc Dion. Tous droits réservés.

#ifndef CC3_EMU_MENU_H
#define CC3_EMU_MENU_H

#include <Arduino.h>
#include "VGA.h"

extern VGA *vga;

// Texte : colonnes de 6 pixels, lignes de 8 pixels, plus un décalage en pixels.
void DrawText(const char *text, uint8_t col, uint8_t row, uint8_t dx, uint8_t dy, uint8_t fg, uint8_t bg);
uint8_t Font_Row(uint8_t ch, uint8_t row);
void EMULATOR_Menu(void);

#define JOY_SLOT_RIGHT 0
#define JOY_SLOT_LEFT  1
#define JOY_MODE_DIGITAL 0
#define JOY_MODE_ANALOG  1
// 1.1.89 : D-pad « hat » (un octet, quartet bas 0-7 = direction, 8-15 = repos) : X et Y dans le même octet
#define JOY_MODE_HAT     0x04

struct JoystickDeviceConfig
{
  bool configured;
  uint16_t vid;
  uint16_t pid;
  uint8_t mode;
  uint8_t xByte;
  bool xInvert;
  uint8_t yByte;
  bool yInvert;
  uint8_t fire1Byte;
  uint8_t fire1Mask;
  uint8_t fire2Byte;
  uint8_t fire2Mask;
};

extern JoystickDeviceConfig JoystickCfg[2];
extern bool SaveJoystickConfigToSD(void);

extern uint8_t JoyWizard_GetDeviceCount(void);
extern bool JoyWizard_GetDeviceInfo(uint8_t index, uint16_t &vid, uint16_t &pid, uint8_t &address);
extern bool JoyWizard_GetSnapshot(uint8_t address, uint8_t *outData, uint8_t *outLen, uint8_t *outChangedByte);
extern void JoyWizard_ResetChangeDetector(uint8_t address);

#define UDEV_KBD   1
#define UDEV_MOUSE 2
#define UDEV_PAD   3
#define UTAG_AUTO  0
#define UTAG_SET   1
#define UTAG_NEW   2
#define UTAG_KBD   3
#define UPORT_AUTO  0
#define UPORT_KBD   1
#define UPORT_MOUSE 2
#define UPORT_PAD   3
struct UsbDevView
{
  uint8_t  type, tag, pad, npads;
  uint16_t vid, pid;
  bool     online;
  uint8_t  key;
  char     name[26];
  uint8_t  nochan;
};
int  UsbDev_List(UsbDevView *out, int max, int *nOnline);
UsbDevView *UsbDev_Scratch(int n);
void UsbDev_Forget(const UsbDevView &d);
bool UsbDev_SameDev(const UsbDevView &a, const UsbDevView &b);
uint8_t UsbPort_Kind(uint8_t port);
bool UsbPort_Device(uint8_t port, UsbDevView &d);
int  UsbPort_Choices(uint8_t port, UsbDevView *out, int max);
void UsbPort_Set(uint8_t port, const UsbDevView &d);
void UsbPort_StoreMap(uint8_t port);
bool UsbKbd_Get(UsbDevView &d);
int  UsbKbd_Choices(UsbDevView *out, int max);
void UsbKbd_Set(const UsbDevView &d);
bool UsbKbd_Changed(void);
void UsbDev_SaveIfDirty(void);
extern uint8_t g_kbjoy_set2;
bool JoyWizard_ForDevice(uint8_t slot, const UsbDevView &d);

#endif
