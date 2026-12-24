// (C) 2026 Luc Dion
// ESP32-CoCo3 1.1.64 — lecteur de modules ProTracker (.MOD), voir esmod.h.
// Tics : 2,5 / tempo s (CIA, 125 = 50 Hz) ; vitesse = tics par ligne. Fréquence d'une voix = 3 546 895 / période
// (horloge PAL de l'Amiga). Mélange à la cadence de sortie avec interpolation linéaire.
// Effets : 0 arpège, 1/2 portamento, 3 portamento vers la note, 4 vibrato, 5 = 3 + A, 6 = 4 + A, 7 trémolo,
// 8 panoramique, 9 décalage, A glissement de volume, B saut, C volume, D fin du motif, F vitesse / tempo ;
// E1/E2 fins, E4/E7 formes, E5 finetune, E6 boucle, E8 événement, E9 redéclenchement, EA/EB volume fin,
// EC coupure, ED retard, EE pause du motif. Non faits : E0 (filtre), E3 (glissando), EF.
// 1.1.93 (EsModCtl) : volume par voie avec fondu, tempo en % (durée des tics), transposition (pas de lecture x
// 2^(cents/1200)), saut synchronisé fait à la fin d'une ligne (fin de motif, ou ligne multiple de la grille).

#include "esmod.h"
#include <string.h>
#include <math.h>

#if defined(ESP_PLATFORM)
#pragma GCC optimize ("O2")
#include "esp_attr.h"
#define MOD_HOT IRAM_ATTR
#define MOD_DRAM DRAM_ATTR
#else
#define MOD_HOT
#define MOD_DRAM
#endif

