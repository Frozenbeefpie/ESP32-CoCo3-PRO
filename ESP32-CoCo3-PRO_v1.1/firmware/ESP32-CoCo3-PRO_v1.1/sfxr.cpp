// (C) 2026 Luc Dion
// ===========================================================================
// sfxr.cpp — voir sfxr.h. Algorithme de sfxr (DrPetter, licence MIT),
// suivi de jsfxr (licence MIT). Écrit pour l'ESP32-CoCo3-Pro.
// ===========================================================================
#include "sfxr.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>

#if defined(ESP_PLATFORM)
#pragma GCC optimize ("O2")
#endif

namespace {
struct Rng {
  uint32_t a;
  explicit Rng(uint32_t seed) { a = seed * 2654435761u; if (!a) a = 1; }
  float next() {
    a += 0x6D2B79F5u;
    uint32_t t = a;
    t = (t ^ (t >> 15)) * (t | 1u);
    t ^= t + (t ^ (t >> 7)) * (t | 61u);
    return (float)((t ^ (t >> 14))) / 4294967296.0f;
  }
};
}

void Sfxr_Default(SfxrParams &p)
{
  memset(&p, 0, sizeof p);
  p.freq = 0.3f; p.sus = 0.3f; p.dec = 0.4f; p.lpf = 1.0f; p.vol = 0.5f;
}

void Sfxr_Preset(SfxrParams &p, int kind, uint32_t seed)
{
  Rng r(seed + 1);
  auto f = [&](float x) { return r.next() * x; };
  auto n = [&](int k) { return (int)(r.next() * (float)(k + 1)); };
  Sfxr_Default(p);
  switch (kind)
  {
    case 0: p.freq = 0.4f + f(0.5f); p.sus = f(0.1f); p.dec = 0.1f + f(0.4f); p.punch = 0.3f + f(0.3f);
            if (n(1)) { p.arpSp = 0.5f + f(0.2f); p.arpMod = 0.2f + f(0.4f); } break;
    case 1: p.wave = n(2); if (p.wave == 2 && n(1)) p.wave = n(1);
            p.freq = 0.5f + f(0.5f); p.limit = p.freq - 0.2f - f(0.6f); if (p.limit < 0.2f) p.limit = 0.2f; p.ramp = -0.15f - f(0.2f);
            if (n(2) == 0) { p.freq = 0.3f + f(0.6f); p.limit = f(0.1f); p.ramp = -0.35f - f(0.3f); }
            if (n(1)) { p.duty = f(0.5f); p.dutyRamp = f(0.2f); } else { p.duty = 0.4f + f(0.5f); p.dutyRamp = -f(0.7f); }
            p.sus = 0.1f + f(0.2f); p.dec = f(0.4f); if (n(1)) p.punch = f(0.3f);
            if (n(2) == 0) { p.phaOff = f(0.2f); p.phaRamp = -f(0.2f); } if (n(1)) p.hpf = f(0.3f); break;
    case 2: p.wave = 3; if (n(1)) { p.freq = 0.1f + f(0.4f); p.ramp = -0.1f + f(0.4f); } else { p.freq = 0.2f + f(0.7f); p.ramp = -0.2f - f(0.2f); }
            p.freq *= p.freq; if (n(4) == 0) p.ramp = 0; if (n(2) == 0) p.rep = 0.3f + f(0.5f);
            p.sus = 0.1f + f(0.3f); p.dec = f(0.5f); if (n(1) == 0) { p.phaOff = -0.3f + f(0.9f); p.phaRamp = -f(0.3f); }
            p.punch = 0.2f + f(0.6f); if (n(1)) { p.vibS = f(0.7f); p.vibSp = f(0.6f); }
            if (n(2) == 0) { p.arpSp = 0.6f + f(0.3f); p.arpMod = 0.8f - f(1.6f); } break;
    case 3: if (n(1)) p.wave = 1; else p.duty = f(0.6f);
            if (n(1)) { p.freq = 0.2f + f(0.3f); p.ramp = 0.1f + f(0.4f); p.rep = 0.4f + f(0.4f); }
            else { p.freq = 0.2f + f(0.3f); p.ramp = 0.05f + f(0.2f); if (n(1)) { p.vibS = f(0.7f); p.vibSp = f(0.6f); } }
            p.sus = f(0.4f); p.dec = 0.1f + f(0.4f); break;
    case 4: p.wave = n(2); if (p.wave == 2) p.wave = 3; if (p.wave == 0) p.duty = f(0.6f);
            p.freq = 0.2f + f(0.6f); p.ramp = -0.3f - f(0.4f); p.sus = f(0.1f); p.dec = 0.1f + f(0.2f); if (n(1)) p.hpf = f(0.3f); break;
    case 5: p.wave = 0; p.duty = f(0.6f); p.freq = 0.3f + f(0.3f); p.ramp = 0.1f + f(0.2f);
            p.sus = 0.1f + f(0.3f); p.dec = 0.1f + f(0.2f); if (n(1)) p.hpf = f(0.3f); if (n(1)) p.lpf = 1.0f - f(0.6f); break;
    case 6: p.wave = n(1); if (p.wave == 0) p.duty = f(0.6f); p.freq = 0.2f + f(0.4f); p.sus = 0.1f + f(0.1f); p.dec = f(0.2f); p.hpf = 0.1f; break;
    default:
      p.wave = n(3); p.freq = f(1.0f); p.ramp = f(2.0f) - 1.0f; p.dramp = f(2.0f) - 1.0f; p.duty = f(1.0f); p.dutyRamp = f(2.0f) - 1.0f;
      p.vibS = f(0.5f); p.vibSp = f(1.0f); p.att = f(0.4f); p.sus = f(0.5f); p.dec = f(0.6f); p.punch = f(0.6f);
      p.lpf = 1.0f - f(0.5f); p.lpfRes = f(1.0f); p.hpf = f(0.2f); p.phaOff = f(2.0f) - 1.0f; p.phaRamp = f(2.0f) - 1.0f;
      p.rep = f(1.0f); p.arpSp = f(1.0f); p.arpMod = f(2.0f) - 1.0f; break;
  }
}

