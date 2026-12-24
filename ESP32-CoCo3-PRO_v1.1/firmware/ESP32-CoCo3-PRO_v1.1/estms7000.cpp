// Modifications (C) 2026 Luc Dion
// ===========================================================================
// estms7000.cpp — microcontrôleur TI TMS7040 (1.1.68), voir estms7000.h.
// Portage du code de MAME (tms7000.cpp, tms7000op.cpp ; licence BSD-3-Clause,
// copyright-holders : hap, Tim Lindner). Les noms des fonctions d'opérations
// et l'ordre des lectures sont ceux de MAME.
// Différence : MAME ne regarde la minuterie (INT2) qu'au début de chaque
// tranche d'exécution ; ici, les interruptions sont regardées avant chaque
// instruction (comme la vraie puce).
// ===========================================================================
#include "estms7000.h"
#include <string.h>

#define TMS_MAGIC 0x54373034u                                   // 'T704'
enum { SR_C = 0x80, SR_N = 0x40, SR_Z = 0x20, SR_I = 0x10 };
#define WB_NO -1

#define GET_C(t)     ((t).sr >> 7 & 1)
#define SET_C(t, x)  (t).sr = (uint8_t)(((t).sr & 0x7f) | ((uint32_t)(x) >> 1 & 0x80))
#define SET_NZ(t, x) (t).sr = (uint8_t)(((t).sr & 0x9f) | ((uint32_t)(x) >> 1 & 0x40) | (((x) & 0xff) ? 0 : 0x20))
#define SET_CNZ(t, x) (t).sr = (uint8_t)(((t).sr & 0x1f) | ((uint32_t)(x) >> 1 & 0xc0) | (((x) & 0xff) ? 0 : 0x20))

// ---------------------------------------------------------------------------
// minuterie 1 (70x0 : une seule) ; un pas = horloge / 16 / (prédiviseur + 1) = 8 x (p + 1) cycles
// ---------------------------------------------------------------------------
static inline int32_t T_Period(const Tms7000 &t) { return 8 * ((t.tctrl & 0x1f) + 1); }
static void Timer_Run(Tms7000 &t)
{
  if ((t.tctrl & 0xe0) == 0x80) { t.trun = 1; t.trem = T_Period(t); }   // source interne
}
static void Timer_Reload(Tms7000 &t)
{
  t.trun = 0;
  if (t.tctrl & 0x80) { t.tdec = t.tdata; Timer_Run(t); }
}
static inline void Timer_Adv(Tms7000 &t, int c)
{
  if (!t.trun) return;
  t.trem -= c;
  while (t.trem <= 0)                                           // l'avance de la dernière instruction est gardée
  {
    if (--t.tdec < 0) { t.tdec = t.tdata; t.io0 |= 0x08; }      // passage sous zéro : rechargement + INT2
    t.trem += T_Period(t);
  }
}
int Tms_TimerCycles(const Tms7000 &t) { return t.trun ? (int)t.trem : (1 << 30); }
void Tms_Skip(Tms7000 &t, int c) { Timer_Adv(t, c); }

// ---------------------------------------------------------------------------
// interruptions
// ---------------------------------------------------------------------------
static void Flag_Ext(Tms7000 &t, int line)
{
  if (t.irq[line]) t.io0 |= (uint8_t)(0x02 << (4 * line));
  else t.io0 &= (uint8_t)~(0x02 << (4 * line));
}
void Tms_SetInput(Tms7000 &t, int line, bool state)
{
  if ((t.irq[line] != 0) == state) return;
  t.irq[line] = state;
  Flag_Ext(t, line);
  if (state && line == 1) t.tcap = (uint16_t)t.tdec;           // INT3 : capture de la minuterie 1
}

