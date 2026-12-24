// license:BSD-3-Clause
// copyright-holders:Joseph Zbiciak,Tim Lindner
// Modifications (C) 2026 Luc Dion
// ===========================================================================
// essp0256.cpp — GI SP0256 Narrator Speech Processor (1.1.66).
// Portage du code de MAME (src/devices/sound/sp0256.cpp) : « By Joe Zbiciak.
// Ported to MAME by tim lindner. » Tables, microséquenceur et filtre repris
// tels quels (HIGH_QUALITY) ; retirés : FIFO SPB640, flux et journal de MAME.
// Adapté pour l'ESP32-CoCo3 : état POD, ROM passée en paramètre, rendu direct.
// ===========================================================================
#include "essp0256.h"
#include <string.h>

#ifdef ESP_PLATFORM
#include <esp_attr.h>
#define SP_HOT IRAM_ATTR
#else
#define SP_HOT
#endif

#define PER_PAUSE (64)                                          /* Equiv timing period for pauses. */
#define PER_NOISE (64)                                          /* Equiv timing period for noise.  */
static const uint32_t SP_MAGIC = 0x36353253u;                   // 'S256'

void Sp_Reset(Sp0256 &s)
{
  memset(&s, 0, sizeof s);
  s.magic  = SP_MAGIC;
  s.halted = 1;
  s.rpt    = -1;
  s.rng    = 1;
  s.lrq    = 1;
  s.ald    = 0;
  s.page   = 0x1000 << 3;
  s.silent = 1;
  s.sby    = 1;
}
bool Sp_Valid(const Sp0256 &s) { return s.magic == SP_MAGIC; }

void Sp_Ald(Sp0256 &s, uint8_t data)
{
  /* Drop writes to the ALD register if we're busy. */
  if (!s.lrq) return;
  /* Set LRQ to "busy" and load the 8 LSBs of the data into the ALD reg. We take the command address,
     and multiply by 2 bytes to get the new PC address. */
  s.lrq = 0;
  s.ald = data << 4;
  s.sby = 0;
}

/* ======================================================================== */
/*  LIMIT            -- Limiter function for digital sample output.         */
/* ======================================================================== */
static inline int16_t Limit(int16_t v)
{
  if (v >  8191) return  8191;
  if (v < -8192) return -8192;
  return v;
}

/* ======================================================================== */
/*  LPC12_UPDATE     -- Update the 12-pole filter, outputting samples.      */
/* ======================================================================== */
static SP_HOT int Lpc_Update(Sp0256 &f, int num_samp, int16_t *out)
{
  int i;
  for (i = 0; i < num_samp; i++)
  {
    /* Generate a series of periodic impulses, or random noise. */
    bool do_int = false;
    uint16_t samp = 0;
    if (f.per)
    {
      if (f.cnt <= 0)
      {
        f.cnt += f.per;
        samp = (uint16_t)f.amp;
        f.rpt--;
        do_int = f.interp;
        for (int j = 0; j < 6; j++) f.z_data[j][1] = f.z_data[j][0] = 0;
      }
      else
      {
        samp = 0;
        f.cnt--;
      }
    }
    else
    {
      if (--f.cnt <= 0)
      {
        do_int = f.interp;
        f.cnt = PER_NOISE;
        f.rpt--;
        for (int j = 0; j < 6; j++) f.z_data[j][0] = f.z_data[j][1] = 0;
      }
      const bool bit = f.rng & 1;
      f.rng = (f.rng >> 1) ^ (bit ? 0x4001 : 0);
      samp = (uint16_t)(bit ? f.amp : -f.amp);
    }

    /* If we need to, process the interpolation registers. */
    if (do_int)
    {
      f.r[0] += f.r[14];
      f.r[1] += f.r[15];
      f.amp = (f.r[0] & 0x1F) << (((f.r[0] & 0xE0) >> 5) + 0);
      f.per = f.r[1];
    }

    /* Stop if we expire our repeat counter and return the actual number of samples we did. */
    if (f.rpt <= 0) break;

    /* Each 2nd order stage (App. Manual form). */
    for (int j = 0; j < 6; j++)
    {
      samp += (int(f.b_coef[j]) * int(f.z_data[j][1])) >> 9;
      samp += (int(f.f_coef[j]) * int(f.z_data[j][0])) >> 8;
      f.z_data[j][1] = f.z_data[j][0];
      f.z_data[j][0] = (int16_t)samp;
    }
    out[i] = (int16_t)(Limit((int16_t)samp) << 2);              /* HIGH_QUALITY */
  }
  return i;
}

