// (C) 2026 Luc Dion
// ===========================================================================
// essc.cpp — cartouche Speech/Sound Pak (1.1.68), voir essc.h.
// Câblage de MAME (coco_ssc.cpp, licence BSD-3-Clause, tim lindner) :
//   port A : octet de l'hôte ($FF7E écrit) ; sa lecture efface INT3
//   port B : A0-A7 de la RAM de 2 Ko
//   port C : b0 A8 / BC1, b1 A9, b2 A10, b3 R/W* RAM / BDIR, b4 CS* RAM,
//            b5 ALD* SP0256, b6 CS* AY, b7 BUSY* vers l'hôte (bascule)
//   port D : bus de données
//   LRQ du SP0256 -> INT1 du TMS7040
//   $FF7D écrit : b0 = 1 remet le SP0256 à zéro ; 1 -> 0 remet le TMS7040 et l'AY ; lu : $FF
//   $FF7E lu : $1F | b7 pas occupé | b6 SBY | b5 pas de son (circuit SAC)
// Le circuit SAC (détecteur d'activité de l'AY, filtre analogique dans MAME) est
// estimé ici d'après les registres de l'AY (voix audible) + 250 ms de retombée.
// ===========================================================================
#include "essc.h"
#include "estms7000.h"
#include "essp0256.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#include <esp_attr.h>
extern void Sd_Lock(void);
extern void Sd_Unlock(void);
extern bool SD_MMC_MountOK;
#define SSC_DIR "/sdcard/ESP-SOUND/"
static void *Ssc_Ps(size_t n) { void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); return p ? p : malloc(n); }
#define SSC_HOT IRAM_ATTR
#else
static void Sd_Lock(void) {}
static void Sd_Unlock(void) {}
static bool SD_MMC_MountOK = true;
#define SSC_DIR "ESP-SOUND/"
static void *Ssc_Ps(size_t n) { return malloc(n); }
#define SSC_HOT
#endif

volatile bool g_ssc_present = false;

#define C_BC1 0x01
#define C_RRW 0x08
#define C_BDR 0x08
#define C_RCS 0x10
#define C_ALD 0x20
#define C_ACS 0x40
#define C_BSY 0x80
#define TPC   16u
#define AY_T  64u
#define SP_TI 1431u
#define SP_TF 53648u
#define GAP   1431818u
#define SAC_HOLD 3579545u
#define ER_NOFILE 4
#define ER_EMPTY  5
#define ER_FORMAT 6
#define ER_MEM    7

static Tms7000 s_t;
static Sp0256  s_sp;
static uint8_t *s_rom = nullptr, *s_sprom = nullptr, *s_ram = nullptr;
static uint8_t s_rom_st = 0;
static bool    s_ok = false;
static uint8_t s_rst = 1, s_busy = 0, s_pa = 0, s_pb = 0, s_pc = 0, s_pd = 0;
static uint32_t s_now = 0, s_spt = 0, s_spf = 0;
static int16_t s_splast = 0;
static uint8_t s_ayr[16], s_ayl = 0, s_aya = 0;
static uint32_t s_envt = 0, s_sact = 0; static uint8_t s_sacon = 0;
static uint32_t s_ins = 0, s_cyc = 0, s_idl = 0, s_drop = 0, s_ald = 0, s_hw = 0, s_ayw = 0;
static uint8_t s_alog[64];

struct SpS { uint32_t t; int32_t v; };
struct AyE { uint32_t t; uint8_t r, v, p0, p1; };
#define SPQ 4096u
#define AYQ 1024u
static SpS *s_spq = nullptr; static volatile uint32_t s_sph = 0, s_spt_r = 0;
static AyE *s_ayq = nullptr; static volatile uint32_t s_ayh = 0, s_ayt_r = 0;
static volatile bool s_aud = false;

static void Sp_Push(uint32_t t, int16_t v)
{
  const uint32_t h = s_sph;
  if (((h + 1u) & (SPQ - 1u)) == __atomic_load_n(&s_spt_r, __ATOMIC_ACQUIRE)) { s_drop++; return; }
  s_spq[h].t = t; s_spq[h].v = v;
  __atomic_store_n(&s_sph, (h + 1u) & (SPQ - 1u), __ATOMIC_RELEASE);
}
static void Ay_Push(uint8_t r, uint8_t v)
{
  const uint32_t h = s_ayh;
  if (((h + 1u) & (AYQ - 1u)) == __atomic_load_n(&s_ayt_r, __ATOMIC_ACQUIRE)) { s_drop++; return; }
  s_ayq[h].t = s_now; s_ayq[h].r = r; s_ayq[h].v = v;
  __atomic_store_n(&s_ayh, (h + 1u) & (AYQ - 1u), __ATOMIC_RELEASE);
}