// ---------------------------------------------------------------------------
// mémoire
// ---------------------------------------------------------------------------
static uint8_t Pf_R(Tms7000 &t, uint8_t a)
{
  switch (a)
  {
    case 0x00: return t.io0;
    case 0x02: return (uint8_t)t.tdec;
    case 0x03: return (uint8_t)t.tcap;
    case 0x04: case 0x08: case 0x0a:
    {
      const int p = a / 2 - 2;
      return (uint8_t)((Tms_PortIn(p) & ~t.ddr[p]) | (t.latch[p] & t.ddr[p]));
    }
    case 0x06: return t.latch[1];                               // port B : en sortie seulement (ddr = $FF)
    case 0x05: case 0x09: case 0x0b: return t.ddr[a / 2 - 2];
    default: return 0;
  }
}
static void Pf_W(Tms7000 &t, uint8_t a, uint8_t d)
{
  switch (a)
  {
    case 0x00:
      t.io0 = (uint8_t)((t.io0 & (~d & 0x2a)) | (d & 0xd5));
      if (d & 0x02) Flag_Ext(t, 0);
      if (d & 0x20) Flag_Ext(t, 1);
      break;
    case 0x02: t.tdata = d; break;
    case 0x03: t.tctrl = (uint8_t)(d & ~0x20); Timer_Reload(t); break;   // d5 : CMOS seulement
    case 0x06: case 0x08: case 0x0a:
    {
      const int p = a / 2 - 2;
      Tms_PortOut(p, (uint8_t)(d & t.ddr[p]));
      t.latch[p] = d;
      break;
    }
    case 0x09: case 0x0b: t.ddr[a / 2 - 2] = d; break;
    default: break;                                             // $104/$105 (port A) : sans effet
  }
}
static inline uint8_t R8(Tms7000 &t, uint8_t a) { return a < 0x80 ? t.rf[a] : 0; }
static inline void W8(Tms7000 &t, uint8_t a, uint8_t d) { if (a < 0x80) t.rf[a] = d; }
static inline uint16_t R16(Tms7000 &t, uint8_t a) { return (uint16_t)(R8(t, (uint8_t)(a - 1)) << 8 | R8(t, a)); }
static inline void W16(Tms7000 &t, uint8_t a, uint16_t d) { W8(t, (uint8_t)(a - 1), (uint8_t)(d >> 8)); W8(t, a, (uint8_t)d); }
static inline uint8_t RP(Tms7000 &t, uint8_t a) { return a <= 0x0b ? Pf_R(t, a) : 0; }
static inline void WP(Tms7000 &t, uint8_t a, uint8_t d) { if (a <= 0x0b) Pf_W(t, a, d); }
static uint8_t M8(Tms7000 &t, const uint8_t *rom, uint16_t a)
{
  if (a >= 0xf000) return rom[a & 0x0fff];
  if (a < 0x100) return R8(t, (uint8_t)a);
  if (a < 0x200) return RP(t, (uint8_t)a);
  return 0;
}
static void MW8(Tms7000 &t, uint16_t a, uint8_t d)
{
  if (a < 0x100) W8(t, (uint8_t)a, d);
  else if (a < 0x200) WP(t, (uint8_t)a, d);
}
static inline uint16_t M16(Tms7000 &t, const uint8_t *rom, uint16_t a) { return (uint16_t)(M8(t, rom, a) << 8 | M8(t, rom, (uint16_t)(a + 1))); }
static inline uint8_t Imm8(Tms7000 &t, const uint8_t *rom)
{
  const uint16_t a = t.pc++;
  return a >= 0xf000 ? rom[a & 0x0fff] : M8(t, rom, a);
}
static inline uint16_t Imm16(Tms7000 &t, const uint8_t *rom) { const uint16_t h = Imm8(t, rom); return (uint16_t)(h << 8 | Imm8(t, rom)); }
static inline uint8_t Pull8(Tms7000 &t) { return R8(t, t.sp--); }
static inline void Push8(Tms7000 &t, uint8_t d) { W8(t, ++t.sp, d); }
static inline uint16_t Pull16(Tms7000 &t) { uint16_t r = R8(t, t.sp--); return (uint16_t)(r | R8(t, t.sp--) << 8); }
static inline void Push16(Tms7000 &t, uint16_t d) { W8(t, ++t.sp, (uint8_t)(d >> 8)); W8(t, ++t.sp, (uint8_t)d); }