void Sfxr_FromBytes(SfxrParams &p, const uint8_t b[24])
{
  auto u = [](uint8_t v) { return (float)v / 255.0f; };
  auto s = [](uint8_t v) { return ((float)v - 128.0f) / 127.0f; };
  p.wave = b[0] & 3; p.att = u(b[1]); p.sus = u(b[2]); p.punch = u(b[3]); p.dec = u(b[4]);
  p.freq = u(b[5]); p.limit = u(b[6]); p.ramp = s(b[7]); p.dramp = s(b[8]);
  p.vibS = u(b[9]); p.vibSp = u(b[10]); p.arpMod = s(b[11]); p.arpSp = u(b[12]);
  p.duty = u(b[13]); p.dutyRamp = s(b[14]); p.rep = u(b[15]); p.phaOff = s(b[16]); p.phaRamp = s(b[17]);
  p.lpf = u(b[18]); p.lpfRamp = s(b[19]); p.lpfRes = u(b[20]); p.hpf = u(b[21]); p.hpfRamp = s(b[22]); p.vol = u(b[23]);
}

size_t Sfxr_RenderEx(const SfxrParams &p, uint32_t seed, int16_t *out, size_t n, int ss, int decim)
{
  if (ss < 1) ss = 1;
  if (decim < 1) decim = 1;
  Rng r(seed + 99);
  float fperiod, fmax, fslide, fdslide, duty, dutySlide, arpMod;
  uint32_t arpTime, arpLimit;
  auto reset = [&]() {
    fperiod = 100.0f / (p.freq * p.freq + 0.001f); fmax = 100.0f / (p.limit * p.limit + 0.001f);
    fslide = 1.0f - p.ramp * p.ramp * p.ramp * 0.01f; fdslide = -p.dramp * p.dramp * p.dramp * 0.000001f;
    duty = 0.5f - p.duty * 0.5f; dutySlide = -p.dutyRamp * 0.00005f;
    arpMod = p.arpMod >= 0 ? 1.0f - p.arpMod * p.arpMod * 0.9f : 1.0f + p.arpMod * p.arpMod * 10.0f;
    arpTime = 0; arpLimit = p.arpSp >= 1.0f ? 0 : (uint32_t)((1.0f - p.arpSp) * (1.0f - p.arpSp) * 20000.0f + 32.0f);
  };
  reset();
  float fltp = 0, fltdp = 0, fltw = p.lpf * p.lpf * p.lpf * 0.1f;
  const float fltwd = 1.0f + p.lpfRamp * 0.0001f;
  float fltdmp = 5.0f / (1.0f + p.lpfRes * p.lpfRes * 20.0f) * (0.01f + fltw); if (fltdmp > 0.8f) fltdmp = 0.8f;
  float fltphp = 0, flthp = p.hpf * p.hpf * 0.1f; const float flthpd = 1.0f + p.hpfRamp * 0.0003f;
  float vibPhase = 0; const float vibSpeed = p.vibSp * p.vibSp * 0.01f, vibAmp = p.vibS * 0.5f;
  const float envLen[3] = { p.att * p.att * 100000.0f, p.sus * p.sus * 100000.0f, p.dec * p.dec * 100000.0f };
  int envStage = 0; float envTime = 0, envVol = 0;
  float fphase = (p.phaOff < 0 ? -1.0f : 1.0f) * p.phaOff * p.phaOff * 1020.0f;
  const float fdphase = (p.phaRamp < 0 ? -1.0f : 1.0f) * p.phaRamp * p.phaRamp;
  static float phaser[1024];
  memset(phaser, 0, sizeof phaser);
  float noise[32]; for (int j = 0; j < 32; j++) noise[j] = r.next() * 2.0f - 1.0f;
  int ipp = 0, phase = 0, period;
  uint32_t repTime = 0; const uint32_t repLimit = p.rep == 0 ? 0 : (uint32_t)((1.0f - p.rep) * (1.0f - p.rep) * 20000.0f + 32.0f);
  float peak = 0.0001f;
  size_t i = 0, step = 0;
  float dacc = 0; int dcnt = 0;
  for (; i < n; step++)
  {
    if (repLimit && ++repTime >= repLimit) { repTime = 0; reset(); }
    if (arpLimit && ++arpTime >= arpLimit) { arpLimit = 0; fperiod *= arpMod; }
    fslide += fdslide; fperiod *= fslide;
    if (fperiod > fmax) { fperiod = fmax; if (p.limit > 0) break; }
    float rf = fperiod; if (vibAmp > 0) { vibPhase += vibSpeed; rf = fperiod * (1.0f + sinf(vibPhase) * vibAmp); }
    period = (int)rf; if (period < 8) period = 8;
    duty += dutySlide; if (duty < 0) duty = 0; if (duty > 0.5f) duty = 0.5f;
    if (++envTime > envLen[envStage]) { envTime = 0; if (++envStage > 2) break; }
    if (envStage == 0) envVol = envLen[0] > 0 ? envTime / envLen[0] : 1.0f;
    else if (envStage == 1) envVol = 1.0f + (1.0f - envTime / envLen[1]) * 2.0f * p.punch;
    else envVol = 1.0f - envTime / envLen[2];
    fphase += fdphase; int iphase = (int)fabsf(fphase); if (iphase > 1023) iphase = 1023;
    if (flthpd != 1.0f) { flthp *= flthpd; if (flthp < 0.00001f) flthp = 0.00001f; if (flthp > 0.1f) flthp = 0.1f; }
    float s8 = 0;
    for (int k = 0; k < ss; k++)
    {
      if (++phase >= period) { phase %= period; if (p.wave == 3) for (int j = 0; j < 32; j++) noise[j] = r.next() * 2.0f - 1.0f; }
      const float fp = (float)phase / (float)period;
      float s;
      switch (p.wave)
      {
        case 0: s = fp < duty ? 0.5f : -0.5f; break;
        case 1: s = 1.0f - fp * 2.0f; break;
        case 2: s = sinf(fp * 6.2831853f); break;
        default: s = noise[phase * 32 / period]; break;
      }
      const float pp = fltp; fltw *= fltwd; if (fltw < 0) fltw = 0; if (fltw > 0.1f) fltw = 0.1f;
      if (p.lpf != 1.0f) { fltdp += (s - fltp) * fltw; fltdp -= fltdp * fltdmp; } else { fltp = s; fltdp = 0; }
      fltp += fltdp; fltphp += fltp - pp; fltphp -= fltphp * flthp; s = fltphp;
      phaser[ipp & 1023] = s; s += phaser[(ipp - iphase + 1024) & 1023]; ipp = (ipp + 1) & 1023;
      s8 += s * envVol;
    }
    dacc += s8 / (float)ss;
    if (++dcnt < decim) continue;
    const float v = dacc / (float)decim; dacc = 0; dcnt = 0;
    if (fabsf(v) > peak) peak = fabsf(v);
    int32_t q = (int32_t)(v * 8192.0f); if (q > 32767) q = 32767; if (q < -32768) q = -32768;
    out[i++] = (int16_t)q;
  }
  (void)step;
  const float g = 0.6f * 32767.0f / (peak * 8192.0f);
  for (size_t j = 0; j < i; j++) { int32_t q = (int32_t)((float)out[j] * g); if (q > 32767) q = 32767; if (q < -32768) q = -32768; out[j] = (int16_t)q; }
  return i;
}