static const uint8_t k_aymask[16] = { 0xff, 0x0f, 0xff, 0x0f, 0xff, 0x0f, 0x1f, 0xff, 0x1f, 0x1f, 0x1f, 0xff, 0xff, 0x0f, 0xff, 0xff };
static void Ay_HostReset(void)
{
  memset(s_ayr, 0, sizeof s_ayr); s_ayl = 0; s_aya = 0;
  Ay_Push(0xff, 0);
}
static void Ay_Addr(uint8_t d) { s_aya = (d >> 4) == 0; if (s_aya) s_ayl = d & 0x0f; }
static void Ay_Data(uint8_t d)
{
  if (!s_aya) return;
  s_ayr[s_ayl] = d; s_ayw++;
  if (s_ayl == 13) s_envt = s_now;
  Ay_Push(s_ayl, d);
}
static uint8_t Ay_Rd(void) { return s_aya ? (uint8_t)(s_ayr[s_ayl] & k_aymask[s_ayl]) : 0xff; }
static bool Ay_Audible(uint32_t now)
{
  const uint32_t ep = (uint32_t)s_ayr[11] | (uint32_t)s_ayr[12] << 8;
  const uint32_t ramp = 2048u * (ep ? ep : 1u);
  const uint8_t sh = s_ayr[13] & 0x0f;
  const bool once = sh < 8 || sh == 9 || sh == 0x0f;
  const bool rep = sh == 8 || sh == 0x0a || sh == 0x0c || sh == 0x0e;
  const bool inr = (uint32_t)(now - s_envt) < ramp;
  const bool env_on = once ? inr : true, env_mod = rep || inr;
  for (int c = 0; c < 3; c++)
  {
    const uint8_t v = s_ayr[8 + c];
    const bool tone = !(s_ayr[7] >> c & 1), noise = !(s_ayr[7] >> (3 + c) & 1);
    const bool amp = (v & 0x10) ? env_on : (v & 0x0f) != 0;
    if (amp && (tone || noise || ((v & 0x10) && env_mod))) return true;
  }
  return false;
}

static inline void Int1_Update(void) { if ((s_sp.lrq != 0) != (s_t.irq[0] != 0)) Tms_SetInput(s_t, 0, s_sp.lrq != 0); }
uint8_t Tms_PortIn(int port)
{
  switch (port)
  {
    case 0: Tms_SetInput(s_t, 1, false); return s_pa;
    case 2: return s_pc;
    case 3:
      if (!(s_pc & C_RCS) && (s_pc & C_RRW)) s_pd = s_ram[((uint32_t)s_pc << 8 | s_pb) & 0x7ffu];
      if (!(s_pc & C_ACS) && !(s_pc & C_BDR) && (s_pc & C_BC1)) s_pd = Ay_Rd();
      return s_pd;
    default: return 0xff;
  }
}
void Tms_PortOut(int port, uint8_t v)
{
  switch (port)
  {
    case 1: s_pb = v; break;
    case 3: s_pd = v; break;
    case 2:
      if (!(v & C_RCS) && !(v & C_RRW)) s_ram[((uint32_t)v << 8 | s_pb) & 0x7ffu] = s_pd;
      if (!(v & C_ACS))
      {
        if ((v & (C_BDR | C_BC1)) == (C_BDR | C_BC1)) Ay_Addr(s_pd);
        if ((v & C_BDR) && !(v & C_BC1)) Ay_Data(s_pd);
      }
      if ((s_pc & C_ALD) && !(v & C_ALD) && s_pd < 64) { Sp_Ald(s_sp, s_pd); s_alog[s_ald & 63u] = s_pd; s_ald++; Int1_Update(); }
      if (!(s_pc & C_BSY) && (v & C_BSY)) s_busy = 0;
      s_pc = v;
      break;
    default: break;
  }
}