/* ======================================================================== */
/*  qtbl  -- Coefficient Quantization Table (SP0250 data sheet).            */
/* ======================================================================== */
static const int16_t qtbl[128] =
{
  0,      9,      17,     25,     33,     41,     49,     57,
  65,     73,     81,     89,     97,     105,    113,    121,
  129,    137,    145,    153,    161,    169,    177,    185,
  193,    201,    209,    217,    225,    233,    241,    249,
  257,    265,    273,    281,    289,    297,    301,    305,
  309,    313,    317,    321,    325,    329,    333,    337,
  341,    345,    349,    353,    357,    361,    365,    369,
  373,    377,    381,    385,    389,    393,    397,    401,
  405,    409,    413,    417,    421,    425,    427,    429,
  431,    433,    435,    437,    439,    441,    443,    445,
  447,    449,    451,    453,    455,    457,    459,    461,
  463,    465,    467,    469,    471,    473,    475,    477,
  479,    481,    482,    483,    484,    485,    486,    487,
  488,    489,    490,    491,    492,    493,    494,    495,
  496,    497,    498,    499,    500,    501,    502,    503,
  504,    505,    506,    507,    508,    509,    510,    511
};

/* ======================================================================== */
/*  LPC12_REGDEC -- Decode the register set in the filter bank.             */
/* ======================================================================== */
static void Lpc_Regdec(Sp0256 &f)
{
  /* Decode the Amplitude and Period registers. Force the 'cnt' to 0 to get an initial impulse.
     We compensate elsewhere by setting the repeat count to "repeat + 1". */
  f.amp = (f.r[0] & 0x1F) << (((f.r[0] & 0xE0) >> 5) + 0);
  f.cnt = 0;
  f.per = f.r[1];
  /* Decode the filter coefficients from the quant table. */
  for (int i = 0; i < 6; i++)
  {
    auto IQ = [] (uint8_t x) { return (int16_t)((x & 0x80) ? qtbl[0x7F & -x] : -qtbl[x]); };
    f.b_coef[i] = IQ(f.r[2 + 2 * i]);
    f.f_coef[i] = IQ(f.r[3 + 2 * i]);
  }
  /* Set the Interp flag based on whether we have interpolation parms */
  f.interp = f.r[14] || f.r[15];
}

/* ======================================================================== */
/*  SP0256_DATAFMT   -- Data format table for the SP0256's microsequencer   */
/*  len 4 bits, lshift 4 bits, param 4 bits, delta, field, clr5, clrall     */
/* ======================================================================== */
#define CR(l,s,p,d,f,c5,ca) ((((l) & 15) << 0) | (((s) & 15) << 4) | (((p) & 15) << 8) | \
                             (((d) & 1) << 12) | (((f) & 1) << 13) | (((c5) & 1) << 14) | (((ca) & 1) << 15))
#define CR_DELTA  CR(0,0,0,1,0,0,0)
#define CR_FIELD  CR(0,0,0,0,1,0,0)
#define CR_CLR5   CR(0,0,0,0,0,1,0)
#define CR_CLRA   CR(0,0,0,0,0,0,1)
#define CR_LEN(x) ((x) & 15)
#define CR_SHF(x) (((x) >> 4) & 15)
#define CR_PRM(x) (((x) >> 8) & 15)

enum { AM = 0, PR, B0, F0, B1, F1, B2, F2, B3, F3, B4, F4, B5, F5, IA, IP };