namespace {
MOD_DRAM const int16_t k_per[60] = {
  1712, 1616, 1524, 1440, 1356, 1280, 1208, 1140, 1076, 1016,  960,  906,
   856,  808,  762,  720,  678,  640,  604,  570,  538,  508,  480,  453,
   428,  404,  381,  360,  339,  320,  302,  285,  269,  254,  240,  226,
   214,  202,  190,  180,  170,  160,  151,  143,  135,  127,  120,  113,
   107,  101,   95,   90,   85,   80,   75,   71,   67,   63,   60,   56 };
uint8_t s_sin[32];
bool    s_tab = false;
const int PMIN = 113, PMAX = 856;

void Tables(void)
{
  if (s_tab) return;
  for (int i = 0; i < 32; i++) s_sin[i] = (uint8_t)lround(255.0 * sin(3.14159265358979 * i / 32.0));
  s_tab = true;
}
inline uint32_t Be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
int Channels(const uint8_t *s)
{
  if (!memcmp(s, "M.K.", 4) || !memcmp(s, "M!K!", 4) || !memcmp(s, "FLT4", 4) || !memcmp(s, "4CHN", 4)) return 4;
  if (!memcmp(s, "FLT8", 4) || !memcmp(s, "CD81", 4) || !memcmp(s, "OKTA", 4)) return 8;
  if (s[0] >= '1' && s[0] <= '8' && !memcmp(s + 1, "CHN", 3)) return s[0] - '0';
  return 0;
}
int NoteOf(int per)
{
  int best = 0, bd = 1 << 30;
  for (int n = 0; n < 60; n++) { const int d = per > k_per[n] ? per - k_per[n] : k_per[n] - per; if (d < bd) { bd = d; best = n; } }
  return best;
}
int Per(int note, int fine)
{
  if (note < 0) note = 0;
  if (note > 59) note = 59;
  if (!fine) return k_per[note];
  return (int)lroundf((float)k_per[note] * exp2f((float)-fine / 96.0f));
}
inline int Wave(uint8_t wav, uint8_t pos)
{
  pos &= 63;
  switch (wav & 3)
  {
    case 1: return 255 - pos * 8;
    case 2: return pos < 32 ? 255 : -255;
    default: { const int v = s_sin[pos & 31]; return pos < 32 ? v : -v; }
  }
}
void Ev(EsModEv ev, uint8_t c, uint8_t a) { if (ev) ev(c, a); }

void Trigger(EsMod &m, EsModCh &c, int per, uint8_t smp)
{
  if (smp) c.smp = smp;
  if (!c.smp || !m.smp[c.smp].len) { c.on = 0; return; }
  c.per = (int16_t)per; c.pos = 0; c.frac = 0; c.on = 1;
  if (!(c.vwav & 4)) c.vpos = 0;
  if (!(c.twav & 4)) c.tpos = 0;
}
void VolSlide(EsModCh &c, uint8_t par)
{
  const int x = par >> 4, y = par & 15;
  int v = c.vol + (x ? x : -y);
  c.vol = (uint8_t)(v < 0 ? 0 : v > 64 ? 64 : v);
}
void TonePorta(EsModCh &c)
{
  if (!c.tper) return;
  if (c.per < c.tper) { c.per = (int16_t)(c.per + c.pspd); if (c.per > c.tper) c.per = c.tper; }
  else if (c.per > c.tper) { c.per = (int16_t)(c.per - c.pspd); if (c.per < c.tper) c.per = c.tper; }
}

void Row(EsMod &m, const uint8_t *d, EsModEv ev, bool notes)
{
  const uint8_t *r = d + m.patoff + ((uint32_t)m.order[m.ord] * 64u + m.row) * m.nch * 4u;
  for (int k = 0; k < m.nch; k++, r += 4)
  {
    EsModCh &c = m.ch[k];
    const uint8_t smp = (r[0] & 0xF0) | (r[2] >> 4);
    const int per = (int)((r[0] & 0x0F) << 8 | r[1]);
    c.eff = r[2] & 0x0F; c.par = r[3];
    const uint8_t x = c.par >> 4, y = c.par & 15;
    c.oper = c.per; c.ovol = c.vol;
    if (!notes) goto effects;
    if (smp && smp < 32) { c.ins = smp; c.vol = m.smp[smp].vol; c.fine = m.smp[smp].fine; }
    if (c.eff == 0xE && x == 0x5) c.fine = (int8_t)(y < 8 ? y : y - 16);
    if (per)
    {
      const int note = NoteOf(per);
      const int fp = Per(note, c.fine);
      if (c.eff == 0x3 || c.eff == 0x5) c.tper = (int16_t)fp;
      else if (c.eff == 0xE && x == 0xD && y) { c.dper = (int16_t)fp; c.dnote_smp = c.ins; c.dtick = y; c.note = (uint8_t)note; }
      else
      {
        c.note = (uint8_t)note;
        Trigger(m, c, fp, c.ins);
        if (c.eff == 0x9) { if (c.par) c.offm = c.par; c.pos = (uint32_t)c.offm << 8; if (c.smp && c.pos >= m.smp[c.smp].len) c.on = 0; }
      }
    }
  effects:
    switch (c.eff)
    {
      case 0x3: if (c.par) c.pspd = c.par; break;
      case 0x4: if (x) c.vspd = x; if (y) c.vdep = y; break;
      case 0x7: if (x) c.tspd = x; if (y) c.tdep = y; break;
      case 0x8: c.pan = c.par; break;
      case 0xB: m.jmp |= 1; m.jord = c.par; if (!(m.jmp & 2)) m.jrow = 0; break;
      case 0xC: c.vol = c.par > 64 ? 64 : c.par; break;
      case 0xD: { int rr = x * 10 + y; if (rr > 63) rr = 0; m.jmp |= 2; m.jrow = (uint8_t)rr; if (!(m.jmp & 1)) m.jord = (uint8_t)(m.ord + 1); break; }
      case 0xE:
        switch (x)
        {
          case 0x1: if (notes) { c.per = (int16_t)(c.per - y); if (c.per < PMIN) c.per = PMIN; } break;
          case 0x2: if (notes) { c.per = (int16_t)(c.per + y); if (c.per > PMAX) c.per = PMAX; } break;
          case 0x4: c.vwav = y; break;
          case 0x6:
            if (!notes) break;
            if (!y) c.lrow = m.row;
            else if (!c.lcnt) { c.lcnt = y; m.jmp |= 4; m.jrow = c.lrow; }
            else if (--c.lcnt) { m.jmp |= 4; m.jrow = c.lrow; }
            break;
          case 0x7: c.twav = y; break;
          case 0x8: if (notes) Ev(ev, 6, y); break;
          case 0xA: if (notes) { int v = c.vol + y; c.vol = (uint8_t)(v > 64 ? 64 : v); } break;
          case 0xB: if (notes) { int v = c.vol - y; c.vol = (uint8_t)(v < 0 ? 0 : v); } break;
          case 0xC: if (!y) c.vol = 0; break;
          case 0xE: if (notes && !m.pdrep && y) m.pd = y; break;
          default: break;
        }
        break;
      case 0xF:
        if (!c.par) { m.on = 0; Ev(ev, 2, 0); return; }
        if (c.par < 0x20) m.speed = c.par; else m.bpm = c.par;
        break;
      default: break;
    }
    c.oper = c.per; c.ovol = c.vol;
  }
}

void TickFx(EsMod &m)
{
  for (int k = 0; k < m.nch; k++)
  {
    EsModCh &c = m.ch[k];
    const uint8_t x = c.par >> 4, y = c.par & 15;
    c.oper = c.per; c.ovol = c.vol;
    switch (c.eff)
    {
      case 0x0:
        if (c.par)
        {
          const int s = m.tick % 3;
          const int n = NoteOf(c.per);
          c.oper = (int16_t)(s == 0 ? c.per : Per(n + (s == 1 ? x : y), c.fine));
        }
        break;
      case 0x1: c.per = (int16_t)(c.per - c.par); if (c.per < PMIN) c.per = PMIN; c.oper = c.per; break;
      case 0x2: c.per = (int16_t)(c.per + c.par); if (c.per > PMAX) c.per = PMAX; c.oper = c.per; break;
      case 0x3: TonePorta(c); c.oper = c.per; break;
      case 0x5: TonePorta(c); c.oper = c.per; VolSlide(c, c.par); c.ovol = c.vol; break;
      case 0x4: case 0x6:
        c.oper = (int16_t)(c.per + (Wave(c.vwav, c.vpos) * c.vdep) / 128);
        c.vpos = (uint8_t)(c.vpos + c.vspd);
        if (c.eff == 0x6) { VolSlide(c, c.par); c.ovol = c.vol; }
        break;
      case 0x7:
      {
        int v = c.vol + (Wave(c.twav, c.tpos) * c.tdep) / 64;
        c.ovol = (uint8_t)(v < 0 ? 0 : v > 64 ? 64 : v);
        c.tpos = (uint8_t)(c.tpos + c.tspd);
        break;
      }
      case 0xA: VolSlide(c, c.par); c.ovol = c.vol; break;
      case 0xE:
        if (x == 0x9 && y && m.tick % y == 0) { c.pos = 0; c.frac = 0; if (c.smp) c.on = 1; }
        else if (x == 0xC && m.tick == y) { c.vol = 0; c.ovol = 0; }
        else if (x == 0xD && c.dtick && m.tick == c.dtick) { Trigger(m, c, c.dper, c.dnote_smp); c.vol = c.dnote_smp ? m.smp[c.dnote_smp].vol : c.vol; c.ovol = c.vol; c.oper = c.per; c.dtick = 0; }
        break;
      default: break;
    }
  }
}

void Steps(EsMod &m, const EsModCtl &q)
{
  const uint32_t K = (uint32_t)((3546895.0 * 65536.0) / (m.rate ? m.rate : 48000));
  for (int k = 0; k < m.nch; k++)
  {
    EsModCh &c = m.ch[k];
    int p = c.oper; if (p < 28) p = 28;
    c.step = q.pfac == 0x10000u ? K / (uint32_t)p : (uint32_t)(((uint64_t)K * q.pfac / (uint32_t)p) >> 16);
  }
}

uint32_t TickUs(const EsMod &m, const EsModCtl &q)
{
  return (uint32_t)(250000000u / ((uint32_t)(m.bpm < 32 ? 32 : m.bpm) * (q.tempo ? q.tempo : 100)));
}

void Fades(EsModCtl &q, uint32_t us)
{
  for (int k = 0; k < ESMOD_CH; k++)
  {
    if (!q.left[k]) continue;
    const int32_t to = (int32_t)q.tgt[k] << 8;
    if (q.left[k] <= us) { q.cur[k] = (uint16_t)to; q.left[k] = 0; continue; }
    q.cur[k] = (uint16_t)(q.cur[k] + (int32_t)((int64_t)(to - q.cur[k]) * us / q.left[k]));
    q.left[k] -= us;
  }
}

void EndRow(EsMod &m, EsModCtl &q, EsModEv ev)
{
  if (m.pd) { m.pd--; m.pdrep = 1; return; }
  m.pdrep = 0;
  const uint8_t old = m.ord;
  if (q.qon && ((m.jmp & 3) || m.row >= 63 || (q.qgrid && (m.row + 1u) % q.qgrid == 0)))
  {
    q.qon = 0; m.jmp = 0;
    m.ord = q.qord < m.len ? q.qord : 0; m.row = q.qrow < 64 ? q.qrow : 0;
    for (auto &c : m.ch) { c.lcnt = 0; c.lrow = 0; }
    Ev(ev, 7, m.ord);
    return;
  }
  bool wrap = false;
  if (m.jmp & 3)
  {
    if (m.jord <= m.ord && (m.jmp & 1)) wrap = true;
    m.ord = m.jord; m.row = m.jrow;
  }
  else if (m.jmp & 4) m.row = m.jrow;
  else if (++m.row >= 64) { m.row = 0; m.ord++; }
  m.jmp = 0;
  if (m.ord >= m.len) { m.ord = m.restart < m.len ? m.restart : 0; wrap = true; }
  if (m.row > 63) m.row = 0;
  if (wrap)
  {
    if (!m.loop) { m.on = 0; Ev(ev, 2, 0); return; }
    m.loops++; Ev(ev, 2, 1);
    for (auto &c : m.ch) { c.lcnt = 0; c.lrow = 0; }
  }
  if (m.ord != old || wrap) Ev(ev, 7, m.ord);
}

void Tick(EsMod &m, EsModCtl &q, const uint8_t *d, EsModEv ev)
{
  if (m.tick == 0) Row(m, d, ev, !m.pdrep);
  else TickFx(m);
  if (!m.on) return;
  Steps(m, q);
  if (++m.tick >= (m.speed ? m.speed : 1)) { m.tick = 0; EndRow(m, q, ev); }
  const uint32_t r = m.rate ? m.rate : 48000, tp = q.tempo ? q.tempo : 100;
  m.spt = (uint32_t)(((uint64_t)r * 500u << 16) / (2u * (m.bpm < 32 ? 32 : m.bpm) * tp));
  Fades(q, TickUs(m, q));
}

MOD_HOT __attribute__((noinline)) void Mix(EsMod &m, EsModCh &c, const int8_t *sd, int32_t *L, int32_t *R, size_t n, int32_t gl, int32_t gr)
{
  const EsModSmp &s = m.smp[c.smp];
  const bool lp = s.ll > 2;
  const uint32_t end = lp ? s.ls + s.ll : s.len;
  uint32_t pos = c.pos, frac = c.frac; const uint32_t st = c.step;
  for (size_t i = 0; i < n; i++)
  {
    if (pos >= end)
    {
      if (!lp) { c.on = 0; break; }
      pos = s.ls + (pos - end) % s.ll;
    }
    const int32_t s0 = sd[pos];
    const int32_t s1 = pos + 1u < end ? sd[pos + 1u] : (lp ? sd[s.ls] : 0);
    const int32_t v = (s0 << 8) + (((s1 - s0) * (int32_t)frac) >> 8);
    L[i] += (v * gl) >> 10; R[i] += (v * gr) >> 10;
    frac += st; pos += frac >> 16; frac &= 0xFFFFu;
  }
  c.pos = pos; c.frac = frac;
}
}

