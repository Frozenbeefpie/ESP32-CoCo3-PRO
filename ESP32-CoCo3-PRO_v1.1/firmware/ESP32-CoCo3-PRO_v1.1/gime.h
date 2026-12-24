// (C) 2026 Luc Dion
// ESP32-CoCo3-Pro — émulateur Tandy Color Computer 3 sur ESP32-S3.
// GIME (TCC1014) : MMU 2 tâches x 8 pages, registres $FF90-$FFBF, interruptions, timer.

#ifndef __GIME_H
#define __GIME_H

#include <stdint.h>

#define GIME_RAM_SIZE        (512u * 1024u)
#define GIME_RAM_MAX         (4u * 1024u * 1024u)
#define GIME_RAM_GUARD       (80u * 1024u)
#define GIME_RAM_ALLOC       (GIME_RAM_SIZE + GIME_RAM_GUARD)
#define GIME_RAM_ALLOC_FOR(sz) ((uint32_t)(sz) + GIME_RAM_GUARD)
#define GIME_CART_ROM_SIZE   (32u * 1024u)
#define GIME_BLOCK_SIZE      0x2000u

enum GimeReg : uint8_t
{
  GIME_INIT0   = 0x0,
  GIME_INIT1   = 0x1,
  GIME_IRQENR  = 0x2,
  GIME_FIRQENR = 0x3,
  GIME_TMR_MSB = 0x4,
  GIME_TMR_LSB = 0x5,
  GIME_VMODE   = 0x8,
  GIME_VRES    = 0x9,
  GIME_BRDR    = 0xA,
  GIME_VSC     = 0xC,
  GIME_VOFS_HI = 0xD,
  GIME_VOFS_LO = 0xE,
  GIME_HOFS    = 0xF,
};

#define GIME_INIT0_COCO   0x80
#define GIME_INIT0_MMUEN  0x40
#define GIME_INIT0_IEN    0x20
#define GIME_INIT0_FEN    0x10
#define GIME_INIT0_MC3    0x08
#define GIME_INIT0_MC2    0x04
#define GIME_INIT0_MCMASK 0x03

struct gime_t
{
  uint8_t reg[16];
  uint8_t mmu[16];
  uint8_t mmu_ext[16];
  uint8_t palette[16];
  bool    ty;
  uint8_t irq_pending;
  uint8_t firq_pending;
};

extern gime_t gime;

extern uint8_t *gime_rd[9];
extern uint8_t *gime_wr[9];

void gime_init(uint8_t *ram, const uint8_t *rom_int, const uint8_t *cart);
void     gime_set_ram_size(uint32_t size);
uint32_t gime_ram_size(void);
void gime_reset(void);
#include "devtrace.h"
#if CC3_DEV_TRACES
void gime_trace_rearm(void);
void gime_trace_print(void (*out)(const char *));
#endif
void gime_update_memory(void);

bool gime_write_register(uint16_t address, uint8_t value);
bool gime_read_register(uint16_t address, uint8_t *value);
void gime_set_ty(bool all_ram);

static inline uint8_t gime_read_mem(uint16_t a)
{
  if (a < 0xFE00) return gime_rd[a >> 13][a & 0x1FFF];
  return gime_rd[8][a & 0x00FF];
}
static inline uint8_t *gime_wr_ptr(uint16_t a)
{
  return (a < 0xFE00) ? &gime_wr[a >> 13][a & 0x1FFF] : &gime_wr[8][a & 0x00FF];
}
static inline void gime_write_mem(uint16_t a, uint8_t v)
{
  if (a < 0xFE00) gime_wr[a >> 13][a & 0x1FFF] = v;
  else            gime_wr[8][a & 0x00FF] = v;
}

uint8_t gime_peek(uint16_t address);
#include <stddef.h>
uint8_t *gime_ram_ptr(void);
size_t   gime_state_size(void);
void     gime_state_save(uint8_t *p);
void     gime_state_load(const uint8_t *p);
void    gime_poke(uint16_t address, uint8_t value);

#define GIME_TICKS_PER_LINE    912u
#define GIME_LINES_PER_FRAME   263u
#define GIME_VBORD_LINE        0u
#define GIME_LINES_PER_FRAME_50 314u
extern uint16_t gime_frame_lines;
extern uint8_t gime_timer_adjust;
extern uint8_t gime_line_reg[16];
extern uint8_t gime_pitch_vres;
extern int16_t gime_pitch_adj;
extern uint32_t gime_edge_frame;
extern uint8_t gime_rib_hist;
extern uint8_t gime_b_hist;
void gime_line_reg_sync(void);
void gime_set_1987(bool on);
static inline bool gime_is_1987(void) { return gime_timer_adjust == 1u; }
static inline uint32_t gime_visible_tick(bool wide)
{
  return gime_is_1987() ? (wide ? 342u : 398u) : (wide ? 408u : 400u);
}
uint8_t gime_vlatch_reg(uint8_t idx);
#define GIME_TIMER_ADJUST      ((uint32_t)gime_timer_adjust)

#define GIME_INT_TMR    0x20
#define GIME_OPEN_BUS   0x1B
#define GIME_INT_HBORD  0x10
#define GIME_INT_VBORD  0x08
#define GIME_INT_EI2    0x04
#define GIME_INT_EI1    0x02
#define GIME_INT_EI0    0x01

