// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// Rendu vidéo des modes CoCo 3 (voir gime_video.h).

#include "gime_video.h"
#include "gime.h"
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_heap_caps.h"
#else
#define IRAM_ATTR
#define DRAM_ATTR
#endif
#pragma GCC optimize ("O2", "no-jump-tables")
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static const uint8_t lut_rgb[64] = {
  0x00, 0x01, 0x08, 0x09, 0x40, 0x41, 0x48, 0x49, 0x02, 0x03, 0x0A, 0x0B, 0x42, 0x43, 0x4A, 0x4B,
  0x10, 0x11, 0x18, 0x19, 0x50, 0x51, 0x58, 0x59, 0x12, 0x13, 0x1A, 0x1B, 0x52, 0x53, 0x5A, 0x5B,
  0x80, 0x81, 0x88, 0x89, 0xC0, 0xC1, 0xC8, 0xC9, 0x82, 0x83, 0x8A, 0x8B, 0xC2, 0xC3, 0xCA, 0xCB,
  0x90, 0x91, 0x98, 0x99, 0xD0, 0xD1, 0xD8, 0xD9, 0x92, 0x93, 0x9A, 0x9B, 0xD2, 0xD3, 0xDA, 0xDB
};
static const uint8_t lut_cmp[64] = {
  0x00, 0x51, 0x08, 0x50, 0x91, 0x48, 0x89, 0x40, 0x81, 0x41, 0x4A, 0x42, 0x01, 0x0A, 0x09, 0x52,
  0x49, 0x11, 0x18, 0x58, 0x90, 0x88, 0x88, 0x80, 0xC1, 0x82, 0x8A, 0x43, 0x02, 0x0B, 0x12, 0x1A,
  0x92, 0x19, 0x10, 0x98, 0xD8, 0xD0, 0xC8, 0xC0, 0xCA, 0xC3, 0x83, 0x4B, 0x03, 0x13, 0x1B, 0x5A,
  0xDB, 0x9A, 0x59, 0x99, 0xD9, 0xD1, 0xC9, 0xD2, 0xCB, 0xD3, 0x8B, 0x93, 0x53, 0x5B, 0x9B, 0xDA
};
static const uint8_t lut_cmp180[64] = {
  0x00, 0x40, 0x81, 0x41, 0x4A, 0x42, 0x01, 0x51, 0x08, 0x50, 0x91, 0x48, 0x89, 0x0A, 0x09, 0x52,
  0x49, 0x80, 0xC1, 0x82, 0x8A, 0x43, 0x02, 0x11, 0x18, 0x58, 0x90, 0x88, 0x88, 0x0B, 0x12, 0x1A,
  0x92, 0xC0, 0xCA, 0xC3, 0x83, 0x4B, 0x03, 0x19, 0x10, 0x98, 0xD8, 0xD0, 0xC8, 0x13, 0x1B, 0x5A,
  0xDB, 0xD2, 0xCB, 0xD3, 0x8B, 0x93, 0x53, 0x9A, 0x59, 0x99, 0xD9, 0xD1, 0xC9, 0x5B, 0x9B, 0xDA
};

static const uint8_t *s_font = nullptr;
static bool           s_rgb  = false;

static gime_vframe_t *s_frp = nullptr;
#define s_fr (*s_frp)
static uint8_t       R[16];
static uint16_t      s_ei;
static int           s_line_base;
static uint32_t      s_rpitch;
static bool          s_vf_got;

static uint8_t          *s_cap_buf[3] = { nullptr, nullptr, nullptr };
static volatile uint8_t  s_cap_ready   = 0xFF;
static volatile uint8_t  s_cap_reading = 0xFF;
static uint16_t          s_cap_rows[3];
static uint32_t          s_cap_frame[3];
static bool              s_cap_enabled = true;
static int               s_cw      = -1;
static int               s_ck      = -1;
static int               s_cfirst  = 0;
static int               s_crows   = 0;
static uint32_t          s_cvpos   = 0;
static uint16_t          s_clir    = 0;
static uint32_t          s_cpitch  = 0;
static uint8_t           s_cgl     = 0;
static uint32_t          s_vw_cv   = 0;
gime_vw_win_t g_vw = { 0, 0 };
uint8_t   g_vw_n    = 0;
gime_vw_t g_vw_log[GIME_VW_MAX];

struct cap_q_t { uint8_t *dst; uint8_t *lir_dst; uint16_t n; uint8_t lir; int8_t done_w; uint16_t rows; uint16_t row; uint32_t frame; uint32_t vp; };
#define CAPQ_MAX 32u
static uint8_t          *s_q_mem   = nullptr;
static uint32_t          s_q_slots = 0;
static cap_q_t           s_q[CAPQ_MAX];
static volatile uint32_t s_q_head = 0, s_q_tail = 0;
static volatile uint8_t  s_cap_pending = 0xFF;
static volatile uint32_t s_cst_pub = 0, s_cst_drop = 0, s_cst_wait = 0, s_cst_nobuf = 0;
static uint32_t          s_q_slots_cfg = 0;
static volatile int8_t   s_q_want = -1;
void gime_video_capture_stats(uint32_t *pub, uint32_t *drop, uint32_t *wait, uint32_t *nobuf, bool *queue_on)
{ *pub = s_cst_pub; *drop = s_cst_drop; *wait = s_cst_wait; *nobuf = s_cst_nobuf; *queue_on = s_q_slots != 0; }
static struct
{
  const uint8_t *ram;
  int      out_w, out_h;
  bool     graphics;
  bool     attributes;
  bool     hven;
  int      xres;
  int      bpp;
  int      logical_w;
  int      body_w;
  int      left;
  int      body_lines;
  int      top;
  uint16_t lpr;
  int      underline_line;
  uint32_t vpos;
  uint16_t line_in_row;
  uint8_t  glyph;
  bool     free_glyph;
  uint32_t hoff;
  uint32_t gpitch;
  uint32_t step;
  uint8_t  pal6[16];
  uint8_t  pal[16];
  uint8_t  border;
  bool     blink;
  const uint8_t *cap;
  const uint8_t *cap_lir;
  const uint32_t *cap_vp;
  bool     vdg;
  uint8_t  vdg_mode;
  uint8_t  vdg_samf;
} F;

static uint8_t s_row[1280];
static uint8_t s_edge_any = 0;
static bool s_cin = false;