bool Mod_Detect(const uint8_t *d, uint32_t n) { return n >= 1084u + 1024u && Channels(d + 1080) != 0; }

bool Mod_Load(EsMod &m, const uint8_t *d, uint32_t n)
{
  Tables();
  if (!Mod_Detect(d, n)) return false;
  const uint8_t sep = m.magic == 0x444F4D45u ? m.sep : 128, mute = m.magic == 0x444F4D45u ? m.mute : 0;
  memset(&m, 0, sizeof m);
  m.magic = 0x444F4D45u; m.size = sizeof(EsMod); m.sep = sep; m.mute = mute;
  m.nch = (uint8_t)Channels(d + 1080); m.nbytes = n;
  m.len = d[950]; m.restart = d[951];
  if (!m.len || m.len > 128) return false;
  memcpy(m.order, d + 952, 128);
  uint8_t np = 0; for (int i = 0; i < 128; i++) if (m.order[i] > np) np = m.order[i];
  m.npat = (uint8_t)(np + 1u);
  m.patoff = 1084;
  uint32_t off = 1084u + (uint32_t)m.npat * 64u * m.nch * 4u;
  if (off > n) return false;
  for (int i = 1; i <= 31; i++)
  {
    const uint8_t *h = d + 20 + (i - 1) * 30;
    EsModSmp &s = m.smp[i];
    uint32_t len = Be16(h + 22) * 2u, ls = Be16(h + 26) * 2u, ll = Be16(h + 28) * 2u;
    s.fine = (int8_t)((h[24] & 15) < 8 ? (h[24] & 15) : (h[24] & 15) - 16);
    s.vol = h[25] > 64 ? 64 : h[25];
    s.off = off;
    if (off >= n) len = 0; else if (len > n - off) len = n - off;
    if (ls >= len) { ls = 0; ll = 0; }
    if (ls + ll > len) ll = len - ls;
    s.len = len; s.ls = ls; s.ll = ll > 2 ? ll : 0;
    off += Be16(h + 22) * 2u;
  }
  return true;
}