static void Sp_Tick(void)
{
  int16_t v = 0;
  if (!(s_sp.sby && s_sp.halted && s_sp.silent)) Sp_Render(s_sp, s_sprom, &v, 1);
  if (v || s_splast) Sp_Push(s_spt, v);
  s_splast = v;
  s_spf += SP_TF; s_spt += SP_TI + (s_spf >> 16); s_spf &= 0xffffu;
  Int1_Update();
}
static void Run(uint32_t now)
{
  if (!s_ok) return;
  const int32_t d = (int32_t)(now - s_now);
  if (d <= 0) return;
  if ((uint32_t)d > GAP) { s_now = now; s_spt = now; s_spf = 0; return; }
  while ((int32_t)(now - s_now) > 0)
  {
    while ((int32_t)(s_now - s_spt) >= 0) Sp_Tick();
    if (s_t.idle && !Tms_Pending(s_t))
    {
      int32_t lim = (int32_t)(now - s_now), l2 = (int32_t)(s_spt - s_now);
      if (l2 < lim) lim = l2;
      int c = (int)(((uint32_t)lim + TPC - 1u) / TPC);
      const int tc = Tms_TimerCycles(s_t);
      if (tc < c) c = tc;
      c = ((c + 5) / 6) * 6; if (c < 6) c = 6;
      Tms_Skip(s_t, c);
      s_now += (uint32_t)c * TPC; s_cyc += (uint32_t)c; s_idl += (uint32_t)c;
      continue;
    }
    const int c = Tms_Step(s_t, s_rom);
    s_now += (uint32_t)c * TPC; s_cyc += (uint32_t)c; s_ins++;
  }
}
#define SLICE 28636u
void Ssc_Poll(uint32_t now) { if (g_ssc_present && (int32_t)(now - s_now) >= (int32_t)SLICE) Run(now); }

void Ssc_Reset(uint32_t now)
{
  if (!s_ok) return;
  Tms_PowerOn(s_t);
  memset(s_ram, 0, 2048);
  Sp_Reset(s_sp);
  s_rst = 1; s_busy = 0; s_pa = s_pb = s_pc = s_pd = 0; s_splast = 0;
  s_sacon = 0;
  Ay_HostReset();
  s_now = now; s_spt = now; s_spf = 0;
  const int c = Tms_Reset(s_t, s_rom);
  s_now += (uint32_t)c * TPC;
  Int1_Update();
}

uint8_t Ssc_Read(uint16_t addr, uint32_t now)
{
  if (addr != 0xFF7E || !s_ok) return 0xff;
  Run(now);
  uint8_t d = 0x1f;
  if (!s_busy) d |= 0x80;
  if (s_sp.sby) d |= 0x40;
  if (Ay_Audible(now)) { s_sact = now; s_sacon = 1; }
  if (!(s_sacon && (uint32_t)(now - s_sact) < SAC_HOLD)) d |= 0x20;
  return d;
}
void Ssc_Write(uint16_t addr, uint8_t v, uint32_t now)
{
  if (!s_ok) return;
  Run(now);
  if (addr == 0xFF7D)
  {
    if (v & 1) { Sp_Reset(s_sp); Int1_Update(); }
    if ((s_rst & 1) && !(v & 1))
    {
      const int c = Tms_Reset(s_t, s_rom);
      s_now += (uint32_t)c * TPC;
      Ay_HostReset();
      s_busy = 0;
    }
    s_rst = v;
  }
  else if (addr == 0xFF7E)
  {
    s_pa = v; s_busy = 1; s_hw++;
    Tms_SetInput(s_t, 1, true);
  }
}