struct gime_raster_t
{
  uint32_t line_ticks;
  uint16_t line;
  uint32_t frame;
  uint32_t timer_count;
  uint32_t timer_ticks;
  uint32_t n_hbord, n_vbord, n_tmr;
  bool     blink;
};
extern gime_raster_t gime_raster;

void gime_tick(uint32_t cpu_cycles, bool fast);
static inline __attribute__((always_inline)) uint32_t gime_hs_tick(void)
{
  if (gime_is_1987()) return ((gime.reg[GIME_VRES] >> 2) & 1u) ? 153u : 145u;
  return ((gime.reg[GIME_VRES] >> 2) & 1u) ? 223u : 145u;
}
static inline __attribute__((always_inline)) uint32_t gime_ph_tick(void)
{
  return gime_is_1987() ? 296u : 376u;
}
extern bool gime_hs_done;
extern uint32_t gime_abs;
extern uint32_t gime_int_evt;
extern bool     gime_int_evt_new;
extern bool gime_ph_done;
#define GIME_HS_RISE_TICKS 80u
extern bool gime_hr_done;
static inline __attribute__((always_inline)) uint32_t gime_next_evt(void)
{
  if (!gime_hs_done) return gime_hs_tick();
  if (!gime_hr_done) return gime_hs_tick() + GIME_HS_RISE_TICKS;
  return !gime_ph_done ? gime_ph_tick() : GIME_TICKS_PER_LINE;
}

static inline uint32_t gime_wait_step(bool fast)
{
  const uint32_t sh = fast ? 3u : 4u, lt = gime_raster.line_ticks;
  const uint32_t ev = gime_next_evt();
  uint32_t t = (ev > lt) ? ev - lt : 1u;
  if ((gime.reg[GIME_INIT1] & 0x20) && gime_raster.timer_count)
  {
    const uint32_t need = (gime_raster.timer_count << 2) - gime_raster.timer_ticks;
    if (need < t) t = need;
  }
  const uint32_t c = (t + (1u << sh) - 1u) >> sh;
  return c < 1u ? 1u : (c > 8u ? 8u : c);
}
static inline __attribute__((always_inline)) void gime_tick_inline(uint32_t cpu_cycles, bool fast)
{
  if (!(gime.reg[GIME_INIT1] & 0x20))
  {
    const uint32_t dt = cpu_cycles << (fast ? 3 : 4);
    const uint32_t lt = gime_raster.line_ticks + dt;
    const uint32_t lim = gime_next_evt();
    if (lt < lim) { gime_raster.line_ticks = lt; gime_abs += dt; return; }
  }
  gime_tick(cpu_cycles, fast);
}

void gime_signal(uint8_t source);

void gime_set_ext_line(uint8_t source, bool active);

void gime_set_cart_clock(bool on);

void gime_set_cart(const uint8_t *cart, uint32_t mask = GIME_CART_ROM_SIZE - 1);
void gime_set_cart_banks8(const uint8_t *lo, const uint8_t *hi);

static inline bool gime_irq_active(void)
{
  return (gime.reg[GIME_INIT0] & GIME_INIT0_IEN) && gime.irq_pending;
}
static inline bool gime_firq_active(void)
{
  return (gime.reg[GIME_INIT0] & GIME_INIT0_FEN) && gime.firq_pending;
}

#define GIME_VLOG_MAX 4096u

struct gime_vlog_entry_t
{
  uint16_t line;
  uint16_t tick;
  uint8_t  idx;
  uint8_t  val;
};

struct gime_vframe_t
{
  uint8_t  reg[16];
  uint8_t  palette[16];
  uint16_t n;
  bool     overflow;
  uint32_t frame;
  uint8_t  vl[3];
  uint8_t  vl_ok;
  uint8_t  vdg_mode;
  uint8_t  vdg_samf;
  gime_vlog_entry_t e[GIME_VLOG_MAX];
};

#define GIME_VLOG_VDG_MODE 0x20u
#define GIME_VLOG_VDG_SAMF 0x21u
#define GIME_VLOG_MID_VMODE 0x22u
#define GIME_VLOG_MID_VRES  0x23u
#define GIME_VLOG_EDGE      0x24u
extern uint8_t gime_mid_wr;
extern uint8_t gime_vdg_mode;
extern uint8_t gime_vdg_samf;
void gime_vdg_source(const uint8_t *mode, const uint8_t *samf);
void gime_vdg_mode_write(void);

bool gime_vlog_get_frame(gime_vframe_t *dst);
extern volatile uint32_t gime_vlog_published_frame;
extern volatile uint8_t gime_vlog_close_line;

extern void (*gime_field_sync_cb)(void);
extern void (*gime_field_sync_rise_cb)(void);
extern void (*gime_hsync_cb)(void);
extern void (*gime_hs_edge_cb)(bool rising);
extern uint8_t (*gime_open_bus_cb)(void);
static inline uint8_t gime_open_bus(void) { return gime_open_bus_cb ? gime_open_bus_cb() : GIME_OPEN_BUS; }

#endif