void Mod_Start(EsMod &m, const uint8_t *d, bool loop, int rate)
{
  (void)d;
  m.on = 1; m.pause = 0; m.loop = loop ? 1 : 0; m.ord = 0; m.row = 0; m.tick = 0; m.speed = 6; m.bpm = 125;
  m.pd = m.pdrep = m.jmp = 0; m.loops = 0; m.rate = (uint32_t)rate; m.w = 0;
  m.spt = (uint32_t)(((uint64_t)m.rate * 5u << 16) / (2u * 125u));
  for (int k = 0; k < ESMOD_CH; k++)
  {
    EsModCh &c = m.ch[k]; memset(&c, 0, sizeof c);
    c.pan = ((k & 3) == 0 || (k & 3) == 3) ? 0 : 255;
  }
}

void Mod_Jump(EsMod &m, uint8_t ord, uint8_t row)
{
  m.ord = ord < m.len ? ord : 0; m.row = row < 64 ? row : 0; m.tick = 0; m.pd = m.pdrep = m.jmp = 0; m.w = 0;
}

bool Mod_Render(EsMod &m, EsModCtl &q, const uint8_t *d, int32_t *L, int32_t *R, size_t n, EsModEv ev)
{
  size_t i = 0;
  while (i < n && m.on)
  {
    if (m.w < 0x10000u) { Tick(m, q, d, ev); if (!m.on) break; m.w += m.spt; continue; }
    size_t k = m.w >> 16; if (k > n - i) k = n - i;
    for (int ci = 0; ci < m.nch; ci++)
    {
      EsModCh &c = m.ch[ci];
      if (!c.on || !c.smp || (m.mute >> ci & 1)) continue;
      const int32_t p = 128 + ((int32_t)c.pan - 128) * m.sep / 255;
      const uint32_t cv = q.cur[ci] >> 8;
      int32_t g = (int32_t)c.ovol * 1024 * 4 / m.nch;
      if (cv != 255) g = (int32_t)((uint32_t)g * cv / 255u);
      const int32_t gl = (g >> 8) * (256 - p) / 128, gr = (g >> 8) * p / 128;
      Mix(m, c, (const int8_t *)(d + m.smp[c.smp].off), L + i, R + i, k, gl, gr);
    }
    m.w -= (uint32_t)k << 16; i += k;
  }
  return m.on != 0;
}