static void gv_frame_alloc(void)
{
  if (s_frp) return;
  s_frp = (gime_vframe_t *)heap_caps_calloc(1, sizeof(gime_vframe_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_frp) s_frp = (gime_vframe_t *)calloc(1, sizeof(gime_vframe_t));
}
void gime_video_init(const uint8_t *font) { s_font = font; gv_frame_alloc(); }
void gime_video_set_monitor_rgb(bool rgb) { s_rgb = rgb; }
bool gime_video_monitor_rgb(void)         { return s_rgb; }
static const uint8_t DRAM_ATTR k_vdg_bytes[8] = { 32, 16, 32, 16, 32, 16, 32, 32 };
static const uint8_t DRAM_ATTR k_vdg_lpr[8]   = { 3, 3, 3, 2, 2, 1, 1, 1 };
static uint8_t s_vdgf[128 * 12];
static bool    s_vdgf_ok = false;
static bool    s_opt_lower = false, s_opt_art = false, s_opt_swap = false;
// Police des modes CoCo 1/2 : memes dessins que la police du GIME, $00-$1F = $40-$5F, $40-$7F = inverse.
void gime_video_set_vdg_font(const uint8_t *font12)
{
  if (!font12) return;
  for (int c = 0; c < 128; c++)
    for (int r = 0; r < 12; r++)
    {
      const int     k = c & 0x3F;
      const uint8_t b = font12[(k < 0x20 ? k + 0x40 : k) * 12 + r];
      s_vdgf[c * 12 + r] = (c & 0x40) ? (uint8_t)~b : b;
    }
  s_vdgf_ok = true;
}
void gime_video_set_vdg_options(bool lower, bool art, bool art_swap)
{
  s_opt_lower = lower; s_opt_art = art; s_opt_swap = art_swap;
}
static uint8_t s_art_tab[128];
static void vga_to_rgb(uint8_t v, uint8_t &r, uint8_t &g, uint8_t &b)
{
  r = (uint8_t)(((v >> 6) & 3) * 85); g = (uint8_t)(((v >> 3) & 3) * 85); b = (uint8_t)((v & 3) * 85);
}
static uint8_t vga_from_rgb(uint8_t r, uint8_t g, uint8_t b)
{
  const uint8_t R = (uint8_t)((r + 42) / 85), G = (uint8_t)((g + 42) / 85), B = (uint8_t)((b + 42) / 85);
  return (uint8_t)((R << 6) | ((R >> 1) << 5) | (G << 3) | ((G >> 1) << 2) | B);
}
static void art_build(uint8_t c0, uint8_t c1, bool swap)
{
  static int32_t s_k = -1;
  const int32_t k = (int32_t)((c0 << 8) ^ c1 ^ (swap ? 0x4000 : 0));
  if (k == s_k) return;
  s_k = k;
  static const float f[14 * 3] = {
    0.157f, 0.000f, 0.157f,  0.000f, 0.157f, 0.000f,  1.000f, 0.824f, 1.000f,  0.824f, 1.000f, 0.824f,
    0.706f, 0.236f, 0.118f,  0.000f, 0.197f, 0.471f,  1.000f, 0.550f, 0.393f,  0.275f, 0.785f, 1.000f,
    0.000f, 0.500f, 1.000f,  1.000f, 0.500f, 0.000f,  1.000f, 0.942f, 0.785f,  0.393f, 0.942f, 1.000f,
    0.236f, 0.000f, 0.000f,  0.000f, 0.000f, 0.236f };
  static const uint8_t corr[128] = {
    0,0, 0,0, 0,6, 0,2,  5,7, 5,7, 1,3, 1,11,  8,6, 8,14, 8,9, 8,9,  4,4, 4,15, 12,12, 12,15,
    5,13, 5,13, 13,0, 13,2,  10,10, 10,10, 10,15, 10,11,  3,1, 3,1, 15,9, 15,9,  11,11, 11,11, 15,15, 15,15,
    14,0, 14,0, 14,6, 14,2,  0,7, 0,7, 1,3, 1,11,  9,6, 9,14, 9,9, 9,9,  15,4, 15,15, 12,12, 12,15,
    2,13, 2,13, 2,0, 2,2,  10,10, 10,10, 10,15, 10,11,  12,1, 12,1, 12,9, 12,9,  15,11, 15,11, 15,15, 15,15 };
  uint8_t r0, g0, b0, r1, g1, b1;
  vga_to_rgb(c0, r0, g0, b0); vga_to_rgb(c1, r1, g1, b1);
  uint8_t col[16];
  col[0] = c0; col[15] = c1;
  for (int i = 1; i <= 14; i++)
  {
    const float *ff = &f[((i - 1) ^ (swap ? 1 : 0)) * 3];
    col[i] = vga_from_rgb((uint8_t)(r0 * (1.0f - ff[0]) + r1 * ff[0] + 0.5f),
                          (uint8_t)(g0 * (1.0f - ff[1]) + g1 * ff[1] + 0.5f),
                          (uint8_t)(b0 * (1.0f - ff[2]) + b1 * ff[2] + 0.5f));
  }
  for (int i = 0; i < 128; i++) s_art_tab[i] = col[corr[i]];
}
static inline bool vdg_text_row_end(uint16_t lc) { return lc == 12 || lc >= 16; }
#define VDG_SG_TOP 0x10u
static inline uint8_t vdg_sg_line(bool &top, uint16_t lc)
{
  if (lc == 0) top = true;
  if ((lc & 7) == 6) top = false;
  return (uint8_t)((lc & 15) | (top ? VDG_SG_TOP : 0));
}
static bool s_csg = false, s_rsg = false;

static inline uint8_t color_for(uint8_t c, uint8_t vmode)
{
  c &= 0x3F;
  if (s_rgb) return lut_rgb[c];
  return (vmode & 0x20) ? lut_cmp180[c] : lut_cmp[c];
}

static const uint8_t DRAM_ATTR k_gfx_bytes[8] = {
  16, 20, 32, 40, 64, 80, 128, 160 };

static IRAM_ATTR void decode_mode(uint8_t vmode, uint8_t vres, bool &graphics, bool &attr, int &xres, int &bpp, int &logical_w)
{
  graphics = (vmode & 0x80) != 0;
  if (graphics)
  {
    xres = k_gfx_bytes[(vres >> 2) & 7];
    switch (vres & 3)
    {
      case 0:  bpp = 1; break;
      case 1:  bpp = 2; break;
      case 2:  bpp = 4; break;
      default: bpp = 0; break;
    }
    if (bpp == 4 && xres <= 20) bpp = 5;
    attr = false;
    logical_w = xres * (bpp == 0 ? 2 : (bpp == 5 ? 4 : 8 / bpp));
  }
  else
  {
    switch (vres & 0x14)
    {
      case 0x00: xres = 32; break;
      case 0x04: xres = 40; break;
      case 0x10: xres = 64; break;
      default:   xres = 80; break;
    }
    bpp  = 0;
    attr = (vres & 0x01) != 0;
    logical_w = xres * 8;
  }
}

static bool s_f640 = false;
int gime_video_wanted_width(void)
{
  if (s_f640) return 640;
  if (gime.reg[GIME_INIT0] & GIME_INIT0_COCO) return 320;
  bool g, a; int x, b, w;
  decode_mode(gime.reg[GIME_VMODE], gime.reg[GIME_VRES], g, a, x, b, w);
  return (w > 320) ? 640 : 320;
}

static inline uint32_t gfx_row_pitch(uint8_t vmode, uint8_t vres)
{
  return ((vmode & 0x80) && ((vres >> 2) & 7) == 1) ? 16u : 0u;
}

static void setup_horizontal(void)
{
  decode_mode(R[GIME_VMODE], R[GIME_VRES], F.graphics, F.attributes, F.xres, F.bpp, F.logical_w);
  F.gpitch = gfx_row_pitch(R[GIME_VMODE], R[GIME_VRES]);
  const bool wide = (R[GIME_VRES] & 0x04) != 0;
  int body = wide ? 640 : 512;
  if (F.out_w < 640) body >>= 1;
  if (body > F.out_w) body = F.out_w;
  F.body_w = body;
  F.left   = (F.out_w - body) / 2;
  F.step   = (uint32_t)(((uint64_t)F.logical_w << 16) / (uint32_t)body);
  if (F.logical_w > 320) s_f640 = true;
}

static bool mid_decode(uint8_t idx, uint8_t val)
{
  uint8_t m = R[GIME_VMODE], r = R[GIME_VRES];
  if (idx == GIME_VLOG_MID_VMODE) m = val; else r = val;
  bool g, a; int x, b, w;
  decode_mode(m, r, g, a, x, b, w);
  if ((r ^ R[GIME_VRES]) & 0x04) return false;
  R[GIME_VMODE] = m;
  R[GIME_VRES]  = r;
  F.graphics = g; F.attributes = a; F.xres = x; F.bpp = b; F.logical_w = w;
  F.step = (uint32_t)(((uint64_t)w << 16) / (uint32_t)F.body_w);
  if (w > 320) s_f640 = true;
  return true;
}

static inline bool lpr_free_glyph(uint8_t vmode)
{
  const uint8_t l = vmode & 7;
  return l <= 2 || l == 7;
}

static void setup_lpr(void)
{
  static const uint16_t DRAM_ATTR k_lpr[8] = { 1, 1, 2, 8, 9, 10, 11, 0xFFFF };
  F.lpr = k_lpr[R[GIME_VMODE] & 7];
  switch (R[GIME_VMODE] & 7)
  {
    case 3:  F.underline_line = 7; break;
    case 4:
    case 5:  F.underline_line = 8; break;
    case 6:  F.underline_line = 9; break;
    default: F.underline_line = -1; break;
  }
  F.free_glyph = lpr_free_glyph(R[GIME_VMODE]);
  if (!F.free_glyph) F.glyph = (uint8_t)F.line_in_row;
}

static void setup_hoffset(void)
{
  F.hoff = (uint32_t)(R[GIME_HOFS] & 0x7F) * 2;
  F.hven = (R[GIME_HOFS] & 0x80) != 0;
}

static void resolve_palette(void)
{
  for (int i = 0; i < 16; i++) F.pal[i] = color_for(F.pal6[i], R[GIME_VMODE]);
  F.border = color_for(R[GIME_BRDR], R[GIME_VMODE]);
}

static void vdg_border(void)
{
  const uint8_t m = F.vdg_mode;
  const bool css = (m & 0x08) != 0;
  if (m & 0x80)      F.border = F.pal[((m >> 4) & 1) ? (css ? 11 : 9) : (css ? 4 : 0)];
  else if ((m & 0x70) == 0x40) F.border = F.pal[css ? 15 : 13];
  else               F.border = 0x00;
}
static void setup_vdg(void)
{
  const uint8_t m = F.vdg_mode;
  F.vdg        = true;
  F.graphics   = (m & 0x80) != 0;
  F.attributes = false;
  F.xres       = F.graphics ? k_vdg_bytes[m & 7] : 32;
  F.bpp        = 1;
  F.logical_w  = 256;
  F.gpitch     = 0;
  F.lpr        = F.graphics ? k_vdg_lpr[m & 7] : 12;
  F.underline_line = -1;
  F.free_glyph = false;
  F.glyph      = (uint8_t)F.line_in_row;
  int body = 512;
  if (F.out_w < 640) body >>= 1;
  if (body > F.out_w) body = F.out_w;
  F.body_w = body;
  F.left   = (F.out_w - body) / 2;
  F.step   = (uint32_t)(((uint64_t)F.logical_w << 16) / (uint32_t)body);
  resolve_palette();
  vdg_border();
}
static void setup_mode(void)
{
  if (R[GIME_INIT0] & GIME_INIT0_COCO) { setup_vdg(); return; }
  F.vdg = false;
  setup_horizontal();
  setup_lpr();
  resolve_palette();
}

#define VLOG_DONE 0xFFu
static void apply_entry(const gime_vlog_entry_t &e)
{
  if (e.idx == GIME_VLOG_VDG_MODE)
  {
    F.vdg_mode = e.val;
    if (F.vdg) setup_vdg();
    return;
  }
  if (e.idx == GIME_VLOG_VDG_SAMF)
  {
    F.vdg_samf = e.val;
    return;
  }
  if (e.idx == GIME_VLOG_MID_VMODE || e.idx == GIME_VLOG_MID_VRES)
  {
    if (!F.vdg) mid_decode(e.idx, e.val);
    return;
  }
  if (e.idx == GIME_VLOG_EDGE) return;
  if (e.idx >= 0x10)
  {
    const uint8_t i = e.idx & 0x0F;
    F.pal6[i] = e.val & 0x3F;
    F.pal[i]  = color_for(e.val, R[GIME_VMODE]);
    if (F.vdg) vdg_border();
    return;
  }
  R[e.idx] = e.val;
  switch (e.idx)
  {
    case GIME_INIT0:
      setup_mode();
      break;
    case GIME_VMODE:
      setup_mode();
      break;
    case GIME_VRES:
      if (!F.vdg) setup_horizontal();
      break;
    case GIME_BRDR:
      if (!F.vdg) F.border = color_for(e.val, R[GIME_VMODE]);
      break;
    case GIME_HOFS:
      setup_hoffset();
      break;
    default:
      break;
  }
}

static inline bool vlog_is_colour(const gime_vlog_entry_t &e)
{
  if (e.idx == GIME_VLOG_VDG_MODE) return F.vdg && !((e.val ^ F.vdg_mode) & 0xF7);
  if (e.idx == GIME_VLOG_MID_VMODE || e.idx == GIME_VLOG_MID_VRES) return !F.vdg;
  return (e.idx >= 0x10 && e.idx < 0x20) || (e.idx == GIME_BRDR && !F.vdg);
}
#define LINE_EV_MAX 48
static uint16_t s_ev[LINE_EV_MAX];
static int16_t  s_evx[LINE_EV_MAX];

static int prepare_line(int L)
{
  const uint16_t n = s_fr.n;
  for (uint16_t i = s_ei; i < n && (int)s_fr.e[i].line <= L; i++)
  {
    gime_vlog_entry_t &e = s_fr.e[i];
    if (e.idx == VLOG_DONE || vlog_is_colour(e)) continue;
    apply_entry(e);
    e.idx = VLOG_DONE;
  }
  const int tpp = F.out_w < 640 ? 2 : 1;
  const int32_t t0   = (int32_t)gime_visible_tick((R[GIME_VRES] & 0x04) != 0) - F.left * tpp;
  const int32_t tend = t0 + F.out_w * tpp;
  int nev = 0;
  uint8_t rv = R[GIME_VRES];
  for (uint16_t i = s_ei; i < n && (int)s_fr.e[i].line <= L + 1; i++)
  {
    gime_vlog_entry_t &e = s_fr.e[i];
    if (e.idx == VLOG_DONE || !vlog_is_colour(e)) continue;
    int32_t tau = ((int32_t)e.line - L) * (int32_t)GIME_TICKS_PER_LINE + e.tick;
    if (e.idx == GIME_VLOG_MID_VRES)
    {
      if ((e.val ^ rv) & 0x18) tau += 8;
      rv = e.val;
    }
    if (tau <= t0)
    {
      apply_entry(e);
      e.idx = VLOG_DONE;
      continue;
    }
    if (tau >= tend) continue;
    if (nev == LINE_EV_MAX)
    {
      if ((int)e.line <= L) { apply_entry(e); e.idx = VLOG_DONE; }
      continue;
    }
    s_ev[nev]  = i;
    {
      int32_t x = (tau - t0 + tpp - 1) / tpp;
      if (e.idx == GIME_VLOG_VDG_MODE && x > 0 && gime_is_1987()) x--;
      s_evx[nev] = (int16_t)x;
    }
    nev++;
  }
  return nev;
}

static void finish_line(int L, int nev)
{
  for (int k = 0; k < nev; k++)
  {
    gime_vlog_entry_t &e = s_fr.e[s_ev[k]];
    if ((int)e.line <= L) { apply_entry(e); e.idx = VLOG_DONE; }
  }
  while (s_ei < s_fr.n && s_fr.e[s_ei].idx == VLOG_DONE) s_ei++;
}

static const uint8_t DRAM_ATTR k_ident[17] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
static uint32_t fetch_row(const uint8_t *row, uint16_t lir_cap, const uint8_t *pal17, uint32_t off = 0);

static inline uint32_t px_per_byte(void)
{
  const int nb = (!F.graphics && F.attributes) ? 2 * F.xres : F.xres;
  const int p = nb > 0 ? F.logical_w / nb : 1;
  return p > 0 ? (uint32_t)p : 1u;
}

static void paint_line(uint8_t *out, int nev, bool body, const uint8_t *row = nullptr, uint16_t lir = 0)
{
  uint8_t ctab[17], cpal[16], map[16];
  memcpy(ctab, F.pal, 16);
  memcpy(cpal, F.pal, 16);
  for (int i = 0; i < 16; i++) map[i] = (uint8_t)i;
  ctab[16] = 0x00;
  uint8_t bord = F.border;
  const uint8_t m0 = F.vdg_mode;
  const int left = F.left, bend = F.left + F.body_w, w = F.out_w;
  int x = 0;
  int sx0 = left;
  uint32_t sacc0 = 0, sb0 = 0;
  for (int k = 0; k <= nev; k++)
  {
    int xe = (k < nev) ? s_evx[k] : w;
    if (xe > w) xe = w;
    if (xe > x)
    {
      int a = x, z = xe < left ? xe : left;
      if (z > a) { memset(out + a, bord, z - a); a = z; }
      z = xe < bend ? xe : bend;
      if (z > a)
      {
        if (body)
        {
          uint32_t acc = sacc0 + (uint32_t)(a - sx0) * F.step;
          for (int c = a; c < z; c++, acc += F.step) out[c] = ctab[s_row[acc >> 16]];
        }
        else memset(out + a, bord, z - a);
        a = z;
      }
      if (xe > a) memset(out + a, bord, xe - a);
      x = xe;
    }
    if (k < nev)
    {
      const gime_vlog_entry_t &e = s_fr.e[s_ev[k]];
      if (e.idx == GIME_VLOG_MID_VMODE || e.idx == GIME_VLOG_MID_VRES)
      {
        if (F.vdg) continue;
        const int xc = x < left ? left : (x > bend ? bend : x);
        const uint32_t pos = sacc0 + (uint32_t)(xc - sx0) * F.step;
        const uint32_t ppb0 = px_per_byte();
        if (mid_decode(e.idx, e.val) && body)
        {
          const uint32_t bp = pos / ppb0;
          sb0  += bp >> 16;
          sx0   = xc;
          sacc0 = (bp & 0xFFFFu) * px_per_byte();
          fetch_row(row, lir, k_ident, sb0);
        }
        continue;
      }
      if (e.idx == GIME_VLOG_VDG_MODE)
      {
        const int b = (m0 & 0x08) ? 1 : 0, n = (e.val & 0x08) ? 1 : 0;
        if (!(m0 & 0x80))           for (int j = 0; j < 2; j++) map[12 + 2 * b + j] = (uint8_t)(12 + 2 * n + j);
        else if (!((m0 >> 4) & 1))  for (int j = 0; j < 4; j++) map[4 * b + j] = (uint8_t)(4 * n + j);
        else                        for (int j = 0; j < 2; j++) map[8 + 2 * b + j] = (uint8_t)(8 + 2 * n + j);
        if (e.val & 0x80)                bord = cpal[((e.val >> 4) & 1) ? (n ? 11 : 9) : (n ? 4 : 0)];
        else if ((e.val & 0x70) == 0x40) bord = cpal[n ? 15 : 13];
        else                             bord = 0x00;
      }
      else
      {
        const uint8_t c = color_for(e.val, R[GIME_VMODE]);
        if (e.idx >= 0x10) cpal[e.idx & 0x0F] = c; else bord = c;
      }
      for (int j = 0; j < 16; j++) ctab[j] = cpal[map[j]];
    }
  }
}

static inline uint32_t video_bank(uint8_t ff9b)
{
  return ((uint32_t)(ff9b & 0x0F) * GIME_RAM_SIZE) & (gime_ram_size() - 1);
}

void gime_video_begin_frame(const uint8_t *ram, int out_w, int out_h)
{
  F.ram   = ram;
  F.out_w = out_w;
  F.out_h = out_h;

  {
    const uint8_t r = s_cap_ready;
    if (s_cap_enabled && r < 3 && (int32_t)(s_cap_frame[r] - gime_vlog_published_frame) == 1)
    {
      for (uint32_t i = 0; i < 2000000u && (int32_t)(s_cap_frame[r] - gime_vlog_published_frame) == 1; i++)
        __asm__ __volatile__("" ::: "memory");
    }
  }
  s_f640 = false;
  gv_frame_alloc();
  s_vf_got = gime_vlog_get_frame(s_frp);
  if (!s_vf_got)
  {
    memcpy(s_fr.reg, gime.reg, sizeof(s_fr.reg));
    memcpy(s_fr.palette, gime.palette, sizeof(s_fr.palette));
    s_fr.n = 0;
  }
  if (s_fr.n == 0 && !s_vf_got) { s_fr.vdg_mode = gime_vdg_mode; s_fr.vdg_samf = gime_vdg_samf; }
  memcpy(R, s_fr.reg, sizeof(R));
  memcpy(F.pal6, s_fr.palette, sizeof(F.pal6));
  F.vdg_mode = s_fr.vdg_mode;
  F.vdg_samf = s_fr.vdg_samf;
  F.ram = ram + video_bank(R[0x0B]);
  s_ei = 0;
  s_edge_any = 0;
  s_cin = false;
  for (uint16_t i = 0; i < s_fr.n; i++) if (s_fr.e[i].idx == GIME_VLOG_EDGE) { s_edge_any = 1; break; }

  switch (R[GIME_VRES] & 0x60)
  {
    case 0x20: F.body_lines = 200; break;
    case 0x60: F.body_lines = 225; break;
    default:   F.body_lines = 192; break;
  }
  const bool lpf2 = (R[GIME_VRES] & 0x60) == 0x40;
  if (lpf2 || F.body_lines > out_h) F.body_lines = out_h;
  F.top = (out_h - F.body_lines) / 2;
  s_line_base = (int)gime_frame_lines - F.body_lines - F.top;
  gime_vlog_close_line = (uint8_t)(out_h - F.body_lines - F.top);

  const uint8_t v9d = (s_fr.vl_ok & 1u) ? s_fr.vl[1] : R[GIME_VOFS_HI];
  const uint8_t v9e = (s_fr.vl_ok & 1u) ? s_fr.vl[2] : R[GIME_VOFS_LO];
  const uint8_t v9c = (s_fr.vl_ok & 2u) ? s_fr.vl[0] : R[GIME_VSC];
  if (R[GIME_INIT0] & GIME_INIT0_COCO)
  {
    F.vpos = ((((uint32_t)(v9d & 0xE0)) << 11) | ((uint32_t)(v9e & 0x3F) << 3)) + (uint32_t)F.vdg_samf * 512u;
    F.vpos &= (GIME_RAM_SIZE - 1);
    F.line_in_row = (F.vdg_mode & 0x80) ? 0 : (uint16_t)((v9c + 1u) & 15u);
    s_rsg = false;
  }
  else
  {
    F.vpos = (((uint32_t)v9d << 11) | ((uint32_t)v9e << 3)) & (GIME_RAM_SIZE - 1);
    F.line_in_row = v9c & 0x0F;
  }
  F.glyph       = (uint8_t)F.line_in_row;

  setup_hoffset();
  setup_mode();
  F.blink  = gime_raster.blink;

  F.cap = nullptr;
  F.cap_lir = nullptr;
  F.cap_vp = nullptr;
  s_cap_reading = 0xFF;
  const uint8_t r = s_cap_ready;
  if (s_cap_enabled && !lpf2 && r < 3 && s_cap_rows[r] == (uint16_t)F.body_lines &&
      (uint32_t)(gime_raster.frame - s_cap_frame[r]) <= 2 &&
      (s_fr.n == 0 || s_cap_frame[r] == s_fr.frame))
  {
    s_cap_reading = r;
    __sync_synchronize();
    F.cap     = s_cap_buf[r];
    F.cap_lir = s_cap_buf[r] + GIME_CAP_ROWS * GIME_CAP_ROW_BYTES;
    F.cap_vp  = (const uint32_t *)(s_cap_buf[r] + GIME_CAP_VP_OFF);
  }
}

void gime_video_set_capture_queue(uint8_t *mem, uint32_t slots)
{
  uint32_t n = 1; while (n * 2 <= slots && n * 2 <= CAPQ_MAX) n *= 2;
  s_q_mem = mem; s_q_slots = (mem && slots >= 2) ? n : 0;
  s_q_slots_cfg = s_q_slots;
}

IRAM_ATTR void gime_video_capture_drain(void)
{
  if (!s_q_slots) return;
  uint32_t t = s_q_tail;
  const uint32_t h = __atomic_load_n(&s_q_head, __ATOMIC_ACQUIRE);
  while (t != h)
  {
    const uint32_t k = t & (s_q_slots - 1);
    const cap_q_t &e = s_q[k];
    if (e.n) memcpy(e.dst, s_q_mem + k * 256u, e.n);
    if (e.lir_dst)
    {
      *e.lir_dst = e.lir;
      ((uint32_t *)(e.dst - (uint32_t)e.row * GIME_CAP_ROW_BYTES + GIME_CAP_VP_OFF))[e.row] = e.vp;
    }
    if (e.done_w >= 0)
    {
      s_cap_rows[e.done_w]  = e.rows;
      s_cap_frame[e.done_w] = e.frame;
      __sync_synchronize();
      s_cap_ready   = (uint8_t)e.done_w;
      s_cap_pending = 0xFF;
      s_cst_pub++;
    }
    t++;
    __atomic_store_n(&s_q_tail, t, __ATOMIC_RELEASE);
  }
}

IRAM_ATTR bool gime_video_capture_has_work(void)
{
  return s_q_slots && s_q_tail != __atomic_load_n(&s_q_head, __ATOMIC_ACQUIRE);
}

static inline cap_q_t *capq_reserve(uint32_t *slot)
{
  if (!s_q_slots) return nullptr;
  const uint32_t h = s_q_head;
  if (h - __atomic_load_n(&s_q_tail, __ATOMIC_ACQUIRE) >= s_q_slots) return nullptr;
  *slot = h & (s_q_slots - 1);
  return &s_q[*slot];
}
static inline void capq_publish(void)
{
  __atomic_store_n(&s_q_head, s_q_head + 1, __ATOMIC_RELEASE);
#if !defined(ESP_PLATFORM) && !defined(CAPQ_THREAD_TEST)
  gime_video_capture_drain();
#endif
}

void gime_video_set_capture_buffers(uint8_t *b0, uint8_t *b1, uint8_t *b2)
{
  s_cap_buf[0] = b0; s_cap_buf[1] = b1; s_cap_buf[2] = b2;
  if (!b0 || !b1 || !b2) s_cap_buf[0] = nullptr;
}

static inline int body_lines_of(uint8_t vres)
{
  switch (vres & 0x60)
  {
    case 0x20: return 200;
    case 0x60: return 225;
    case 0x40: return 0;
    default:   return 192;
  }
}

static uint8_t s_cvm   = 0;
static bool    s_chven = false;

IRAM_ATTR void gime_video_capture_line(const uint8_t *ram, uint16_t line)
{
  const uint32_t vwn = g_vw_n;
  g_vw_n = 0;
  const uint8_t midw = gime_mid_wr;
  gime_mid_wr = 0;
  g_vw.len = 0;
  if (s_cap_buf[0] == nullptr) return;
  if (line == 0)
  {
    s_ck = -1;
    return;
  }
  if (s_ck == -1)
  {
    const int n = body_lines_of(gime_line_reg[GIME_VRES]);
    if (n == 0 || (int)line != (int)gime_frame_lines - n) return;
    if (s_q_want >= 0 && __atomic_load_n(&s_q_tail, __ATOMIC_ACQUIRE) == s_q_head && s_cap_pending == 0xFF)
    {
      s_q_slots = s_q_want ? s_q_slots_cfg : 0;
      s_q_want = -1;
    }
    uint8_t w = 0;
    while (w == s_cap_ready || w == s_cap_reading || w == s_cap_pending) w++;
    if (w > 2) { s_ck = -2; s_cst_nobuf++; return; }
    s_cw     = w;
    s_crows  = n;
    s_cfirst = line;
    if (gime.reg[GIME_INIT0] & GIME_INIT0_COCO)
    {
      s_cvpos = ((((uint32_t)(gime_vlatch_reg(GIME_VOFS_HI) & 0xE0)) << 11) | ((uint32_t)(gime_vlatch_reg(GIME_VOFS_LO) & 0x3F) << 3))
                + (uint32_t)gime_vdg_samf * 512u;
      s_cvpos &= (GIME_RAM_SIZE - 1);
      s_clir  = (gime_vdg_mode & 0x80) ? 0 : (uint16_t)((gime_vlatch_reg(GIME_VSC) + 1u) & 15u);
      s_csg   = false;
    }
    else
    {
      s_cvpos  = (((uint32_t)gime_vlatch_reg(GIME_VOFS_HI) << 11) | ((uint32_t)gime_vlatch_reg(GIME_VOFS_LO) << 3)) & (GIME_RAM_SIZE - 1);
      s_clir   = gime_vlatch_reg(GIME_VSC) & 0x0F;
    }
    s_cgl    = (uint8_t)s_clir;
    s_ck     = 0;
  }
  if (s_ck < 0) return;
  if ((int)line - s_cfirst != s_ck) { s_ck = -2; return; }

  const bool     vdg   = (gime.reg[GIME_INIT0] & GIME_INIT0_COCO) != 0;
  const uint8_t  vm    = gime_vdg_mode;
  bool graphics, attr; int xres, bpp, lw;
  decode_mode(gime_line_reg[GIME_VMODE], gime_line_reg[GIME_VRES], graphics, attr, xres, bpp, lw);
  if (vdg) { graphics = (vm & 0x80) != 0; attr = false; xres = graphics ? k_vdg_bytes[vm & 7] : 32; }
  const bool     hven  = (gime_line_reg[GIME_HOFS] & 0x80) != 0;
  const uint32_t hoff  = (uint32_t)(gime_line_reg[GIME_HOFS] & 0x7F) * 2;
  const uint32_t used  = graphics ? (uint32_t)xres : (uint32_t)xres * (attr ? 2u : 1u);
  const uint32_t gp    = vdg ? 0u : gfx_row_pitch(gime_line_reg[GIME_VMODE], gime_line_reg[GIME_VRES]);
  const uint32_t pitch = hven ? 256u : (gp ? gp : used);
  uint32_t n = hoff + used;
  if (hven || n > 256u || midw || gime_raster.frame - gime_edge_frame < 120u) n = 256u;
  static const uint16_t DRAM_ATTR k_lpr[8] = { 1, 1, 2, 8, 9, 10, 11, 0xFFFF };
  uint16_t lpr = vdg ? (graphics ? k_vdg_lpr[vm & 7] : 12u) : k_lpr[gime_line_reg[GIME_VMODE] & 7];
  if (vdg && !graphics)
  {
    if (vdg_text_row_end(s_clir))
    {
      if (s_ck > 0) s_cvpos = (s_cvpos + s_cpitch) & (GIME_RAM_SIZE - 1);
      if (s_clir >= 16) s_csg = true;
      s_clir = (uint16_t)((gime.reg[GIME_VSC] + 1u) & 15u);
    }
  }
  else if (s_clir >= lpr)
  {
    uint32_t adv = s_cpitch;
    if (!vdg && !s_chven)
    {
      bool g2, a2; int x2, b2, w2;
      decode_mode(s_cvm, gime_pitch_vres, g2, a2, x2, b2, w2);
      const uint32_t gp2 = gfx_row_pitch(s_cvm, gime_pitch_vres);
      adv = gp2 ? gp2 : (g2 ? (uint32_t)x2 : (uint32_t)x2 * (a2 ? 2u : 1u));
      if ((gime_b_hist & 3u) == 1u)
      {
        bool g3, a3; int x3, b3, w3;
        const uint8_t nv = (uint8_t)(gime_pitch_vres & ~0x04u);
        decode_mode(s_cvm, nv, g3, a3, x3, b3, w3);
        const uint32_t gp3 = gfx_row_pitch(s_cvm, nv);
        adv += gp3 ? gp3 : (g3 ? (uint32_t)x3 : (uint32_t)x3 * (a3 ? 2u : 1u));
      }
      adv += (uint32_t)(int32_t)gime_pitch_adj;
      if (!gime_is_1987() && (gime_rib_hist & 3u) == 3u) adv = 0;
    }
    if (s_ck > 0) s_cvpos = (s_cvpos + adv) & (GIME_RAM_SIZE - 1);
    s_clir = 0;
  }
  s_cpitch = pitch;
  s_cvm    = gime_line_reg[GIME_VMODE];
  s_chven  = hven;
  const bool free_gl = !vdg && lpr_free_glyph(gime_line_reg[GIME_VMODE]);
  if (!free_gl) s_cgl = (uint8_t)s_clir;
  if (vdg && !graphics) s_cgl = vdg_sg_line(s_csg, s_clir);

  uint8_t *dst = s_cap_buf[s_cw] + (uint32_t)s_ck * GIME_CAP_ROW_BYTES;
  uint8_t *lir_dst = s_cap_buf[s_cw] + GIME_CAP_ROWS * GIME_CAP_ROW_BYTES + s_ck;
  ram += video_bank(gime.reg[0x0B]);
  const uint32_t first = GIME_RAM_SIZE - s_cvpos;
  uint32_t slot;
  cap_q_t *e = capq_reserve(&slot);
#ifdef ESP_PLATFORM
  if (!e && s_q_slots)
  {
    uint32_t c0; __asm__ __volatile__("rsr %0, ccount" : "=a"(c0));
    s_cst_wait++;
    for (;;)
    {
      e = capq_reserve(&slot);
      if (e) break;
      uint32_t c1; __asm__ __volatile__("rsr %0, ccount" : "=a"(c1));
      if (c1 - c0 > 720000u) break;
    }
  }
#elif defined(CAPQ_THREAD_TEST)
  for (uint32_t i = 0; !e && s_q_slots && i < 20000000u; i++) e = capq_reserve(&slot);
#endif
  if (!e && s_q_slots)
  {
    s_ck = -2;
    s_cst_drop++;
    return;
  }
  uint8_t *cd = e ? s_q_mem + slot * 256u : dst;
  if (n <= first)
  {
    memcpy(cd, ram + s_cvpos, n);
  }
  else
  {
    memcpy(cd, ram + s_cvpos, first);
    memcpy(cd + first, ram, n - first);
  }
  if (vwn)
  {
    const bool     wide  = (gime_line_reg[GIME_VRES] & 0x04) != 0;
    const uint32_t vis   = gime_visible_tick(wide), wt = wide ? 640u : 512u;
    const uint32_t delta = (s_cvpos - s_vw_cv) & (GIME_RAM_SIZE - 1);
    for (int j = (int)vwn - 1; j >= 0; j--)
    {
      const gime_vw_t &w = g_vw_log[j];
      const uint32_t k = (uint32_t)w.off - delta;
      if (k >= n) continue;
      const uint32_t i = hven ? ((k - hoff) & 0xFFu) : k - hoff;
      if (i >= used) continue;
      if ((uint32_t)w.tick > vis + i * wt / used) cd[k] = w.old;
    }
  }
  const bool last = (s_ck + 1 == s_crows);
  if (!last)
  {
    const uint32_t room = GIME_RAM_SIZE - s_cvpos;
    g_vw.base = (uintptr_t)(ram + s_cvpos);
    g_vw.len  = room < 512u ? room : 512u;
    s_vw_cv   = s_cvpos;
  }
  if (e)
  {
    e->dst = dst; e->n = (uint16_t)n; e->lir_dst = lir_dst; e->lir = s_cgl;
    e->row = (uint16_t)s_ck; e->vp = s_cvpos;
    e->done_w = last ? (int8_t)s_cw : (int8_t)-1;
    e->rows = (uint16_t)s_crows; e->frame = gime_raster.frame;
    if (last) s_cap_pending = (uint8_t)s_cw;
  }
  else
  {
    *lir_dst = s_cgl;
    ((uint32_t *)(s_cap_buf[s_cw] + GIME_CAP_VP_OFF))[s_ck] = s_cvpos;
  }

  ++s_clir;
  s_cgl = free_gl ? (uint8_t)((s_cgl + 1u) & 15u) : (uint8_t)s_clir;
  if (++s_ck == s_crows)
  {
    if (!e)
    {
      s_cap_rows[s_cw]  = (uint16_t)s_crows;
      s_cap_frame[s_cw] = gime_raster.frame;
      __sync_synchronize();
      s_cap_ready = (uint8_t)s_cw;
      s_cst_pub++;
    }
    else
    {
      capq_publish();
      s_ck = -2;
      return;
    }
    s_ck = -2;
    return;
  }
  if (e) capq_publish();
}

static uint32_t fetch_row(const uint8_t *row, uint16_t lir_cap, const uint8_t *pal17, uint32_t off)
{
  const int xres = F.xres;
  int nb = (!F.graphics && F.attributes) ? 2 * xres : xres;
  if (nb > 256) nb = 256;
  const uint32_t hoff = F.hoff + off;
  uint8_t v[256];
  if (row)
    for (int i = 0; i < nb; i++) v[i] = row[(hoff + i) & 0xFF];
  else
  {
    const uint8_t *ram = F.ram;
    const uint32_t vp = F.vpos;
    for (int i = 0; i < nb; i++) v[i] = ram[(vp + ((hoff + i) & 0xFF)) & (GIME_RAM_SIZE - 1)];
  }
  uint8_t pal[17];
  memcpy(pal, pal17, sizeof pal);
  uint8_t *o = s_row;

  if (F.vdg)
  {
    const uint8_t m = F.vdg_mode;
    const bool css = (m & 0x08) != 0;
    if (m & 0x80)
    {
      const int gm = (m >> 4) & 7;
      if (!(gm & 1))
      {
        const uint8_t *p = pal + (css ? 4 : 0);
        const int w = (F.xres <= 16) ? 4 : 2;
        for (int i = 0; i < nb; i++)
        {
          const uint8_t d = v[i];
          for (int k = 6; k >= 0; k -= 2) { const uint8_t c = p[(d >> k) & 3]; for (int j = 0; j < w; j++) *o++ = c; }
        }
      }
      else if (F.xres <= 16)
      {
        const uint8_t c0 = pal[css ? 10 : 8], c1 = pal[css ? 11 : 9];
        for (int i = 0; i < nb; i++)
        {
          const uint8_t d = v[i];
          for (int k = 7; k >= 0; k--) { const uint8_t c = ((d >> k) & 1) ? c1 : c0; *o++ = c; *o++ = c; }
        }
      }
      else if (!s_opt_art || pal17 == k_ident)
      {
        const uint8_t c0 = pal[css ? 10 : 8], c1 = pal[css ? 11 : 9];
        for (int i = 0; i < nb; i++)
        {
          const uint8_t d = v[i];
          for (int k = 7; k >= 0; k--) *o++ = ((d >> k) & 1) ? c1 : c0;
        }
      }
      else
      {
        art_build(pal[css ? 10 : 8], pal[css ? 11 : 9], s_opt_swap);
        uint8_t bits[256 + 6];
        bits[0] = bits[1] = 1;
        int x = 2;
        for (int i = 0; i < nb && x < 258; i++)
          for (int k = 7; k >= 0; k--) bits[x++] = (v[i] >> k) & 1;
        while (x < 262) bits[x++] = 1;
        for (int p = 0; p < 256; p += 2)
        {
          const uint8_t *b = &bits[p];
          const uint8_t val = (uint8_t)((b[0] << 5) | (b[1] << 4) | (b[2] << 3) | (b[3] << 2) | (b[4] << 1) | b[5]);
          o[p] = s_art_tab[val * 2]; o[p + 1] = s_art_tab[val * 2 + 1];
        }
      }
    }
    else
    {
      const uint16_t lirf = row ? lir_cap : F.glyph;
      const bool     sgtop = (lirf & VDG_SG_TOP) != 0;
      const uint16_t lir = lirf & 15u;
      const uint8_t  gl  = (lir < 12) ? (uint8_t)lir : 11;
      const bool lower = (m & 0x10) || s_opt_lower;
      const bool inv   = (m & 0x20) != 0;
      const uint8_t cl = pal[css ? 15 : 13], cd = pal[css ? 14 : 12];
      const uint8_t light = inv ? cd : cl, dark = inv ? cl : cd;
      const uint8_t black = pal[16];
      for (int i = 0; i < nb; i++, o += 8)
      {
        const uint8_t c = v[i];
        if (c & 0x80)
        {
          const uint8_t on = pal[(c >> 4) & 7];
          const uint8_t q  = sgtop ? (uint8_t)(c >> 2) : c;
          const uint8_t a = (q & 2) ? on : black, b = (q & 1) ? on : black;
          o[0] = o[1] = o[2] = o[3] = a; o[4] = o[5] = o[6] = o[7] = b;
          continue;
        }
        uint8_t bits;
        if (lower && c < 0x20)
          bits = s_font ? (uint8_t)~s_font[(0x60 + c) * 12 + gl] : 0xFF;
        else
          bits = s_vdgf_ok ? s_vdgf[c * 12 + gl] : 0xFF;
        for (int b = 0; b < 8; b++) o[b] = (bits & (0x80 >> b)) ? light : dark;
      }
    }
    return F.hven ? 256 : (uint32_t)nb;
  }

  if (F.graphics)
  {
    if (F.bpp == 0)
    {
      memset(o, pal[0], (size_t)nb * 2u);
    }
    else if (F.bpp == 5)
    {
      const uint8_t p0 = pal[0];
      for (int i = 0; i < nb; i++, o += 4)
      {
        const uint8_t d = v[i];
        o[0] = pal[d >> 4]; o[1] = pal[d & 15]; o[2] = p0; o[3] = p0;
      }
    }
    else if (F.bpp == 1)
    {
      const uint8_t p0 = pal[0], p1 = pal[1];
      for (int i = 0; i < nb; i++, o += 8)
      {
        const uint8_t d = v[i];
        o[0] = (d & 0x80) ? p1 : p0; o[1] = (d & 0x40) ? p1 : p0;
        o[2] = (d & 0x20) ? p1 : p0; o[3] = (d & 0x10) ? p1 : p0;
        o[4] = (d & 0x08) ? p1 : p0; o[5] = (d & 0x04) ? p1 : p0;
        o[6] = (d & 0x02) ? p1 : p0; o[7] = (d & 0x01) ? p1 : p0;
      }
    }
    else if (F.bpp == 2)
    {
      for (int i = 0; i < nb; i++, o += 4)
      {
        const uint8_t d = v[i];
        o[0] = pal[d >> 6]; o[1] = pal[(d >> 4) & 3]; o[2] = pal[(d >> 2) & 3]; o[3] = pal[d & 3];
      }
    }
    else
    {
      for (int i = 0; i < nb; i++, o += 2)
      {
        const uint8_t d = v[i];
        o[0] = pal[d >> 4]; o[1] = pal[d & 15];
      }
    }
  }
  else
  {
    const uint16_t lir = row ? lir_cap : F.glyph;
    const uint8_t *frow = (lir < 12 && s_font) ? s_font + lir : nullptr;
    if (F.attributes)
    {
      const bool blink = F.blink;
      const bool ul_line = lir == F.underline_line;
      for (int i = 0; i < nb; i += 2, o += 8)
      {
        uint8_t ch = v[i], at = v[i + 1];
        if ((at & 0x80) && blink)
        {
          ch = 0x20;
          at &= ~0x40;
        }
        const uint8_t fg = pal[8 + ((at >> 3) & 7)], bg = pal[at & 7];
        uint8_t bits = frow ? frow[(ch & 0x7F) * 12] : 0;
        if ((at & 0x40) && ul_line) bits = 0xFF;
        for (int b = 0; b < 8; b++) o[b] = (bits & (0x80 >> b)) ? fg : bg;
      }
    }
    else
    {
      const uint8_t fg = pal[1], bg = pal[0];
      for (int i = 0; i < nb; i++, o += 8)
      {
        const uint8_t bits = frow ? frow[(v[i] & 0x7F) * 12] : 0;
        for (int b = 0; b < 8; b++) o[b] = (bits & (0x80 >> b)) ? fg : bg;
      }
    }
  }
  return F.hven ? 256 : (F.gpitch ? F.gpitch : (uint32_t)nb);
}

static int  s_cin_ox = 0;
static const uint8_t *s_pv_row = nullptr;
static uint32_t s_pv_vpos = 0;
static uint32_t s_rb_vpos = 0;
static uint8_t  s_rb_k = 0;
static uint8_t  s_rbpx[640];

static int edge_of(int L)
{
  const uint16_t n = s_fr.n;
  for (uint16_t i = s_ei; i < n; i++)
  {
    const gime_vlog_entry_t &e = s_fr.e[i];
    if ((int)e.line > L + 2) break;
    if (e.idx == GIME_VLOG_EDGE && (int)e.line == L + 1) return e.val;
  }
  return -1;
}

static uint32_t edge_line(uint8_t *dst, int code, const uint8_t *row, uint16_t lir, const uint8_t *pal17, bool cin, uint32_t vp)
{
  const int w = F.out_w, hr = w < 640 ? 1 : 2;
  const int nl = (w - 256 * hr) / 2, wl = (w - 320 * hr) / 2;
  const int nr = nl + 256 * hr, wr = wl + 320 * hr;
  const int st = code & 3, en = (code >> 2) & 3, ow = (code >> 4) & 1, lg = (code >> 5) & 1;
  const int ox = st == 1 ? wl : (st == 0 ? nl : (ow ? wl : nl));
  const int bl = st == 2 ? ox + 128 * hr : ox;
  int ex = en == 0 ? nr : (en == 1 ? wr : w);
  if (ex > w) ex = w;
  const uint32_t lw = (uint32_t)F.logical_w, ppb = px_per_byte();
  static uint8_t out[640];
  if (w > 640) return fetch_row(row, lir, pal17);
  memset(out, F.border, w);
  const uint32_t ppx = lw;
  const bool n87 = gime_is_1987();
  const uint32_t P = lw / ppb, M = n87 ? 256u * ppb : 2u * ppx;
  if (cin && P && M <= sizeof s_rbpx)
  {
    const uint32_t k = s_rb_k;
    const uint32_t sv = F.vpos;
    if (n87)
    {
      const uint32_t a0 = s_rb_vpos + (1u + k) * P;
      for (uint32_t got = 0; got < 256u; got += P)
      {
        F.vpos = (a0 + got) & (GIME_RAM_SIZE - 1);
        fetch_row(nullptr, lir, pal17);
        const uint32_t n = (P < 256u - got ? P : 256u - got) * ppb;
        memcpy(s_rbpx + got * ppb, s_row, n);
      }
    }
    else
    {
      F.vpos = s_rb_vpos & (GIME_RAM_SIZE - 1);
      fetch_row(nullptr, lir, pal17);
      memcpy(s_rbpx, s_row, ppx);
      F.vpos = (s_rb_vpos + P) & (GIME_RAM_SIZE - 1);
      fetch_row(nullptr, lir, pal17);
      memcpy(s_rbpx + ppx, s_row, ppx);
    }
    if (!n87 && k)
    {
      uint32_t nf = k * (ppx / 4);
      if (nf > ppx) nf = ppx;
      F.vpos = (s_rb_vpos + 2u * P) & (GIME_RAM_SIZE - 1);
      fetch_row(nullptr, lir, pal17);
      memcpy(s_rbpx, s_row, nf);
    }
    F.vpos = sv;
    const int32_t s0 = (int32_t)(((uint64_t)(456u * hr * (k + 1u)) * F.step) >> 16) + (int32_t)(n87 ? 0u : k * (ppx / 4));
    const int xe = en == 2 ? w : ex;
    for (int x = 0; x < xe; x++)
    {
      const int32_t d = (int32_t)(((int64_t)(x - s_cin_ox) * (int64_t)F.step) >> 16);
      int32_t q = (s0 + d) % (int32_t)M;
      if (q < 0) q += (int32_t)M;
      out[x] = s_rbpx[q];
    }
    memcpy(dst, out, w);
    s_cin = en == 2;
    s_rb_k = (uint8_t)(k + 1u);
    const uint32_t rp = fetch_row(row, lir, pal17);
    if (!n87 && en == 2) return 0;
    return rp;
  }
  if (cin && ox > 0)
  {
    const uint32_t lp0 = (uint32_t)(((uint64_t)(456 * hr - s_cin_ox) * F.step) >> 16);
    const uint32_t ob = lp0 / ppb;
    const uint32_t sv = F.vpos;
    F.vpos = s_pv_vpos;
    fetch_row(s_pv_row, lir, pal17, ob);
    F.vpos = sv;
    uint32_t acc = (lp0 - ob * ppb) << 16;
    for (int x = 0; x < ox && x < bl; x++, acc += F.step)
      if ((acc >> 16) < lw) out[x] = s_row[acc >> 16];
  }
  const uint32_t pitch = fetch_row(row, lir, pal17);
  const int od = (st == 2 && (ow || lg || !n87)) ? bl : ox;
  int x = bl < 0 ? 0 : bl;
  for (; x < ex; x++)
  {
    const uint32_t p = (uint32_t)(((uint64_t)(x - od) * F.step) >> 16);
    if (p >= lw) break;
    out[x] = s_row[p];
  }
  if (x < ex)
  {
    fetch_row(row, lir, pal17, lw / ppb);
    for (; x < ex; x++)
    {
      const uint32_t p = (uint32_t)(((uint64_t)(x - od) * F.step) >> 16) - lw;
      if (p >= lw) break;
      out[x] = s_row[p];
    }
  }
  memcpy(dst, out, w);
  s_cin = en == 2;
  s_cin_ox = ox;
  s_rb_vpos = vp;
  s_rb_k = 0;
  return pitch;
}

void gime_video_render_line(int y, uint8_t *out)
{
  const int L = s_line_base + y;
  const int nev = prepare_line(L);
  const int ec = (s_edge_any && !F.vdg) ? edge_of(L) : -1;

  if (y < F.top || y >= F.top + F.body_lines)
  {
    s_cin = false;
    if (nev) paint_line(out, nev, false);
    else     memset(out, F.border, F.out_w);
    finish_line(L, nev);
    return;
  }

  const int b = y - F.top;
  const uint8_t *row = F.cap ? F.cap + (uint32_t)b * GIME_CAP_ROW_BYTES : nullptr;
  const bool cvp = s_edge_any && F.cap_vp;
  if (F.vdg && !F.graphics)
  {
    if (vdg_text_row_end(F.line_in_row))
    {
      if (b > 0) F.vpos = (F.vpos + s_rpitch) & (GIME_RAM_SIZE - 1);
      if (F.line_in_row >= 16) s_rsg = true;
      F.line_in_row = (uint16_t)((R[GIME_VSC] + 1u) & 15u);
    }
    F.glyph = vdg_sg_line(s_rsg, F.line_in_row);
  }
  else if (F.line_in_row >= F.lpr)
  {
    if (b > 0) F.vpos = (F.vpos + s_rpitch) & (GIME_RAM_SIZE - 1);
    F.line_in_row = 0;
    if (!F.free_glyph) F.glyph = 0;
  }
  uint8_t pal17[17];
  if (!nev || ec >= 0) { memcpy(pal17, F.pal, 16); pal17[16] = 0x00; }
  if (ec >= 0)
  {
    s_rpitch = edge_line(out, ec, row, F.cap ? F.cap_lir[b] : 0, pal17, s_cin, cvp ? F.cap_vp[b] : F.vpos);
    s_pv_row = row;
    s_pv_vpos = cvp ? F.cap_vp[b] : F.vpos;
    finish_line(L, nev);
    ++F.line_in_row;
    F.glyph = F.free_glyph ? (uint8_t)((F.glyph + 1u) & 15u) : (uint8_t)F.line_in_row;
    return;
  }
  s_cin = false;
  s_pv_row = row;
  s_pv_vpos = cvp ? F.cap_vp[b] : F.vpos;
  const uint32_t pitch = fetch_row(row, F.cap ? F.cap_lir[b] : 0, nev ? k_ident : pal17);
  s_rpitch = pitch;

  if (nev)
  {
    paint_line(out, nev, true, row, F.cap ? F.cap_lir[b] : 0);
  }
  else
  {
  memset(out, F.border, F.left);
  uint8_t *o = out + F.left;
  if (F.step == 0x10000)
  {
    memcpy(o, s_row, F.body_w);
  }
  else
  {
    uint32_t acc = 0;
    for (int x = 0; x < F.body_w; x++, acc += F.step)
    {
      o[x] = s_row[acc >> 16];
    }
  }
  memset(o + F.body_w, F.border, F.out_w - F.left - F.body_w);
  }
  finish_line(L, nev);

  ++F.line_in_row;
  F.glyph = F.free_glyph ? (uint8_t)((F.glyph + 1u) & 15u) : (uint8_t)F.line_in_row;
}

#ifdef CAPQ_THREAD_TEST
int gime_video_test_ready(uint32_t *frame, uint16_t *rows)
{
  const uint8_t r = s_cap_ready;
  if (r > 2) return -1;
  *frame = s_cap_frame[r]; *rows = s_cap_rows[r];
  s_cap_reading = r;
  return r;
}
void gime_video_test_release(void) { s_cap_reading = 0xFF; }
#endif