static const uint16_t sp0256_datafmt[] =
{
  /* OPCODE 1111: PAUSE */
  /*    0 */  CR( 0,  0,  0,  0,  0,  0,  1),
  /* Opcode 0001: LOADALL (all modes) */
  /*    1 */  CR( 8,  0,  AM, 0,  0,  0,  1),
  /*    2 */  CR( 8,  0,  PR, 0,  0,  0,  0),
  /*    3 */  CR( 8,  0,  B0, 0,  0,  0,  0),
  /*    4 */  CR( 8,  0,  F0, 0,  0,  0,  0),
  /*    5 */  CR( 8,  0,  B1, 0,  0,  0,  0),
  /*    6 */  CR( 8,  0,  F1, 0,  0,  0,  0),
  /*    7 */  CR( 8,  0,  B2, 0,  0,  0,  0),
  /*    8 */  CR( 8,  0,  F2, 0,  0,  0,  0),
  /*    9 */  CR( 8,  0,  B3, 0,  0,  0,  0),
  /*   10 */  CR( 8,  0,  F3, 0,  0,  0,  0),
  /*   11 */  CR( 8,  0,  B4, 0,  0,  0,  0),
  /*   12 */  CR( 8,  0,  F4, 0,  0,  0,  0),
  /*   13 */  CR( 8,  0,  B5, 0,  0,  0,  0),
  /*   14 */  CR( 8,  0,  F5, 0,  0,  0,  0),
  /* Mode 01 and 11 only */
  /*   15 */  CR( 8,  0,  IA, 0,  0,  0,  0),
  /*   16 */  CR( 8,  0,  IP, 0,  0,  0,  0),
  /* Opcode 0100: LOAD_4, mode 00 and 01 */
  /*   17 */  CR( 6,  2,  AM, 0,  0,  0,  1),
  /*   18 */  CR( 8,  0,  PR, 0,  0,  0,  0),
  /*   19 */  CR( 4,  3,  B3, 0,  0,  0,  0),
  /*   20 */  CR( 6,  2,  F3, 0,  0,  0,  0),
  /*   21 */  CR( 7,  1,  B4, 0,  0,  0,  0),
  /*   22 */  CR( 6,  2,  F4, 0,  0,  0,  0),
  /* Mode 01 only */
  /*   23 */  CR( 8,  0,  B5, 0,  0,  0,  0),
  /*   24 */  CR( 8,  0,  F5, 0,  0,  0,  0),
  /* Mode 10 and 11 */
  /*   25 */  CR( 6,  2,  AM, 0,  0,  0,  1),
  /*   26 */  CR( 8,  0,  PR, 0,  0,  0,  0),
  /*   27 */  CR( 6,  1,  B3, 0,  0,  0,  0),
  /*   28 */  CR( 7,  1,  F3, 0,  0,  0,  0),
  /*   29 */  CR( 8,  0,  B4, 0,  0,  0,  0),
  /*   30 */  CR( 8,  0,  F4, 0,  0,  0,  0),
  /* Mode 11 only */
  /*   31 */  CR( 8,  0,  B5, 0,  0,  0,  0),
  /*   32 */  CR( 8,  0,  F5, 0,  0,  0,  0),
  /* Opcode 0110: SETMSB_6, mode 00 only */
  /*   33 */  CR( 0,  0,  0,  0,  0,  1,  0),
  /* Mode 00 and 01 */
  /*   34 */  CR( 6,  2,  AM, 0,  0,  0,  0),
  /*   35 */  CR( 6,  2,  F3, 0,  1,  0,  0),
  /*   36 */  CR( 6,  2,  F4, 0,  1,  0,  0),
  /* Mode 01 only */
  /*   37 */  CR( 8,  0,  F5, 0,  1,  0,  0),
  /* Mode 10 only */
  /*   38 */  CR( 0,  0,  0,  0,  0,  1,  0),
  /* Mode 10 and 11 */
  /*   39 */  CR( 6,  2,  AM, 0,  0,  0,  0),
  /*   40 */  CR( 7,  1,  F3, 0,  1,  0,  0),
  /*   41 */  CR( 8,  0,  F4, 0,  1,  0,  0),
  /* Mode 11 only */
  /*   42 */  CR( 8,  0,  F5, 0,  1,  0,  0),
  /*   43 */  0,
  /*   44 */  0,
  /* Opcode 1001: DELTA_9, mode 00 and 01 */
  /*   45 */  CR( 4,  2,  AM, 1,  0,  0,  0),
  /*   46 */  CR( 5,  0,  PR, 1,  0,  0,  0),
  /*   47 */  CR( 3,  4,  B0, 1,  0,  0,  0),
  /*   48 */  CR( 3,  3,  F0, 1,  0,  0,  0),
  /*   49 */  CR( 3,  4,  B1, 1,  0,  0,  0),
  /*   50 */  CR( 3,  3,  F1, 1,  0,  0,  0),
  /*   51 */  CR( 3,  4,  B2, 1,  0,  0,  0),
  /*   52 */  CR( 3,  3,  F2, 1,  0,  0,  0),
  /*   53 */  CR( 3,  3,  B3, 1,  0,  0,  0),
  /*   54 */  CR( 4,  2,  F3, 1,  0,  0,  0),
  /*   55 */  CR( 4,  1,  B4, 1,  0,  0,  0),
  /*   56 */  CR( 4,  2,  F4, 1,  0,  0,  0),
  /* Mode 01 only */
  /*   57 */  CR( 5,  0,  B5, 1,  0,  0,  0),
  /*   58 */  CR( 5,  0,  F5, 1,  0,  0,  0),
  /* Mode 10 and 11 */
  /*   59 */  CR( 4,  2,  AM, 1,  0,  0,  0),
  /*   60 */  CR( 5,  0,  PR, 1,  0,  0,  0),
  /*   61 */  CR( 4,  1,  B0, 1,  0,  0,  0),
  /*   62 */  CR( 4,  2,  F0, 1,  0,  0,  0),
  /*   63 */  CR( 4,  1,  B1, 1,  0,  0,  0),
  /*   64 */  CR( 4,  2,  F1, 1,  0,  0,  0),
  /*   65 */  CR( 4,  1,  B2, 1,  0,  0,  0),
  /*   66 */  CR( 4,  2,  F2, 1,  0,  0,  0),
  /*   67 */  CR( 4,  1,  B3, 1,  0,  0,  0),
  /*   68 */  CR( 5,  1,  F3, 1,  0,  0,  0),
  /*   69 */  CR( 5,  0,  B4, 1,  0,  0,  0),
  /*   70 */  CR( 5,  0,  F4, 1,  0,  0,  0),
  /* Mode 11 only */
  /*   71 */  CR( 5,  0,  B5, 1,  0,  0,  0),
  /*   72 */  CR( 5,  0,  F5, 1,  0,  0,  0),
  /* Opcode 1010: SETMSB_A, mode 00 only */
  /*   73 */  CR( 0,  0,  0,  0,  0,  1,  0),
  /* Mode 00 and 01 */
  /*   74 */  CR( 6,  2,  AM, 0,  0,  0,  0),
  /*   75 */  CR( 5,  3,  F0, 0,  1,  0,  0),
  /*   76 */  CR( 5,  3,  F1, 0,  1,  0,  0),
  /*   77 */  CR( 5,  3,  F2, 0,  1,  0,  0),
  /* Mode 10 only */
  /*   78 */  CR( 0,  0,  0,  0,  0,  1,  0),
  /* Mode 10 and 11 */
  /*   79 */  CR( 6,  2,  AM, 0,  0,  0,  0),
  /*   80 */  CR( 6,  2,  F0, 0,  1,  0,  0),
  /*   81 */  CR( 6,  2,  F1, 0,  1,  0,  0),
  /*   82 */  CR( 6,  2,  F2, 0,  1,  0,  0),
  /* Opcode 0010: LOAD_2 / 1100: LOAD_C, mode 00 */
  /*   83 */  CR( 6,  2,  AM, 0,  0,  0,  1),
  /*   84 */  CR( 8,  0,  PR, 0,  0,  0,  0),
  /*   85 */  CR( 3,  4,  B0, 0,  0,  0,  0),
  /*   86 */  CR( 5,  3,  F0, 0,  0,  0,  0),
  /*   87 */  CR( 3,  4,  B1, 0,  0,  0,  0),
  /*   88 */  CR( 5,  3,  F1, 0,  0,  0,  0),
  /*   89 */  CR( 3,  4,  B2, 0,  0,  0,  0),
  /*   90 */  CR( 5,  3,  F2, 0,  0,  0,  0),
  /*   91 */  CR( 4,  3,  B3, 0,  0,  0,  0),
  /*   92 */  CR( 6,  2,  F3, 0,  0,  0,  0),
  /*   93 */  CR( 7,  1,  B4, 0,  0,  0,  0),
  /*   94 */  CR( 6,  2,  F4, 0,  0,  0,  0),
  /* LOAD_2 only */
  /*   95 */  CR( 5,  0,  IA, 0,  0,  0,  0),
  /*   96 */  CR( 5,  0,  IP, 0,  0,  0,  0),
  /* LOAD_2, LOAD_C mode 10 */
  /*   97 */  CR( 6,  2,  AM, 0,  0,  0,  1),
  /*   98 */  CR( 8,  0,  PR, 0,  0,  0,  0),
  /*   99 */  CR( 6,  1,  B0, 0,  0,  0,  0),
  /*  100 */  CR( 6,  2,  F0, 0,  0,  0,  0),
  /*  101 */  CR( 6,  1,  B1, 0,  0,  0,  0),
  /*  102 */  CR( 6,  2,  F1, 0,  0,  0,  0),
  /*  103 */  CR( 6,  1,  B2, 0,  0,  0,  0),
  /*  104 */  CR( 6,  2,  F2, 0,  0,  0,  0),
  /*  105 */  CR( 6,  1,  B3, 0,  0,  0,  0),
  /*  106 */  CR( 7,  1,  F3, 0,  0,  0,  0),
  /*  107 */  CR( 8,  0,  B4, 0,  0,  0,  0),
  /*  108 */  CR( 8,  0,  F4, 0,  0,  0,  0),
  /* LOAD_2 only */
  /*  109 */  CR( 5,  0,  IA, 0,  0,  0,  0),
  /*  110 */  CR( 5,  0,  IP, 0,  0,  0,  0),
  /* OPCODE 1101: DELTA_D, mode 00 and 01 */
  /*  111 */  CR( 4,  2,  AM, 1,  0,  0,  0),
  /*  112 */  CR( 5,  0,  PR, 1,  0,  0,  0),
  /*  113 */  CR( 3,  3,  B3, 1,  0,  0,  0),
  /*  114 */  CR( 4,  2,  F3, 1,  0,  0,  0),
  /*  115 */  CR( 4,  1,  B4, 1,  0,  0,  0),
  /*  116 */  CR( 4,  2,  F4, 1,  0,  0,  0),
  /* Mode 01 only */
  /*  117 */  CR( 5,  0,  B5, 1,  0,  0,  0),
  /*  118 */  CR( 5,  0,  F5, 1,  0,  0,  0),
  /* Mode 10 and 11 */
  /*  119 */  CR( 4,  2,  AM, 1,  0,  0,  0),
  /*  120 */  CR( 5,  0,  PR, 1,  0,  0,  0),
  /*  121 */  CR( 4,  1,  B3, 1,  0,  0,  0),
  /*  122 */  CR( 5,  1,  F3, 1,  0,  0,  0),
  /*  123 */  CR( 5,  0,  B4, 1,  0,  0,  0),
  /*  124 */  CR( 5,  0,  F4, 1,  0,  0,  0),
  /* Mode 11 only */
  /*  125 */  CR( 5,  0,  B5, 1,  0,  0,  0),
  /*  126 */  CR( 5,  0,  F5, 1,  0,  0,  0),
  /* OPCODE 1110: LOAD_E */
  /*  127 */  CR( 6,  2,  AM, 0,  0,  0,  0),
  /*  128 */  CR( 8,  0,  PR, 0,  0,  0,  0),
  /* Opcode 0010: LOAD_2 / 1100: LOAD_C, mode 01 */
  /*  129 */  CR( 6,  2,  AM, 0,  0,  0,  1),
  /*  130 */  CR( 8,  0,  PR, 0,  0,  0,  0),
  /*  131 */  CR( 3,  4,  B0, 0,  0,  0,  0),
  /*  132 */  CR( 5,  3,  F0, 0,  0,  0,  0),
  /*  133 */  CR( 3,  4,  B1, 0,  0,  0,  0),
  /*  134 */  CR( 5,  3,  F1, 0,  0,  0,  0),
  /*  135 */  CR( 3,  4,  B2, 0,  0,  0,  0),
  /*  136 */  CR( 5,  3,  F2, 0,  0,  0,  0),
  /*  137 */  CR( 4,  3,  B3, 0,  0,  0,  0),
  /*  138 */  CR( 6,  2,  F3, 0,  0,  0,  0),
  /*  139 */  CR( 7,  1,  B4, 0,  0,  0,  0),
  /*  140 */  CR( 6,  2,  F4, 0,  0,  0,  0),
  /*  141 */  CR( 8,  0,  B5, 0,  0,  0,  0),
  /*  142 */  CR( 8,  0,  F5, 0,  0,  0,  0),
  /* LOAD_2 only */
  /*  143 */  CR( 5,  0,  IA, 0,  0,  0,  0),
  /*  144 */  CR( 5,  0,  IP, 0,  0,  0,  0),
  /* LOAD_2, LOAD_C mode 11 */
  /*  145 */  CR( 6,  2,  AM, 0,  0,  0,  1),
  /*  146 */  CR( 8,  0,  PR, 0,  0,  0,  0),
  /*  147 */  CR( 6,  1,  B0, 0,  0,  0,  0),
  /*  148 */  CR( 6,  2,  F0, 0,  0,  0,  0),
  /*  149 */  CR( 6,  1,  B1, 0,  0,  0,  0),
  /*  150 */  CR( 6,  2,  F1, 0,  0,  0,  0),
  /*  151 */  CR( 6,  1,  B2, 0,  0,  0,  0),
  /*  152 */  CR( 6,  2,  F2, 0,  0,  0,  0),
  /*  153 */  CR( 6,  1,  B3, 0,  0,  0,  0),
  /*  154 */  CR( 7,  1,  F3, 0,  0,  0,  0),
  /*  155 */  CR( 8,  0,  B4, 0,  0,  0,  0),
  /*  156 */  CR( 8,  0,  F4, 0,  0,  0,  0),
  /*  157 */  CR( 8,  0,  B5, 0,  0,  0,  0),
  /*  158 */  CR( 8,  0,  F5, 0,  0,  0,  0),
  /* LOAD_2 only */
  /*  159 */  CR( 5,  0,  IA, 0,  0,  0,  0),
  /*  160 */  CR( 5,  0,  IP, 0,  0,  0,  0),
  /* Opcode 0011: SETMSB_3 / 0101: SETMSB_5, mode 00 only */
  /*  161 */  CR( 0,  0,  0,  0,  0,  1,  0),
  /* Mode 00 and 01 */
  /*  162 */  CR( 6,  2,  AM, 0,  0,  0,  0),
  /*  163 */  CR( 8,  0,  PR, 0,  0,  0,  0),
  /*  164 */  CR( 5,  3,  F0, 0,  1,  0,  0),
  /*  165 */  CR( 5,  3,  F1, 0,  1,  0,  0),
  /*  166 */  CR( 5,  3,  F2, 0,  1,  0,  0),
  /* SETMSB_3 only */
  /*  167 */  CR( 5,  0,  IA, 0,  0,  0,  0),
  /*  168 */  CR( 5,  0,  IP, 0,  0,  0,  0),
  /* Mode 10 only */
  /*  169 */  CR( 0,  0,  0,  0,  0,  1,  0),
  /* Mode 10 and 11 */
  /*  170 */  CR( 6,  2,  AM, 0,  0,  0,  0),
  /*  171 */  CR( 8,  0,  PR, 0,  0,  0,  0),
  /*  172 */  CR( 6,  2,  F0, 0,  1,  0,  0),
  /*  173 */  CR( 6,  2,  F1, 0,  1,  0,  0),
  /*  174 */  CR( 6,  2,  F2, 0,  1,  0,  0),
  /* SETMSB_3 only */
  /*  175 */  CR( 5,  0,  IA, 0,  0,  0,  0),
  /*  176 */  CR( 5,  0,  IP, 0,  0,  0,  0),
};