static uint32_t Crc32(const uint8_t *p, size_t n)
{
  uint32_t c = 0xffffffffu;
  while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u))); }
  return ~c;
}
static uint8_t Load(const char *name, uint8_t *b, uint32_t n, uint32_t crc)
{
  if (!SD_MMC_MountOK) return ER_EMPTY;
  char full[96]; snprintf(full, sizeof full, "%s%s", SSC_DIR, name);
  Sd_Lock();
  FILE *f = fopen(full, "rb");
  uint8_t r = ER_NOFILE;
  if (f)
  {
    long sz = -1;
    if (fseek(f, 0, SEEK_END) == 0) { sz = ftell(f); fseek(f, 0, SEEK_SET); }
    r = (sz == (long)n && fread(b, 1, n, f) == n && Crc32(b, n) == crc) ? 1 : ER_FORMAT;
    fclose(f);
  }
  Sd_Unlock();
  return r;
}
uint8_t Ssc_Enable(bool on)
{
  if (!on) { g_ssc_present = false; return 0; }
  if (!s_rom) s_rom = (uint8_t *)Ssc_Ps(4096);
  if (!s_sprom) s_sprom = (uint8_t *)Ssc_Ps(2048);
  if (!s_ram) s_ram = (uint8_t *)Ssc_Ps(2048);
  if (!s_spq) s_spq = (SpS *)Ssc_Ps(SPQ * sizeof(SpS));
  if (!s_ayq) s_ayq = (AyE *)Ssc_Ps(AYQ * sizeof(AyE));
  if (!s_rom || !s_sprom || !s_ram || !s_spq || !s_ayq) { s_rom_st = ER_MEM; g_ssc_present = false; return s_rom_st; }
  if (!s_ok)
  {
    uint8_t r = Load("pic-7040-510.bin", s_rom, 4096, 0xa8e2eb98u);
    if (r == 1) r = Load("sp0256-al2.bin", s_sprom, 2048, 0xb504ac15u);
    s_rom_st = r;
    s_ok = r == 1;
  }
  s_aud = s_ok;
  g_ssc_present = true;
  return s_ok ? 0 : s_rom_st;
}
uint8_t Ssc_RomState(void) { return s_rom_st; }
int Ssc_AldLog(uint8_t *o, int max)
{
  const uint32_t n = s_ald < 64u ? s_ald : 64u;
  int k = 0;
  for (uint32_t i = s_ald - n; i != s_ald && k < max; i++) o[k++] = s_alog[i & 63u];
  return k;
}

