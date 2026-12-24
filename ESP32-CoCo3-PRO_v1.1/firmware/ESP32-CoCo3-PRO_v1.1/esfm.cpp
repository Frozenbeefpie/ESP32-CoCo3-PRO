// (C) 2026 Luc Dion
// ===========================================================================
// esfm.cpp — voir esfm.h. Moteur FM compatible avec les registres
// de l'OPL2, écrit pour l'ESP32-CoCo3-Pro (aucun code repris : construit
// d'après le comportement documenté de la puce ; ymfm sert de référence
// d'écoute sur le banc PC).
// cadence interne réglable (48 ou 24 kHz), tables et tampons du bloc en
// RAM interne (~1,9 Ko), boucle d'opérateur sans branchement de forme d'onde
// dans le cas courant, atténuation fixe + enveloppe regroupées tous les 4 pas.
// ===========================================================================
#include "esfm.h"
#include <math.h>
#include <string.h>

#if defined(ESP_PLATFORM)
#pragma GCC optimize ("O2")
#include "esp_attr.h"
#define ESFM_HOT IRAM_ATTR
#define ESFM_DRAM DRAM_ATTR
#else
#define ESFM_HOT
#define ESFM_DRAM
#endif

namespace {
uint16_t s_logsin[256];
uint16_t s_exp[256];
bool     s_tables = false;
ESFM_DRAM const uint8_t k_mult2[16] = { 1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30 };
ESFM_DRAM const uint8_t k_ksl[16] = { 0, 24, 32, 37, 40, 43, 45, 47, 48, 50, 51, 52, 53, 54, 55, 56 };
const int     MUTE_L = 256 * 12;

int32_t s_attk[2][64], s_ramp[2][64];
void Tables(void)
{
  if (s_tables) return;
  for (int r = 0; r < 2; r++)
  {
    const double rate = r ? 24000.0 : 48000.0;
    for (int q = 0; q < 64; q++)
    {
      if (q >= 60) s_attk[r][q] = 65536;
      else if (q < 4) s_attk[r][q] = 0;
      else
      {
        const double n = 2826.0 * rate / 1000.0 / pow(2.0, (q - 4) / 4.0);
        s_attk[r][q] = (int32_t)((1.0 - pow(1024.0, -1.0 / (n < 1 ? 1 : n))) * 65536.0);
      }
      if (q < 4) s_ramp[r][q] = 0;
      else
      {
        const double n = 39280.0 * rate / 1000.0 / pow(2.0, (q - 4) / 4.0);
        s_ramp[r][q] = (int32_t)(512.0 * 65536.0 / (n < 1 ? 1 : n));
      }
    }
  }
  for (int i = 0; i < 256; i++)
  {
    const double s = sin((i + 0.5) * 3.14159265358979 / 512.0);
    s_logsin[i] = (uint16_t)lround(-log2(s) * 256.0);
    s_exp[i] = (uint16_t)lround(2048.0 * pow(2.0, -i / 256.0));
  }
  s_tables = true;
}

inline int Rq(const EsfmCh &ch, const EsfmOp &op, int r)
{
  if (r == 0) return 0;
  int ksr = (ch.block * 2 + ((ch.fnum >> 9) & 1));
  if (!(op.r20 & 0x10)) ksr >>= 2;
  int q = r * 4 + ksr;
  return q > 63 ? 63 : q;
}

ESFM_HOT void Derive(EsfmCh &ch, EsfmOp &op, int rate)
{
  uint64_t inc = ((uint64_t)ch.fnum << ch.block) * k_mult2[op.r20 & 15] * 49716u * 2048u / (uint32_t)rate;
  if (inc > 2147483647u) inc = 2147483647u;
  op.inc = (uint32_t)inc;
  int ksl = k_ksl[ch.fnum >> 6] - 8 * (7 - ch.block); if (ksl < 0) ksl = 0;
  static ESFM_DRAM const uint8_t ksl_shift_mul[4] = { 0, 2, 1, 4 };
  const int kslu = ksl * ksl_shift_mul[op.r40 >> 6];
  op.tl_ksl = (((op.r40 & 63) * 4) + kslu) * 8;
  const int ar = Rq(ch, op, op.r60 >> 4), dr = Rq(ch, op, op.r60 & 15), rr = Rq(ch, op, op.r80 & 15);
  const int ri = rate == 24000 ? 1 : 0;
  op.att_k = s_attk[ri][ar]; op.dec_inc = s_ramp[ri][dr]; op.rel_inc = s_ramp[ri][rr];
  const int sl = op.r80 >> 4;
  op.sus_lvl = (sl == 15 ? 496 : sl * 16) << 16;
}

inline int OpOut(int wf, uint32_t p10, int base)
{
  const uint32_t idx = (p10 ^ (0u - ((p10 >> 8) & 1u))) & 255u;
  const uint32_t neg = p10 & 512u;
  if (wf)
  {
    if (wf == 1 && neg) return 0;
    if (wf == 3 && (p10 & 256u)) return 0;
    const int L = s_logsin[idx] + base;
    if (L >= MUTE_L) return 0;
    return s_exp[L & 255] >> (L >> 8);
  }
  const int L = s_logsin[idx] + base;
  if (L >= MUTE_L) return 0;
  const int a = s_exp[L & 255] >> (L >> 8);
  return neg ? -a : a;
}

inline void EnvStep(EsfmOp &op)
{
  switch (op.state)
  {
    case 1:
      if (op.att_k >= 65536) op.env = 0;
      else op.env -= (int32_t)(((int64_t)op.env * op.att_k) >> 16) + 1;
      if (op.env <= 0) { op.env = 0; op.state = 2; }
      break;
    case 2:
      op.env += op.dec_inc;
      if (op.env >= op.sus_lvl) { op.env = op.sus_lvl; op.state = 3; }
      break;
    case 3:
      if (!(op.r20 & 0x20)) { op.env += op.rel_inc; if (op.env >= (511 << 16)) { op.env = 511 << 16; op.state = 0; } }
      break;
    case 4:
      op.env += op.rel_inc;
      if (op.env >= (511 << 16)) { op.env = 511 << 16; op.state = 0; }
      break;
    default: break;
  }
}

inline void EnvStep4(EsfmOp &op)
{
  switch (op.state)
  {
    case 1: EnvStep(op); EnvStep(op); EnvStep(op); EnvStep(op); return;
    case 2: op.env += op.dec_inc * 4; if (op.env >= op.sus_lvl) { op.env = op.sus_lvl; op.state = 3; } return;
    case 3: if (!(op.r20 & 0x20)) { op.env += op.rel_inc * 4; if (op.env >= (511 << 16)) { op.env = 511 << 16; op.state = 0; } } return;
    case 4: op.env += op.rel_inc * 4; if (op.env >= (511 << 16)) { op.env = 511 << 16; op.state = 0; } return;
    default: return;
  }
}

struct EsRun { uint32_t mp, kp; int mo, mprev; };
inline int Sine(uint32_t p10, int base)
{
  const uint32_t idx = (p10 ^ (0u - ((p10 >> 8) & 1u))) & 255u;
  const int L = s_logsin[idx] + base;
  if (L >= MUTE_L) return 0;
  const int a = s_exp[L & 255] >> (L >> 8);
  return (p10 & 512u) ? -a : a;
}
template <bool ADD>
ESFM_HOT __attribute__((noinline)) void RunSine(EsRun &r, int32_t *acc, int cnt, uint32_t minc, uint32_t kinc, int mbase, int kbase, int fbsh, int fbmask)
{
  uint32_t mp = r.mp, kp = r.kp;
  int mo = r.mo, mprev = r.mprev;
  for (int i = 0; i < cnt; i++)
  {
    mp += minc;
    const int nmo = Sine(((mp >> 22) + (uint32_t)(((mo + mprev) >> fbsh) & fbmask)) & 1023u, mbase);
    mprev = mo; mo = nmo;
    kp += kinc;
    const int ko = Sine(((kp >> 22) + (ADD ? 0u : (uint32_t)(nmo << 1))) & 1023u, kbase);
    acc[i] += ADD ? (nmo + ko) : ko;
  }
  r.mp = mp; r.kp = kp; r.mo = mo; r.mprev = mprev;
}

#define ESFM_BLK 128
int32_t s_acc[ESFM_BLK];
int16_t s_am[ESFM_BLK];
int8_t  s_vib[ESFM_BLK];
}

