// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// GIME : MMU et cartographie mémoire (voir gime.h).

#include "gime.h"
#include "devtrace.h"
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define IRAM_ATTR
#endif
#ifndef DRAM_ATTR
#define DRAM_ATTR
#endif
#pragma GCC optimize ("O2", "no-jump-tables")
#include <string.h>
#include <stdio.h>
#include <stddef.h>

gime_t        gime;
gime_raster_t gime_raster;
uint16_t gime_frame_lines = GIME_LINES_PER_FRAME;
uint8_t      *gime_rd[9];
uint8_t       gime_timer_adjust = 2;
void (*gime_field_sync_cb)(void) = nullptr;
void (*gime_field_sync_rise_cb)(void) = nullptr;
void (*gime_hsync_cb)(void)      = nullptr;
uint8_t (*gime_open_bus_cb)(void) = nullptr;
void (*gime_hs_edge_cb)(bool rising) = nullptr;

static gime_vframe_t    *s_vf = nullptr;
static void vlog_alloc(void)
{
  if (s_vf) return;
#ifdef ESP_PLATFORM
  s_vf = (gime_vframe_t *)heap_caps_calloc(2, sizeof(gime_vframe_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
  if (!s_vf) s_vf = (gime_vframe_t *)calloc(2, sizeof(gime_vframe_t));
}
static uint8_t           s_vf_w = 0;
static uint16_t          s_vlog_wrap = 0;
volatile uint8_t        gime_vlog_close_line = 0;
static volatile uint32_t s_vf_seq = 0;
static volatile bool     s_vf_valid = false;
volatile uint32_t gime_vlog_published_frame = 0;
static uint8_t           s_ext_lines = 0;

uint8_t gime_vdg_mode = 0, gime_vdg_samf = 2;
static const uint8_t *s_vdg_pm = nullptr, *s_vdg_pf = nullptr;
void gime_vdg_source(const uint8_t *mode, const uint8_t *samf)
{
  s_vdg_pm = mode; s_vdg_pf = samf;
  if (mode) gime_vdg_mode = *mode;
  if (samf) gime_vdg_samf = *samf;
}

static IRAM_ATTR void vlog_start_frame(void)
{
  if (!s_vf) return;
  gime_vframe_t &f = s_vf[s_vf_w];
  memcpy(f.reg, gime.reg, sizeof(f.reg));
  f.vdg_mode = gime_vdg_mode;
  f.vdg_samf = gime_vdg_samf;
  memcpy(f.palette, gime.palette, sizeof(f.palette));
  f.n        = 0;
  f.overflow = false;
  f.frame    = gime_raster.frame;
  f.vl_ok    = 0;
}

static IRAM_ATTR void vlog_publish(void)
{
  s_vf_seq++;
  __sync_synchronize();
  s_vf_w ^= 1;
  s_vf_valid = true;
  gime_vlog_published_frame = s_vf[s_vf_w ^ 1].frame;
  __sync_synchronize();
  s_vf_seq++;
  vlog_start_frame();
  s_vlog_wrap = 0;
}

static inline IRAM_ATTR void vlog_note_at(uint8_t idx, uint8_t val, uint16_t line, uint16_t tick)
{
  gime_vframe_t &f = s_vf[s_vf_w];
  if (f.n < GIME_VLOG_MAX)
  {
    gime_vlog_entry_t &e = f.e[f.n++];
    e.line = line;
    e.tick = tick;
    e.idx  = idx;
    e.val  = val;
  }
  else
  {
    f.overflow = true;
  }
}
static inline IRAM_ATTR void vlog_note(uint8_t idx, uint8_t val)
{
  vlog_note_at(idx, val, (uint16_t)(gime_raster.line + s_vlog_wrap), (uint16_t)gime_raster.line_ticks);
}
void gime_vdg_mode_write(void)
{
  if (!s_vdg_pm) return;
  const uint8_t m = *s_vdg_pm;
  if (m != gime_vdg_mode) { gime_vdg_mode = m; vlog_note(GIME_VLOG_VDG_MODE, m); }
}

uint8_t gime_line_reg[16];
uint8_t gime_mid_wr = 0;
static inline IRAM_ATTR uint32_t lr_latch_tick(void)
{
  return ((gime_line_reg[GIME_VRES] >> 2) & 1u) ? 350u : 480u;
}
#define GIME_ACTIVE_START lr_latch_tick()
static inline IRAM_ATTR uint32_t vres_mid_tick(void)
{
  if (!((gime_line_reg[GIME_VRES] >> 2) & 1u)) return gime_is_1987() ? 406u : 396u;
  return lr_latch_tick();
}
static inline IRAM_ATTR uint32_t hofs_latch_tick(void)
{
  if (!gime_is_1987()) return 378u;
  return ((gime_line_reg[GIME_VRES] >> 2) & 1u) ? 316u : 388u;
}

static uint8_t  s_vl[3];
static uint8_t  s_vl_pend = 0;
static uint8_t  s_vl_ok   = 0;
static uint32_t s_vl_fs   = 0;
static uint32_t s_vl_late = 2966u * 8u;
static uint16_t s_fs_fall = 12;
#define VL_D_LATE  s_vl_late
#define VL_D_1987  (454u * 8u)
static IRAM_ATTR void vl_take(uint32_t now)
{
  if (!s_vl_pend) return;
  const uint32_t dt = now - s_vl_fs;
  gime_vframe_t &f = s_vf[s_vf_w];
  if ((s_vl_pend & 1u) && dt >= (gime_is_1987() ? VL_D_1987 : VL_D_LATE))
  {
    s_vl[1] = gime.reg[GIME_VOFS_HI]; s_vl[2] = gime.reg[GIME_VOFS_LO];
    f.vl[1] = s_vl[1]; f.vl[2] = s_vl[2]; f.vl_ok |= 1u;
    s_vl_pend &= (uint8_t)~1u; s_vl_ok |= 1u;
  }
  if ((s_vl_pend & 2u) && dt >= VL_D_LATE)
  {
    s_vl[0] = gime.reg[GIME_VSC];
    f.vl[0] = s_vl[0]; f.vl_ok |= 2u;
    s_vl_pend &= (uint8_t)~2u; s_vl_ok |= 2u;
  }
}
IRAM_ATTR uint8_t gime_vlatch_reg(uint8_t idx)
{
  vl_take(gime_abs);
  const uint8_t b = (idx == GIME_VSC) ? 2u : 1u;
  if (!(s_vl_ok & b)) return gime.reg[idx];
  return s_vl[idx == GIME_VSC ? 0 : (idx == GIME_VOFS_HI ? 1 : 2)];
}
bool    gime_hs_done = false;
bool    gime_hr_done = false;
bool    gime_ph_done = true;
uint32_t gime_abs = 0;
uint32_t gime_int_evt = 0;
bool     gime_int_evt_new = false;
static uint32_t s_tmr_after = 0;
static uint8_t s_ph_kind = 0;
static bool s_tmr_zero = false;
static bool s_tmr_pend = true;
bool gime_cpu_fast = false;
static uint8_t s_lr_pend = 0;
static uint8_t s_lr_val[3];
static inline IRAM_ATTR int lr_slot(uint8_t idx)
{
  return idx == GIME_VMODE ? 0 : (idx == GIME_VRES ? 1 : (idx == GIME_HOFS ? 2 : -1));
}
uint8_t gime_pitch_vres = 0;
static uint8_t s_pv_pend = 0;
static uint8_t s_pv_val = 0;
static uint8_t s_pv_lo_on = 0;
static uint8_t s_pv_lo = 0;
int16_t gime_pitch_adj = 0;
uint32_t gime_edge_frame = 0x80000000u;
uint8_t gime_rib_hist = 0;
uint8_t gime_b_hist = 0;
static uint8_t  s_n86_n = 0;
static uint8_t  s_n86_T = 0;
static uint16_t s_n86_t[4];
static uint8_t  s_n86_o[4];
static uint8_t  s_n86_v[4];
static int32_t  s_n86_pdn = -100000;
static inline __attribute__((always_inline)) uint32_t n86_size(uint8_t v) { return 16u << ((v >> 3) & 3u); }
static IRAM_ATTR bool n86_eval(int16_t &adj, uint8_t &base)
{
  bool ovr = false;
  for (uint8_t i = 0; i < s_n86_n; i++)
  {
    const int32_t t = s_n86_t[i];
    if ((s_n86_v[i] & 0x18) <= (s_n86_o[i] & 0x18) || t < 154 || t >= 402) continue;
    const int32_t d = (int32_t)n86_size(s_n86_v[i]) - (int32_t)n86_size(s_n86_o[i]);
    bool peak = false;
    for (uint8_t j = i + 1; j < s_n86_n; j++)
      if ((s_n86_v[j] & 0x18) < (s_n86_o[j] & 0x18)) { peak = (int32_t)s_n86_t[j] - t <= 64; break; }
    if (peak)
    {
      if (t >= 146 && t < 322) { adj += (int16_t)d; base = s_n86_o[i]; ovr = true; }
      continue;
    }
    int32_t tdn = s_n86_pdn;
    for (uint8_t j = 0; j < i; j++)
      if ((s_n86_v[j] & 0x18) < (s_n86_o[j] & 0x18)) tdn = s_n86_t[j];
    const bool brief = t - tdn <= 64;
    if (!brief && (t < 242 || t >= 362)) continue;
    s_n86_T ^= 1u;
    if (!s_n86_T) adj -= (int16_t)d;
    else if (brief && tdn >= 146 && tdn < 338) adj += (int16_t)(d + (int32_t)n86_size(s_n86_v[i]));
    else adj += (int16_t)d;
    base = s_n86_v[i];
    ovr = true;
  }
  int32_t pdn = s_n86_pdn - (int32_t)GIME_TICKS_PER_LINE;
  for (uint8_t j = 0; j < s_n86_n; j++)
    if ((s_n86_v[j] & 0x18) < (s_n86_o[j] & 0x18)) pdn = (int32_t)s_n86_t[j] - (int32_t)GIME_TICKS_PER_LINE;
  s_n86_pdn = pdn < -100000 ? -100000 : pdn;
  s_n86_n = 0;
  return ovr;
}
static uint8_t  s_eg_n[2] = { 0, 0 };
static uint8_t  s_eg_v[2][8];
static uint16_t s_eg_t[2][8];
static uint8_t  s_eg_w0[2] = { 0, 0 };
static uint8_t  s_eg_fb = 0;
static uint32_t s_eg_up = 0;
static uint8_t  s_eg_wide = 0;
static uint8_t  s_eg_long = 0;
static const uint16_t DRAM_ATTR k_eg[4][4] = { { 330, 396, 920, 984 }, { 314, 380, 904, 968 }, { 322, 386, 904, 962 }, { 374, 426, 978, 1038 } };
static inline IRAM_ATTR uint8_t eg_mode(uint32_t t, uint32_t ud)
{
  uint8_t w = s_eg_w0[0];
  for (uint8_t i = 0; i < s_eg_n[0]; i++) { if (s_eg_t[0][i] + (s_eg_v[0][i] ? ud : 0u) > t) return w; w = s_eg_v[0][i]; }
  for (uint8_t i = 0; i < s_eg_n[1]; i++) { if ((uint32_t)s_eg_t[1][i] + (s_eg_v[1][i] ? ud : 0u) + GIME_TICKS_PER_LINE > t) return w; w = s_eg_v[1][i]; }
  return w;
}
static IRAM_ATTR bool w86_pulse(void)
{
  if (s_eg_w0[1]) return false;
  uint8_t w = 0;
  uint16_t tu = 0;
  for (uint8_t i = 0; i < s_eg_n[1]; i++)
  {
    const uint16_t t = s_eg_t[1][i];
    const uint8_t v = s_eg_v[1][i];
    if (v && !w) tu = t;
    else if (!v && w && t - tu <= 64u && tu < 382u && t > 158u) return true;
    w = v;
  }
  return false;
}
static IRAM_ATTR void eg_end_of_line(void)
{
  uint8_t rib = 0, bl = 0;
  if (s_eg_n[0] | s_eg_n[1])
  {
    static const uint16_t DRAM_ATTR k_l86[4] = { 322, 386, 912, 970 };
    const bool n87 = gime_is_1987();
    const uint8_t lg = !s_eg_fb && (s_eg_wide ? gime_abs - s_eg_up > 64u : s_eg_long);
    const uint16_t *k = n87 ? k_eg[s_eg_fb | lg] : (lg ? k_l86 : k_eg[2 + s_eg_fb]);
    const uint32_t ud = !n87 && lg ? 8u : 0u;
    const uint8_t st = eg_mode(k[0], ud) ? 1u : (eg_mode(k[1], ud) ? 2u : 0u);
    const uint8_t en = eg_mode(k[2], ud) ? (eg_mode(k[3], ud) ? 1u : 2u) : 0u;
    vlog_note_at(GIME_VLOG_EDGE, (uint8_t)(st | (en << 2) | ((lg ? eg_mode(540u, 0u) : s_eg_w0[0]) << 4) | (lg << 5)), (uint16_t)(gime_raster.line + s_vlog_wrap), 0);
    gime_edge_frame = gime_raster.frame;
    rib = en == 2;
    bl = st == 1 && !s_eg_fb && !lg && !n87;
  }
  gime_rib_hist = (uint8_t)((gime_rib_hist << 1) | rib);
  gime_b_hist = (uint8_t)((gime_b_hist << 1) | bl);
  s_eg_n[0] = s_eg_n[1];
  memcpy(s_eg_t[0], s_eg_t[1], sizeof(s_eg_t[0]));
  memcpy(s_eg_v[0], s_eg_v[1], sizeof(s_eg_v[0]));
  s_eg_w0[0] = s_eg_w0[1];
  s_eg_w0[1] = (gime.reg[GIME_VRES] >> 2) & 1u;
  s_eg_n[1] = 0;
}
static inline IRAM_ATTR bool pitch_n86(void)
{
  return !gime_is_1987() && ((gime_line_reg[GIME_VRES] >> 2) & 1u) == 0;
}
static inline IRAM_ATTR uint32_t pitch_latch_tick(void)
{
  return gime_visible_tick(!gime_is_1987() && ((gime_line_reg[GIME_VRES] >> 2) & 1u) != 0) - 102u + (pitch_n86() ? 64u : 0u);
}
static inline IRAM_ATTR void lr_apply_pending(void)
{
  if (!s_lr_pend) return;
  if (s_lr_pend & 1) gime_line_reg[GIME_VMODE] = s_lr_val[0];
  if (s_lr_pend & 2) gime_line_reg[GIME_VRES]  = s_lr_val[1];
  if (s_lr_pend & 4) gime_line_reg[GIME_HOFS]  = s_lr_val[2];
  s_lr_pend = 0;
}
void gime_line_reg_sync(void)
{
  memcpy(gime_line_reg, gime.reg, sizeof(gime_line_reg));
  s_lr_pend = 0;
  gime_pitch_vres = gime.reg[GIME_VRES];
  s_pv_pend = 0;
  s_pv_lo_on = 0;
  s_n86_n = 0;
  s_n86_T = 0;
  s_eg_n[0] = s_eg_n[1] = 0;
  s_eg_w0[0] = s_eg_w0[1] = (gime.reg[GIME_VRES] >> 2) & 1u;
  s_eg_fb = s_eg_w0[0];
}

bool gime_vlog_get_frame(gime_vframe_t *dst)
{
  for (int tries = 0; tries < 4; tries++)
  {
    const uint32_t s0 = s_vf_seq;
    if (!s_vf_valid || !s_vf || !dst) return false;
    if (s0 & 1) continue;
    const gime_vframe_t &src = s_vf[s_vf_w ^ 1];
    memcpy(dst, &src, offsetof(gime_vframe_t, e));
    const uint16_t n = (src.n <= GIME_VLOG_MAX) ? src.n : GIME_VLOG_MAX;
    memcpy(dst->e, src.e, n * sizeof(gime_vlog_entry_t));
    dst->n = n;
    __sync_synchronize();
    if (s_vf_seq == s0) return true;
  }
  return false;
}
uint8_t *gime_wr[9];

static uint8_t       *s_ram     = nullptr;
static const uint8_t *s_rom_int = nullptr;
static const uint8_t *s_cart    = nullptr;
static uint32_t       s_cart_mask = GIME_CART_ROM_SIZE - 1;
static const uint8_t *s_cart_b8[2] = { nullptr, nullptr };
static uint8_t       *s_sink = nullptr;
static uint8_t       *s_open_bus = nullptr;
static void gime_alloc_pages(void)
{
  vlog_alloc();
  if (s_sink) return;
#ifdef ESP_PLATFORM
  s_sink     = (uint8_t *)heap_caps_malloc(GIME_BLOCK_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  s_open_bus = (uint8_t *)heap_caps_malloc(GIME_BLOCK_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
  if (!s_sink)     s_sink     = (uint8_t *)malloc(GIME_BLOCK_SIZE);
  if (!s_open_bus) s_open_bus = (uint8_t *)malloc(GIME_BLOCK_SIZE);
  memset(s_open_bus, 0xFF, GIME_BLOCK_SIZE);
}

static uint32_t s_ram_size = GIME_RAM_SIZE;

void gime_set_ram_size(uint32_t size)
{
  s_ram_size = size;
  gime_update_memory();
}
uint32_t gime_ram_size(void) { return s_ram_size; }

void gime_init(uint8_t *ram, const uint8_t *rom_int, const uint8_t *cart)
{
  s_ram     = ram;
  s_rom_int = rom_int;
  s_cart    = cart;
  gime_alloc_pages();
  gime_reset();
}

void gime_reset(void)
{
  memset(gime.reg, 0, sizeof(gime.reg));
#if CC3_DEV_TRACES
  gime_trace_rearm();
#endif
  gime_line_reg_sync();
  for (int i = 0; i < 8; i++)
  {
    gime.mmu[i] = gime.mmu[i + 8] = (uint8_t)(0x38 + i);
    gime.mmu_ext[i] = gime.mmu_ext[i + 8] = 0;
  }
  memset(gime.palette, 0, sizeof(gime.palette));
  gime.ty           = false;
  gime.irq_pending  = 0;
  gime.firq_pending = 0;
  s_ext_lines       = 0;
  memset(&gime_raster, 0, sizeof(gime_raster));
  s_tmr_zero = false;
  s_tmr_pend = true;
  s_vf_valid = false;
  vlog_start_frame();
  gime_update_memory();
}

IRAM_ATTR void gime_signal(uint8_t source)
{
  if (gime.reg[GIME_IRQENR]  & source) gime.irq_pending  |= source;
  if (gime.reg[GIME_FIRQENR] & source) gime.firq_pending |= source;
}

static bool s_cart_clock = false;
void gime_set_cart_clock(bool on)
{
  s_cart_clock = on;
  if (on) gime_signal(GIME_INT_EI0);
}

void gime_set_ext_line(uint8_t source, bool active)
{
  source &= (GIME_INT_EI0 | GIME_INT_EI1 | GIME_INT_EI2);
  const uint8_t old = s_ext_lines;
  if (active) s_ext_lines |= source; else s_ext_lines &= ~source;
  const uint8_t rising = s_ext_lines & ~old;
  if (rising) gime_signal(rising);
}

static inline IRAM_ATTR uint32_t timer_value(void)
{
  return ((uint32_t)(gime.reg[GIME_TMR_MSB] & 0x0F) << 8) | gime.reg[GIME_TMR_LSB];
}
static inline IRAM_ATTR void timer_pend_count(void)
{
  const uint32_t v = timer_value();
  gime_raster.timer_count = v ? v + 2u : 0u;
}
static IRAM_ATTR void timer_write_lsb(void)
{
  if (s_tmr_pend) timer_pend_count();
}
static IRAM_ATTR void timer_write_msb(void)
{
  const uint32_t v = timer_value();
  gime_raster.timer_ticks = 0;
  if (v)
  {
    if (gime_is_1987()) s_tmr_pend = false;
    if (s_tmr_pend) gime_raster.timer_count = v + 2u;
    else            gime_raster.timer_count = v + 1u;
    s_tmr_zero = false;
    return;
  }
  if (gime_raster.timer_count && !s_tmr_zero)
  {
    bool now = false;
    if (gime_is_1987() && !(gime.reg[GIME_INIT1] & 0x20))
    {
      if (!gime_cpu_fast) now = true;
      else if (gime_hs_done && gime_raster.line_ticks - gime_hs_tick() < 9u * 8u) now = true;
    }
    if (!now)
    {
      gime_raster.timer_count = 1u;
      s_tmr_pend = false;
      return;
    }
    gime_raster.n_tmr++;
    gime_raster.blink = !gime_raster.blink;
    gime_int_evt = gime_abs; gime_int_evt_new = true;
    s_tmr_zero = true;
    gime_raster.timer_count = 0;
    s_tmr_pend = true;
    gime_signal(GIME_INT_TMR);
    return;
  }
  gime_raster.timer_count = 0;
  s_tmr_pend = true;
}

void gime_set_1987(bool on)
{
  gime_timer_adjust = on ? 1u : 2u;
}

static inline IRAM_ATTR void timer_count_down(uint32_t n)
{
  if (!n || !gime_raster.timer_count) return;
  if (n < gime_raster.timer_count)
  {
    gime_raster.timer_count -= n;
    s_tmr_pend = false;
    s_tmr_zero = false;
    return;
  }
  n -= gime_raster.timer_count;
  uint32_t k = 1;
  const uint32_t v = timer_value();
  if (v)
  {
    const uint32_t p = v + GIME_TIMER_ADJUST;
    k += n / p;
    const uint32_t r = n % p;
    s_tmr_after = r;
    if (r) { gime_raster.timer_count = p - r; s_tmr_pend = false; s_tmr_zero = false; }
    else   { gime_raster.timer_count = p; s_tmr_pend = !gime_is_1987(); s_tmr_zero = true; }
  }
  else
  {
    gime_raster.timer_count = 0;
    s_tmr_pend = true;
    s_tmr_zero = true;
    s_tmr_after = n;
  }
  gime_raster.n_tmr += k;
  if (k & 1u) gime_raster.blink = !gime_raster.blink;
  gime_signal(GIME_INT_TMR);
}

static uint8_t s_hb_early = 0;
static inline IRAM_ATTR bool hb_narrow87(void) { return gime_is_1987() && !((gime.reg[GIME_VRES] >> 2) & 1u); }
static IRAM_ATTR void end_of_line(void)
{
  if (s_vl_pend) vl_take(gime_abs);
  if (s_vdg_pm)
  {
    const uint8_t m = *s_vdg_pm, f = *s_vdg_pf;
    const uint16_t ln = (uint16_t)(gime_raster.line + s_vlog_wrap);
    if (m != gime_vdg_mode) { gime_vdg_mode = m; vlog_note_at(GIME_VLOG_VDG_MODE, m, ln, 0); }
    if (f != gime_vdg_samf) { gime_vdg_samf = f; vlog_note_at(GIME_VLOG_VDG_SAMF, f, ln, 0); }
  }
  gime_raster.n_hbord++;
  if (s_hb_early) s_hb_early = 0; else gime_signal(GIME_INT_HBORD);
  uint8_t pv_keep = gime_pitch_vres;
  int16_t adj = 0;
  uint8_t n86b = 0;
  const bool w86 = !gime_is_1987() && w86_pulse();
  if (s_n86_n)
  {
    if (n86_eval(adj, n86b)) { gime_pitch_vres = n86b; gime_pitch_adj = adj; }
  }
  else if (s_pv_lo_on && (s_pv_lo & 0x18) < (gime_pitch_vres & 0x18)) gime_pitch_vres = s_pv_lo;
  if (w86) gime_pitch_vres |= 0x04u;
  if (gime_hsync_cb) gime_hsync_cb();
  gime_pitch_adj = 0;
  gime_pitch_vres = pv_keep;
  s_pv_lo_on = 0;
  lr_apply_pending();
  if (s_pv_pend) { gime_pitch_vres = s_pv_val; s_pv_pend = 0; }
  eg_end_of_line();
  if (++gime_raster.line >= gime_frame_lines)
  {
    s_vlog_wrap = gime_frame_lines;
    gime_raster.line = 0;
    gime_raster.frame++;
    s_n86_T = 0;
    s_eg_fb = (gime.reg[GIME_VRES] >> 2) & 1u;
    gime_frame_lines = (gime.reg[GIME_VMODE] & 0x08) ? GIME_LINES_PER_FRAME_50 : GIME_LINES_PER_FRAME;
  }
  if (s_vlog_wrap && gime_raster.line >= (gime_vlog_close_line <= 40 ? gime_vlog_close_line : 40))
    vlog_publish();
  {
    static const uint8_t DRAM_ATTR k_bb[2][4] = { { 28, 23, 28, 12 }, { 52, 47, 52, 36 } };
    const uint16_t fs_fall = k_bb[gime_frame_lines != GIME_LINES_PER_FRAME][(gime.reg[GIME_VRES] >> 5) & 3];
    const uint16_t l = gime_raster.line;
    s_fs_fall = fs_fall;
    s_ph_kind = (uint8_t)((l == GIME_VBORD_LINE ? 1u : 0u) | (l == fs_fall ? 2u : 0u) | (l == fs_fall + 4u ? 4u : 0u));
    gime_ph_done = (s_ph_kind == 0);
  }
}

#define GIME_HBORD_LEVEL_TICKS 400u
static IRAM_ATTR bool vbord_level(void)
{
  const uint8_t lpf = (gime.reg[GIME_VRES] >> 5) & 3;
  if (lpf == 2) return false;
  static const uint16_t DRAM_ATTR k_h[4] = { 192, 200, 192, 225 };
  const uint16_t first = (uint16_t)(gime_frame_lines - k_h[lpf]);
  const uint16_t l = gime_raster.line;
  const uint32_t ph = gime_ph_tick();
  if (l == GIME_VBORD_LINE) return gime_raster.line_ticks >= ph;
  if (l < first) return true;
  if (l == first) return gime_raster.line_ticks < ph;
  return false;
}
static IRAM_ATTR uint8_t border_levels(uint8_t want)
{
  uint8_t r = 0;
  if (want & GIME_INT_HBORD)
  {
    const uint32_t off = hb_narrow87() ? 8u : 0u;
    const uint32_t t = gime_raster.line_ticks;
    if (t < GIME_HBORD_LEVEL_TICKS - off || t >= GIME_TICKS_PER_LINE - off) r |= GIME_INT_HBORD;
  }
  if ((want & GIME_INT_VBORD) && vbord_level()) r |= GIME_INT_VBORD;
  return r;
}

static IRAM_ATTR void phase_event(void)
{
  if (s_ph_kind & 1u)
  {
    if (((gime.reg[GIME_VRES] >> 5) & 3) != 2)
    {
      gime_raster.n_vbord++;
      gime_signal(GIME_INT_VBORD);
    }
  }
  if (s_ph_kind & 2u)
  {
    vl_take(gime_int_evt);
    s_vl_fs   = gime_int_evt;
    {
      static const uint16_t DRAM_ATTR k_body[4] = { 192, 200, 192, 225 };
      const uint32_t body = k_body[(gime.reg[GIME_VRES] >> 5) & 3];
      const int32_t  fa   = (int32_t)gime_frame_lines - (int32_t)body - (int32_t)s_fs_fall;
      s_vl_late = (fa > 0 ? (uint32_t)fa : 26u) * GIME_TICKS_PER_LINE + 16u;
    }
    s_vl_pend = 3u;
    s_vl_ok   = 0;
  }
  if ((s_ph_kind & 2u) && gime_field_sync_cb) gime_field_sync_cb();
  if ((s_ph_kind & 4u) && gime_field_sync_rise_cb) gime_field_sync_rise_cb();
  s_ph_kind = 0;
}

IRAM_ATTR void gime_tick(uint32_t cpu_cycles, bool fast)
{
  gime_cpu_fast = fast;
  const uint32_t t = cpu_cycles << (fast ? 3 : 4);
  gime_abs += t;

  if (gime.reg[GIME_INIT1] & 0x20)
  {
    gime_raster.timer_ticks += t;
    const uint32_t n = gime_raster.timer_ticks >> 2;
    gime_raster.timer_ticks &= 3;
    if (n)
    {
      const uint32_t k0 = gime_raster.n_tmr;
      timer_count_down(n);
      if (gime_raster.n_tmr != k0)
      {
        gime_int_evt = gime_abs - (s_tmr_after * 4u + gime_raster.timer_ticks);
        gime_int_evt_new = true;
      }
    }
  }

  uint32_t rem = t;
  for (;;)
  {
    const uint32_t lt = gime_raster.line_ticks;
    if (!gime_hs_done)
    {
      const uint32_t hs = gime_hs_tick();
      if (lt + rem < hs) { gime_raster.line_ticks = lt + rem; return; }
      if (lt < hs) { rem -= hs - lt; gime_raster.line_ticks = hs; }
      gime_hs_done = true;
      gime_int_evt = gime_abs - rem; gime_int_evt_new = true;
      if (gime_hs_edge_cb) gime_hs_edge_cb(false);
      if (!(gime.reg[GIME_INIT1] & 0x20)) timer_count_down(1);
      continue;
    }
    if (!gime_hr_done)
    {
      const uint32_t hr = gime_hs_tick() + GIME_HS_RISE_TICKS;
      if (lt + rem < hr) { gime_raster.line_ticks = lt + rem; return; }
      if (lt < hr) { rem -= hr - lt; gime_raster.line_ticks = hr; }
      gime_hr_done = true;
      gime_int_evt = gime_abs - rem; gime_int_evt_new = true;
      if (gime_hs_edge_cb) gime_hs_edge_cb(true);
      continue;
    }
    if (!gime_ph_done)
    {
      const uint32_t ph = gime_ph_tick();
      if (lt + rem < ph) { gime_raster.line_ticks = lt + rem; return; }
      if (lt < ph) { rem -= ph - lt; gime_raster.line_ticks = ph; }
      gime_ph_done = true;
      gime_int_evt = gime_abs - rem; gime_int_evt_new = true;
      phase_event();
      continue;
    }
    if (lt + rem < GIME_TICKS_PER_LINE) { gime_raster.line_ticks = lt + rem; return; }
    rem -= GIME_TICKS_PER_LINE - lt;
    gime_raster.line_ticks = 0;
    gime_hs_done = false;
    gime_hr_done = false;
    gime_int_evt = gime_abs - rem; gime_int_evt_new = true;
    end_of_line();
  }
}

// Portage direct de gime_device::update_memory(int bank) (MAME).
static void update_slot(int slot_index)
{
  int      slot   = slot_index;
  uint32_t offset = 0;
  bool     force_ram  = false;
  bool     enable_mmu = (gime.reg[GIME_INIT0] & GIME_INIT0_MMUEN) != 0;

  if (slot_index == 8)
  {
    slot       = 7;
    offset     = 0x1E00;
    force_ram  = (gime.reg[GIME_INIT0] & GIME_INIT0_MC3) != 0;
    enable_mmu = enable_mmu && !force_ram;
  }

  uint32_t block;
  if (enable_mmu)
  {
    int task = (gime.reg[GIME_INIT1] & 0x01) ? 8 : 0;
    block = gime.mmu[slot + task] | ((uint32_t)gime.mmu_ext[slot + task] << 8);
  }
  else
  {
    block = (uint32_t)(slot + 0x38);
  }

  const uint8_t *rd;
  uint8_t       *wr;
  if ((block & 0x3F) >= 0x3C && !gime.ty && !force_ram)
  {
    const uint8_t rom_mode = gime.reg[GIME_INIT0] & GIME_INIT0_MCMASK;
    if (rom_mode == 3 || (rom_mode < 2 && (block & 0x3F) >= 0x3E))
    {
      if (s_cart)
      {
        const uint32_t coff = (((slot & 3) ^ 2) * GIME_BLOCK_SIZE) & s_cart_mask;
        rd = s_cart_b8[0] ? s_cart_b8[(coff >> 13) & 1] : (s_cart + coff);
      }
      else
      {
        rd = s_open_bus;
      }
    }
    else
    {
      rd = s_rom_int + (slot & 3) * GIME_BLOCK_SIZE;
    }
    wr = s_sink;
  }
  else
  {
    uint8_t *mem = s_ram + ((block * GIME_BLOCK_SIZE) & (s_ram_size - 1));
    rd = mem;
    wr = mem;
  }

  gime_rd[slot_index] = (uint8_t *)(rd + offset);
  gime_wr[slot_index] = (wr == s_sink) ? s_sink : (wr + offset);
}

void gime_update_memory(void)
{
  gime_alloc_pages();
  for (int i = 0; i <= 8; i++)
  {
    update_slot(i);
  }
}

void gime_set_cart(const uint8_t *cart, uint32_t mask)
{
  if (s_cart == cart && s_cart_mask == mask && !s_cart_b8[0]) return;
  s_cart = cart;
  s_cart_mask = mask;
  s_cart_b8[0] = s_cart_b8[1] = nullptr;
  gime_update_memory();
}
void gime_set_cart_banks8(const uint8_t *lo, const uint8_t *hi)
{
  if (s_cart_b8[0] == lo && s_cart_b8[1] == hi) return;
  s_cart_b8[0] = lo; s_cart_b8[1] = hi;
  s_cart_mask = 0x3FFF;
  gime_update_memory();
}

void gime_set_ty(bool all_ram)
{
  if (gime.ty != all_ram)
  {
    gime.ty = all_ram;
    gime_update_memory();
  }
}

#if CC3_DEV_TRACES
struct GimeTrEv { uint32_t frame; uint16_t line, ticks, pc; uint8_t reg, val; };
#define GIME_TR_MAX 512
static GimeTrEv *s_tr = nullptr;
static volatile uint16_t s_tr_n = 0;
static uint8_t s_tr_rd = 0;
extern uint16_t Cpu_PC(void);
static void gime_tr_add(uint8_t reg, uint8_t val)
{
  if (!s_tr || s_tr_n >= GIME_TR_MAX) return;
  GimeTrEv &e = s_tr[s_tr_n];
  e.frame = gime_raster.frame; e.line = (uint16_t)gime_raster.line; e.ticks = (uint16_t)gime_raster.line_ticks;
  e.pc = Cpu_PC(); e.reg = reg; e.val = val;
  s_tr_n++;
}
void gime_trace_rearm(void)
{
  if (!s_tr) s_tr = (GimeTrEv *)heap_caps_malloc(GIME_TR_MAX * sizeof(GimeTrEv), MALLOC_CAP_SPIRAM);
  s_tr_rd = 0; s_tr_n = 0;
}
void gime_trace_print(void (*out)(const char *))
{
  char b[96];
  snprintf(b, sizeof b, "[TRACE] %u evenement(s) (max %u) ; GIME %s", (unsigned)s_tr_n, (unsigned)GIME_TR_MAX, gime_is_1987() ? "1987" : "1986");
  out(b);
  for (uint16_t i = 0; s_tr && i < s_tr_n; i++)
  {
    const GimeTrEv &e = s_tr[i];
    snprintf(b, sizeof b, "[TRACE] %3u f=%lu l=%u t=%u pc=%04X %s FF9%X=%02X", (unsigned)i, (unsigned long)(e.frame - s_tr[0].frame),
             (unsigned)e.line, (unsigned)e.ticks, (unsigned)e.pc, (e.reg & 0x80) ? "R" : "W", (unsigned)(e.reg & 0x0F), (unsigned)e.val);
    out(b);
  }
}
#endif

IRAM_ATTR bool gime_write_register(uint16_t address, uint8_t value)
{
  if (address < 0xFF90 || address > 0xFFBF)
  {
    return false;
  }

#if CC3_DEV_TRACES
  if (address <= 0xFF95)
  {
    gime_tr_add((uint8_t)(address & 0x0F), value);
    if (address >= 0xFF94) s_tr_rd = 64;
  }
#endif
  if (address <= 0xFF9F)
  {
    const uint8_t idx    = address & 0x0F;
    if (idx >= GIME_VSC && idx <= GIME_VOFS_LO) vl_take(gime_abs);
    const uint8_t xorval = gime.reg[idx] ^ value;
    const uint8_t oldval = gime.reg[idx];
    gime.reg[idx] = value;
    if (idx >= GIME_VMODE && xorval)
    {
      const int sl = lr_slot(idx);
      if (idx == GIME_VRES)
      {
        if (xorval & 0x04)
        {
          if (value & 0x04) { s_eg_up = gime_abs; s_eg_wide = 1; }
          else { s_eg_long = s_eg_wide && gime_abs - s_eg_up > 64u; s_eg_wide = 0; }
        }
        if ((xorval & 0x04) && s_eg_n[1] < 8)
        {
          s_eg_t[1][s_eg_n[1]] = (uint16_t)gime_raster.line_ticks;
          s_eg_v[1][s_eg_n[1]] = (value >> 2) & 1u;
          s_eg_n[1]++;
        }
        const uint32_t plt = pitch_latch_tick();
        if (pitch_n86() && ((oldval ^ value) & 0x18) && s_n86_n < 4)
        {
          s_n86_t[s_n86_n] = (uint16_t)gime_raster.line_ticks;
          s_n86_o[s_n86_n] = oldval;
          s_n86_v[s_n86_n] = value;
          s_n86_n++;
        }
        if (gime_raster.line_ticks < plt)
        {
          if (pitch_n86() && gime_raster.line_ticks + 216u >= plt)
          {
            const uint8_t lo = (oldval & 0x18) <= (value & 0x18) ? oldval : value;
            if (!s_pv_lo_on || (lo & 0x18) < (s_pv_lo & 0x18)) { s_pv_lo = lo; s_pv_lo_on = 1; }
          }
          gime_pitch_vres = value; s_pv_pend = 0;
        }
        else { s_pv_val = value; s_pv_pend = 1; }
      }
      if (sl >= 0 && gime_raster.line_ticks >= (sl == 2 ? hofs_latch_tick() : (sl == 1 ? vres_mid_tick() : GIME_ACTIVE_START)))
      {
        if (sl < 2) { vlog_note(sl == 0 ? GIME_VLOG_MID_VMODE : GIME_VLOG_MID_VRES, value); gime_mid_wr = 1; }
        s_lr_pend |= (uint8_t)(1u << sl);
        s_lr_val[sl] = value;
        vlog_note_at(idx, value, (uint16_t)(gime_raster.line + 1u + s_vlog_wrap), 0);
      }
      else
      {
        gime_line_reg[idx] = value;
        if (sl >= 0) s_lr_pend &= (uint8_t)~(1u << sl);
        vlog_note(idx, value);
      }
    }
    if (idx == GIME_INIT0 && (xorval & GIME_INIT0_COCO)) vlog_note(GIME_INIT0, value);
    switch (idx)
    {
      case GIME_INIT0:
        if (xorval & (GIME_INIT0_MMUEN | GIME_INIT0_MC3 | GIME_INIT0_MCMASK))
        {
          gime_update_memory();
        }
        break;
      case GIME_INIT1:
        if (xorval & 0x01)
        {
          gime_update_memory();
        }
        if (xorval & 0x20)
        {
          gime_raster.timer_ticks = 0;
        }
        break;
      case GIME_TMR_MSB:
        timer_write_msb();
        break;
      case GIME_TMR_LSB:
        timer_write_lsb();
        break;
      case GIME_IRQENR:
        if (s_tmr_zero && (xorval & value & GIME_INT_TMR)) gime.irq_pending |= GIME_INT_TMR;
        gime.irq_pending |= border_levels(xorval & value & (GIME_INT_HBORD | GIME_INT_VBORD));
        gime.irq_pending |= s_ext_lines & xorval & value & GIME_INT_EI1;
        if (s_cart_clock) gime_signal(GIME_INT_EI0);
        break;
      case GIME_FIRQENR:
        if (s_tmr_zero && (xorval & value & GIME_INT_TMR)) gime.firq_pending |= GIME_INT_TMR;
        gime.firq_pending |= border_levels(xorval & value & (GIME_INT_HBORD | GIME_INT_VBORD));
        gime.firq_pending |= s_ext_lines & xorval & value & GIME_INT_EI1;
        if (s_cart_clock) gime_signal(GIME_INT_EI0);
        break;
      default:
        break;
    }
    return true;
  }

  if (address <= 0xFFAF)
  {
    const uint8_t idx = address & 0x0F;
    const uint8_t ext = (gime.reg[0x0B] >> 4) & 0x03;
    if (gime.mmu[idx] != value || gime.mmu_ext[idx] != ext)
    {
      gime.mmu[idx]     = value;
      gime.mmu_ext[idx] = ext;
      gime_update_memory();
    }
    return true;
  }

  const uint8_t pi = address & 0x0F;
  if (gime.palette[pi] != (value & 0x3F))
  {
    gime.palette[pi] = value & 0x3F;
    vlog_note(0x10 | pi, value & 0x3F);
  }
  return true;
}

IRAM_ATTR bool gime_read_register(uint16_t address, uint8_t *value)
{
  if (address < 0xFF90 || address > 0xFFBF)
  {
    return false;
  }
  if ((address == 0xFF92 || address == 0xFF93) && !s_hb_early && gime_raster.line_ticks >= GIME_TICKS_PER_LINE - 8u && hb_narrow87())
  {
    s_hb_early = 1;
    gime_signal(GIME_INT_HBORD);
  }
  if (address == 0xFF92)
  {
    *value = gime.irq_pending;
    gime.irq_pending = 0;
#if CC3_DEV_TRACES
    if (s_tr_rd && *value) { s_tr_rd--; gime_tr_add(0x82, *value); }
#endif
    if (s_cart_clock) gime_signal(GIME_INT_EI0);
  }
  else if (address == 0xFF93)
  {
    *value = gime.firq_pending;
    gime.firq_pending = 0;
#if CC3_DEV_TRACES
    if (s_tr_rd && *value) { s_tr_rd--; gime_tr_add(0x83, *value); }
#endif
    if (s_cart_clock) gime_signal(GIME_INT_EI0);
  }
  else if (address <= 0xFF9F)
  {
    *value = (address <= 0xFF91 && !gime_is_1987()) ? 0u : gime_open_bus();
  }
  else if (address <= 0xFFAF)
  {
    *value = (uint8_t)((gime.mmu[address & 0x0F] & 0x3F) | (gime_open_bus() & 0xC0));
  }
  else
  {
    *value = (uint8_t)((gime.palette[address & 0x0F] & 0x3F) | (gime_open_bus() & 0xC0));
  }
  return true;
}

uint8_t *gime_ram_ptr(void) { return s_ram; }
size_t gime_state_size(void) { return sizeof(gime) + sizeof(gime_raster) + 2; }
void gime_state_save(uint8_t *p)
{
  memcpy(p, &gime, sizeof(gime)); p += sizeof(gime);
  memcpy(p, &gime_raster, sizeof(gime_raster)); p += sizeof(gime_raster);
  p[0] = s_ext_lines; p[1] = gime_timer_adjust;
}
void gime_state_load(const uint8_t *p)
{
  memcpy(&gime, p, sizeof(gime)); p += sizeof(gime);
  memcpy(&gime_raster, p, sizeof(gime_raster)); p += sizeof(gime_raster);
  s_ext_lines = p[0];
  gime_timer_adjust = (p[1] == 1u) ? 1u : 2u;
  gime_frame_lines = (gime.reg[GIME_VMODE] & 0x08) ? GIME_LINES_PER_FRAME_50 : GIME_LINES_PER_FRAME;
  if (gime_raster.line >= gime_frame_lines) gime_raster.line = 0;
  s_vf_valid = false;
  vlog_start_frame();
  gime_update_memory();
  gime_line_reg_sync();
  gime_hs_done = gime_raster.line_ticks >= gime_hs_tick();
  gime_hr_done = gime_raster.line_ticks >= gime_hs_tick() + GIME_HS_RISE_TICKS;
  gime_ph_done = true; s_ph_kind = 0;
  s_tmr_pend = (gime_raster.timer_count == 0);
}

uint8_t gime_peek(uint16_t address)
{
  if (address < 0xFF00)
  {
    return gime_read_mem(address);
  }
  if (address >= 0xFF90 && address <= 0xFF9F && address != 0xFF92 && address != 0xFF93)
  {
    return gime.reg[address & 0x0F];
  }
  if (address >= 0xFFA0 && address <= 0xFFBF)
  {
    uint8_t v;
    gime_read_register(address, &v);
    return v;
  }
  return s_rom_int[address - 0x8000];
}

void gime_poke(uint16_t address, uint8_t value)
{
  if (address < 0xFF00)
  {
    gime_write_mem(address, value);
  }
}