// ---------------------------------------------------------------------------
// opérations (rendent la valeur à écrire, ou WB_NO) ; c = cycles en plus
// ---------------------------------------------------------------------------
static inline void ShortBranch(Tms7000 &t, const uint8_t *rom, bool check, int &c)
{
  c += 2;
  const int8_t d = (int8_t)Imm8(t, rom);
  if (check) { t.pc = (uint16_t)(t.pc + d); c += 2; }
}
static const uint8_t k_bcd_out[6] = { 0x00, 0x06, 0x00, 0x66, 0x60, 0x66 };
// 2 opérandes : quartet bas de l'opcode 2 mov 3 and 4 or 5 xor 6 btjo 7 btjz 8 add 9 adc a sub b sbb c mpy d cmp e dac f dsb
static int Op2(Tms7000 &t, const uint8_t *rom, int k, uint8_t p1, uint8_t p2, int &c)
{
  switch (k)
  {
    case 0x2: { const uint8_t r = p2; SET_CNZ(t, r); return r; }
    case 0x3: { const uint8_t r = p1 & p2; SET_CNZ(t, r); return r; }
    case 0x4: { const uint8_t r = p1 | p2; SET_CNZ(t, r); return r; }
    case 0x5: { const uint8_t r = p1 ^ p2; SET_CNZ(t, r); return r; }
    case 0x6: { const uint8_t r = p1 & p2; SET_CNZ(t, r); ShortBranch(t, rom, r != 0, c); return WB_NO; }
    case 0x7: { const uint8_t r = (uint8_t)(~p1 & p2); SET_CNZ(t, r); ShortBranch(t, rom, r != 0, c); return WB_NO; }
    case 0x8: { const uint16_t r = (uint16_t)(p1 + p2); SET_CNZ(t, r); return r & 0xff; }
    case 0x9: { const uint16_t r = (uint16_t)(p1 + p2 + GET_C(t)); SET_CNZ(t, r); return r & 0xff; }
    case 0xa: { const uint16_t r = (uint16_t)(p1 - p2); SET_NZ(t, r); SET_C(t, ~(uint32_t)r); return r & 0xff; }
    case 0xb: { const uint16_t r = (uint16_t)(p1 - p2 - (!GET_C(t))); SET_NZ(t, r); SET_C(t, ~(uint32_t)r); return r & 0xff; }
    case 0xc:
    {
      c += 39;
      const uint16_t r = (uint16_t)(p1 * p2);
      SET_CNZ(t, r >> 8);
      t.rf[0] = (uint8_t)(r >> 8); t.rf[1] = (uint8_t)r;       // toujours dans A-B
      return WB_NO;
    }
    case 0xd: { const uint16_t r = (uint16_t)(p1 - p2); SET_NZ(t, r); SET_C(t, ~(uint32_t)r); return WB_NO; }
    case 0xe:
    {
      c += 2;
      const int cy = GET_C(t);
      const uint8_t h1 = p1 >> 4 & 0xf, l1 = p1 & 0xf, h2 = p2 >> 4 & 0xf, l2 = p2 & 0xf;
      uint8_t d = ((l1 + l2 + cy) < 10) ? 0 : 1;
      if ((h1 + h2) == 9) d |= 2; else if ((h1 + h2) > 9) d |= 4;
      const uint8_t r = (uint8_t)(p1 + p2 + cy + k_bcd_out[d]);
      SET_CNZ(t, r);
      if (d > 2) t.sr |= SR_C;
      return r;
    }
    default:
    {
      c += 2;
      const int cy = !GET_C(t);
      const uint8_t h1 = p1 >> 4 & 0xf, l1 = p1 & 0xf, h2 = p2 >> 4 & 0xf, l2 = p2 & 0xf;
      uint8_t d = ((l1 - cy) >= l2) ? 0 : 1;
      if (h1 == h2) d |= 2; else if (h1 < h2) d |= 4;
      const uint8_t r = (uint8_t)(p1 - p2 - cy - k_bcd_out[d]);
      SET_CNZ(t, r);
      if (d <= 2) t.sr |= SR_C;
      return r;
    }
  }
}
// 1 opérande : 2 dec 3 inc 4 inv 5 clr 6 xchb 7 swap a djnz c rr d rrc e rl f rlc
static int Op1(Tms7000 &t, const uint8_t *rom, int k, uint8_t p1, int &c)
{
  switch (k)
  {
    case 0x2: { const uint16_t r = (uint16_t)(p1 - 1); SET_NZ(t, r); SET_C(t, ~(uint32_t)r); return r & 0xff; }
    case 0x3: { const uint16_t r = (uint16_t)(p1 + 1); SET_CNZ(t, r); return r & 0xff; }
    case 0x4: { const uint8_t r = (uint8_t)~p1; SET_CNZ(t, r); return r; }
    case 0x5: { SET_CNZ(t, 0); return 0; }
    case 0x6: { c += 1; const uint8_t r = t.rf[1]; SET_CNZ(t, r); t.rf[1] = p1; return r; }
    case 0x7: { c += 3; const uint16_t r = (uint16_t)(p1 >> 4 | p1 << 4); SET_CNZ(t, r); return r & 0xff; }
    case 0xa: { const uint16_t r = (uint16_t)(p1 - 1); ShortBranch(t, rom, r != 0, c); return r & 0xff; }
    case 0xc: { const uint16_t r = (uint16_t)(p1 >> 1 | p1 << 8 | (p1 << 7 & 0x80)); SET_CNZ(t, r); return r & 0xff; }
    case 0xd: { const uint16_t r = (uint16_t)(p1 >> 1 | p1 << 8 | GET_C(t) << 7); SET_CNZ(t, r); return r & 0xff; }
    case 0xe: { const uint16_t r = (uint16_t)(p1 << 1 | p1 >> 7); SET_CNZ(t, r); return r & 0xff; }
    default:  { const uint16_t r = (uint16_t)(p1 << 1 | GET_C(t)); SET_CNZ(t, r); return r & 0xff; }
  }
}
static void DecD(Tms7000 &t, uint8_t r)
{
  const uint32_t v = (uint32_t)R16(t, r) - 1u;
  W16(t, r, (uint16_t)v);
  SET_NZ(t, v >> 8);
  SET_C(t, ~(v >> 8));
}
static int TakeIrq(Tms7000 &t, const uint8_t *rom)
{
  for (int line = 0; line < 3; line++)
  {
    const int sh = line * 2;
    if ((t.io0 >> sh & 3) != 3) continue;
    t.io0 &= (uint8_t)~(0x02 << sh);                            // acquittement
    if (line == 0 || line == 2) Flag_Ext(t, line / 2);          // ligne externe encore active : drapeau remis
    int c = 19;
    if (t.idle) { c = 17; t.pc++; t.idle = 0; }
    Push8(t, t.sr);
    Push16(t, t.pc);
    t.sr = 0;
    t.pc = M16(t, rom, (uint16_t)(0xfffc - line * 2));
    return c;
  }
  return 0;
}
static int Trap(Tms7000 &t, const uint8_t *rom, uint8_t a)
{
  Push16(t, t.pc);
  t.pc = M16(t, rom, (uint16_t)(0xff00 | a));
  return 14;
}