static const int16_t sp0256_df_idx[16 * 8] =
{
  /*  OPCODE 0000 */      -1, -1,     -1, -1,     -1, -1,     -1, -1,
  /*  OPCODE 1000 */      -1, -1,     -1, -1,     -1, -1,     -1, -1,
  /*  OPCODE 0100 */      17, 22,     17, 24,     25, 30,     25, 32,
  /*  OPCODE 1100 */      83, 94,     129,142,    97, 108,    145,158,
  /*  OPCODE 0010 */      83, 96,     129,144,    97, 110,    145,160,
  /*  OPCODE 1010 */      73, 77,     74, 77,     78, 82,     79, 82,
  /*  OPCODE 0110 */      33, 36,     34, 37,     38, 41,     39, 42,
  /*  OPCODE 1110 */      127,128,    127,128,    127,128,    127,128,
  /*  OPCODE 0001 */      1,  14,     1,  16,     1,  14,     1,  16,
  /*  OPCODE 1001 */      45, 56,     45, 58,     59, 70,     59, 72,
  /*  OPCODE 0101 */      161,166,    162,166,    169,174,    170,174,
  /*  OPCODE 1101 */      111,116,    111,118,    119,124,    119,126,
  /*  OPCODE 0011 */      161,168,    162,168,    169,176,    170,176,
  /*  OPCODE 1011 */      -1, -1,     -1, -1,     -1, -1,     -1, -1,
  /*  OPCODE 0111 */      -1, -1,     -1, -1,     -1, -1,     -1, -1,
  /*  OPCODE 1111 */      0,  0,      0,  0,      0,  0,      0,  0
};