struct AyR
{
  uint8_t  reg[16];
  uint16_t tcnt[3]; uint8_t tout[3];
  uint8_t  ncnt, npre; uint32_t rng;
  uint32_t ecnt; int8_t estep; uint8_t eattack, ehold, ealt, eholding;
};
static AyR s_ay;
static uint32_t s_ayclk = 0; static int32_t s_aylast = 0;
static SpS s_cur = { 0, 0 };
static const uint16_t k_aylvl[16] = { 0, 87, 123, 182, 262, 382, 545, 851, 1013, 1627, 2296, 2906, 3852, 4940, 6169, 8192 };
static void AyR_Reset(void) { memset(&s_ay, 0, sizeof s_ay); s_ay.rng = 1; }
static void AyR_Write(uint8_t r, uint8_t v)
{
  if (r == 0xff) { AyR_Reset(); return; }
  AyR &a = s_ay;
  a.reg[r & 15] = v;
  if ((r & 15) == 13)
  {
    a.eattack = (v & 0x04) ? 0x1f : 0x00;
    if ((v & 0x08) == 0) { a.ehold = 1; a.ealt = a.eattack; }
    else { a.ehold = v & 0x01; a.ealt = v & 0x02; }
    a.estep = 0x1f; a.eholding = 0; a.ecnt = 0;
  }
}
static SSC_HOT int32_t AyR_Tick(void)
{
  AyR &a = s_ay;
  for (int c = 0; c < 3; c++)
  {
    uint16_t per = (uint16_t)(a.reg[c * 2] | ((a.reg[c * 2 + 1] & 0x0f) << 8)); if (!per) per = 1;
    if (++a.tcnt[c] >= per) { a.tcnt[c] = 0; a.tout[c] ^= 1; }
  }
  if (++a.ncnt >= (a.reg[6] & 0x1f)) { a.ncnt = 0; a.npre ^= 1; if (!a.npre) a.rng = (a.rng >> 1) | (((a.rng & 1) ^ ((a.rng >> 3) & 1)) << 16); }
  if (!a.eholding)
  {
    const uint32_t ep = (uint32_t)a.reg[11] | (uint32_t)a.reg[12] << 8;
    if (++a.ecnt >= ep)
    {
      a.ecnt = 0; a.estep--;
      if (a.estep < 0)
      {
        if (a.ehold) { if (a.ealt) a.eattack ^= 0x1f; a.eholding = 1; a.estep = 0; }
        else { if (a.ealt && (a.estep & 0x20)) a.eattack ^= 0x1f; a.estep &= 0x1f; }
      }
    }
  }
  const uint8_t ev = (uint8_t)(((a.estep ^ a.eattack) & 0x1f) >> 1);
  const uint8_t en = a.reg[7], no = a.rng & 1;
  int32_t s = 0;
  for (int c = 0; c < 3; c++)
  {
    if (!((a.tout[c] | ((en >> c) & 1)) & (no | ((en >> (3 + c)) & 1)))) continue;
    const uint8_t vr = a.reg[8 + c];
    s += k_aylvl[(vr & 0x10) ? ev : (vr & 0x0f)];
  }
  return s;
}
SSC_HOT bool Ssc_Render(int32_t *L, int32_t *R, size_t n, uint32_t t0, uint32_t t1, bool add, bool paused)
{
  if (!g_ssc_present || !s_aud || paused || !n) return false;
  uint32_t at = s_ayt_r; const uint32_t ah = __atomic_load_n(&s_ayh, __ATOMIC_ACQUIRE);
  uint32_t st = s_spt_r; const uint32_t sh = __atomic_load_n(&s_sph, __ATOMIC_ACQUIRE);
  const uint32_t span = t1 - t0;
  if (at == ah && st == sh && !s_cur.v && !(s_ay.reg[8] | s_ay.reg[9] | s_ay.reg[10]))
  {
    s_ayclk = t1; s_aylast = 0;
    if (!add) { memset(L, 0, n * sizeof(int32_t)); memset(R, 0, n * sizeof(int32_t)); }
    return true;
  }
  for (size_t i = 0; i < n; i++)
  {
    const uint32_t T = t0 + (uint32_t)(((uint64_t)span * (i + 1u)) / n);
    while (at != ah && (int32_t)(s_ayq[at].t - T) <= 0) { AyR_Write(s_ayq[at].r, s_ayq[at].v); at = (at + 1u) & (AYQ - 1u); }
    if ((uint32_t)(T - s_ayclk) > AY_T * 4096u) s_ayclk = T - AY_T * 8u;
    if (!(s_ay.reg[8] | s_ay.reg[9] | s_ay.reg[10])) { s_ayclk = T; s_aylast = 0; }
    int32_t sum = 0, k = 0;
    while ((int32_t)(T - s_ayclk) >= (int32_t)AY_T) { s_ayclk += AY_T; sum += AyR_Tick(); k++; }
    if (k) s_aylast = sum / k;
    while (st != sh && (int32_t)(s_spq[st].t - T) <= 0) { s_cur = s_spq[st]; st = (st + 1u) & (SPQ - 1u); }
    int32_t v = s_cur.v;
    if (st != sh)
    {
      const SpS &nx = s_spq[st];
      const uint32_t gap = nx.t - s_cur.t, el = T - s_cur.t;
      if (gap <= SP_TI + 2u && el < gap) v += (int32_t)(((int64_t)(nx.v - s_cur.v) * el) / gap);
    }
    const int32_t o = ((v * 7) >> 2) + s_aylast;
    if (add) { L[i] += o; R[i] += o; } else { L[i] = o; R[i] = o; }
  }
  __atomic_store_n(&s_ayt_r, at, __ATOMIC_RELEASE);
  __atomic_store_n(&s_spt_r, st, __ATOMIC_RELEASE);
  return true;
}

void Ssc_Report(char *b, size_t n)
{
  static const char *const k_st[8] = { "?", "ok", "?", "?", "absente", "pas de SD", "mauvais fichier", "memoire" };
  snprintf(b, n, "SSC Speech/Sound: ROM %s, PC %04X%s, %s, SBY %d, %lu instr %lu cycles (%lu %% IDLE), %lu ALD, %lu AY, %lu octets hote, perdus %lu",
           k_st[s_rom_st & 7], (unsigned)s_t.pc, s_t.idle ? " IDLE" : "", s_busy ? "occupee" : "libre", (int)s_sp.sby,
           (unsigned long)s_ins, (unsigned long)s_cyc, (unsigned long)(s_cyc ? (uint64_t)s_idl * 100u / s_cyc : 0u),
           (unsigned long)s_ald, (unsigned long)s_ayw, (unsigned long)s_hw, (unsigned long)s_drop);
  s_ins = s_cyc = s_idl = 0;
}