bool Mod_Valid(const EsMod &m, uint32_t n)
{
  if (m.magic != 0x444F4D45u || m.size != sizeof(EsMod) || m.nbytes != n || !m.nch || m.nch > ESMOD_CH || !m.len || m.len > 128) return false;
  if (m.patoff + (uint32_t)m.npat * 64u * m.nch * 4u > n || m.ord >= m.len || m.row > 63) return false;
  for (int i = 0; i < 128; i++) if (m.order[i] >= m.npat) return false;
  for (int i = 1; i <= 31; i++) if (m.smp[i].len && (uint64_t)m.smp[i].off + m.smp[i].len > n) return false;
  for (const auto &c : m.ch) if (c.smp > 31) return false;
  return true;
}

void Mod_CtlReset(EsModCtl &k)
{
  memset(&k, 0, sizeof k);
  k.magic = 0x4C54434Du;
  for (int i = 0; i < ESMOD_CH; i++) { k.tgt[i] = 255; k.cur[i] = 255u << 8; }
  k.tempo = 100; k.pfac = 0x10000u;
}

bool Mod_CtlValid(const EsModCtl &k)
{
  if (k.magic != 0x4C54434Du || k.tempo < 25 || k.semi < -24 || k.semi > 24 || k.cents < -99 || k.cents > 99) return false;
  for (int i = 0; i < ESMOD_CH; i++) if (k.cur[i] > (255u << 8) || k.left[i] > 65535000u) return false;
  return k.pfac >= 0x4000u && k.pfac <= 0x40000u;
}

void Mod_SetVol(EsModCtl &k, uint8_t ch, uint8_t vol, uint16_t ms)
{
  for (int i = 0; i < ESMOD_CH; i++)
  {
    if (ch != 0xFF && ch != i) continue;
    k.tgt[i] = vol;
    if (ms) k.left[i] = (uint32_t)ms * 1000u;
    else { k.cur[i] = (uint16_t)(vol << 8); k.left[i] = 0; }
  }
}

void Mod_SetPitch(EsModCtl &k, int8_t semi, int8_t cents)
{
  k.semi = semi; k.cents = cents;
  const int c = semi * 100 + cents;
  k.pfac = c ? (uint32_t)lround(65536.0 * exp2((double)c / 1200.0)) : 0x10000u;
}