// ---------------------------------------------------------------------------
// une instruction
// ---------------------------------------------------------------------------
static int Exec(Tms7000 &t, const uint8_t *rom, uint8_t op)
{
  int c = 0;
  const int hi = op >> 4, k = op & 0x0f;
  // groupes à 2 opérandes $1x-$7x (quartet bas 2-F)
  if (hi >= 1 && hi <= 7 && k >= 2)
  {
    uint8_t p1, p2, dst;
    switch (hi)
    {
      case 1: c = 8; p2 = R8(t, Imm8(t, rom)); dst = 0; p1 = t.rf[0]; break;                     // r2a
      case 2: c = 7; p2 = Imm8(t, rom); dst = 0; p1 = t.rf[0]; break;                            // i2a
      case 3: c = 8; p2 = R8(t, Imm8(t, rom)); dst = 1; p1 = t.rf[1]; break;                     // r2b
      case 4: c = 10; p2 = R8(t, Imm8(t, rom)); dst = Imm8(t, rom); p1 = R8(t, dst); break;      // r2r
      case 5: c = 7; p2 = Imm8(t, rom); dst = 1; p1 = t.rf[1]; break;                            // i2b
      case 6: c = 5; p2 = t.rf[1]; dst = 0; p1 = t.rf[0]; break;                                 // b2a
      default: c = 9; p2 = Imm8(t, rom); dst = Imm8(t, rom); p1 = R8(t, dst); break;             // i2r
    }
    const int r = Op2(t, rom, k, p1, p2, c);
    if (r > WB_NO) W8(t, dst, (uint8_t)r);
    return c;
  }
  // vers le fichier périphérique $8x/$9x/$Ax (quartet bas 2-7)
  if (hi >= 8 && hi <= 0xa && k >= 2 && k <= 7)
  {
    uint8_t p2, a;
    if (hi == 8) { c = 10; a = Imm8(t, rom); p2 = t.rf[0]; }                                     // a2p
    else if (hi == 9) { c = 9; a = Imm8(t, rom); p2 = t.rf[1]; }                                 // b2p
    else { c = 11; p2 = Imm8(t, rom); a = Imm8(t, rom); }                                        // i2p
    const uint8_t p1 = RP(t, a);
    const int r = Op2(t, rom, k, p1, p2, c);
    if (r > WB_NO) WP(t, a, (uint8_t)r);
    return c;
  }
  // 1 opérande $Bx (A) $Cx (B) $Dx (Rn) : quartet bas 2-7, A, C-F
  if (hi >= 0xb && hi <= 0xd && ((k >= 2 && k <= 7) || k == 0xa || k >= 0xc))
  {
    uint8_t a;
    if (hi == 0xb) { c = 5; a = 0; } else if (hi == 0xc) { c = 5; a = 1; } else { c = 7; a = Imm8(t, rom); }
    const int r = Op1(t, rom, k, R8(t, a), c);
    if (r > WB_NO) W8(t, a, (uint8_t)r);
    return c;
  }
  switch (op)
  {
    case 0x00: return 5;                                                                 // nop
    case 0x01: t.pc--; t.idle = 1; return 6;                                             // idle
    case 0x05: t.sr |= (SR_N | SR_Z | SR_C | SR_I); return 5;                            // eint
    case 0x06: t.sr &= (uint8_t)~(SR_N | SR_Z | SR_C | SR_I); return 5;                  // dint
    case 0x07: t.sr = (uint8_t)((t.sr & ~SR_N) | SR_C | SR_Z); return 5;                 // setc
    case 0x08: t.sr = Pull8(t) & 0xf0; return 6;                                         // pop st
    case 0x09: t.rf[1] = t.sp; return 6;                                                 // stsp
    case 0x0a: t.pc = Pull16(t); return 7;                                               // rets
    case 0x0b: t.pc = Pull16(t); t.sr = Pull8(t) & 0xf0; return 9;                       // reti
    case 0x0d: t.sp = t.rf[1]; return 5;                                                 // ldsp
    case 0x0e: Push8(t, t.sr); return 6;                                                 // push st
    // mov (variantes)
    case 0x80: { const uint8_t v = RP(t, Imm8(t, rom)); SET_CNZ(t, v); t.rf[0] = v; return 9; }   // movp p,a
    case 0x91: { const uint8_t v = RP(t, Imm8(t, rom)); SET_CNZ(t, v); t.rf[1] = v; return 8; }   // movp p,b
    case 0xb0: { const uint8_t v = t.rf[0]; SET_CNZ(t, v); t.rf[0] = v; return 6; }      // tsta / clrc
    case 0xb1: { const uint8_t v = t.rf[1]; SET_CNZ(t, v); t.rf[0] = v; return 5; }      // b2a (non documenté)
    case 0xc0: { const uint8_t v = t.rf[0]; SET_CNZ(t, v); t.rf[1] = v; return 6; }      // mov a,b
    case 0xc1: { const uint8_t v = t.rf[1]; SET_CNZ(t, v); t.rf[1] = v; return 6; }      // tstb
    case 0xd0: { const uint8_t r = Imm8(t, rom); const uint8_t v = t.rf[0]; SET_CNZ(t, v); W8(t, r, v); return 8; }   // mov a,rn
    case 0xd1: { const uint8_t r = Imm8(t, rom); const uint8_t v = t.rf[1]; SET_CNZ(t, v); W8(t, r, v); return 7; }   // mov b,rn
    // push / pop / decd
    case 0xb8: { const uint8_t v = t.rf[0]; Push8(t, v); SET_CNZ(t, v); return 6; }
    case 0xc8: { const uint8_t v = t.rf[1]; Push8(t, v); SET_CNZ(t, v); return 6; }
    case 0xd8: { const uint8_t v = R8(t, Imm8(t, rom)); Push8(t, v); SET_CNZ(t, v); return 8; }
    case 0xb9: { const uint8_t v = Pull8(t); t.rf[0] = v; SET_CNZ(t, v); return 6; }
    case 0xc9: { const uint8_t v = Pull8(t); t.rf[1] = v; SET_CNZ(t, v); return 6; }
    case 0xd9: { const uint8_t v = Pull8(t); W8(t, Imm8(t, rom), v); SET_CNZ(t, v); return 8; }
    case 0xbb: DecD(t, 0); return 9;
    case 0xcb: DecD(t, 1); return 9;
    case 0xdb: DecD(t, Imm8(t, rom)); return 11;
    // movd
    case 0x88: { const uint16_t v = Imm16(t, rom); W16(t, Imm8(t, rom), v); SET_CNZ(t, v >> 8); return 15; }
    case 0xa8: { const uint16_t v = (uint16_t)(Imm16(t, rom) + t.rf[1]); W16(t, Imm8(t, rom), v); SET_CNZ(t, v >> 8); return 17; }
    case 0x98: { const uint16_t v = R16(t, Imm8(t, rom)); W16(t, Imm8(t, rom), v); SET_CNZ(t, v >> 8); return 14; }
    // lda / sta / cmpa
    case 0x8a: { const uint8_t v = M8(t, rom, Imm16(t, rom)); t.rf[0] = v; SET_CNZ(t, v); return 11; }
    case 0xaa: { const uint8_t v = M8(t, rom, (uint16_t)(Imm16(t, rom) + t.rf[1])); t.rf[0] = v; SET_CNZ(t, v); return 13; }
    case 0x9a: { const uint8_t v = M8(t, rom, R16(t, Imm8(t, rom))); t.rf[0] = v; SET_CNZ(t, v); return 10; }
    case 0x8b: { const uint8_t v = t.rf[0]; MW8(t, Imm16(t, rom), v); SET_CNZ(t, v); return 11; }
    case 0xab: { const uint8_t v = t.rf[0]; MW8(t, (uint16_t)(Imm16(t, rom) + t.rf[1]), v); SET_CNZ(t, v); return 13; }
    case 0x9b: { const uint8_t v = t.rf[0]; MW8(t, R16(t, Imm8(t, rom)), v); SET_CNZ(t, v); return 10; }
    case 0x8d: { const uint16_t v = (uint16_t)(t.rf[0] - M8(t, rom, Imm16(t, rom))); SET_NZ(t, v); SET_C(t, ~(uint32_t)v); return 12; }
    case 0xad: { const uint16_t v = (uint16_t)(t.rf[0] - M8(t, rom, (uint16_t)(Imm16(t, rom) + t.rf[1]))); SET_NZ(t, v); SET_C(t, ~(uint32_t)v); return 14; }
    case 0x9d: { const uint16_t v = (uint16_t)(t.rf[0] - M8(t, rom, R16(t, Imm8(t, rom)))); SET_NZ(t, v); SET_C(t, ~(uint32_t)v); return 11; }
    // br / call
    case 0x8c: t.pc = Imm16(t, rom); return 10;
    case 0xac: t.pc = (uint16_t)(Imm16(t, rom) + t.rf[1]); return 12;
    case 0x9c: t.pc = R16(t, Imm8(t, rom)); return 9;
    case 0x8e: { const uint16_t a = Imm16(t, rom); Push16(t, t.pc); t.pc = a; return 14; }
    case 0xae: { const uint16_t a = (uint16_t)(Imm16(t, rom) + t.rf[1]); Push16(t, t.pc); t.pc = a; return 16; }
    case 0x9e: { const uint16_t a = R16(t, Imm8(t, rom)); Push16(t, t.pc); t.pc = a; return 13; }
    // sauts courts
    case 0xe0: c = 3; ShortBranch(t, rom, true, c); return c;
    case 0xe1: c = 3; ShortBranch(t, rom, (t.sr & SR_N) != 0, c); return c;
    case 0xe2: c = 3; ShortBranch(t, rom, (t.sr & SR_Z) != 0, c); return c;
    case 0xe3: c = 3; ShortBranch(t, rom, (t.sr & SR_C) != 0, c); return c;
    case 0xe4: c = 3; ShortBranch(t, rom, !(t.sr & (SR_Z | SR_N)), c); return c;
    case 0xe5: c = 3; ShortBranch(t, rom, !(t.sr & SR_N), c); return c;
    case 0xe6: c = 3; ShortBranch(t, rom, !(t.sr & SR_Z), c); return c;
    case 0xe7: c = 3; ShortBranch(t, rom, !(t.sr & SR_C), c); return c;
    default:
      if (op >= 0xe8) return Trap(t, rom, (uint8_t)(op << 1));
      return 5;                                                                          // illégal (durée devinée par MAME)
  }
}

void Tms_PowerOn(Tms7000 &t)
{
  memset(&t, 0, sizeof t);
  t.magic = TMS_MAGIC;
  t.ddr[1] = 0xff;
}
int Tms_Reset(Tms7000 &t, const uint8_t *rom)
{
  if (t.idle) { t.pc++; t.idle = 0; }
  Pf_W(t, 0x06, 0xff);                                          // port B
  Pf_W(t, 0x09, 0x00); Pf_W(t, 0x0b, 0x00);                     // ddr C, D
  Pf_W(t, 0x08, 0xff); Pf_W(t, 0x0a, 0xff);                     // ports C, D (NMOS)
  t.sr = 0;
  Pf_W(t, 0x00, 0x00);                                          // IOCNT0
  t.sp = 0xff;
  t.op = 0xff;
  return Trap(t, rom, 0xfe) + 3;                                // vecteur $FFFE, 17 cycles
}
int Tms_Step(Tms7000 &t, const uint8_t *rom)
{
  int c;
  if (Tms_Pending(t)) c = TakeIrq(t, rom);
  else
  {
    t.op = Imm8(t, rom);
    c = Exec(t, rom, t.op);
  }
  Timer_Adv(t, c);
  return c;
}