/* BITREV32 -- Bit-reverse a 32-bit number. */
static inline uint32_t bitrev32(uint32_t val)
{
  val = ((val & 0xFFFF0000) >> 16) | ((val & 0x0000FFFF) << 16);
  val = ((val & 0xFF00FF00) >>  8) | ((val & 0x00FF00FF) <<  8);
  val = ((val & 0xF0F0F0F0) >>  4) | ((val & 0x0F0F0F0F) <<  4);
  val = ((val & 0xCCCCCCCC) >>  2) | ((val & 0x33333333) <<  2);
  val = ((val & 0xAAAAAAAA) >>  1) | ((val & 0x55555555) <<  1);
  return val;
}

/* Octet de la carte mémoire du SP0256 : ROM interne de l'AL2 à $1000-$17FF, le reste vide. */
static inline uint32_t RomB(const uint8_t *rom, uint32_t a)
{
  a &= 0xFFFF;
  return (a >= 0x1000 && a < 0x1800) ? rom[a - 0x1000] : 0u;
}

/* SP0256_GETB -- Get up to 8 bits at the current PC. */
static uint32_t Getb(Sp0256 &s, const uint8_t *rom, int len)
{
  const uint32_t d0 = RomB(rom, (uint32_t)s.pc >> 3);
  const uint32_t d1 = RomB(rom, (uint32_t)(s.pc + 8) >> 3);
  uint32_t data = ((d1 << 8) | d0) >> (s.pc & 7);
  s.pc += len;
  data &= ((1u << len) - 1);
  return data;
}