void Esfm_Init(Esfm &c, int rate)
{
  Tables();
  memset(&c, 0, sizeof c);
  c.rate = (rate == 24000) ? 24000 : 48000;
  for (auto &ch : c.ch) for (auto &op : ch.op) { op.env = 511 << 16; Derive(ch, op, c.rate); }
}

void Esfm_SetRate(Esfm &c, int rate)
{
  c.rate = (rate == 24000) ? 24000 : 48000;
  for (auto &ch : c.ch) for (auto &op : ch.op) Derive(ch, op, c.rate);
}

ESFM_HOT void Esfm_Write(Esfm &c, uint8_t reg, uint8_t val)
{
  static ESFM_DRAM const int8_t k_slot_ch[32] = { 0, 1, 2, 0, 1, 2, -1, -1, 3, 4, 5, 3, 4, 5, -1, -1, 6, 7, 8, 6, 7, 8, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
  if (reg == 0x01) { c.reg01 = val; return; }
  if (reg == 0xBD) { c.regBD = val; return; }
  const uint8_t grp = reg & 0xE0, slot = reg & 0x1F;
  if (grp == 0x20 || grp == 0x40 || grp == 0x60 || grp == 0x80 || grp == 0xE0)
  {
    const int ch = k_slot_ch[slot]; if (ch < 0) return;
    const int o = (slot % 8) >= 3 ? 1 : 0;
    EsfmOp &op = c.ch[ch].op[o];
    switch (grp) { case 0x20: op.r20 = val; break; case 0x40: op.r40 = val; break; case 0x60: op.r60 = val; break; case 0x80: op.r80 = val; break; default: op.rE0 = val; break; }
    Derive(c.ch[ch], op, c.rate);
    return;
  }
  if (reg >= 0xA0 && reg <= 0xA8) { EsfmCh &ch = c.ch[reg - 0xA0]; ch.fnum = (uint16_t)((ch.fnum & 0x300) | val); Derive(ch, ch.op[0], c.rate); Derive(ch, ch.op[1], c.rate); return; }
  if (reg >= 0xB0 && reg <= 0xB8)
  {
    EsfmCh &ch = c.ch[reg - 0xB0];
    ch.fnum = (uint16_t)((ch.fnum & 0xFF) | ((val & 3) << 8)); ch.block = (val >> 2) & 7;
    const uint8_t key = (val >> 5) & 1;
    for (auto &op : ch.op)
    {
      Derive(ch, op, c.rate);
      if (key && !ch.key) { op.state = 1; op.phase = 0; }
      else if (!key && ch.key && op.state) op.state = 4;
    }
    ch.key = key;
    return;
  }
  if (reg >= 0xC0 && reg <= 0xC8) { c.ch[reg - 0xC0].rC0 = val; return; }
}

ESFM_HOT int Esfm_Render(Esfm &c, int16_t *out, size_t n)
{
  const bool r24 = c.rate == 24000;
  const uint32_t am_inc = r24 ? (uint32_t)(3.7 / 24000.0 * 4294967296.0) : (uint32_t)(3.7 / 48000.0 * 4294967296.0);
  const uint32_t vib_inc = r24 ? (uint32_t)(6.1 / 24000.0 * 4294967296.0) : (uint32_t)(6.1 / 48000.0 * 4294967296.0);
  const int am_depth = (c.regBD & 0x80) ? 26 : 5;
  const int vib_sh = (c.regBD & 0x40) ? 7 : 8;
  const bool wsel = (c.reg01 & 0x20) != 0;
  int active = 0;
  for (auto &ch : c.ch) if (ch.op[0].state || ch.op[1].state) active++;
  while (n)
  {
    const size_t blk = n > ESFM_BLK ? ESFM_BLK : n;
    bool any_am = false, any_vib = false;
    for (auto &ch : c.ch) if (ch.op[0].state || ch.op[1].state)
    {
      any_am |= ((ch.op[0].r20 | ch.op[1].r20) & 0x80) != 0;
      any_vib |= ((ch.op[0].r20 | ch.op[1].r20) & 0x40) != 0;
    }
    if (any_am || any_vib)
      for (size_t i = 0; i < blk; i++)
      {
        c.lfo_am += am_inc; c.lfo_vib += vib_inc;
        const int tri_am = (int)((c.lfo_am >> 23) ^ ((c.lfo_am & 0x80000000u) ? 0x1FF : 0)) & 0x1FF;
        s_am[i] = (int16_t)(((tri_am * am_depth) >> 9) << 3);
        const int vib = (int)((c.lfo_vib >> 24) & 0xFF);
        s_vib[i] = (int8_t)((vib < 128 ? vib : 255 - vib) - 64);
      }
    else { c.lfo_am += am_inc * (uint32_t)blk; c.lfo_vib += vib_inc * (uint32_t)blk; }
    memset(s_acc, 0, blk * sizeof(int32_t));
    for (auto &ch : c.ch)
    {
      EsfmOp &m = ch.op[0], &k = ch.op[1];
      if (!m.state && !k.state) continue;
      const bool add = ch.rC0 & 1;
      if (!add && !k.state)
      {
        for (size_t i = 0; i < blk; i += 4) EnvStep4(m);
        continue;
      }
      const int fb = (ch.rC0 >> 1) & 7, fbsh = 8 - fb;
      const bool m_am = m.r20 & 0x80, k_am = k.r20 & 0x80, m_vib = m.r20 & 0x40, k_vib = k.r20 & 0x40;
      const int mwf = wsel ? (m.rE0 & 3) : 0, kwf = wsel ? (k.rE0 & 3) : 0;
      const bool simple = !m_am && !k_am && !m_vib && !k_vib;
      uint32_t mp = m.phase, kp = k.phase;
      const uint32_t minc = m.inc, kinc = k.inc;
      int mo = m.out, mprev = m.prev;
      for (size_t i0 = 0; i0 < blk; i0 += 4)
      {
        EnvStep4(m); EnvStep4(k);
        const int mbase = m.tl_ksl + ((m.env >> 16) << 3), kbase = k.tl_ksl + ((k.env >> 16) << 3);
        const size_t i1 = (i0 + 4 < blk) ? i0 + 4 : blk;
        if (kbase >= MUTE_L && (!add || mbase >= MUTE_L))
        {
          const uint32_t cnt = (uint32_t)(i1 - i0);
          mp += minc * cnt; kp += kinc * cnt; mprev = 0; mo = 0;
          continue;
        }
        if (simple && !mwf && !kwf)
        {
          EsRun r = { mp, kp, mo, mprev };
          if (add) RunSine<true>(r, s_acc + i0, (int)(i1 - i0), minc, kinc, mbase, kbase, fb ? fbsh : 0, fb ? -1 : 0);
          else     RunSine<false>(r, s_acc + i0, (int)(i1 - i0), minc, kinc, mbase, kbase, fb ? fbsh : 0, fb ? -1 : 0);
          mp = r.mp; kp = r.kp; mo = r.mo; mprev = r.mprev;
        }
        else if (simple)
        {
          for (size_t i = i0; i < i1; i++)
          {
            mp += minc;
            const int fbm = fb ? ((mo + mprev) >> fbsh) : 0;
            const int nmo = OpOut(mwf, ((mp >> 22) + (uint32_t)fbm) & 1023u, mbase);
            mprev = mo; mo = nmo;
            kp += kinc;
            const int ko = OpOut(kwf, ((kp >> 22) + (uint32_t)(add ? 0 : (nmo << 1))) & 1023u, kbase);
            s_acc[i] += add ? (nmo + ko) : ko;
          }
        }
        else
        {
          for (size_t i = i0; i < i1; i++)
          {
            uint32_t mi = minc; if (m_vib) mi += (uint32_t)(((int32_t)(mi >> vib_sh) * s_vib[i]) >> 6);
            mp += mi;
            const int fbm = fb ? ((mo + mprev) >> fbsh) : 0;
            const int nmo = OpOut(mwf, ((mp >> 22) + (uint32_t)fbm) & 1023u, mbase + (m_am ? s_am[i] : 0));
            mprev = mo; mo = nmo;
            uint32_t ki = kinc; if (k_vib) ki += (uint32_t)(((int32_t)(ki >> vib_sh) * s_vib[i]) >> 6);
            kp += ki;
            const int ko = OpOut(kwf, ((kp >> 22) + (uint32_t)(add ? 0 : (nmo << 1))) & 1023u, kbase + (k_am ? s_am[i] : 0));
            s_acc[i] += add ? (nmo + ko) : ko;
          }
        }
      }
      m.phase = mp; k.phase = kp; m.out = (int16_t)mo; m.prev = (int16_t)mprev;
    }
    for (size_t i = 0; i < blk; i++)
    {
      int32_t v = s_acc[i] * 2;
      if (v > 32767) v = 32767; else if (v < -32768) v = -32768;
      *out++ = (int16_t)v;
    }
    n -= blk;
  }
  return active;
}
