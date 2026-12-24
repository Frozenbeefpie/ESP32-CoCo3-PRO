// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// Wi-Fi (station) et heure NTP ; F12 > NETWORK.

#pragma once
#include <stdint.h>
#include <stddef.h>
#include <time.h>

#define NET_TZ_COUNT 9
extern const char *const k_net_tz_label[NET_TZ_COUNT];

struct NetAp { char ssid[33]; int8_t rssi; bool open; };

void        Net_Init(void);
void        Net_Poll(void);
void        Net_SetEnabled(bool on);
bool        Net_Enabled(void);
void        Net_SetCredentials(const char *ssid, const char *pass);
const char *Net_Ssid(void);
int         Net_Scan(NetAp *list, int max);
void        Net_SetTz(uint8_t idx);
uint8_t     Net_Tz(void);
bool        Net_Connected(void);
void        Net_StatusLine(char *buf, size_t n);
bool        Net_TimeValid(void);
bool        Net_LocalTime(struct tm *t);
void        Net_Report(void);

void        NetDw_SetEnabled(bool on);
bool        NetDw_Enabled(void);
void        NetDw_SetServer(const char *hostport);
const char *NetDw_Server(void);
bool        NetDw_Linked(void);
void        NetDw_StatusLine(char *buf, size_t n);
bool        NetDw_Active(void);
void        NetDw_Put(uint8_t b);
bool        NetDw_Ready(void);
int         NetDw_Get(void);
void        NetDw_Flush(void);
void        NetDw_Shutdown(void);