/* ======================================================================== */
/*  SP0256_MICRO -- Emulate the microsequencer in the SP0256. Executes      */
/*  instructions either until the repeat count != 0 or the sequencer gets  */
/*  halted by a RTS to 0.                                                   */
/* ======================================================================== */
static void Micro(Sp0256 &s, const uint8_t *rom)
{
  while (s.rpt <= 0)
  {
    /* If the CPU is halted, see if we have a new command pending in the Address LoaD buffer. */
    if (s.halted && !s.lrq)
    {
      s.pc     = s.ald | (0x1000 << 3);
      s.halted = 0;
      s.lrq    = 1;
      s.ald    = 0;
      for (int i = 0; i < 16; i++) s.r[i] = 0;
    }
    /* If we're still halted, do nothing. */
    if (s.halted)
    {
      s.rpt = 1;
      s.lrq = 1;
      s.ald = 0;
      for (int i = 0; i < 16; i++) s.r[i] = 0;
      s.sby = 1;
      return;
    }
    /* Fetch the first 8 bits of the opcode: immed4 followed by opcode. */
    const uint8_t immed4 = (uint8_t)Getb(s, rom, 4);
    const uint8_t opcode = (uint8_t)Getb(s, rom, 4);
    int repeat = 0, ctrl_xfer = 0;
    switch (opcode)
    {
      case 0x0:                                                 /* RTS / SETPAGE */
        if (immed4) s.page = bitrev32(immed4) >> 13;
        else
        {
          const uint32_t btrg = (uint32_t)s.stack;
          s.stack = 0;
          if (!btrg) { s.halted = 1; s.pc = 0; ctrl_xfer = 1; }
          else { s.pc = (int32_t)btrg; ctrl_xfer = 1; }
        }
        break;
      case 0xE: case 0xD:                                       /* JMP / JSR */
      {
        const uint32_t btrg = s.page | (bitrev32(immed4) >> 17) | (bitrev32(Getb(s, rom, 8)) >> 21);
        ctrl_xfer = 1;
        if (opcode == 0xD) s.stack = (s.pc + 7) & ~7;
        s.pc = (int32_t)btrg;
        break;
      }
      case 0x1:                                                 /* SETMODE */
        s.mode = ((immed4 & 8) >> 2) | (immed4 & 4) | ((immed4 & 3) << 4);
        break;
      default:                                                  /* LOADALL ... PAUSE */
        repeat = immed4 | (s.mode & 0x30);
        break;
    }
    if (opcode != 1) s.mode &= 0xF;
    if (ctrl_xfer) continue;                                    /* pas de FIFO (SPB640) ici */
    if (!repeat) continue;

    s.rpt = repeat + 1;
    int i = (opcode << 3) | (s.mode & 6);
    const int idx0 = sp0256_df_idx[i++];
    const int idx1 = sp0256_df_idx[i];
    if (idx0 < 0 || idx1 < idx0) { s.halted = 1; s.rpt = 0; continue; }   // impossible avec une vraie ROM

    for (i = idx0; i <= idx1; i++)
    {
      const uint16_t cr = sp0256_datafmt[i];
      const int len = CR_LEN(cr), shf = CR_SHF(cr), prm = CR_PRM(cr);
      const int clra = cr & CR_CLRA, clr5 = cr & CR_CLR5, delta = cr & CR_DELTA, field = cr & CR_FIELD;
      int8_t value = 0;
      if (clra) { for (int j = 0; j < 16; j++) s.r[j] = 0; s.silent = 1; }
      if (clr5) s.r[B5] = s.r[F5] = 0;
      if (len) value = (int8_t)Getb(s, rom, len);
      else continue;
      if (delta) { if (value & (1 << (len - 1))) value |= -1 << len; }   /* Sign extend */
      if (shf) value = (int8_t)(value << shf);
      s.silent = 0;
      if (field)
      {
        s.r[prm] &= ~(~0 << shf);                               /* Clear the old bits.    */
        s.r[prm] |= value;                                      /* Merge in the new bits. */
        continue;
      }
      if (delta) { s.r[prm] += value; continue; }
      s.r[prm] = value;
    }
    /* Special case: Set PAUSE's equivalent period. */
    if (opcode == 0xF) { s.silent = 1; s.r[1] = PER_PAUSE; }
    Lpc_Regdec(s);
    break;
  }
}

/* Équivalent de sound_stream_update (sans le tampon intermédiaire de MAME). */
SP_HOT void Sp_Render(Sp0256 &s, const uint8_t *rom, int16_t *out, int n)
{
  int done = 0, stall = 0;
  while (done < n)
  {
    if (s.rpt <= 0) Micro(s, rom);
    if (s.silent && s.rpt <= 0) { out[done++] = 0; continue; }
    const int k = Lpc_Update(s, n - done, out + done);
    done += k;
    if (k) stall = 0;
    else if (++stall > 4) { out[done++] = 0; stall = 0; }       // garde-fou (aucun cas connu)
  }
}
