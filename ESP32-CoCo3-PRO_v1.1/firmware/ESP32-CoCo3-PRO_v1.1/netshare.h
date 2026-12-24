// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// Dossier partagé d'un PC (tools/coco_share.py) : images .DSK du PC montées dans le menu D.

#pragma once
#include <stdint.h>
#include <stddef.h>

enum
{
  NS_OK = 0,
  NS_NOWIFI = -1,
  NS_NOSERVER = -2,
  NS_PIN = -3,
  NS_ERR = -4,
  NS_NOMEM = -5,
  NS_NOTFOUND = -6,
  NS_READONLY = -7,
};

#define NS_MAX_ENTRIES 400

int         NetShare_Connect(void);
const char *NetShare_ServerName(void);
void        NetShare_SetPin(const char *pin);
const char *NetShare_ErrorText(int code);

int  NetShare_List(const char *path);
int  NetShare_Count(void);
bool NetShare_Entry(int i, bool *dir, uint32_t *size, const char **name);
int  NetShare_Read(const char *path, uint32_t off, uint32_t len, uint8_t *buf, uint32_t *got);
int  NetShare_Get(const char *path, uint8_t **buf, uint32_t *size);
int  NetShare_Put(const char *path, const uint8_t *data, uint32_t size);

void NetShare_QueueMount(uint8_t drv, const char *path);
void NetShare_Poll(void);
void NetShare_Report(void);
