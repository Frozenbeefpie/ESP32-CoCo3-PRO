// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// Rendu vidéo GIME (modes CoCo 3 : texte 40/80 colonnes, graphiques 2/4/16 couleurs, palette).

#ifndef __GIME_VIDEO_H
#define __GIME_VIDEO_H

#include <stdint.h>

void gime_video_init(const uint8_t *font);

void gime_video_set_monitor_rgb(bool rgb);
bool gime_video_monitor_rgb(void);

void gime_video_set_vdg_font(const uint8_t *font12);
void gime_video_set_vdg_options(bool lower, bool art, bool art_swap);

int gime_video_wanted_width(void);

void gime_video_begin_frame(const uint8_t *ram, int out_w, int out_h);
void gime_video_render_line(int y, uint8_t *out);

#define GIME_CAP_ROWS      225u
#define GIME_CAP_ROW_BYTES 256u
#define GIME_CAP_VP_OFF    ((GIME_CAP_ROWS * GIME_CAP_ROW_BYTES + GIME_CAP_ROWS + 3u) & ~3u)
#define GIME_CAP_BUF_SIZE  (GIME_CAP_VP_OFF + GIME_CAP_ROWS * 4u)

void gime_video_set_capture_buffers(uint8_t *b0, uint8_t *b1, uint8_t *b2);

void gime_video_capture_line(const uint8_t *ram, uint16_t line);
void gime_video_set_capture_queue(uint8_t *mem, uint32_t slots);
void gime_video_capture_drain(void);
bool gime_video_capture_has_work(void);
void gime_video_capture_stats(uint32_t *pub, uint32_t *drop, uint32_t *wait, uint32_t *nobuf, bool *queue_on);
#define GIME_VW_MAX 64u
struct gime_vw_t { uint16_t off; uint16_t tick; uint8_t old; };
#ifndef GIME_VW_WIN_T
#define GIME_VW_WIN_T
struct gime_vw_win_t { uintptr_t base; uint32_t len; };
#endif
extern gime_vw_win_t g_vw;
extern uint8_t   g_vw_n;
extern gime_vw_t g_vw_log[GIME_VW_MAX];

#endif
