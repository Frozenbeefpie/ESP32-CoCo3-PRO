// (C) 2026 Luc Dion
// ===========================================================================
// essound.cpp — carte de son émulée ESP SOUND (voir essound.h et la
// spécification ESP SOUND v0.2). Écrit pour l'ESP32-CoCo3-Pro.
//   Coeur 1 (CPU émulé)  : Es_Write / Es_Read : analyse des commandes, file
//                          de réponses, minuteries de l'OPL2, évènements
//                          horodatés vers la tâche audio.
//   Coeur 0, tâche audio : Es_Render : applique les évènements à leur heure,
//                          8 voix (effets ou échantillons) + FM (esfm 48 kHz),
//                          limiteur doux.
//   Coeur 0, « EsFx »    : calcule les effets sfxr (SFX DEFINE / PRESET) une
//                          fois, en tâche de fond (priorité 1, comme la vidéo) ;
//                          lit les fichiers (disquette montée, dossier SD
//                          /ESP-SOUND) ; libère les tampons remplacés.
// ===========================================================================
#include "essound.h"
#include "esfm.h"
#include "esmod.h"
#include "essp0256.h"
#include "sfxr.h"
#include "audio.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef ESP_PLATFORM
#pragma GCC optimize ("O2")
#include <Arduino.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gime.h"
static void *Es_Ps(size_t n) { void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); return p ? p : malloc(n); }
static bool s_fm_internal = false;
static void *Es_In(size_t n) { if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= n + 16384u) { void *p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); if (p) { s_fm_internal = true; return p; } } s_fm_internal = false; return Es_Ps(n); }
static size_t Es_FreePs(void) { return heap_caps_get_free_size(MALLOC_CAP_SPIRAM); }
static void *Es_Big(size_t n, size_t keep = 256u * 1024u) { if (Es_FreePs() < n + keep) return nullptr; return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
static void  Es_Free(void *p) { heap_caps_free(p); }
static uint32_t Es_Ms(void) { return millis(); }
static uint8_t *Es_SioAlloc(uint32_t &n, bool &intl)
{
  if (heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) >= 4096u + 8192u &&
      heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) >= 4096u + 12288u)
  { uint8_t *p = (uint8_t *)heap_caps_malloc(4096u, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL); if (p) { n = 4096u; intl = true; return p; } }
  intl = false; n = 16384u; return (uint8_t *)heap_caps_aligned_alloc(64u, 16384u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
static void Es_Prio(UBaseType_t p) { vTaskPrioritySet(nullptr, p); }
static void Es_Sleep(int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
#include <unistd.h>
static size_t Stm_Raw(FILE *f, void *d, size_t n) { const ssize_t r = read(fileno(f), d, n); return r > 0 ? (size_t)r : 0u; }
static void   Stm_RawSeek(FILE *f, uint32_t pos) { lseek(fileno(f), (off_t)pos, SEEK_SET); }
extern bool Disk_ReadSector(uint8_t drv, uint8_t track, uint8_t side, uint8_t sector, uint8_t *buf);
extern void Sd_Lock(void);
extern void Sd_Unlock(void);
extern bool SD_MMC_MountOK;
#define ES_SD_DIR "/sdcard/ESP-SOUND/"
#include "esp_timer.h"
static uint32_t Es_Us(void) { return (uint32_t)esp_timer_get_time(); }
#include "esp_attr.h"
#define ES_DRAM DRAM_ATTR
#define ES_HOT IRAM_ATTR
#include "mp3dec.h"
static HMP3Decoder s_hmp3 = nullptr;
uint32_t g_mp3_int = 0, g_mp3_ps = 0;
static void Es_Mp3New(void)
{
  if (s_hmp3) { MP3FreeDecoder(s_hmp3); s_hmp3 = nullptr; }
  const size_t i0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), p0 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  const bool room = i0 >= 48u * 1024u && heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= 10u * 1024u;
  if (room) heap_caps_malloc_extmem_enable(16384u);
  s_hmp3 = MP3InitDecoder();
  if (room) heap_caps_malloc_extmem_enable(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL);
  const size_t i1 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), p1 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  g_mp3_int = i0 > i1 ? (uint32_t)(i0 - i1) : 0u; g_mp3_ps = p0 > p1 ? (uint32_t)(p0 - p1) : 0u;
}
bool Es_Mp3Init(void) { if (!s_hmp3) Es_Mp3New(); return s_hmp3 != nullptr; }
void Es_Mp3Reset(void) { if (s_hmp3) Es_Mp3New(); }
int Es_Mp3Frame(const uint8_t *in, int n, int16_t *pcm, int *used, int *ch, int *rate, int *kbps)
{
  *used = 0;
  if (!s_hmp3) return -1;
  const int off = MP3FindSyncWord((unsigned char *)in, n);
  if (off < 0) { *used = n > 3 ? n - 3 : 0; return -1; }
  unsigned char *p = (unsigned char *)in + off; int left = n - off;
  const int e = MP3Decode(s_hmp3, &p, &left, pcm, 0);
  if (e == ERR_MP3_INDATA_UNDERFLOW) { *used = off; return -1; }
  if (e == ERR_MP3_MAINDATA_UNDERFLOW) { *used = (int)(p - in); if (*used <= off) *used = off + 1; return 0; }
  if (e) { *used = off + 1; return 0; }
  MP3FrameInfo fi; MP3GetLastFrameInfo(s_hmp3, &fi);
  *used = (int)(p - in); *ch = fi.nChans; *rate = fi.samprate; *kbps = fi.bitrate / 1000;
  return fi.nChans ? fi.outputSamps / fi.nChans : 0;
}
#else
extern bool Disk_ReadSector(uint8_t drv, uint8_t track, uint8_t side, uint8_t sector, uint8_t *buf);
extern uint8_t *gime_ram_ptr(void);
extern uint32_t gime_ram_size(void);
extern uint8_t gime_peek(uint16_t address);
static void Sd_Lock(void) {}
static void Sd_Unlock(void) {}
static bool SD_MMC_MountOK = true;
#define ES_SD_DIR "ESP-SOUND/"
size_t g_es_bench_free = 64u * 1024u * 1024u;
static size_t Es_FreePs(void) { return g_es_bench_free; }
static void *Es_Big(size_t n, size_t keep = 256u * 1024u) { if (Es_FreePs() < n + keep) return nullptr; return malloc(n); }
static void *Es_Ps(size_t n) { return malloc(n); }
static bool s_fm_internal = false;
static void *Es_In(size_t n) { s_fm_internal = true; return malloc(n); }
static void  Es_Free(void *p) { free(p); }
static uint32_t Es_Ms(void) { return 0; }
static uint8_t *Es_SioAlloc(uint32_t &n, bool &intl) { n = 4096u; intl = false; return (uint8_t *)malloc(n); }
static void Es_Prio(int) {}
static void Es_Sleep(int) {}
static size_t Stm_Raw(FILE *f, void *d, size_t n) { return fread(d, 1, n, f); }
static void   Stm_RawSeek(FILE *f, uint32_t pos) { fseek(f, (long)pos, SEEK_SET); }
static uint32_t Es_Us(void) { return 0; }
#define ES_HOT
#define ES_DRAM
bool Es_Mp3Init(void);
void Es_Mp3Reset(void);
int  Es_Mp3Frame(const uint8_t *in, int n, int16_t *pcm, int *used, int *ch, int *rate, int *kbps);
#endif

#ifndef ESP_PLATFORM
void Es_AudioHouseNow(void);
#endif
namespace {
const int     ES_VOICES = 8, ES_FX = 64;
const uint32_t FX_RATE = 22050, FX_MAX = 22050u * 3u;
const uint32_t FX_MEM_MAX = 1024u * 1024u;
const uint32_t TICKS_US = 14318180u / 1000000u;
const int     ES_SMP = 32;
const uint32_t SMP_MEM_MAX = 255u * 16384u;
const uint32_t SMP_KEEP = 256u * 1024u;
const uint32_t SMP_RATE_MIN = 1000, SMP_RATE_MAX = 48000;
const uint32_t SMP_RATE_LOW = 5000;
enum : uint8_t { EV_OPL = 1, EV_PLAY, EV_STOP, EV_SET, EV_PITCH, EV_MASTER, EV_GROUP, EV_RESET, EV_OPLRESET, EV_SPLAY, EV_STM, EV_MUS, EV_FADE, EV_DUCK, EV_MARK, EV_ECHO, EV_ECHOL, EV_REV, EV_SEND, EV_FMRATE, EV_MODSET, EV_MODJMP, EV_SPK, EV_SPSET, EV_SPSTOP, EV_SAY, EV_MODVOL, EV_MODTEMPO, EV_MODPITCH, EV_MODQJ };
enum : uint8_t { ER_UNK = 1, ER_RANGE = 2, ER_MEM = 3, ER_NOFILE = 4, ER_EMPTY = 5, ER_FORMAT = 6, ER_ABSENT = 7, ER_BUSY = 8 };

volatile bool s_present = false;
volatile uint8_t s_outvol = 100;
struct EsEv { uint32_t t; uint8_t ty, a, b, c, d; };
#define EV_N 1024u
EsEv *s_ev = nullptr;
volatile uint32_t s_evh = 0, s_evt = 0;
volatile uint32_t s_ev_drop = 0;

struct FxDesc { uint8_t preset, kind, seed; uint8_t b[24]; };
FxDesc *s_fxd = nullptr;
bool   s_fxdef[ES_FX];
volatile uint16_t s_fxgen[ES_FX];
int32_t *volatile s_fxbuf[ES_FX];
volatile uint32_t s_jobs[2] = { 0, 0 };
volatile bool s_job_freeall = false;
volatile uint32_t s_fx_mem = 0, s_fx_renders = 0, s_fx_last_ms = 0, s_fx_worst_ms = 0;
int32_t *volatile s_retire = nullptr; volatile bool s_retire_all = false;
volatile uint32_t s_retire_ack = 0, s_retire_req = 0;

volatile uint8_t s_err = 0, s_errcmd = 0;
volatile bool s_errbit = false;
volatile uint8_t s_vact = 0;
struct EsEvt { uint8_t c, a, b; };
#define EVQ_N 32u
EsEvt s_evq[EVQ_N];
volatile uint32_t s_eqh = 0, s_eqt = 0, s_eq_lost = 0;
volatile uint8_t s_evmask = 0;
struct MusP { const int32_t *blk = nullptr; const uint8_t *d = nullptr; uint32_t start = 0, end = 0, pos = 0, spt = 0, hz = 0, loops = 0; uint64_t w = 0; bool on = false, pause = false, loop = false; uint8_t b0[9] = {}; uint8_t kind = 0; };
MusP s_mp;
struct ModBuf { EsMod m; EsModCtl k; int32_t L[128], R[128]; };
ModBuf *s_modb = nullptr;
uint8_t s_mod_sep = 128, s_mod_mute = 0;
struct SpkState { Sp0256 sp; uint8_t q[256]; uint32_t rh, out, frac, step; int16_t prev, cur, buf[16]; uint8_t bn, bp, vol, pan, grp, speed, on, pad; };
SpkState *s_spk = nullptr;
const uint8_t *s_sprom = nullptr;
volatile uint8_t s_sprom_st = 0;
volatile bool s_sprom_req = false;
uint32_t s_spk_in = 0;
volatile uint32_t s_spk_out = 0;
volatile uint8_t s_spk_busy = 0;
inline uint32_t Spk_StepOf(uint8_t sp) { return (uint32_t)((((uint64_t)SP0256_RATE * sp) << 16) / (128u * 48000u)); }
void Spk_Defaults(SpkState &k) { k.vol = 255; k.pan = 128; k.grp = 1; k.speed = 128; k.step = Spk_StepOf(128); }
void Spk_Stop(SpkState &k)
{
  k.out = k.rh; s_spk_out = k.out;
  Sp_Reset(k.sp); k.frac = 0; k.prev = k.cur = 0; k.bn = k.bp = 0; k.on = 0; s_spk_busy = 0;
}
struct SyBank { uint8_t *ix; uint32_t rate, nent, nclip, o_ent, o_key, o_clip, o_dat, size; uint16_t gap[5]; uint8_t kind; char name[32]; char file[28]; };
SyBank s_sy{};
volatile uint8_t s_sy_bkreq = 0xFF, s_sy_bkst = 0;
volatile uint8_t s_sy_voice = 0xFF;
char s_sy_txt[256]; uint16_t s_sy_n = 0;
char s_sy_job[256];
volatile uint8_t s_sy_req = 0, s_sy_take = 0;
volatile uint8_t s_sy_busy = 0, s_sy_miss = 0, s_sy_ok = 0;
volatile uint32_t s_sy_phr = 0, s_sy_ms = 0, s_sy_len = 0;
int32_t *volatile s_sy_b[2] = { nullptr, nullptr };
volatile int16_t s_sy_g[2] = { -1, -1 };
const uint32_t SY_MAXW = 8, SY_MAXTOK = 160, SY_MAXSEC = 15;

volatile uint32_t s_pos_mus_ms = 0, s_pos_stm_ms = 0;
volatile uint8_t s_pos_mst = 0, s_pos_loops = 0;
uint8_t s_es[3] = { 0, 0, 0 }, s_rs[3] = { 0, 0, 0 };
uint8_t s_e_lvl = 0, s_e_fb = 0, s_e_damp = 0, s_e_flags = 0; uint16_t s_e_ms = 0;
uint8_t s_r_lvl = 0, s_r_size = 128, s_r_damp = 128;
#define ECHO_N 32768u
int16_t *volatile s_ebuf = nullptr; int16_t *volatile s_rbuf = nullptr;
ES_DRAM const uint16_t k_rcomb[4] = { 607, 647, 695, 738 }, k_rap[2] = { 303, 240 };
uint32_t Rev_Bytes(void) { uint32_t t = 0; for (auto c : k_rcomb) t += c; for (auto c : k_rap) t += c; return t * 2u; }

uint8_t s_cmd = 0, s_need = 0, s_have = 0, s_par[48];
bool    s_busy = false, s_ignore = false;
uint8_t s_resp[64]; uint8_t s_rh = 0, s_rt = 0;
uint8_t s_opl_addr = 0, s_t1 = 0, s_t2 = 0, s_tmask = 0, s_tflags = 0;
bool    s_t1on = false, s_t2on = false; uint32_t s_t1s = 0, s_t2s = 0;
bool    s_stereo_cap = false;

void Err(uint8_t cmd, uint8_t code) { s_errcmd = cmd; s_err = code; s_errbit = true; }
void Resp(uint8_t v) { const uint8_t h = (uint8_t)((s_rh + 1) & 63); if (h != s_rt) { s_resp[s_rh] = v; s_rh = h; } }
void Ev(uint32_t t, uint8_t ty, uint8_t a = 0, uint8_t b = 0, uint8_t c = 0, uint8_t d = 0)
{
  if (!s_ev) return;
  const uint32_t h = s_evh, nh = (h + 1u) & (EV_N - 1u);
  if (nh == s_evt) { s_ev_drop++; Err(s_cmd, ER_MEM); return; }
  s_ev[h] = EsEv{ t, ty, a, b, c, d };
  __atomic_store_n(&s_evh, nh, __ATOMIC_RELEASE);
}
uint32_t EvFill(void) { return (s_evh - s_evt) & (EV_N - 1u); }
void Job(int fx) { __atomic_fetch_or(&s_jobs[fx >> 5], 1u << (fx & 31), __ATOMIC_ACQ_REL); }
void Worker_Kick(void);

int32_t *volatile s_smp[ES_SMP];
volatile uint32_t s_smp_mem = 0;
inline const int16_t *Smp_Data(const int32_t *b) { return (const int16_t *)(b + 3); }
inline uint32_t Smp_Bytes(uint32_t n) { return n * 2u + 12u; }
uint32_t Smp_Room(void)
{
  const uint32_t used = __atomic_load_n(&s_smp_mem, __ATOMIC_ACQUIRE);
  const size_t fr = Es_FreePs();
  uint32_t room = fr > SMP_KEEP ? (uint32_t)(fr - SMP_KEEP) : 0u;
  if (used + room > SMP_MEM_MAX) room = used < SMP_MEM_MAX ? SMP_MEM_MAX - used : 0u;
  return room;
}
int32_t *Smp_Alloc(uint32_t n, uint32_t rate, uint8_t flags)
{
  if (n < 2 || n > SMP_MEM_MAX / 2u) return nullptr;
  const uint32_t sz = Smp_Bytes(n);
  if (__atomic_load_n(&s_smp_mem, __ATOMIC_ACQUIRE) + sz > SMP_MEM_MAX) return nullptr;
  int32_t *b = (int32_t *)Es_Big(sz, SMP_KEEP);
  if (!b) return nullptr;
  b[0] = (int32_t)n; b[1] = (int32_t)rate; b[2] = flags;
  __atomic_fetch_add(&s_smp_mem, sz, __ATOMIC_ACQ_REL);
  return b;
}
void Smp_Free(int32_t *b) { if (!b) return; __atomic_fetch_sub(&s_smp_mem, Smp_Bytes((uint32_t)b[0]), __ATOMIC_ACQ_REL); Es_Free(b); }
#define OLD_N 64u
int32_t *s_old[OLD_N];
volatile uint32_t s_oh = 0, s_ot = 0, s_old_lost = 0;
void Old_Push(int32_t *b)
{
  if (!b) return;
  const uint32_t h = s_oh, nh = (h + 1u) & (OLD_N - 1u);
  if (nh == s_ot) { s_old_lost++; return; }
  s_old[h] = b; __atomic_store_n(&s_oh, nh, __ATOMIC_RELEASE);
  Worker_Kick();
}
void Smp_InstallCpu(int n, int32_t *b) { Old_Push(__atomic_exchange_n(&s_smp[n], b, __ATOMIC_ACQ_REL)); }

const uint32_t MUS_MAX = 2048u * 1024u;
int32_t *volatile s_mus = nullptr;
volatile bool s_mus_on = false;
int32_t *Mus_Alloc(uint32_t len) { return Smp_Alloc((len + 1u) / 2u + 1u, len, 0); }
void Mus_InstallCpu(int32_t *b) { Old_Push(__atomic_exchange_n(&s_mus, b, __ATOMIC_ACQ_REL)); }
bool s_mupl = false; uint32_t s_mupl_left = 0, s_mupl_pos = 0; int32_t *s_mupl_buf = nullptr;

const int16_t k_ima_step[89] = {
  7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
  107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
  876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
  5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
  27086, 29794, 32767 };
const int8_t k_ima_idx[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
struct Dec { uint8_t fmt = 0; int32_t pred = 0; int idx = 0; int16_t *out = nullptr; uint32_t pos = 0, cap = 0; };
inline void Dec_Nib(Dec &d, uint8_t nib)
{
  const int st = k_ima_step[d.idx];
  int diff = st >> 3;
  if (nib & 4) diff += st;
  if (nib & 2) diff += st >> 1;
  if (nib & 1) diff += st >> 2;
  d.pred += (nib & 8) ? -diff : diff;
  if (d.pred > 32767) d.pred = 32767; else if (d.pred < -32768) d.pred = -32768;
  d.idx += k_ima_idx[nib & 7]; if (d.idx < 0) d.idx = 0; else if (d.idx > 88) d.idx = 88;
  if (d.pos < d.cap) d.out[d.pos++] = (int16_t)d.pred;
}
inline void Dec_Byte(Dec &d, uint8_t v)
{
  switch (d.fmt & 3)
  {
    case 0: if (d.pos < d.cap) d.out[d.pos++] = (int16_t)(((int)v - 128) * 256); break;
    case 1: if (d.pos < d.cap) d.out[d.pos++] = (int16_t)((int8_t)v * 256); break;
    default: Dec_Nib(d, v & 15); Dec_Nib(d, v >> 4); break;
  }
}
inline uint32_t Dec_Count(uint8_t fmt, uint32_t bytes) { return (fmt & 3) == 2 ? bytes * 2u : bytes; }
bool Fmt_Ok(uint8_t fmt) { return (fmt & 3) != 3; }

bool s_upl = false; uint32_t s_upl_left = 0; uint8_t s_upl_n = 0; int32_t *s_upl_buf = nullptr; Dec s_upl_dec;

struct LoadJob { uint8_t src, drive, kind, dest, cmd, flags, vol, pan; char name[44]; uint32_t seek; };
LoadJob s_lj;
volatile uint8_t s_load_st = 0, s_load_res = 0;
uint8_t s_bank[ES_FX * 24]; uint8_t s_bank_n = 0;
volatile uint32_t s_loads = 0, s_load_last_ms = 0, s_load_div = 1;

volatile uint8_t s_stm = 0;
volatile bool    s_stm_stop = false, s_stm_pause = false;
volatile uint8_t s_stm_vol = 255, s_stm_pan = 128;
int16_t *s_ring = nullptr; uint32_t s_rcap = 0;
volatile uint32_t s_rhd = 0, s_rtl = 0;
volatile uint32_t s_stm_rate = 44100, s_stm_under = 0, s_stm_plays = 0;
volatile uint32_t s_stm_gen = 0;
uint32_t s_lpm[8]; volatile uint32_t s_lph = 0, s_lpbase = 0;
void Stm_LoopMark(void) { const uint32_t h = s_lph; s_lpm[h & 7u] = s_rhd; __atomic_store_n(&s_lph, h + 1u, __ATOMIC_RELEASE); }
FILE    *s_sf = nullptr;
char     s_stm_name[44] = "";
uint32_t s_sf_data = 0, s_sf_len = 0, s_sf_left = 0; uint8_t s_sf_ch = 2, s_sf_bits = 16; bool s_sf_loop = false;
uint8_t *s_io = nullptr;
uint8_t *s_sio = nullptr; uint32_t s_sio_n = 0; bool s_sio_int = false;
uint32_t s_sf_pos = 0;
volatile uint32_t s_stm_kbs = 0, s_stm_gap_ms = 0, s_stm_low = 0;
uint32_t s_stm_t0 = 0, s_stm_bytes = 0, s_stm_last = 0; volatile uint32_t s_stm_rd_max = 0;
bool s_sf_mp3 = false;
uint32_t s_mi_n = 0, s_mi_off = 0;
int16_t *s_mpcm = nullptr;
volatile uint32_t s_mp3_kbps = 0, s_mp3_us_max = 0, s_mp3_load = 0, s_mp3_bad = 0;
volatile uint32_t s_mp3_us_min = 0, s_mp3_us_avg = 0;
uint32_t s_mp3_us_acc = 0, s_mp3_n = 0;

int  ParLen(uint8_t c)
{
  switch (c)
  {
    case 0x00: case 0x01: case 0x02: case 0x50: case 0x7F: return 0;
    case 0x03: case 0x13: return 1;
    case 0x04: case 0x15: return 2;
    case 0x11: case 0x14: return 3;
    case 0x12: case 0x21: return 4;
    case 0x10: return 25;
    case 0x20: return 7;
    case 0x22: return 1;
    case 0x24: return 10;
    case 0x30: return 14;
    case 0x31: return 3;
    case 0x32: return 4;
    case 0x33: return 0;
    case 0x34: return 1;
    case 0x35: return 2;
    case 0x40: return 3;
    case 0x41: return 3;
    case 0x42: return 0;
    case 0x43: return 1;
    case 0x44: return 7;
    case 0x45: return 0;
    case 0x46: return 4;
    case 0x47: return 1;
    case 0x48: return 2;
    case 0x49: return 3;
    case 0x60: case 0x61: case 0x65: return 4;
    case 0x62: return 1;
    case 0x66: return 6;
    case 0x67: case 0x68: return 3;
    case 0x69: return 1;
    case 0x6A: case 0x6B: return 2;
    case 0x6C: return 1;
    case 0x6D: return 4;
    case 0x6E: case 0x6F: return 0;
    case 0x63: case 0x64: return 0;
    case 0x70: return 1;
    case 0x71: return 3;
    case 0x72: return 1;
    case 0x73: return 0;
    default: return -1;
  }
}
void CardReset(uint32_t t)
{
  for (int i = 0; i < ES_FX; i++) { s_fxdef[i] = false; s_fxgen[i]++; }
  s_jobs[0] = s_jobs[1] = 0;
  s_job_freeall = true;
  s_t1on = s_t2on = false; s_tflags = 0; s_tmask = 0;
  if (s_upl_buf) { Smp_Free(s_upl_buf); s_upl_buf = nullptr; }
  s_upl = false;
  if (s_mupl_buf) { Smp_Free(s_mupl_buf); s_mupl_buf = nullptr; }
  s_mupl = false; s_mus_on = false;
  s_mod_sep = 128; s_mod_mute = 0;
  s_sy_n = 0;
  if (s_sprom_st != 1) { s_sprom_st = 0; s_sprom_req = true; }
  Mus_InstallCpu(nullptr);
  for (int i = 0; i < ES_SMP; i++) Smp_InstallCpu(i, nullptr);
  if (s_stm) s_stm_stop = true;
  s_evmask = 0; s_eqt = s_eqh;
  Ev(t, EV_RESET);
  Worker_Kick();
}
void Exec(uint32_t t)
{
  const uint8_t *p = s_par;
  switch (s_cmd)
  {
    case 0x00: break;
    case 0x01:
    {
#ifdef ESP_PLATFORM
      s_stereo_cap = Audio_IsStereo();
#endif
      const uint16_t caps = (uint16_t)(0x01FFu |    (s_stereo_cap ? 0x0200u : 0u) | (s_sprom_st == 1 ? 0x0400u : 0u) | 0x0800u | 0x1000u);
      const uint32_t blk = (__atomic_load_n(&s_smp_mem, __ATOMIC_ACQUIRE) + Smp_Room()) / 16384u;
      Resp('E'); Resp('S'); Resp(1); Resp(1); Resp((uint8_t)(caps >> 8)); Resp((uint8_t)caps); Resp(ES_VOICES); Resp((uint8_t)(blk > 255 ? 255 : blk));
      break;
    }
    case 0x02: CardReset(t); break;
    case 0x03: Ev(t, EV_MASTER, p[0]); break;
    case 0x04: if (p[0] > 2) Err(s_cmd, ER_RANGE); else Ev(t, EV_GROUP, p[0], p[1]); break;
    case 0x10: case 0x11:
    {
      const uint8_t fx = p[0];
      if (fx >= ES_FX || (s_cmd == 0x11 && p[1] > 7)) { Err(s_cmd, ER_RANGE); break; }
      FxDesc &d = s_fxd[fx];
      d.preset = s_cmd == 0x11;
      if (d.preset) { d.kind = p[1]; d.seed = p[2]; } else memcpy(d.b, p + 1, 24);
      s_fxdef[fx] = true;
      s_fxgen[fx]++;
      Job(fx); Worker_Kick();
      break;
    }
    case 0x12:
      if (p[0] >= ES_FX || !s_fxdef[p[0]] || (p[1] >= ES_VOICES && p[1] != 0xFF)) { Err(s_cmd, ER_RANGE); break; }
      Ev(t, EV_PLAY, p[0], p[1], p[2], p[3]);
      break;
    case 0x13: if (p[0] >= ES_VOICES && p[0] != 0xFF) Err(s_cmd, ER_RANGE); else Ev(t, EV_STOP, p[0]); break;
    case 0x14: if (p[0] >= ES_VOICES) Err(s_cmd, ER_RANGE); else Ev(t, EV_SET, p[0], p[1], p[2]); break;
    case 0x15:
    {
      const int8_t st = (int8_t)p[1];
      if (p[0] >= ES_VOICES || st < -24 || st > 24) Err(s_cmd, ER_RANGE); else Ev(t, EV_PITCH, p[0], p[1]);
      break;
    }
    case 0x20:
    case 0x24:
    {
      const uint8_t fmt = p[1];
      const uint32_t rate = (uint32_t)p[2] << 8 | p[3];
      const uint32_t len = s_cmd == 0x20 ? ((uint32_t)p[4] << 16 | (uint32_t)p[5] << 8 | p[6])
                                         : ((uint32_t)p[7] << 16 | (uint32_t)p[8] << 8 | p[9]);
      if (p[0] >= ES_SMP || !Fmt_Ok(fmt) || rate < SMP_RATE_MIN || rate > SMP_RATE_MAX || !len) { Err(s_cmd, ER_RANGE); if (s_cmd == 0x20) s_ignore = true; break; }
      const uint32_t ns = Dec_Count(fmt, len);
      int32_t *b = Smp_Alloc(ns < 2 ? 2 : ns, rate, fmt & 0x80);
      if (!b) { Err(s_cmd, ER_MEM); if (s_cmd == 0x20) s_ignore = true; break; }
      Dec d; d.fmt = fmt; d.out = (int16_t *)(b + 3); d.cap = (uint32_t)b[0];
      if (ns < 2) d.out[1] = 0;
      if (s_cmd == 0x20)
      {
        s_upl_dec = d; s_upl_buf = b; s_upl_left = len; s_upl_n = p[0]; s_upl = true; s_busy = true;
        break;
      }
      const uint32_t a = (uint32_t)p[4] << 16 | (uint32_t)p[5] << 8 | p[6];
      if (fmt & 0x40)
        for (uint32_t i = 0; i < len; i++) Dec_Byte(d, gime_peek((uint16_t)(a + i)));
      else
      {
        const uint8_t *ram = gime_ram_ptr(); const uint32_t m = gime_ram_size() - 1u;
        for (uint32_t i = 0; i < len; i++) Dec_Byte(d, ram[(a + i) & m]);
      }
      Smp_InstallCpu(p[0], b);
      break;
    }
    case 0x21:
      if (p[0] >= ES_SMP || !s_smp[p[0]] || (p[1] >= ES_VOICES && p[1] != 0xFF)) { Err(s_cmd, ER_RANGE); break; }
      Ev(t, EV_SPLAY, p[0], p[1], p[2], p[3]);
      break;
    case 0x22:
      if (p[0] == 0xFF) { for (int i = 0; i < ES_SMP; i++) Smp_InstallCpu(i, nullptr); }
      else if (p[0] >= ES_SMP) Err(s_cmd, ER_RANGE);
      else Smp_InstallCpu(p[0], nullptr);
      break;
    case 0x40:
    case 0x44:
    {
      const bool up = s_cmd == 0x40;
      const uint32_t len = up ? ((uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]) : ((uint32_t)p[4] << 16 | (uint32_t)p[5] << 8 | p[6]);
      if (len < 4 || len > MUS_MAX) { Err(s_cmd, ER_RANGE); if (up) s_ignore = true; break; }
      int32_t *b = Mus_Alloc(len);
      if (!b) { Err(s_cmd, ER_MEM); if (up) s_ignore = true; break; }
      if (up) { s_mupl_buf = b; s_mupl_left = len; s_mupl_pos = 0; s_mupl = true; s_busy = true; break; }
      uint8_t *d = (uint8_t *)(b + 3);
      const uint32_t a = (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
      if (p[0] & 0x40) for (uint32_t i = 0; i < len; i++) d[i] = gime_peek((uint16_t)(a + i));
      else { const uint8_t *ram = gime_ram_ptr(); const uint32_t m = gime_ram_size() - 1u; for (uint32_t i = 0; i < len; i++) d[i] = ram[(a + i) & m]; }
      Mus_InstallCpu(b);
      break;
    }
    case 0x41:
    {
      uint32_t hz = (uint32_t)p[1] << 8 | p[2];
      if (!hz) hz = 560;
      if (!__atomic_load_n(&s_mus, __ATOMIC_ACQUIRE) || hz < 10 || hz > 10000) { Err(s_cmd, ER_RANGE); break; }
      s_mus_on = true;
      Ev(t, EV_MUS, 1, p[0], (uint8_t)(hz >> 8), (uint8_t)hz);
      break;
    }
    case 0x42: Ev(t, EV_MUS, 0); break;
    case 0x45: s_mus_on = false; Mus_InstallCpu(nullptr); break;
    case 0x43: Ev(t, EV_MUS, 2, p[0] & 1); break;
    case 0x46: if (p[0] >= ESMOD_CH && p[0] != 0xFF) Err(s_cmd, ER_RANGE); else Ev(t, EV_MODVOL, p[0], p[1], p[2], p[3]); break;
    case 0x47: if (p[0] < 25) Err(s_cmd, ER_RANGE); else Ev(t, EV_MODTEMPO, p[0]); break;
    case 0x48:
      if ((int8_t)p[0] < -24 || (int8_t)p[0] > 24 || (int8_t)p[1] < -99 || (int8_t)p[1] > 99) Err(s_cmd, ER_RANGE);
      else Ev(t, EV_MODPITCH, p[0], p[1]);
      break;
    case 0x49: if (p[0] > 64 && p[0] != 0xFF) Err(s_cmd, ER_RANGE); else Ev(t, EV_MODQJ, p[0], p[1], p[2]); break;
    case 0x33: s_stm_stop = true; Worker_Kick(); break;
    case 0x34: Ev(t, EV_STM, 0, p[0] & 1); break;
    case 0x35: Ev(t, EV_STM, 1, p[0], p[1]); break;
    case 0x30:
    case 0x31:
    case 0x32:
    {
      if (s_load_st) { Err(s_cmd, ER_BUSY); Resp(ER_BUSY); break; }
      LoadJob &j = s_lj;
      j.cmd = s_cmd; j.seek = 0;
      if (s_cmd == 0x32)
      {
        j.src = 1; j.drive = 0; j.kind = 3; j.dest = 0; j.flags = p[0]; j.vol = p[1]; j.pan = p[2];
        const uint8_t n = p[3];
        bool ok = true;
        for (int i = 0; i < n; i++)
        {
          const char c = (char)p[4 + i];
          ok &= (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '/';
          j.name[i] = c;
        }
        j.name[n] = 0;
        if (!ok || j.name[0] == '/' || strstr(j.name, "..")) { Err(s_cmd, ER_RANGE); Resp(ER_RANGE); break; }
        __atomic_store_n(&s_load_st, 1, __ATOMIC_RELEASE);
        Worker_Kick();
        break;
      }
      if (s_cmd == 0x30)
      {
        j.src = 0; j.drive = p[0]; j.kind = p[1]; j.dest = p[2];
        for (int i = 0; i < 11; i++) { uint8_t c = p[3 + i]; if (c >= 'a' && c <= 'z') c -= 32; if (c < 32) c = ' '; j.name[i] = (char)c; }
        j.name[11] = 0;
        if (j.drive > 3) { Err(s_cmd, ER_RANGE); Resp(ER_RANGE); break; }
      }
      else
      {
        j.src = 1; j.drive = 0; j.kind = p[0]; j.dest = p[1];
        const uint8_t n = p[2];
        bool ok = true;
        for (int i = 0; i < n; i++)
        {
          const char c = (char)p[3 + i];
          ok &= (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '/';
          j.name[i] = c;
        }
        j.name[n] = 0;
        if (!ok || j.name[0] == '/' || strstr(j.name, "..")) { Err(s_cmd, ER_RANGE); Resp(ER_RANGE); break; }
      }
      if (j.kind > 2 || (j.kind == 0 && j.dest >= ES_FX) || (j.kind == 1 && j.dest >= ES_SMP)) { Err(s_cmd, ER_RANGE); Resp(ER_RANGE); break; }
      __atomic_store_n(&s_load_st, 1, __ATOMIC_RELEASE);
      Worker_Kick();
      break;
    }
    case 0x50: s_t1on = s_t2on = false; s_tflags = 0; s_tmask = 0; Ev(t, EV_OPLRESET); break;
    case 0x60:
    {
      const uint8_t tg = p[0] & 0x7F;
      if (tg > 7 && !(tg >= 0x10 && tg < 0x10 + ES_VOICES)) Err(s_cmd, ER_RANGE); else Ev(t, EV_FADE, p[0], p[1], p[2], p[3]);
      break;
    }
    case 0x61: Ev(t, EV_DUCK, p[0], p[1], p[2], p[3]); break;
    case 0x62: s_evmask = p[0]; s_eqt = s_eqh; break;
    case 0x63:
    {
      const uint32_t tl = s_eqt;
      if (tl == __atomic_load_n(&s_eqh, __ATOMIC_ACQUIRE)) { Resp(0); Resp(0); Resp(0); break; }
      const EsEvt e = s_evq[tl & (EVQ_N - 1u)];
      __atomic_store_n(&s_eqt, tl + 1u, __ATOMIC_RELEASE);
      Resp(e.c); Resp(e.a); Resp(e.b);
      break;
    }
    case 0x64:
    {
      const uint32_t mm = s_pos_mus_ms > 0xFFFFFFu ? 0xFFFFFFu : s_pos_mus_ms, sm = s_pos_stm_ms > 0xFFFFFFu ? 0xFFFFFFu : s_pos_stm_ms;
      Resp(s_pos_mst); Resp((uint8_t)(mm >> 16)); Resp((uint8_t)(mm >> 8)); Resp((uint8_t)mm); Resp(s_pos_loops);
      Resp((uint8_t)(sm >> 16)); Resp((uint8_t)(sm >> 8)); Resp((uint8_t)sm);
      const bool md = s_modb && s_mp.on && s_mp.kind == 1;
      Resp(md ? s_modb->m.ord : 0); Resp(md ? s_modb->m.row : 0);
      break;
    }
    case 0x65: if ((p[0] & 0x18) == 0x10) Err(s_cmd, ER_RANGE); else Ev(t, EV_MARK, p[0], p[1], p[2], p[3]); break;
    case 0x66:
    {
      const uint32_t ms = (uint32_t)p[0] << 8 | p[1];
      if (ms > 1000) { Err(s_cmd, ER_RANGE); break; }
      if (ms && p[4] && !s_ebuf) { int16_t *b = (int16_t *)Es_Ps(ECHO_N * 4u); if (!b) { Err(s_cmd, ER_MEM); break; } __atomic_store_n(&s_ebuf, b, __ATOMIC_RELEASE); }
      Ev(t, EV_ECHO, p[0], p[1], p[2], p[3]); Ev(t, EV_ECHOL, p[4], p[5]);
      break;
    }
    case 0x67:
      if (p[2] && !s_rbuf) { int16_t *b = (int16_t *)Es_Ps(Rev_Bytes()); if (!b) { Err(s_cmd, ER_MEM); break; } __atomic_store_n(&s_rbuf, b, __ATOMIC_RELEASE); }
      Ev(t, EV_REV, p[0], p[1], p[2]);
      break;
    case 0x68:
      if (p[0] > 2 && p[0] != 0xFF) { Err(s_cmd, ER_RANGE); break; }
      Ev(t, EV_SEND, p[0], p[1], p[2]);
      break;
    case 0x69: Ev(t, EV_FMRATE, p[0] & 1); break;
    case 0x6A: Ev(t, EV_MODSET, p[0], p[1]); break;
    case 0x6C:
    {
      const uint8_t n = p[0];
      if (!n) break;
      if (s_sprom_st != 1)
      {
        const uint8_t st = s_sprom_st;
        if (st) { s_sprom_st = 0; s_sprom_req = true; Worker_Kick(); }
        Err(s_cmd, st ? st : ER_BUSY); break;
      }
      bool ok = true;
      for (int i = 0; i < n; i++) if (p[1 + i] >= 64 && p[1 + i] < 0xC0) ok = false;
      if (!ok) { Err(s_cmd, ER_RANGE); break; }
      if (s_spk_in - s_spk_out + n > 256u) { Err(s_cmd, ER_BUSY); break; }
      for (int i = 0; i < n; i += 3)
      {
        const int k = n - i < 3 ? n - i : 3;
        Ev(t, EV_SPK, (uint8_t)k, p[1 + i], k > 1 ? p[2 + i] : 0, k > 2 ? p[3 + i] : 0);
      }
      s_spk_in += n;
      break;
    }
    case 0x6D:
      if (p[2] > 2 || p[3] < 64) Err(s_cmd, ER_RANGE); else Ev(t, EV_SPSET, p[0], p[1], p[2], p[3]);
      break;
    case 0x6E: Ev(t, EV_SPSTOP); break;
    case 0x6F:
    {
      const uint32_t q = s_spk_in - s_spk_out;
      Resp((uint8_t)((s_spk_busy || q ? 1 : 0) | (s_sprom_st == 1 ? 2 : 0)));
      Resp((uint8_t)(q > 255 ? 255 : q));
      Resp(s_sprom_st);
      break;
    }
    case 0x6B: Ev(t, EV_MODJMP, p[0], p[1]); break;
    case 0x70:
      if (s_sy_n + p[0] > 255u) { Err(s_cmd, ER_RANGE); break; }
      memcpy(s_sy_txt + s_sy_n, p + 1, p[0]); s_sy_n = (uint16_t)(s_sy_n + p[0]);
      break;
    case 0x71:
    {
      if (p[0] >= ES_VOICES && p[0] != 0xFF) { Err(s_cmd, ER_RANGE); break; }
      if (__atomic_load_n(&s_sy_take, __ATOMIC_ACQUIRE) != s_sy_req) { Err(s_cmd, ER_BUSY); s_sy_n = 0; break; }
      memcpy(s_sy_job, s_sy_txt, s_sy_n); s_sy_job[s_sy_n] = 0; s_sy_n = 0;
      const uint8_t g = (uint8_t)(s_sy_req + 1u);
      __atomic_store_n(&s_sy_req, g, __ATOMIC_RELEASE);
      Ev(t, EV_SAY, p[0], p[1], p[2], g);
      Worker_Kick();
      break;
    }
    case 0x72:
      if (p[0] > 9) { Err(s_cmd, ER_RANGE); break; }
      s_sy_bkst = 0; s_sy_bkreq = p[0]; Worker_Kick();
      break;
    case 0x73:
      Resp((uint8_t)((s_sy_bkst == 1 ? 1 : 0) | (s_sy_busy || s_sy_bkreq != 0xFF || __atomic_load_n(&s_sy_take, __ATOMIC_ACQUIRE) != s_sy_req ? 2 : 0) | (s_sy_ok ? 4 : 0)));
      Resp(s_sy_bkst == 1 ? 0 : s_sy_bkst);
      Resp(s_sy_miss);
      Resp(s_sy_bkst == 1 ? s_sy.kind : 0xFF);
      break;
    case 0x7F: Resp(s_errcmd); Resp(s_err); break;
    default: break;
  }
}
void CmdByte(uint8_t v, uint32_t t)
{
  if (s_ignore) return;
  if (s_mupl)
  {
    ((uint8_t *)(s_mupl_buf + 3))[s_mupl_pos++] = v;
    if (--s_mupl_left == 0) { s_mupl = false; s_busy = false; Mus_InstallCpu(s_mupl_buf); s_mupl_buf = nullptr; }
    return;
  }
  if (s_upl)
  {
    Dec_Byte(s_upl_dec, v);
    if (--s_upl_left == 0) { s_upl = false; s_busy = false; Smp_InstallCpu(s_upl_n, s_upl_buf); s_upl_buf = nullptr; }
    return;
  }
  if (!s_busy)
  {
    const int n = ParLen(v);
    if (n < 0)
    {
      const bool known = v >= 0x40 && v <= 0x44;
      Err(v, known ? ER_ABSENT : ER_UNK);
      s_ignore = true;
      return;
    }
    s_cmd = v; s_need = (uint8_t)n; s_have = 0;
    if (!n) { Exec(t); return; }
    s_busy = true;
    return;
  }
  s_par[s_have++] = v;
  if ((s_cmd == 0x6C || s_cmd == 0x70) && s_have == 1)
  {
    if (v > 40) { s_busy = false; Err(s_cmd, ER_RANGE); s_ignore = true; return; }
    if (v) { s_need = (uint8_t)(1 + v); return; }
  }
  if ((s_cmd == 0x31 && s_have == 3) || (s_cmd == 0x32 && s_have == 4))
  {
    if (!v || v > 40) { s_busy = false; Err(s_cmd, ER_RANGE); Resp(ER_RANGE); s_ignore = true; return; }
    s_need = (uint8_t)(s_have + v);
    return;
  }
  if (s_have >= s_need) { s_busy = false; Exec(t); }
}
uint8_t OplStatus(uint32_t t)
{
  if (s_t1on && !(s_tmask & 0x40) && (uint32_t)(t - s_t1s) >= (uint32_t)(256u - s_t1) * 80u * TICKS_US) s_tflags |= 0x40;
  if (s_t2on && !(s_tmask & 0x20) && (uint32_t)(t - s_t2s) >= (uint32_t)(256u - s_t2) * 320u * TICKS_US) s_tflags |= 0x20;
  return (uint8_t)(s_tflags | (s_tflags ? 0x80 : 0));
}
void OplWrite(uint8_t r, uint8_t v, uint32_t t)
{
  if (r == 0x02) { s_t1 = v; return; }
  if (r == 0x03) { s_t2 = v; return; }
  if (r == 0x04)
  {
    if (v & 0x80) { s_tflags = 0; return; }
    s_tmask = v & 0x60;
    if ((v & 1) && !s_t1on) s_t1s = t;
    if ((v & 2) && !s_t2on) s_t2s = t;
    s_t1on = v & 1; s_t2on = (v & 2) != 0;
    return;
  }
  Ev(t, EV_OPL, r, v);
}

int16_t *s_tmp = nullptr;
bool Retire(int32_t *p, bool all)
{
  s_retire = p; s_retire_all = all;
  const uint32_t req = ++s_retire_req;
#ifdef ESP_PLATFORM
  for (int i = 0; i < 40 && s_retire_ack != req; i++) vTaskDelay(pdMS_TO_TICKS(5));
#else
  ::Es_AudioHouseNow();
#endif
  return s_retire_ack == req;
}
uint8_t Load_Disk(uint8_t drv, const char *name11, uint8_t **out, uint32_t *n)
{
  uint8_t fat[256], sec[256];
  if (!Disk_ReadSector(drv, 17, 0, 2, fat)) return ER_EMPTY;
  int first = -1; uint16_t lastb = 0;
  for (int s = 3; s <= 11 && first < 0; s++)
  {
    if (!Disk_ReadSector(drv, 17, 0, (uint8_t)s, sec)) return ER_EMPTY;
    for (int e = 0; e < 8; e++)
    {
      const uint8_t *d = sec + e * 32;
      if (d[0] == 0xFF) { s = 99; break; }
      if (d[0] == 0x00) continue;
      bool eq = true;
      for (int i = 0; i < 11; i++) { uint8_t c = d[i]; if (c >= 'a' && c <= 'z') c -= 32; eq &= c == (uint8_t)name11[i]; }
      if (eq) { first = d[13]; lastb = (uint16_t)(d[14] << 8 | d[15]); break; }
    }
  }
  if (first < 0) return ER_NOFILE;
  uint32_t size = 0; int gr = first, guard = 0;
  for (;;)
  {
    if (gr < 0 || gr >= 156 || guard++ > 156) return ER_FORMAT;
    const uint8_t v = fat[gr];
    if (v >= 0xC0) { int secs = v & 0x1F; if (secs < 1) secs = 1; if (secs > 9) secs = 9; size += (uint32_t)(secs - 1) * 256u + (lastb > 256 ? 256u : lastb); break; }
    size += 9u * 256u; gr = v;
  }
  uint8_t *b = (uint8_t *)Es_Big(size + 1u);
  if (!b) return ER_MEM;
  uint32_t k = 0; gr = first;
  for (;;)
  {
    const uint8_t v = fat[gr];
    int t = gr / 2; if (t >= 17) t++;
    const int s0 = (gr & 1) * 9 + 1;
    for (int i = 0; i < 9 && k < size; i++)
    {
      if (!Disk_ReadSector(drv, (uint8_t)t, 0, (uint8_t)(s0 + i), sec)) { Es_Free(b); return ER_EMPTY; }
      const uint32_t take = size - k < 256u ? size - k : 256u;
      memcpy(b + k, sec, take); k += take;
    }
    if (v >= 0xC0) break;
    gr = v;
  }
  *out = b; *n = size;
  return 0;
}
struct Src { FILE *f; const uint8_t *m; uint32_t n, pos; };
bool Src_Read(Src &s, void *d, uint32_t len)
{
  if (s.pos + len > s.n) return false;
  if (s.m) memcpy(d, s.m + s.pos, len);
  else { Sd_Lock(); const size_t r = fread(d, 1, len, s.f); Sd_Unlock(); if (r != len) return false; }
  s.pos += len; return true;
}
bool Src_Seek(Src &s, uint32_t pos)
{
  if (pos > s.n) return false;
  if (!s.m) { Sd_Lock(); const int r = fseek(s.f, (long)pos, SEEK_SET); Sd_Unlock(); if (r) return false; }
  s.pos = pos; return true;
}
uint8_t Sd_Open(const char *name, Src &s)
{
  if (!SD_MMC_MountOK) return ER_EMPTY;
  char full[96]; snprintf(full, sizeof full, "%s%s", ES_SD_DIR, name);
  Sd_Lock();
  FILE *f = fopen(full, "rb");
  long sz = -1;
  if (f && fseek(f, 0, SEEK_END) == 0) { sz = ftell(f); fseek(f, 0, SEEK_SET); }
  Sd_Unlock();
  if (!f) return ER_NOFILE;
  if (sz <= 0) { Sd_Lock(); fclose(f); Sd_Unlock(); return ER_FORMAT; }
  s.f = f; s.m = nullptr; s.n = (uint32_t)sz; s.pos = 0;
  return 0;
}
void Src_Close(Src &s) { if (s.f) { Sd_Lock(); fclose(s.f); Sd_Unlock(); s.f = nullptr; } }
inline uint32_t Le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
inline uint32_t Le32(const uint8_t *p) { return Le16(p) | Le16(p + 2) << 16; }
struct WavInfo { uint32_t ch, rate, bits, data, len; };
uint8_t Wav_Header(Src &s, WavInfo &w)
{
  uint8_t h[24];
  if (!Src_Seek(s, 0) || !Src_Read(s, h, 12) || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return ER_FORMAT;
  bool fmtok = false; uint32_t pos = 12;
  for (int guard = 0; guard < 64 && pos + 8u <= s.n; guard++)
  {
    if (!Src_Seek(s, pos) || !Src_Read(s, h, 8)) return ER_FORMAT;
    const uint32_t cl = Le32(h + 4), body = pos + 8u;
    if (!memcmp(h, "fmt ", 4) && cl >= 16)
    {
      if (!Src_Read(s, h, 16)) return ER_FORMAT;
      fmtok = Le16(h) == 1; w.ch = Le16(h + 2); w.rate = Le32(h + 4); w.bits = Le16(h + 14);
    }
    else if (!memcmp(h, "data", 4))
    {
      if (!fmtok || (w.ch != 1 && w.ch != 2) || (w.bits != 8 && w.bits != 16) || w.rate < SMP_RATE_MIN) return ER_FORMAT;
      w.data = body; w.len = cl > s.n - body ? s.n - body : cl;
      w.len -= w.len % (w.ch * (w.bits / 8u));
      return w.len ? 0 : ER_FORMAT;
    }
    if (cl > s.n) break;
    pos = body + cl + (cl & 1u);
  }
  return ER_FORMAT;
}
uint8_t Mp3_Header(Src &s, WavInfo &w)
{
  uint8_t h[10];
  uint32_t data = 0, end = s.n;
  if (!Src_Seek(s, 0) || !Src_Read(s, h, 10)) return ER_FORMAT;
  if (!memcmp(h, "ID3", 3))
    data = 10u + ((uint32_t)(h[6] & 0x7F) << 21 | (uint32_t)(h[7] & 0x7F) << 14 | (uint32_t)(h[8] & 0x7F) << 7 | (h[9] & 0x7F)) + ((h[5] & 0x10) ? 10u : 0u);
  if (end >= data + 128u && Src_Seek(s, end - 128u) && Src_Read(s, h, 3) && !memcmp(h, "TAG", 3)) end -= 128u;
  static const uint32_t k_hz[3] = { 44100u, 48000u, 32000u };
  for (uint32_t p = data, lim = data + 8192u; p + 4u <= end && p < lim; p++)
  {
    if (!Src_Seek(s, p) || !Src_Read(s, h, 4)) return ER_FORMAT;
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) continue;
    const uint8_t ver = (h[1] >> 3) & 3, lay = (h[1] >> 1) & 3, br = h[2] >> 4, sr = (h[2] >> 2) & 3;
    if (ver == 1 || lay != 1 || br == 0 || br == 15 || sr == 3) continue;
    w.rate = k_hz[sr] >> (ver == 3 ? 0 : (ver == 2 ? 1 : 2));
    w.ch = (h[3] >> 6) == 3 ? 1u : 2u; w.bits = 16; w.data = p; w.len = end - p;
    return 0;
  }
  return ER_FORMAT;
}
struct Red { int16_t *out; uint32_t pos, cap, k, cnt; int32_t acc; };
inline void Red_Put(Red &r, int32_t v)
{
  r.acc += v;
  if (++r.cnt >= r.k) { if (r.pos < r.cap) r.out[r.pos++] = (int16_t)(r.acc / (int32_t)r.k); r.acc = 0; r.cnt = 0; }
}
uint32_t Fit_Div(uint32_t n, uint32_t rate)
{
  const uint32_t room = Smp_Room();
  for (uint32_t k = 1; rate / k >= SMP_RATE_LOW || k == 1; k *= 2)
    if (n / k >= 2 && Smp_Bytes(n / k) <= room) return k;
  return 0;
}
uint8_t Parse_Sample(Src &s, int32_t **out)
{
  uint8_t h[9];
  if (!Src_Seek(s, 0) || !Src_Read(s, h, 4)) return ER_FORMAT;
  if (!s_io) s_io = (uint8_t *)Es_Ps(4096);
  if (!s_io) return ER_MEM;
  if (h[0] == 'E' && h[1] == 'S' && h[2] == 0x01)
  {
    if (!Src_Seek(s, 0) || !Src_Read(s, h, 9)) return ER_FORMAT;
    const uint8_t fmt = h[3];
    const uint32_t rate = (uint32_t)h[4] << 8 | h[5], len = (uint32_t)h[6] << 16 | (uint32_t)h[7] << 8 | h[8];
    if (!Fmt_Ok(fmt) || rate < SMP_RATE_MIN || rate > SMP_RATE_MAX || !len || len > s.n - 9u) return ER_FORMAT;
    uint32_t ns = Dec_Count(fmt, len); if (ns < 2) ns = 2;
    const uint32_t k = Fit_Div(ns, rate);
    if (!k) return ER_MEM;
    int32_t *b = Smp_Alloc(ns / k, rate / k, fmt & 0x80);
    if (!b) return ER_MEM;
    int16_t *tmp = (int16_t *)(s_io + 512);
    Dec d; d.fmt = fmt; d.out = tmp; d.cap = 512;
    Red r{ (int16_t *)(b + 3), 0, (uint32_t)b[0], k, 0, 0 };
    for (uint32_t done = 0; done < len;)
    {
      const uint32_t want = len - done < 256u ? len - done : 256u;
      if (!Src_Read(s, s_io, want)) { Smp_Free(b); return ER_EMPTY; }
      d.pos = 0;
      for (uint32_t i = 0; i < want; i++) Dec_Byte(d, s_io[i]);
      for (uint32_t i = 0; i < d.pos; i++) Red_Put(r, tmp[i]);
      done += want;
    }
    while (r.pos < r.cap) r.out[r.pos++] = 0;
    s_load_div = k;
    *out = b; return 0;
  }
  WavInfo w;
  const uint8_t e = Wav_Header(s, w);
  if (e) return e;
  const uint32_t bpf = w.ch * (w.bits / 8u), fr = w.len / bpf;
  const uint32_t rate = w.rate > SMP_RATE_MAX ? SMP_RATE_MAX : w.rate;
  const uint32_t k = Fit_Div(fr, rate);
  if (!k) return ER_MEM;
  int32_t *b = Smp_Alloc(fr / k, rate / k, 0);
  if (!b) return ER_MEM;
  Red r{ (int16_t *)(b + 3), 0, (uint32_t)b[0], k, 0, 0 };
  if (!Src_Seek(s, w.data)) { Smp_Free(b); return ER_EMPTY; }
  const uint32_t chunk = 4096u - 4096u % bpf;
  for (uint32_t done = 0; done < w.len;)
  {
    const uint32_t want = w.len - done < chunk ? w.len - done : chunk;
    if (!Src_Read(s, s_io, want)) { Smp_Free(b); return ER_EMPTY; }
    const uint8_t *q = s_io;
    for (uint32_t i = 0; i < want / bpf; i++)
    {
      int32_t v;
      if (w.bits == 8) { v = ((int)q[0] - 128) * 256; if (w.ch == 2) v = (v + ((int)q[1] - 128) * 256) / 2; }
      else { v = (int16_t)Le16(q); if (w.ch == 2) v = (v + (int16_t)Le16(q + 2)) / 2; }
      Red_Put(r, v); q += bpf;
    }
    done += want;
  }
  s_load_div = k;
  *out = b; return 0;
}

bool Retire(int32_t *p, bool all);
void Stm_Close(void)
{
  static int32_t s_bar = 0;
  if (s_stm) { __atomic_store_n(&s_stm, 0, __ATOMIC_RELEASE); Retire(&s_bar, false); }
  if (s_sf) { Sd_Lock(); fclose(s_sf); Sd_Unlock(); s_sf = nullptr; }
  s_rhd = s_rtl = 0;
  if (s_sio) { Es_Free(s_sio); s_sio = nullptr; }
}
void Stm_Stats(void)
{
  const uint32_t dt = Es_Ms() - s_stm_t0;
  if (dt >= 1000u)
  {
    s_stm_kbs = (uint32_t)((uint64_t)s_stm_bytes * 1000u / dt / 1024u); s_stm_bytes = 0;
    s_mp3_load = (uint32_t)((uint64_t)s_mp3_us_acc / dt);
    s_mp3_us_avg = s_mp3_n ? s_mp3_us_acc / s_mp3_n : 0u; s_mp3_us_acc = 0; s_mp3_n = 0;
    s_stm_t0 = Es_Ms();
  }
}
void Stm_FillMp3(uint32_t now)
{
  const uint32_t m = s_rcap - 1u;
  for (int rounds = 0; rounds < 256; rounds++)
  {
    if (Es_Ms() - now > 20u) break;
    const uint32_t room = s_rcap - (s_rhd - __atomic_load_n(&s_rtl, __ATOMIC_ACQUIRE));
    if (room < 1152u) break;
    Es_Prio(s_rcap - room < s_stm_rate / 4u ? 2 : 1);
    uint32_t avail = s_mi_n - s_mi_off;
    if (avail < 2048u && s_sf_left)
    {
      if (s_mi_off) { memmove(s_sio, s_sio + s_mi_off, avail); s_mi_off = 0; s_mi_n = avail; }
      uint32_t want = s_sio_n - avail;
      const uint32_t end = (s_sf_pos + want) & ~511u;
      if (end > s_sf_pos) want = end - s_sf_pos;
      if (want > s_sf_left) want = s_sf_left;
      Sd_Lock(); const uint32_t r0 = Es_Ms(); const size_t got = Stm_Raw(s_sf, s_sio + avail, want); const uint32_t rd = Es_Ms() - r0; Sd_Unlock();
      if (rd > s_stm_rd_max) s_stm_rd_max = rd;
      if (!got) s_sf_left = 0;
      else { s_sf_left -= (uint32_t)got; s_sf_pos += (uint32_t)got; s_stm_bytes += (uint32_t)got; s_mi_n += (uint32_t)got; }
      avail = s_mi_n - s_mi_off;
    }
    int used = 0, ch = 2, rate = 0, kb = 0, k = -1;
    if (avail >= 4u)
    {
      const uint32_t u0 = Es_Us();
      k = Es_Mp3Frame(s_sio + s_mi_off, (int)avail, s_mpcm, &used, &ch, &rate, &kb);
      const uint32_t du = Es_Us() - u0;
      s_mp3_us_acc += du; if (du > s_mp3_us_max) s_mp3_us_max = du;
      if (k > 0) { s_mp3_n++; if (!s_mp3_us_min || du < s_mp3_us_min) s_mp3_us_min = du; }
      if (used < 0) used = 0;
      if ((uint32_t)used > avail) used = (int)avail;
      s_mi_off += (uint32_t)used;
    }
    if (k < 0)
    {
      if (s_sf_left) { if (avail >= 2048u && !used) s_mi_off++; continue; }
      if (s_sf_loop) { Sd_Lock(); Stm_RawSeek(s_sf, s_sf_data); Sd_Unlock(); s_sf_left = s_sf_len; s_sf_pos = s_sf_data; s_mi_n = s_mi_off = 0; Stm_LoopMark(); continue; }
      Sd_Lock(); fclose(s_sf); Sd_Unlock(); s_sf = nullptr; __atomic_store_n(&s_stm, 2, __ATOMIC_RELEASE); break;
    }
    if (k == 0) { s_mp3_bad++; continue; }
    if (k > 1152) k = 1152;
    if (rate >= (int)SMP_RATE_MIN && rate <= (int)SMP_RATE_MAX) s_stm_rate = (uint32_t)rate;
    if (kb) s_mp3_kbps = (uint32_t)kb;
    uint32_t h = s_rhd;
    for (int i = 0; i < k; i++, h++)
    {
      const int16_t l = ch == 2 ? s_mpcm[2 * i] : s_mpcm[i], r = ch == 2 ? s_mpcm[2 * i + 1] : l;
      s_ring[(h & m) * 2] = l; s_ring[(h & m) * 2 + 1] = r;
    }
    __atomic_store_n(&s_rhd, h, __ATOMIC_RELEASE);
  }
}
void Stm_Fill(void)
{
  if (s_stm != 1 || !s_sf || !s_sio) return;
  const uint32_t bpf = (uint32_t)s_sf_ch * (s_sf_bits / 8u);
  const uint32_t now = Es_Ms();
  if (s_stm_last) { const uint32_t g = now - s_stm_last; if (g > s_stm_gap_ms) s_stm_gap_ms = g; }
  s_stm_last = now;
  { const uint32_t lv = s_rhd - __atomic_load_n(&s_rtl, __ATOMIC_ACQUIRE); if (lv < s_stm_low) s_stm_low = lv; }
  if (s_sf_mp3) { Stm_FillMp3(now); Stm_Stats(); return; }
  for (int rounds = 0; rounds < 64; rounds++)
  {
    if (Es_Ms() - now > 20u) break;
    const uint32_t room = s_rcap - (s_rhd - __atomic_load_n(&s_rtl, __ATOMIC_ACQUIRE));
    if (!s_sf_left)
    {
      if (s_sf_loop) { Sd_Lock(); Stm_RawSeek(s_sf, s_sf_data); Sd_Unlock(); s_sf_left = s_sf_len; s_sf_pos = s_sf_data; Stm_LoopMark(); }
      else { Sd_Lock(); fclose(s_sf); Sd_Unlock(); s_sf = nullptr; __atomic_store_n(&s_stm, 2, __ATOMIC_RELEASE); break; }
    }
    uint32_t want = s_sio_n;
    const uint32_t end = (s_sf_pos + want) & ~511u;
    if (end > s_sf_pos + bpf) want = end - s_sf_pos;
    want -= want % bpf;
    if (want > s_sf_left) want = s_sf_left - s_sf_left % bpf;
    if (want / bpf > room) break;
    if (!want) { s_sf_left = 0; continue; }
    Sd_Lock(); const uint32_t r0 = Es_Ms(); const size_t got = Stm_Raw(s_sf, s_sio, want); const uint32_t rd = Es_Ms() - r0; Sd_Unlock();
    if (rd > s_stm_rd_max) s_stm_rd_max = rd;
    const uint32_t gf = (uint32_t)got / bpf;
    if (!gf) { s_sf_left = 0; continue; }
    s_sf_left -= gf * bpf; s_sf_pos += (uint32_t)got; s_stm_bytes += (uint32_t)got;
    uint32_t h = s_rhd; const uint32_t m = s_rcap - 1u; const uint8_t *q = s_sio;
    for (uint32_t i = 0; i < gf; i++, q += bpf, h++)
    {
      int16_t l, r;
      if (s_sf_bits == 8) { l = (int16_t)(((int)q[0] - 128) * 256); r = s_sf_ch == 2 ? (int16_t)(((int)q[1] - 128) * 256) : l; }
      else { l = (int16_t)Le16(q); r = s_sf_ch == 2 ? (int16_t)Le16(q + 2) : l; }
      s_ring[(h & m) * 2] = l; s_ring[(h & m) * 2 + 1] = r;
    }
    __atomic_store_n(&s_rhd, h, __ATOMIC_RELEASE);
  }
  Stm_Stats();
}
uint8_t Stm_Open(const LoadJob &j)
{
  Stm_Close();
  if (!s_sio) s_sio = Es_SioAlloc(s_sio_n, s_sio_int);
  if (!s_sio) return ER_MEM;
  if (!s_ring)
  {
    static const uint32_t k_caps[2] = { 65536u, 16384u }, k_keep[2] = { 768u * 1024u, 64u * 1024u };
    for (int i = 0; i < 2 && !s_ring; i++) { s_ring = (int16_t *)Es_Big(k_caps[i] * 4u, k_keep[i]); if (s_ring) s_rcap = k_caps[i]; }
    if (!s_ring) return ER_MEM;
  }
  Src s{};
  uint8_t e = Sd_Open(j.name, s);
  if (e) { Stm_Close(); return e; }
  WavInfo w;
  e = Wav_Header(s, w);
  bool mp3 = false;
  if (e == ER_FORMAT && !Mp3_Header(s, w))
  {
    mp3 = true;
    if (!s_mpcm) s_mpcm = (int16_t *)Es_Ps(1152u * 2u * sizeof(int16_t));
    e = s_mpcm && Es_Mp3Init() ? 0 : ER_MEM;
    if (!e) Es_Mp3Reset();
  }
  if (!e && w.rate > SMP_RATE_MAX) e = ER_FORMAT;
  if (!e && !Src_Seek(s, w.data)) e = ER_EMPTY;
  if (e) { Src_Close(s); Stm_Close(); return e; }
  Sd_Lock(); Stm_RawSeek(s.f, w.data); Sd_Unlock();
  s_stm_rd_max = 0;
  s_sf_pos = w.data; s_stm_gap_ms = 0; s_stm_low = 0xFFFFFFFFu; s_stm_last = 0; s_stm_bytes = 0; s_stm_t0 = Es_Ms(); s_stm_kbs = 0;
  s_sf = s.f; s_sf_data = w.data; s_sf_len = s_sf_left = w.len; s_sf_ch = (uint8_t)w.ch; s_sf_bits = (uint8_t)w.bits;
  s_sf_mp3 = mp3; s_mi_n = s_mi_off = 0; s_mp3_kbps = 0; s_mp3_us_max = 0; s_mp3_us_acc = 0; s_mp3_load = 0; s_mp3_bad = 0; s_mp3_us_min = 0; s_mp3_us_avg = 0; s_mp3_n = 0;
  if (mp3) s_sf_ch = 2;
  s_sf_loop = j.flags & 1; s_stm_rate = w.rate; s_stm_vol = j.vol; s_stm_pan = j.pan; s_stm_pause = (j.flags & 0x80) != 0;
  snprintf(s_stm_name, sizeof s_stm_name, "%s", j.name);
  if (j.seek > w.data && j.seek < w.data + w.len)
  {
    const uint32_t bpf0 = mp3 ? 1u : (uint32_t)w.ch * (w.bits / 8u);
    const uint32_t off = (j.seek - w.data) / bpf0 * bpf0;
    Sd_Lock(); Stm_RawSeek(s.f, w.data + off); Sd_Unlock();
    s_sf_pos = w.data + off; s_sf_left = w.len - off;
  }
  s_rhd = s_rtl = 0;
  s_lpbase = s_lph;
  s_stm_under = 0;
  __atomic_add_fetch(&s_stm_gen, 1u, __ATOMIC_RELEASE);
  __atomic_store_n(&s_stm, 1, __ATOMIC_RELEASE);
  Stm_Fill();
  if (s_stm == 1) Stm_Fill();
  s_stm_low = 0xFFFFFFFFu; s_stm_last = 0;
  s_stm_plays++;
  return 0;
}
void Stm_Service(void)
{
  if (s_stm_stop) { s_stm_stop = false; Stm_Close(); return; }
  if (s_stm == 3) { Stm_Close(); return; }
  Stm_Fill();
}
void Load_Run(void)
{
  if (__atomic_load_n(&s_load_st, __ATOMIC_ACQUIRE) != 1) return;
  s_load_st = 2;
  const LoadJob j = s_lj;
  const uint32_t t0 = Es_Ms();
  uint8_t res = 0;
  s_load_div = 1;
  if (j.kind == 3) res = Stm_Open(j);
  else
  {
    Src s{}; uint8_t *f = nullptr; uint32_t n = 0;
    if (j.src == 0) { res = Load_Disk(j.drive, j.name, &f, &n); if (!res) { s.m = f; s.n = n; } }
    else res = Sd_Open(j.name, s);
    if (!res && j.kind == 0)
    {
      uint8_t h[4];
      if (!Src_Read(s, h, 4) || h[0] != 'E' || h[1] != 'S' || h[2] != 0x00 || !h[3] || s.n < 4u + (uint32_t)h[3] * 24u) res = ER_FORMAT;
      else if (j.dest + h[3] > ES_FX) res = ER_RANGE;
      else if (!Src_Read(s, s_bank, (uint32_t)h[3] * 24u)) res = ER_FORMAT;
      else s_bank_n = h[3];
    }
    else if (!res && j.kind == 1)
    {
      int32_t *b = nullptr;
      res = Parse_Sample(s, &b);
      if (!res)
      {
        int32_t *old = __atomic_exchange_n(&s_smp[j.dest], b, __ATOMIC_ACQ_REL);
        if (old) { if (Retire(old, false)) Smp_Free(old); else s_old_lost++; }
      }
    }
    else if (!res && j.kind == 2)
    {
      int32_t *b = nullptr;
      if (s.n < 4) res = ER_FORMAT;
      else if (s.n > MUS_MAX || !(b = Mus_Alloc(s.n))) res = ER_MEM;
      else if (!Src_Read(s, (uint8_t *)(b + 3), s.n)) { Smp_Free(b); res = ER_FORMAT; }
      else
      {
        int32_t *old = __atomic_exchange_n(&s_mus, b, __ATOMIC_ACQ_REL);
        if (old) { if (Retire(old, false)) Smp_Free(old); else s_old_lost++; }
      }
    }
    Src_Close(s);
    if (f) Es_Free(f);
  }
  s_loads++; s_load_last_ms = Es_Ms() - t0;
  s_load_res = res;
  __atomic_store_n(&s_load_st, 3, __ATOMIC_RELEASE);
}
uint32_t Crc32(const uint8_t *d, uint32_t n)
{
  uint32_t c = 0xFFFFFFFFu;
  for (uint32_t i = 0; i < n; i++) { c ^= d[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
  return ~c;
}
void Spk_LoadRom(void)
{
  if (s_sprom_st == 1) return;
  Src s; memset(&s, 0, sizeof s);
  const uint8_t r = Sd_Open("sp0256-al2.bin", s);
  if (r) { s_sprom_st = r; return; }
  uint8_t *b = s.n == 2048u ? (uint8_t *)Es_Ps(2048) : nullptr;
  const bool ok = b && Src_Read(s, b, 2048);
  Src_Close(s);
  if (!ok || Crc32(b, 2048) != 0xB504AC15u) { if (b) Es_Free(b); s_sprom_st = b || s.n != 2048u ? ER_FORMAT : ER_MEM; return; }
  __atomic_store_n(&s_sprom, (const uint8_t *)b, __ATOMIC_RELEASE);
  s_sprom_st = 1;
}
uint8_t Sy_LoadBank(uint8_t k)
{
  char fn[28]; snprintf(fn, sizeof fn, "SSEE/VOICE%u.SSB", (unsigned)k);
  Src s; memset(&s, 0, sizeof s);
  uint8_t r = Sd_Open(fn, s);
  if (r) return r;
  uint8_t h[64];
  if (!Src_Read(s, h, 64) || memcmp(h, "SSB1", 4) || h[10] != 2) { Src_Close(s); return ER_FORMAT; }
  SyBank b{}; b.rate = Le32(h + 4); b.nent = Le16(h + 8); b.kind = h[11];
  b.o_ent = Le32(h + 12); b.o_key = Le32(h + 16); b.o_clip = Le32(h + 20); b.nclip = Le32(h + 24); b.o_dat = Le32(h + 28); b.size = s.n;
  memcpy(b.file, fn, sizeof fn);
  if (h[63] & 1)
  { memcpy(b.name, h + 32, 24); b.name[24] = 0; for (int i = 0; i < 5; i++) b.gap[i] = (uint16_t)(h[56 + i] * 2u); }
  else
  { memcpy(b.name, h + 32, 31); b.name[31] = 0; const uint16_t d[5] = { 30, 180, 250, 350, 40 }; memcpy(b.gap, d, sizeof d); }
  if (b.rate < SMP_RATE_MIN || b.rate > SMP_RATE_MAX || !b.nent || b.o_ent != 64 || b.o_key != 64 + 8 * b.nent || b.o_clip < b.o_key ||
      b.o_dat != b.o_clip + 12 * b.nclip || b.o_dat > s.n || b.o_dat > 4u * 1024u * 1024u) { Src_Close(s); return ER_FORMAT; }
  b.ix = (uint8_t *)Es_Big(b.o_dat + 1u);
  if (!b.ix) { Src_Close(s); return ER_MEM; }
  memcpy(b.ix, h, 64);
  const bool ok = Src_Read(s, b.ix + 64, b.o_dat - 64);
  Src_Close(s);
  if (!ok) { Es_Free(b.ix); return ER_FORMAT; }
  b.ix[b.o_dat] = 0;
  for (uint32_t i = 0; i < b.nent; i++)
  {
    const uint8_t *e = b.ix + b.o_ent + 8 * i;
    if (b.o_key + Le32(e) >= b.o_clip || Le16(e + 4) + (uint32_t)e[6] > b.nclip || !e[6]) { Es_Free(b.ix); return ER_FORMAT; }
  }
  b.ix[b.o_clip - 1] = 0;
  for (uint32_t i = 0; i < b.nclip; i++)
  {
    const uint8_t *c = b.ix + b.o_clip + 12 * i;
    if ((uint64_t)b.o_dat + Le32(c) + Le32(c + 4) > s.n || c[10] > 88) { Es_Free(b.ix); return ER_FORMAT; }
  }
  if (s_sy.ix) Es_Free(s_sy.ix);
  s_sy = b; s_sy_voice = k;
  return 0;
}
int Sy_Find(const char *key)
{
  int lo = 0, hi = (int)s_sy.nent - 1;
  while (lo <= hi)
  {
    const int m = (lo + hi) >> 1;
    const uint8_t *e = s_sy.ix + s_sy.o_ent + 8 * m;
    const int c = strcmp((const char *)s_sy.ix + s_sy.o_key + Le32(e), key);
    if (!c) return m;
    if (c < 0) lo = m + 1; else hi = m - 1;
  }
  return -1;
}
struct SyTok { char t[24]; };
SyTok *s_sytk = nullptr; uint32_t s_sytn = 0;
const char *const k_ones[20] = { "ZERO", "ONE", "TWO", "THREE", "FOUR", "FIVE", "SIX", "SEVEN", "EIGHT", "NINE", "TEN", "ELEVEN", "TWELVE",
  "THIRTEEN", "FOURTEEN", "FIFTEEN", "SIXTEEN", "SEVENTEEN", "EIGHTEEN", "NINETEEN" };
const char *const k_tens[10] = { "", "", "TWENTY", "THIRTY", "FORTY", "FIFTY", "SIXTY", "SEVENTY", "EIGHTY", "NINETY" };
void Sy_Add(const char *w, size_t n) { if (s_sytn < SY_MAXTOK) { if (n > 23) n = 23; memcpy(s_sytk[s_sytn].t, w, n); s_sytk[s_sytn].t[n] = 0; s_sytn++; } }
void Sy_AddS(const char *w) { Sy_Add(w, strlen(w)); }
void Sy_Num(uint32_t n)
{
  if (n < 20) { Sy_AddS(k_ones[n]); return; }
  if (n < 100) { Sy_AddS(k_tens[n / 10]); if (n % 10) Sy_AddS(k_ones[n % 10]); return; }
  if (n < 1000) { Sy_AddS(k_ones[n / 100]); Sy_AddS("HUNDRED"); if (n % 100) Sy_Num(n % 100); return; }
  Sy_Num(n / 1000); Sy_AddS("THOUSAND"); if (n % 1000) Sy_Num(n % 1000);
}
inline bool Sy_Up(char c) { return c >= 'A' && c <= 'Z'; }
inline bool Sy_Dig(char c) { return c >= '0' && c <= '9'; }
inline bool Sy_Punct(const char *t) { return t[0] && !t[1] && strchr(",;:.!?", t[0]); }
void Sy_Tokens(const char *src)
{
  char u[256]; size_t n = 0;
  for (; src[n] && n < 255; n++) { char c = src[n]; if (c >= 'a' && c <= 'z') c -= 32; u[n] = c; }
  u[n] = 0; s_sytn = 0;
  for (size_t i = 0; i < n;)
  {
    const char c = u[i];
    if (c == '#' && i + 1 < n && (Sy_Up(u[i + 1]) || Sy_Dig(u[i + 1]) || u[i + 1] == '_'))
    { size_t j = i + 1; while (j < n && (Sy_Up(u[j]) || Sy_Dig(u[j]) || u[j] == '_')) j++; Sy_Add(u + i, j - i); i = j; }
    else if (Sy_Up(c) || c == '\'') { size_t j = i; while (j < n && (Sy_Up(u[j]) || u[j] == '\'')) j++; Sy_Add(u + i, j - i); i = j; }
    else if (Sy_Dig(c))
    {
      size_t j = i; while (j < n && Sy_Dig(u[j])) j++;
      if (j - i <= 6) { uint32_t v = 0; for (size_t k = i; k < j; k++) v = v * 10u + (uint32_t)(u[k] - '0'); Sy_Num(v); }
      else for (size_t k = i; k < j; k++) Sy_AddS(k_ones[u[k] - '0']);
      i = j;
    }
    else { if (strchr(",;:.!?", c)) Sy_Add(u + i, 1); i++; }
  }
}
uint32_t Sy_Gap(const char *nx)
{
  uint32_t ms = s_sy.gap[0];
  if (Sy_Punct(nx)) ms = nx[0] == ',' ? s_sy.gap[1] : ((nx[0] == ';' || nx[0] == ':') ? s_sy.gap[2] : s_sy.gap[3]);
  return (ms * s_sy.rate + 500u) / 1000u;
}
struct SyPart { uint16_t clip; uint32_t gap; };
SyPart *s_sypl = nullptr;
uint32_t Sy_Plan(uint32_t &npl, uint8_t &miss)
{
  npl = 0; miss = 0; const uint32_t cap = SY_MAXTOK * 2u;
  auto put = [&](uint16_t c, uint32_t g) { if (npl < cap) { s_sypl[npl].clip = c; s_sypl[npl].gap = g; npl++; } };
  char key[SY_MAXW * 24 + 4];
  for (uint32_t i = 0; i < s_sytn;)
  {
    const char *t = s_sytk[i].t;
    if (Sy_Punct(t)) { if (npl) { const uint32_t g = Sy_Gap(t); if (g > s_sypl[npl - 1].gap) s_sypl[npl - 1].gap = g; } i++; continue; }
    int hit = -1; uint32_t hk = 0;
    for (uint32_t k = SY_MAXW; k >= 1 && hit < 0; k--)
    {
      if (i + k > s_sytn) continue;
      bool ok = true; size_t kl = 0;
      for (uint32_t j = 0; j < k && ok; j++)
      {
        const char *w = s_sytk[i + j].t;
        if (Sy_Punct(w)) { ok = false; break; }
        const size_t wl = strlen(w);
        if (j) key[kl++] = ' ';
        memcpy(key + kl, w, wl); kl += wl;
      }
      if (!ok) continue;
      key[kl] = 0;
      if (k == 1 && kl == 1 && key[0] != 'A' && key[0] != 'I') { key[0] = '<'; key[1] = t[0]; key[2] = '>'; key[3] = 0; }
      hit = Sy_Find(key); hk = k;
    }
    const uint32_t end = i + (hit >= 0 ? hk : 1u);
    const char *nx = end < s_sytn ? s_sytk[end].t : ".";
    const int var = nx[0] == '?' && !nx[1] ? 2 : ((!nx[1] && (nx[0] == '.' || nx[0] == '!')) ? 1 : 0);
    if (hit >= 0)
    {
      const uint8_t *e = s_sy.ix + s_sy.o_ent + 8 * hit;
      put((uint16_t)(Le16(e + 4) + (var < e[6] ? var : 0)), Sy_Gap(nx));
      i = end; continue;
    }
    if (miss < 255) miss++;
    if (t[0] != '#')
    {
      const size_t tl = strlen(t);
      for (size_t j = 0; j < tl; j++)
      {
        const char lk[4] = { '<', t[j], '>', 0 };
        const int li = Sy_Find(lk);
        const int v = j == tl - 1 ? var : 0;
        if (li >= 0) { const uint8_t *e = s_sy.ix + s_sy.o_ent + 8 * li; put((uint16_t)(Le16(e + 4) + (v < e[6] ? v : 0)), ((uint32_t)s_sy.gap[4] * s_sy.rate + 500u) / 1000u); }
      }
      if (npl) s_sypl[npl - 1].gap = Sy_Gap(nx);
    }
    i++;
  }
  uint64_t tot = 0;
  for (uint32_t i = 0; i < npl; i++) tot += (uint64_t)Le32(s_sy.ix + s_sy.o_clip + 12 * s_sypl[i].clip + 4) * 2u + s_sypl[i].gap;
  const uint64_t mx = (uint64_t)SY_MAXSEC * s_sy.rate;
  return (uint32_t)(tot > mx ? mx : tot);
}
int32_t *Sy_Build(const char *txt, uint8_t &miss)
{
  miss = 0;
  if (!s_sytk) s_sytk = (SyTok *)Es_Ps(SY_MAXTOK * sizeof(SyTok));
  if (!s_sypl) s_sypl = (SyPart *)Es_Ps(SY_MAXTOK * 2u * sizeof(SyPart));
  if (!s_io) s_io = (uint8_t *)Es_Ps(4096);
  if (!s_sytk || !s_sypl || !s_io || !s_sy.ix) return nullptr;
  Sy_Tokens(txt);
  uint32_t npl = 0;
  const uint32_t ns = Sy_Plan(npl, miss);
  if (!npl || ns < 2) return nullptr;
  int32_t *b = Smp_Alloc(ns, s_sy.rate, 0);
  if (!b) { Err(0x71, ER_MEM); return nullptr; }
  Src s; memset(&s, 0, sizeof s);
  if (Sd_Open(s_sy.file, s)) { Smp_Free(b); Err(0x71, ER_NOFILE); return nullptr; }
  int16_t *out = (int16_t *)(b + 3); uint32_t pos = 0;
  for (uint32_t i = 0; i < npl && pos < ns; i++)
  {
    const uint8_t *c = s_sy.ix + s_sy.o_clip + 12 * s_sypl[i].clip;
    Dec d; d.fmt = 2; d.pred = (int16_t)Le16(c + 8); d.idx = c[10]; d.out = out; d.pos = pos; d.cap = ns;
    uint32_t left = Le32(c + 4);
    if (!Src_Seek(s, s_sy.o_dat + Le32(c))) break;
    while (left)
    {
      const uint32_t k = left < 4096u ? left : 4096u;
      if (!Src_Read(s, s_io, k)) { left = 0; break; }
      for (uint32_t j = 0; j < k; j++) Dec_Byte(d, s_io[j]);
      left -= k;
    }
    pos = d.pos;
    for (uint32_t g = 0; g < s_sypl[i].gap && pos < ns; g++) out[pos++] = 0;
  }
  Src_Close(s);
  while (pos < ns) out[pos++] = 0;
  return b;
}
void Sy_Service(void)
{
  const uint8_t bk = s_sy_bkreq;
  if (bk != 0xFF)
  {
    s_sy_busy = 1; s_sy_bkreq = 0xFF;
    const uint8_t r = Sy_LoadBank(bk);
    s_sy_bkst = r ? r : 1;
    s_sy_busy = 0;
  }
  const uint8_t req = __atomic_load_n(&s_sy_req, __ATOMIC_ACQUIRE);
  if (req == s_sy_take) return;
  char txt[256]; memcpy(txt, s_sy_job, sizeof txt); txt[255] = 0;
  __atomic_store_n(&s_sy_take, req, __ATOMIC_RELEASE);
  s_sy_busy = 1;
  const uint32_t t0 = Es_Ms();
  if (!s_sy.ix && s_sy_bkst != 1) { const uint8_t r = Sy_LoadBank(0); s_sy_bkst = r ? r : 1; }
  uint8_t miss = 0;
  int32_t *b = s_sy.ix ? Sy_Build(txt, miss) : nullptr;
  s_sy_miss = miss; s_sy_ok = b != nullptr;
  if (b) { s_sy_len = (uint32_t)b[0]; s_sy_phr++; }
  const int slot = req & 1;
  __atomic_store_n(&s_sy_g[slot], (int16_t)-1, __ATOMIC_RELEASE);
  int32_t *old = s_sy_b[slot];
  if (old) { if (Retire(old, false)) Smp_Free(old); else s_old_lost++; }
  __atomic_store_n(&s_sy_b[slot], b, __ATOMIC_RELEASE);
  __atomic_store_n(&s_sy_g[slot], (int16_t)req, __ATOMIC_RELEASE);
  s_sy_ms = Es_Ms() - t0;
  s_sy_busy = 0;
}
void Work(void)
{
  while (s_ot != __atomic_load_n(&s_oh, __ATOMIC_ACQUIRE))
  {
    int32_t *b = s_old[s_ot];
    if (Retire(b, false)) Smp_Free(b); else s_old_lost++;
    __atomic_store_n(&s_ot, (s_ot + 1u) & (OLD_N - 1u), __ATOMIC_RELEASE);
  }
  Load_Run();
  Stm_Service();
  if (s_sprom_req) { s_sprom_req = false; Spk_LoadRom(); }
  Sy_Service();
  if (s_job_freeall)
  {
    s_job_freeall = false;
    const bool ok = Retire(nullptr, true);
    for (int i = 0; i < ES_FX; i++)
    {
      int32_t *b = s_fxbuf[i];
      if (!b) continue;
      s_fxbuf[i] = nullptr;
      if (ok) { s_fx_mem -= (uint32_t)b[0] * 2u + 4u; Es_Free(b); }
    }
    if (ok) s_fx_mem = 0;
  }
  for (int w = 0; w < 2; w++)
  {
    uint32_t m = __atomic_exchange_n(&s_jobs[w], 0u, __ATOMIC_ACQ_REL);
    while (m)
    {
      const int bit = __builtin_ctz(m); m &= m - 1u;
      const int fx = w * 32 + bit;
      const uint16_t gen = s_fxgen[fx];
      const FxDesc d = s_fxd[fx];
      if (!s_tmp) s_tmp = (int16_t *)Es_Ps(FX_MAX * sizeof(int16_t));
      if (!s_tmp) { Err(d.preset ? 0x11 : 0x10, ER_MEM); continue; }
      SfxrParams sp;
      if (d.preset) Sfxr_Preset(sp, d.kind, d.seed); else Sfxr_FromBytes(sp, d.b);
      const uint32_t t0 = Es_Ms();
      size_t n = Sfxr_RenderEx(sp, d.preset ? d.seed : 1u, s_tmp, FX_MAX, 2, 2);
      const uint32_t dt = Es_Ms() - t0;
      s_fx_renders++; s_fx_last_ms = dt; if (dt > s_fx_worst_ms) s_fx_worst_ms = dt;
      if (gen != s_fxgen[fx]) { Job(fx); continue; }
      if (n < 2) n = 2;
      int32_t *old = s_fxbuf[fx];
      const uint32_t old_sz = old ? (uint32_t)old[0] * 2u + 4u : 0u;
      const uint32_t sz = (uint32_t)n * 2u + 4u;
      if (s_fx_mem - old_sz + sz > FX_MEM_MAX) { Err(d.preset ? 0x11 : 0x10, ER_MEM); continue; }
      int32_t *b = (int32_t *)Es_Ps(sz + 2u);
      if (!b) { Err(d.preset ? 0x11 : 0x10, ER_MEM); continue; }
      b[0] = (int32_t)n;
      memcpy(b + 1, s_tmp, n * sizeof(int16_t));
      __atomic_store_n(&s_fxbuf[fx], b, __ATOMIC_RELEASE);
      s_fx_mem += sz;
      if (old) { if (Retire(old, false)) { Es_Free(old); s_fx_mem -= old_sz; } }
    }
  }
}
#ifdef ESP_PLATFORM
TaskHandle_t s_worker = nullptr;
void Worker_Task(void *)
{
  for (;;)
  {
    const bool a = s_stm == 1 || s_stm == 3;
    Es_Prio(a ? 2 : 1);
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(a ? 10 : 500));
    if (s_stm) Stm_Service();
    Es_Prio(1);
    Work();
  }
}
void Worker_Kick(void) { if (s_worker) xTaskNotifyGive(s_worker); }
#else
void Worker_Kick(void) { Work(); }
#endif

struct Voice { const int16_t *d; const int32_t *blk; uint32_t len, pos, frac, step, base; uint8_t vol, pan, fx, grp; int8_t pitch; bool on, wait, loop; uint16_t waitb; uint32_t age; uint8_t syg; };
Voice s_v[ES_VOICES];
Esfm *s_fm = nullptr;
bool  s_fm_hot = false;
uint8_t s_fm_hq = 0;
bool s_fmp = false; int16_t s_fmpv = 0; int16_t s_fmh[64];
inline int Fm_RateHz(void) { return s_fm_hq ? 48000 : 24000; }
void Fm_Init(void) { if (s_fm) Esfm_Init(*s_fm, Fm_RateHz()); s_fmp = false; }
ES_HOT int Fm_Render(int16_t *out, size_t n)
{
  if (s_fm->rate != 24000) return Esfm_Render(*s_fm, out, n);
  int act = 0;
  if (n && s_fmp) { *out++ = s_fmpv; n--; s_fmp = false; act |= s_fmpv != 0; }
  while (n)
  {
    size_t pairs = (n + 1) / 2; if (pairs > 64) pairs = 64;
    act |= Esfm_Render(*s_fm, s_fmh, pairs);
    int prev = s_fm->up_last;
    for (size_t i = 0; i < pairs; i++)
    {
      const int v = s_fmh[i];
      *out++ = (int16_t)((prev + v) >> 1); n--;
      if (n) { *out++ = (int16_t)v; n--; } else { s_fmp = true; s_fmpv = (int16_t)v; }
      prev = v;
    }
    s_fm->up_last = (int16_t)prev;
  }
  return act;
}
uint64_t s_mus_smp = 0;
void Evt_Push(uint8_t c, uint8_t a, uint8_t b = 0);
void Mark_Rearm(uint8_t src, bool all);
uint32_t s_mod_blk = 0; volatile uint32_t s_mod_avg = 0;
void Mod_EvCb(uint8_t c, uint8_t a)
{
  if (c == 2 && a == 1) { s_mp.loops++; s_mus_smp = 0; Mark_Rearm(0, false); }
  Evt_Push(c, a);
}
void Mus_KeyOff(bool off)
{
  if (!s_fm) return;
  for (int c = 0; c < 9; c++) Esfm_Write(*s_fm, (uint8_t)(0xB0 + c), off ? (uint8_t)(s_mp.b0[c] & ~0x20) : s_mp.b0[c]);
  s_fm_hot = true;
}
__attribute__((noinline)) void Mus_Stop(void)
{
  if (s_mp.on && s_mp.kind == 0) Mus_KeyOff(true);
  if (s_modb) s_modb->m.on = 0;
  s_mp.on = false; s_mp.pause = false; s_mp.blk = nullptr; s_mus_on = false; s_mp.kind = 0;
}
__attribute__((noinline)) void Mus_Play(uint8_t flags, uint32_t hz)
{
  Mus_Stop();
  const int32_t *b = __atomic_load_n(&s_mus, __ATOMIC_ACQUIRE);
  if (!b || !s_fm) return;
  const uint8_t *d = (const uint8_t *)(b + 3); const uint32_t n = (uint32_t)b[1];
  if (Mod_Detect(d, n))
  {
    if (!s_modb || !Mod_Load(s_modb->m, d, n)) return;
    Mod_Start(s_modb->m, d, flags & 1, 48000);
    s_modb->m.sep = s_mod_sep; s_modb->m.mute = s_mod_mute; s_modb->k.qon = 0;
    s_mp.kind = 1; s_mp.blk = b; s_mp.d = d; s_mp.hz = 0; s_mp.loops = 0; s_mus_smp = 0; Mark_Rearm(0, true);
    s_mp.loop = flags & 1; s_mp.on = true; s_mus_on = true;
    return;
  }
  const uint32_t l1 = (uint32_t)d[0] | (uint32_t)d[1] << 8;
  if (l1 && l1 % 4u == 0 && l1 + 2u <= n) { s_mp.start = 2; s_mp.end = 2 + l1; } else { s_mp.start = 0; s_mp.end = n & ~3u; }
  if (s_mp.end <= s_mp.start) return;
  Fm_Init();
  memset(s_mp.b0, 0, sizeof s_mp.b0);
  s_mp.blk = b; s_mp.d = d; s_mp.pos = s_mp.start; s_mp.w = 0; s_mp.hz = hz; s_mp.loops = 0; s_mus_smp = 0; Mark_Rearm(0, true);
  s_mp.spt = (uint32_t)((48000ull << 16) / hz);
  s_mp.loop = flags & 1; s_mp.on = true; s_mus_on = true; s_fm_hot = true;
}
ES_HOT void Mus_Due(void)
{
  for (int k = 0; k < 4096 && s_mp.on && s_mp.w < 0x10000u; k++)
  {
    if (s_mp.pos + 4u > s_mp.end)
    {
      if (s_mp.loop) { s_mp.pos = s_mp.start; s_mp.loops++; s_mus_smp = 0; Mark_Rearm(0, false); Evt_Push(2, 1); }
      else { Mus_Stop(); Evt_Push(2, 0); return; }
      continue;
    }
    const uint8_t *q = s_mp.d + s_mp.pos; s_mp.pos += 4;
    if (q[0] >= 0xB0 && q[0] <= 0xB8) s_mp.b0[q[0] - 0xB0] = q[1];
    Esfm_Write(*s_fm, q[0], q[1]);
    s_mp.w += (uint64_t)((uint32_t)q[2] | (uint32_t)q[3] << 8) * s_mp.spt;
  }
  if (s_mp.on && s_mp.w < 0x10000u) s_mp.w = 0x10000u;
}
uint8_t s_mvol = 255, s_gvol[3] = { 255, 255, 255 };
uint32_t s_age = 0;
const uint32_t STEP0 = (uint32_t)(((uint64_t)FX_RATE << 16) / 48000u);
const uint32_t k_semi[49] = {
  16384, 17358, 18390, 19484, 20643, 21870, 23170, 24548, 26008, 27554, 29193, 30929,
  32768, 34716, 36781, 38968, 41285, 43740, 46341, 49097, 52016, 55109, 58386, 61858,
  65536, 69433, 73562, 77936, 82570, 87480, 92682, 98193, 104032, 110218, 116772, 123715,
  131072, 138866, 147123, 155872, 165140, 174960, 185364, 196386, 208064, 220436, 233544, 247431, 262144 };

void V_Stop(Voice &v) { v.on = false; v.wait = false; v.d = nullptr; v.blk = nullptr; }
__attribute__((noinline)) void V_Start(Voice &v)
{
  if (v.fx == 0xFE)
  {
    const int slot = v.syg & 1;
    if (__atomic_load_n(&s_sy_g[slot], __ATOMIC_ACQUIRE) != (int16_t)v.syg) return;
    const int32_t *b = __atomic_load_n(&s_sy_b[slot], __ATOMIC_ACQUIRE);
    if (!b) { V_Stop(v); Evt_Push(1, (uint8_t)(&v - s_v)); return; }
    v.blk = b; v.d = Smp_Data(b); v.len = (uint32_t)b[0]; v.pos = 0; v.frac = 0;
    v.base = v.step = (uint32_t)(((uint64_t)(uint32_t)b[1] << 16) / 48000u);
    if (v.pitch) v.step = (uint32_t)(((uint64_t)v.base * k_semi[v.pitch + 24]) >> 16);
    v.wait = false; v.on = true;
    return;
  }
  const int32_t *b = __atomic_load_n(&s_fxbuf[v.fx], __ATOMIC_ACQUIRE);
  if (!b) return;
  v.blk = b; v.d = (const int16_t *)(b + 1); v.len = (uint32_t)b[0]; v.pos = 0; v.frac = 0; v.wait = false; v.on = true;
}
int  V_Pick(int vi)
{
  if (vi != 0xFF) return vi;
  uint32_t oldest = 0xFFFFFFFFu; int ov = 0;
  for (int i = 0; i < ES_VOICES; i++) { if (!s_v[i].on && !s_v[i].wait) return i; if (s_v[i].age < oldest) { oldest = s_v[i].age; ov = i; } }
  return ov;
}
uint8_t s_musvol = 255;
__attribute__((noinline)) void Evt_Push(uint8_t c, uint8_t a, uint8_t b)
{
  if (!(s_evmask & (1u << (c - 1u)))) return;
  const uint32_t h = s_eqh;
  if (h - __atomic_load_n(&s_eqt, __ATOMIC_ACQUIRE) >= EVQ_N) { s_eq_lost++; return; }
  s_evq[h & (EVQ_N - 1u)] = EsEvt{ c, a, b };
  __atomic_store_n(&s_eqh, h + 1u, __ATOMIC_RELEASE);
}
struct Fade { uint8_t tgt, end, from; bool on, stop; int32_t cur, inc; uint32_t left; };
#define FADE_N 8
Fade s_fd[FADE_N];
uint8_t *Fade_Ptr(uint8_t tgt)
{
  switch (tgt)
  {
    case 0: return &s_mvol;
    case 1: case 2: case 3: return &s_gvol[tgt - 1];
    case 4: return (uint8_t *)&s_stm_vol;
    case 5: return &s_musvol;
    case 6: return &s_e_lvl;
    case 7: return &s_r_lvl;
    default: return (tgt >= 0x10 && tgt < 0x10 + ES_VOICES) ? &s_v[tgt - 0x10].vol : nullptr;
  }
}
void Fade_Stop(uint8_t tgt)
{
  switch (tgt)
  {
    case 0: for (auto &v : s_v) V_Stop(v); Mus_Stop(); if (s_stm) s_stm_stop = true; break;
    case 1: case 2: for (auto &v : s_v) if (v.grp == tgt - 1) V_Stop(v); break;
    case 3: Mus_Stop(); if (s_stm) s_stm_stop = true; break;
    case 4: if (s_stm) s_stm_stop = true; break;
    case 5: Mus_Stop(); break;
    case 6: case 7: break;
    default: V_Stop(s_v[tgt - 0x10]); break;
  }
}
__attribute__((noinline)) void Fade_Start(uint8_t tgt, uint8_t lvl, uint32_t ms)
{
  const bool stop = tgt & 0x80; tgt &= 0x7F;
  uint8_t *p = Fade_Ptr(tgt); if (!p) return;
  Fade *f = nullptr;
  for (auto &x : s_fd) if (x.on && x.tgt == tgt) f = &x;
  if (!f) for (auto &x : s_fd) if (!x.on) { f = &x; break; }
  if (!f) f = &s_fd[0];
  const uint32_t n = ms * 48u;
  f->tgt = tgt; f->end = lvl; f->from = *p; f->stop = stop && lvl == 0; f->on = true;
  f->cur = (int32_t)*p << 16; f->left = n;
  f->inc = n ? (int32_t)((((int64_t)lvl << 16) - f->cur) / (int64_t)n) : 0;
}
ES_HOT void Fade_Tick(uint32_t n)
{
  for (auto &f : s_fd)
  {
    if (!f.on) continue;
    uint8_t *p = Fade_Ptr(f.tgt);
    if (f.left > n) { f.left -= n; f.cur += f.inc * (int32_t)n; *p = (uint8_t)(f.cur >> 16); continue; }
    f.on = false; *p = f.end;
    if (f.stop) { Fade_Stop(f.tgt); *p = f.from; }
    Evt_Push(4, f.tgt);
  }
}
uint8_t s_dk_lvl = 255, s_dk_att = 0, s_dk_rel = 0, s_dk_mask = 0; uint32_t s_dk = 255u << 16;
inline uint32_t Duck_G(void) { return s_dk >> 16; }
ES_HOT bool Duck_Tick(uint32_t n)
{
  bool trig = false;
  if (s_dk_lvl < 255) for (auto &v : s_v) if ((v.on || v.wait) && v.grp < 2 && (s_dk_mask & (1u << v.grp))) { trig = true; break; }
  if (s_dk_lvl < 255 && s_spk && s_spk->on && s_spk->grp < 2 && (s_dk_mask & (1u << s_spk->grp))) trig = true;
  const uint32_t tg = (trig ? s_dk_lvl : 255u) << 16;
  if (s_dk == tg) return false;
  const uint32_t tm = (trig ? s_dk_att : s_dk_rel) * 480u;
  const uint32_t st = tm ? (uint32_t)((255ull << 16) * n / tm) : 0xFFFFFFFFu;
  if (s_dk < tg) s_dk = tg - s_dk <= st ? tg : s_dk + st; else s_dk = s_dk - tg <= st ? tg : s_dk - st;
  return true;
}
struct Mark { bool on, rep, fired; uint8_t src; uint32_t ms; };
Mark s_mk[8];
__attribute__((noinline)) void Mark_Rearm(uint8_t src, bool all) { for (auto &m : s_mk) if (m.on && m.src == src && (all || m.rep)) m.fired = false; }
uint32_t s_lpt = 0, s_lp_gen = 0;
uint32_t s_stm_frm0 = 0;
void Mark_Set(uint8_t a, uint32_t ms)
{
  const uint8_t id = a & 7, src = (a >> 3) & 3;
  if (src == 3) { if (a & 0x40) { for (auto &m : s_mk) m.on = false; } else s_mk[id].on = false; return; }
  Mark &m = s_mk[id]; m.on = true; m.rep = (a & 0x80) != 0; m.src = src & 1; m.ms = ms;
  const uint8_t st = s_stm;
  m.fired = m.src == 0 ? (s_mp.on && s_pos_mus_ms > ms) : ((st == 1 || st == 2) && s_pos_stm_ms > ms);
}
__attribute__((noinline)) void Pos_Tick(void)
{
  const uint8_t st = __atomic_load_n(&s_stm, __ATOMIC_ACQUIRE);
  const uint32_t g = __atomic_load_n(&s_stm_gen, __ATOMIC_ACQUIRE);
  if (g != s_lp_gen) { s_lp_gen = g; s_lpt = s_lpbase; s_stm_frm0 = 0; Mark_Rearm(1, true); }
  const uint32_t rt = __atomic_load_n(&s_rtl, __ATOMIC_ACQUIRE);
  if (st == 1 || st == 2)
    while (s_lpt != __atomic_load_n(&s_lph, __ATOMIC_ACQUIRE) && (int32_t)(rt - s_lpm[s_lpt & 7u]) >= 0)
    { s_stm_frm0 = s_lpm[s_lpt & 7u]; s_lpt++; Mark_Rearm(1, false); Evt_Push(3, 1); }
  const uint32_t mms = (uint32_t)(s_mus_smp * 1000u / 48000u);
  const uint32_t sms = (st == 1 || st == 2) && s_stm_rate ? (uint32_t)((uint64_t)(rt - s_stm_frm0) * 1000u / s_stm_rate) : 0u;
  s_pos_mus_ms = s_mp.on ? mms : 0u; s_pos_stm_ms = sms;
  for (int i = 0; i < 8; i++)
  {
    Mark &m = s_mk[i];
    if (!m.on || m.fired) continue;
    if (m.src == 0 ? (s_mp.on && mms >= m.ms) : ((st == 1 || st == 2) && sms >= m.ms)) { m.fired = true; Evt_Push(5, (uint8_t)i); }
  }
}
void Sync_Reset(void)
{
  for (auto &f : s_fd) f.on = false;
  for (auto &m : s_mk) m.on = false;
  s_musvol = 255; s_dk_lvl = 255; s_dk_att = s_dk_rel = s_dk_mask = 0; s_dk = 255u << 16;
}

void Dsp_Reset(void);
__attribute__((noinline)) void Apply(const EsEv &e)
{
  switch (e.ty)
  {
    case EV_OPL: if (s_fm) { Esfm_Write(*s_fm, e.a, e.b); s_fm_hot = true; } break;
    case EV_OPLRESET: Mus_Stop(); Fm_Init(); s_fm_hot = false; break;
    case EV_MODSET: s_mod_sep = e.a; s_mod_mute = e.b; if (s_modb) { s_modb->m.sep = e.a; s_modb->m.mute = e.b; } break;
    case EV_MODJMP: if (s_modb && s_mp.on && s_mp.kind == 1) { s_modb->k.qon = 0; Mod_Jump(s_modb->m, e.a, e.b); } break;
    case EV_MODVOL: if (s_modb) Mod_SetVol(s_modb->k, e.a, e.b, (uint16_t)(e.c << 8 | e.d)); break;
    case EV_MODTEMPO: if (s_modb) s_modb->k.tempo = e.a; break;
    case EV_MODPITCH: if (s_modb) Mod_SetPitch(s_modb->k, (int8_t)e.a, (int8_t)e.b); break;
    case EV_MODQJ:
      if (!s_modb) break;
      if (e.a == 0xFF) { s_modb->k.qon = 0; break; }
      if (s_mp.on && s_mp.kind == 1) { s_modb->k.qgrid = e.a; s_modb->k.qord = e.b; s_modb->k.qrow = e.c; s_modb->k.qon = 1; }
      break;
    case EV_SPK: if (s_spk) { SpkState &k = *s_spk; const uint8_t b3[3] = { e.b, e.c, e.d }; for (int i = 0; i < e.a && i < 3; i++) k.q[k.rh++ & 255u] = b3[i]; } break;
    case EV_SPSET: if (s_spk) { SpkState &k = *s_spk; k.vol = e.a; k.pan = e.b; k.grp = e.c; k.speed = e.d; k.step = Spk_StepOf(e.d); } break;
    case EV_SPSTOP: if (s_spk) Spk_Stop(*s_spk); break;
    case EV_FMRATE: s_fm_hq = e.a; if (s_fm) Esfm_SetRate(*s_fm, Fm_RateHz()); s_fmp = false; break;
    case EV_MUS:
      if (e.a == 1) Mus_Play(e.b, (uint32_t)e.c << 8 | e.d);
      else if (e.a == 0) Mus_Stop();
      else if (s_mp.on && s_mp.pause != (bool)e.b) { s_mp.pause = e.b; if (s_mp.kind == 0) Mus_KeyOff(e.b); }
      break;
    case EV_PLAY:
    {
      Voice &v = s_v[V_Pick(e.b)];
      V_Stop(v);
      v.fx = e.a; v.vol = e.c; v.pan = e.d; v.pitch = 0; v.base = v.step = STEP0; v.grp = 0; v.loop = false; v.age = ++s_age;
      v.wait = true; v.waitb = 0;
      V_Start(v);
      break;
    }
    case EV_SPLAY:
    {
      const int32_t *b = __atomic_load_n(&s_smp[e.a], __ATOMIC_ACQUIRE);
      if (!b) break;
      Voice &v = s_v[V_Pick(e.b)];
      V_Stop(v);
      v.blk = b; v.d = Smp_Data(b); v.len = (uint32_t)b[0]; v.pos = 0; v.frac = 0;
      v.base = v.step = (uint32_t)(((uint64_t)(uint32_t)b[1] << 16) / 48000u);
      v.loop = (b[2] & 0x80) != 0; v.grp = 1; v.fx = 0xFF;
      v.vol = e.c; v.pan = e.d; v.pitch = 0; v.age = ++s_age; v.wait = false; v.on = true;
      break;
    }
    case EV_SAY:
    {
      Voice &v = s_v[V_Pick(e.a)];
      V_Stop(v);
      v.fx = 0xFE; v.syg = e.d; v.vol = e.b; v.pan = e.c; v.pitch = 0; v.grp = 1; v.loop = false; v.age = ++s_age;
      v.wait = true; v.waitb = 0;
      V_Start(v);
      break;
    }
    case EV_STOP: if (e.a == 0xFF) { for (auto &v : s_v) V_Stop(v); } else V_Stop(s_v[e.a]); break;
    case EV_SET: s_v[e.a].vol = e.b; s_v[e.a].pan = e.c; break;
    case EV_PITCH: { Voice &v = s_v[e.a]; v.pitch = (int8_t)e.b; v.step = (uint32_t)(((uint64_t)v.base * k_semi[v.pitch + 24]) >> 16); break; }
    case EV_STM: if (e.a == 0) s_stm_pause = e.b; else { s_stm_vol = e.b; s_stm_pan = e.c; } break;
    case EV_MASTER: s_mvol = e.a; break;
    case EV_GROUP: s_gvol[e.a] = e.b; break;
    case EV_FADE: Fade_Start(e.a, e.b, (uint32_t)e.c << 8 | e.d); break;
    case EV_DUCK: s_dk_lvl = e.a; s_dk_att = e.b; s_dk_rel = e.c; s_dk_mask = e.d; break;
    case EV_ECHO: s_e_ms = (uint16_t)(e.a << 8 | e.b); s_e_fb = e.c; s_e_damp = e.d; break;
    case EV_ECHOL: s_e_lvl = e.a; s_e_flags = e.b; break;
    case EV_REV: s_r_size = e.a; s_r_damp = e.b; s_r_lvl = e.c; break;
    case EV_SEND: for (int g = 0; g < 3; g++) if (e.a == 0xFF || e.a == g) { s_es[g] = e.b; s_rs[g] = e.c; } break;
    case EV_MARK: Mark_Set(e.a, (uint32_t)e.b << 16 | (uint32_t)e.c << 8 | e.d); break;
    case EV_RESET:
      Mus_Stop();
      for (auto &v : s_v) V_Stop(v);
      s_fm_hq = 0; Fm_Init();
      s_fm_hot = false; s_mvol = 255; s_gvol[0] = s_gvol[1] = s_gvol[2] = 255;
      Sync_Reset(); Dsp_Reset();
      if (s_spk) { Spk_Stop(*s_spk); Spk_Defaults(*s_spk); }
      if (s_modb) Mod_CtlReset(s_modb->k);
      break;
    default: break;
  }
}
int32_t s_aL[128], s_aR[128];
int32_t s_xL[128], s_xR[128], s_xM[128];
bool s_dspb = false;
uint32_t s_ew = 0, s_efill = 0;
int32_t s_elpL = 0, s_elpR = 0; bool s_eclr = true;
uint16_t s_rci[4] = {}, s_rai[2] = {}; int32_t s_rlp[4] = {}; bool s_rclr = true;
int32_t s_pwl = 0, s_pwr = 0;
uint32_t s_dsp_tail = 0;
volatile uint32_t s_ren_avg = 0, s_fm_avg = 0, s_ren_max = 0; uint32_t s_fm_blk = 0;
volatile uint32_t s_dsp_us = 0, s_dsp_avg = 0;
bool Dsp_Send(void) { for (int g = 0; g < 3; g++) if ((s_es[g] && s_e_lvl && s_e_ms) || (s_rs[g] && s_r_lvl)) return true; return false; }
bool Dsp_On(void) { return Dsp_Send() || s_dsp_tail; }
void Dsp_Reset(void)
{
  for (int g = 0; g < 3; g++) s_es[g] = s_rs[g] = 0;
  s_e_lvl = s_e_fb = s_e_damp = s_e_flags = 0; s_e_ms = 0; s_r_lvl = 0; s_r_size = 128; s_r_damp = 128;
  s_dsp_tail = 0; s_eclr = s_rclr = true; s_pwl = s_pwr = 0;
}
ES_HOT inline void Bus_Add(size_t i, int32_t x, int32_t y, uint8_t g)
{
  const int32_t se = s_es[g], sr = s_rs[g];
  if (se) { s_xL[i] += (x * se) >> 8; s_xR[i] += (y * se) >> 8; }
  if (sr) s_xM[i] += ((x + y) * sr) >> 9;
}
inline int16_t Sat16(int32_t v) { return (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v)); }
ES_HOT __attribute__((noinline)) void Dsp_Block(size_t n)
{
  const bool eon = s_e_lvl && s_e_ms, ron = s_r_lvl != 0;
  int16_t *const eb = s_ebuf; int16_t *const rb = s_rbuf;
  const bool ew = eon && eb, rw = ron && rb;
  if (ew && s_eclr) { s_efill = 0; s_elpL = s_elpR = 0; s_eclr = false; }
  if (!eon) s_eclr = true;
  if (rw && s_rclr) { memset(rb, 0, Rev_Bytes()); memset(s_rlp, 0, sizeof s_rlp); s_rclr = false; }
  if (!ron) s_rclr = true;
  const uint32_t d = (uint32_t)s_e_ms * 24u, em = ECHO_N - 1u;
  const int32_t efb = s_e_fb > 240 ? 240 : s_e_fb, edk = 256 - s_e_damp, elv = s_e_lvl;
  const int32_t rfb = 179 + (s_r_size * 72) / 255;
  const int32_t rdk = s_r_damp, rlv = s_r_lvl;
  int16_t *cb[4] = {}, *ab[2] = {};
  if (rw) { int16_t *p = rb; for (int k = 0; k < 4; k++) { cb[k] = p; p += k_rcomb[k]; } for (int k = 0; k < 2; k++) { ab[k] = p; p += k_rap[k]; } }
  bool loud = false;
  for (size_t i = 0; i < n; i += 2)
  {
    const size_t j = i + 1 < n ? i + 1 : i;
    const int32_t eL = (s_xL[i] + s_xL[j]) >> 1, eR = (s_xR[i] + s_xR[j]) >> 1, rin = (s_xM[i] + s_xM[j]) >> 1;
    int32_t wl = 0, wr = 0;
    if (ew)
    {
      int16_t *rp = eb + ((s_ew - d) & em) * 2u, *wp = eb + (s_ew & em) * 2u;
      const bool ok = s_efill >= d; if (s_efill < ECHO_N) s_efill++;
      const int32_t dL = ok ? rp[0] : 0, dR = ok ? rp[1] : 0;
      s_elpL += ((dL - s_elpL) * edk) / 256; s_elpR += ((dR - s_elpR) * edk) / 256;
      const int32_t fL = (s_elpL * efb) / 256, fR = (s_elpR * efb) / 256;
      int32_t xL = eL + fL, xR = eR + fR;
      if (s_e_flags & 1) { xL = ((eL + eR) >> 1) + fR; xR = fL; }
      wp[0] = Sat16(xL); wp[1] = Sat16(xR); s_ew++;
      wl += (dL * elv) >> 8; wr += (dR * elv) >> 8;
      if (dL > 8 || dL < -8 || dR > 8 || dR < -8) loud = true;
    }
    if (rw)
    {
      const int32_t in = rin >> 3;
      int32_t o = 0;
      for (int k = 0; k < 4; k++)
      {
        int16_t &x = cb[k][s_rci[k]];
        const int32_t y = x;
        s_rlp[k] = y + ((s_rlp[k] - y) * rdk) / 256;
        x = Sat16(in + (s_rlp[k] * rfb) / 256);
        if (++s_rci[k] >= k_rcomb[k]) s_rci[k] = 0;
        o += y;
      }
      for (int k = 0; k < 2; k++)
      {
        int16_t &x = ab[k][s_rai[k]];
        const int32_t b = x;
        x = Sat16(o + b / 2);
        o = b - o;
        if (++s_rai[k] >= k_rap[k]) s_rai[k] = 0;
      }
      const int32_t w = (o * rlv) >> 8;
      wl += w; wr += w;
      if (o > 16 || o < -16) loud = true;
    }
    if (eL | eR | rin) loud = true;
    s_aL[i] += (s_pwl + wl) >> 1; s_aR[i] += (s_pwr + wr) >> 1;
    if (j != i) { s_aL[j] += wl; s_aR[j] += wr; }
    s_pwl = wl; s_pwr = wr;
  }
  if (loud) s_dsp_tail = (ew ? d * 2u : 0u) + 24000u;
  else s_dsp_tail = s_dsp_tail > n ? s_dsp_tail - (uint32_t)n : 0u;
}
int16_t s_fmb[128];
uint32_t s_sfr = 0; int16_t s_cur[2], s_nxt[2]; bool s_sprim = false;
__attribute__((noinline)) void Stm_Render(size_t a, size_t b)
{
  const uint8_t st = __atomic_load_n(&s_stm, __ATOMIC_ACQUIRE);
  if (st != 1 && st != 2) { s_sprim = false; return; }
  { static uint32_t seen = 0; const uint32_t g = __atomic_load_n(&s_stm_gen, __ATOMIC_ACQUIRE); if (g != seen) { seen = g; s_sprim = false; } }
  if (s_stm_pause) return;
  const uint32_t m = s_rcap - 1u;
  uint32_t t = s_rtl; const uint32_t h = __atomic_load_n(&s_rhd, __ATOMIC_ACQUIRE);
  if (!s_sprim)
  {
    if (h - t < 2) { if (st == 2) { __atomic_store_n(&s_stm, 3, __ATOMIC_RELEASE); Evt_Push(3, 0); } return; }
    { uint32_t pr = s_stm_rate / 4u; if (pr > s_rcap / 2u) pr = s_rcap / 2u; if (st == 1 && h - t < pr) return; }
    s_cur[0] = s_ring[(t & m) * 2]; s_cur[1] = s_ring[(t & m) * 2 + 1]; t++;
    s_nxt[0] = s_ring[(t & m) * 2]; s_nxt[1] = s_ring[(t & m) * 2 + 1]; t++;
    s_sfr = 0; s_sprim = true;
  }
  const uint32_t step = (uint32_t)(((uint64_t)s_stm_rate << 16) / 48000u);
  const uint32_t g = ((uint32_t)s_stm_vol * s_gvol[2] * s_mvol) / (255u * 255u) * Duck_G() / 255u;
  const int32_t gl = (int32_t)(g * (uint32_t)(s_stm_pan <= 128 ? 128 : 255 - s_stm_pan) / 128u);
  const int32_t gr = (int32_t)(g * (uint32_t)(s_stm_pan >= 127 ? 128 : s_stm_pan + 1) / 128u);
  for (size_t i = a; i < b; i++)
  {
    const int32_t l = s_cur[0] + (((s_nxt[0] - s_cur[0]) * (int32_t)s_sfr) >> 16);
    const int32_t r = s_cur[1] + (((s_nxt[1] - s_cur[1]) * (int32_t)s_sfr) >> 16);
    const int32_t x = (l * gl) >> 8, y = (r * gr) >> 8;
    s_aL[i] += x; s_aR[i] += y;
    if (s_dspb) Bus_Add(i, x, y, 2);
    s_sfr += step;
    while (s_sfr >= 0x10000u)
    {
      s_sfr -= 0x10000u;
      s_cur[0] = s_nxt[0]; s_cur[1] = s_nxt[1];
      if (t != h) { s_nxt[0] = s_ring[(t & m) * 2]; s_nxt[1] = s_ring[(t & m) * 2 + 1]; t++; }
      else if (st == 2) { __atomic_store_n(&s_rtl, t, __ATOMIC_RELEASE); __atomic_store_n(&s_stm, 3, __ATOMIC_RELEASE); s_sprim = false; Evt_Push(3, 0); return; }
      else s_stm_under++;
    }
  }
  __atomic_store_n(&s_rtl, t, __ATOMIC_RELEASE);
}
__attribute__((noinline)) void Spk_Feed(SpkState &k, Sp0256 &sp)
{
  while (k.out != k.rh)
  {
    const uint8_t c = k.q[k.out & 255u];
    if (c >= 0xC0) { if (!Sp_Sby(sp)) break; Evt_Push(1, c); }
    else { if (!Sp_Lrq(sp)) break; Sp_Ald(sp, c); }
    k.out++;
  }
  s_spk_out = k.out;
}
ES_HOT void Spk_Seg(size_t a, size_t b, bool stereo)
{
  SpkState &k = *s_spk;
  if (!k.on) { k.on = 1; s_spk_busy = 1; k.frac = 0; k.prev = k.cur = 0; k.bn = k.bp = 0; }
  const uint8_t vg = k.grp < 3 ? k.grp : 0;
  const uint32_t g = ((uint32_t)k.vol * s_gvol[vg] * s_mvol) / (255u * 255u);
  int32_t gl = (int32_t)g, gr = (int32_t)g;
  if (stereo)
  {
    gl = (int32_t)(g * (uint32_t)(k.pan <= 128 ? 128 : 255 - k.pan) / 128u);
    gr = (int32_t)(g * (uint32_t)(k.pan >= 127 ? 128 : k.pan + 1) / 128u);
  }
  const bool bus = s_dspb && (s_es[vg] | s_rs[vg]);
  Sp0256 sp = k.sp; int16_t buf[16]; memcpy(buf, k.buf, sizeof buf);
  const uint8_t *const rom = s_sprom;
  uint32_t frac = k.frac, bp = k.bp, bn = k.bn; const uint32_t step = k.step; int32_t prev = k.prev, cur = k.cur;
  for (size_t i = a; i < b; i++)
  {
    frac += step;
    while (frac >= 65536u)
    {
      frac -= 65536u; prev = cur;
      if (bp >= bn) { Spk_Feed(k, sp); Sp_Render(sp, rom, buf, 16); bn = 16; bp = 0; }
      cur = buf[bp++];
    }
    const int32_t s = prev + (((cur - prev) * (int32_t)frac) >> 16);
    const int32_t x = (s * gl) >> 7, y = (s * gr) >> 7;
    s_aL[i] += x; s_aR[i] += y;
    if (bus) Bus_Add(i, x, y, vg);
  }
  k.sp = sp; memcpy(k.buf, buf, sizeof buf);
  k.frac = frac; k.bp = (uint8_t)bp; k.bn = (uint8_t)bn; k.prev = (int16_t)prev; k.cur = (int16_t)cur;
  if (k.out == k.rh && Sp_Sby(sp))
  {
    k.on = 0; s_spk_busy = 0; k.prev = k.cur = 0; k.frac = 0;
    Evt_Push(1, 0x80);
  }
}
ES_HOT void RenderSeg(size_t a, size_t b, bool stereo)
{
  if (a >= b) return;
  if (s_spk && s_sprom && (s_spk->on || s_spk->out != s_spk->rh)) Spk_Seg(a, b, stereo);
  Stm_Render(a, b);
  for (auto &v : s_v)
  {
    if (!v.on) continue;
    const uint32_t g = ((uint32_t)v.vol * s_gvol[v.grp] * s_mvol) / (255u * 255u);
    int32_t gl = (int32_t)g, gr = (int32_t)g;
    if (stereo)
    {
      gl = (int32_t)(g * (uint32_t)(v.pan <= 128 ? 128 : 255 - v.pan) / 128u);
      gr = (int32_t)(g * (uint32_t)(v.pan >= 127 ? 128 : v.pan + 1) / 128u);
    }
    const uint8_t vg = v.grp < 3 ? v.grp : 0; const bool bus = s_dspb && (s_es[vg] | s_rs[vg]);
    const int16_t *d = v.d; uint32_t pos = v.pos, frac = v.frac; const uint32_t len = v.len, st = v.step;
    for (size_t i = a; i < b; i++)
    {
      if (pos + 1u >= len)
      {
        if (!v.loop) { v.on = false; break; }
        pos -= len - 1u; if (pos + 1u >= len) pos = 0;
      }
      const int32_t s0 = d[pos], s1 = d[pos + 1];
      const int32_t s = s0 + (((s1 - s0) * (int32_t)frac) >> 16);
      const int32_t x = (s * gl) >> 8, y = (s * gr) >> 8;
      s_aL[i] += x; s_aR[i] += y;
      if (bus) Bus_Add(i, x, y, vg);
      frac += st; pos += frac >> 16; frac &= 0xFFFFu;
    }
    v.pos = pos; v.frac = frac;
    if (!v.on) { V_Stop(v); Evt_Push(1, (uint8_t)(&v - s_v)); }
  }
  const bool imf = s_mp.on && s_mp.kind == 0;
  if (s_fm && (s_fm_hot || imf))
  {
    int act = 0; size_t i = a;
    while (i < b)
    {
      size_t k = b;
      const bool run = s_mp.on && s_mp.kind == 0 && !s_mp.pause;
      if (run) { Mus_Due(); if (s_mp.on) { const uint64_t c = s_mp.w >> 16; if (c < (uint64_t)(b - i)) k = i + (size_t)c; } }
      { const uint32_t f0 = Es_Us(); act |= Fm_Render(s_fmb + i, k - i); s_fm_blk += Es_Us() - f0; }
      if (run && s_mp.on) { s_mp.w -= (uint64_t)(k - i) << 16; s_mus_smp += k - i; }
      i = k;
    }
    const int32_t g = (int32_t)((uint32_t)s_gvol[2] * s_mvol / 255u * s_musvol / 255u * Duck_G() / 255u);
    for (size_t j = a; j < b; j++) { const int32_t s = (s_fmb[j] * g) >> 8; s_aL[j] += s; s_aR[j] += s; if (s_dspb) Bus_Add(j, s, s, 2); }
    if (!act && !(s_mp.on && s_mp.kind == 0)) s_fm_hot = false;
  }
  if (s_modb && s_mp.on && s_mp.kind == 1 && !s_mp.pause)
  {
    int32_t *const mL = s_modb->L, *const mR = s_modb->R;
    memset(mL + a, 0, (b - a) * sizeof(int32_t)); memset(mR + a, 0, (b - a) * sizeof(int32_t));
    const uint32_t m0 = Es_Us();
    const bool on = Mod_Render(s_modb->m, s_modb->k, s_mp.d, mL + a, mR + a, b - a, Mod_EvCb);
    s_mod_blk += Es_Us() - m0;
    s_mus_smp += b - a;
    const int32_t g = (int32_t)((uint32_t)s_gvol[2] * s_mvol / 255u * s_musvol / 255u * Duck_G() / 255u);
    for (size_t j = a; j < b; j++)
    {
      int32_t x = (mL[j] * g) >> 8, y = (mR[j] * g) >> 8;
      if (!stereo) { x = y = (x + y) >> 1; }
      s_aL[j] += x; s_aR[j] += y; if (s_dspb) Bus_Add(j, x, y, 2);
    }
    if (!on) Mus_Stop();
  }
}
inline int32_t Soft(int32_t x)
{
  const int32_t K = 20000, R = 32767 - K;
  if (x > K) { const int32_t e = x - K; return K + (int32_t)((int64_t)e * R / (e + R)); }
  if (x < -K) { const int32_t e = -K - x; return -K - (int32_t)((int64_t)e * R / (e + R)); }
  return x;
}
}

bool Es_Present(void) { return s_present; }
void Es_SetPresent(bool on)
{
  if (on)
  {
    if (!s_fm) { s_fm = (Esfm *)Es_In(sizeof(Esfm)); Fm_Init(); }
    if (!s_fxd) s_fxd = (FxDesc *)Es_Ps(ES_FX * sizeof(FxDesc));
    if (!s_modb) { s_modb = (ModBuf *)Es_Ps(sizeof(ModBuf)); if (s_modb) { memset(s_modb, 0, sizeof(ModBuf)); Mod_CtlReset(s_modb->k); } }
    if (!s_spk) { s_spk = (SpkState *)Es_Ps(sizeof(SpkState)); if (s_spk) { memset(s_spk, 0, sizeof(SpkState)); Spk_Stop(*s_spk); Spk_Defaults(*s_spk); s_spk_in = 0; } }
    if (s_sprom_st != 1) { s_sprom_st = 0; s_sprom_req = true; }
    if (s_fm && s_fxd && !s_ev) s_ev = (EsEv *)Es_Ps(EV_N * sizeof(EsEv));
#ifdef ESP_PLATFORM
    if (s_ev && !s_worker) xTaskCreatePinnedToCore(Worker_Task, "EsFx", 4096, nullptr, 1, &s_worker, 0);
    if (!s_worker) on = false;
#endif
    if (on) Worker_Kick();
    if (!s_ev) on = false;
  }
  if (!on && s_present && s_ev) CardReset(0);
  if (!on && s_stm) { s_stm_stop = true; Worker_Kick(); }
  if (on && !s_present) { s_busy = false; s_ignore = false; s_rh = s_rt = 0; s_err = s_errcmd = 0; s_errbit = false; }
  s_present = on;
}

static void Es_Poll(void)
{
  if (__atomic_load_n(&s_load_st, __ATOMIC_ACQUIRE) != 3) return;
  const uint8_t res = s_load_res;
  if (!res && s_lj.kind == 0)
  {
    for (int k = 0; k < s_bank_n; k++)
    {
      FxDesc &d = s_fxd[s_lj.dest + k];
      d.preset = false; memcpy(d.b, s_bank + k * 24, 24);
      s_fxdef[s_lj.dest + k] = true; s_fxgen[s_lj.dest + k]++; Job(s_lj.dest + k);
    }
    Worker_Kick();
  }
  if (s_lj.cmd) { if (res) Err(s_lj.cmd, res); Resp(res); }
  __atomic_store_n(&s_load_st, 0, __ATOMIC_RELEASE);
}

void Es_Write(uint16_t a, uint8_t v, uint32_t t)
{
  if (!s_present) return;
  Es_Poll();
  switch (a & 3)
  {
    case 0: s_opl_addr = v; break;
    case 1: OplWrite(s_opl_addr, v, t); break;
    case 2: CmdByte(v, t); break;
    default:
      if (v & 1) { s_busy = false; s_ignore = false; s_rh = s_rt = 0; s_err = 0; s_errbit = false; CardReset(t); }
      if (v & 2)
      {
        if (s_upl_buf) { Smp_Free(s_upl_buf); s_upl_buf = nullptr; }
        s_upl = false; s_busy = false; s_ignore = false;
      }
      if (v & 4) s_rh = s_rt = 0;
      if (v & 8) { s_err = 0; s_errcmd = 0; s_errbit = false; }
      break;
  }
}
uint8_t Es_Read(uint16_t a, uint32_t t)
{
  Es_Poll();
  switch (a & 3)
  {
    case 0: return OplStatus(t);
    case 1: return 0;
    case 2: { if (s_rh == s_rt) return 0; const uint8_t v = s_resp[s_rt]; s_rt = (uint8_t)((s_rt + 1) & 63); return v; }
    default:
    {
      uint8_t st = 0x40;
      if (s_errbit) st |= 0x20;
      if (s_busy || s_load_st) st |= 0x10;
      if (s_stm == 1 || s_stm == 2 || s_mus_on) st |= 0x08;
      if (s_vact) st |= 0x04;
      if (s_rh != s_rt) st |= 0x02;
      if (EvFill() > (EV_N * 3u) / 4u) st |= 0x01;
      return st;
    }
  }
}

void Es_AudioHouse(void)
{
  const uint32_t req = s_retire_req;
  if (req == s_retire_ack) return;
  for (auto &v : s_v)
    if ((v.on || v.wait) && (s_retire_all || v.blk == s_retire)) V_Stop(v);
  if (s_mp.blk && s_mp.blk == s_retire) Mus_Stop();
  s_retire_ack = req;
}
#ifndef ESP_PLATFORM
void Es_AudioHouseNow(void) { Es_AudioHouse(); }
void Es_BenchPump(void) { Work(); }
size_t Es_BenchSpkBytes(void) { return 1u + sizeof(SpkState) + 1u + sizeof(EsModCtl); }   // blocs 5 (parole) et 6 (MOD 1.1.93)
const int32_t *Es_BenchSay(int slot) { return s_sy_b[slot & 1]; }
#endif

void Es_ApplyUntil(uint32_t t, bool all)
{
  if (!s_ev) return;
  uint32_t tl = s_evt; const uint32_t h = __atomic_load_n(&s_evh, __ATOMIC_ACQUIRE);
  while (tl != h && (all || (int32_t)(s_ev[tl].t - t) <= 0)) { Apply(s_ev[tl]); tl = (tl + 1u) & (EV_N - 1u); }
  s_evt = tl;
}

ES_HOT bool Es_Render(int32_t *L, int32_t *R, size_t n, uint32_t t0, uint32_t t1, bool stereo, bool paused)
{
  if (!s_ev) return false;
  if (n > 128) n = 128;
  uint32_t tl = s_evt; const uint32_t h = __atomic_load_n(&s_evh, __ATOMIC_ACQUIRE);
  bool any = s_fm_hot || s_mp.on || s_stm == 1 || s_stm == 2;
  for (auto &v : s_v) any |= v.on || v.wait;
  for (auto &f : s_fd) any |= f.on;
  any |= s_dk != (255u << 16);
  any |= s_dsp_tail != 0;
  any |= s_spk && s_sprom && (s_spk->on || s_spk->out != s_spk->rh);
  if (!any && tl == h) { s_vact = 0; s_pos_mst = 0; return false; }
  if (paused) return false;
  const uint32_t ru0 = Es_Us(); s_fm_blk = 0; s_mod_blk = 0;
  memset(s_aL, 0, n * sizeof(int32_t)); memset(s_aR, 0, n * sizeof(int32_t));
  const bool dsp = Dsp_On();
  s_dspb = dsp;
  if (dsp) { memset(s_xL, 0, n * sizeof(int32_t)); memset(s_xR, 0, n * sizeof(int32_t)); memset(s_xM, 0, n * sizeof(int32_t)); }
  for (auto &v : s_v) if (v.wait) { V_Start(v); if (v.wait && ++v.waitb > (v.fx == 0xFE ? 1500 : 200)) V_Stop(v); }
  const uint32_t span = t1 - t0;
  size_t pos = 0;
  while (tl != h)
  {
    const EsEv &e = s_ev[tl];
    const int32_t dt = (int32_t)(e.t - t0);
    size_t k = 0;
    if (dt > 0) { if (!span || (uint32_t)dt >= span) break; k = (size_t)(((uint64_t)(uint32_t)dt * n) / span); }
    if (k > pos) { RenderSeg(pos, k, stereo); pos = k; }
    Apply(e);
    tl = (tl + 1u) & (EV_N - 1u);
  }
  s_evt = tl;
  RenderSeg(pos, n, stereo);
  if (dsp) { const uint32_t u0 = Es_Us(); Dsp_Block(n); const uint32_t du = Es_Us() - u0; if (du > s_dsp_us) s_dsp_us = du; s_dsp_avg = (s_dsp_avg * 63u + du * 16u) / 64u; }
  Fade_Tick((uint32_t)n); Duck_Tick((uint32_t)n); Pos_Tick();
  s_pos_mst = s_mp.on ? (s_mp.pause ? 2 : 1) : 0; s_pos_loops = (uint8_t)(s_mp.loops > 255 ? 255 : s_mp.loops);
  uint8_t va = 0; for (auto &v : s_v) va += v.on;
  if (s_spk && s_spk->on) va++;
  s_vact = va;
  { const uint32_t du = Es_Us() - ru0; if (du > s_ren_max) s_ren_max = du; s_ren_avg = (s_ren_avg * 63u + du * 16u) / 64u; s_fm_avg = (s_fm_avg * 63u + s_fm_blk * 16u) / 64u; s_mod_avg = (s_mod_avg * 63u + s_mod_blk * 16u) / 64u; }
  const int32_t og = (int32_t)s_outvol * 256 / 100;
  if (og == 256) for (size_t i = 0; i < n; i++) { L[i] = Soft(s_aL[i]); R[i] = Soft(s_aR[i]); }
  else for (size_t i = 0; i < n; i++) { L[i] = Soft((int32_t)(((int64_t)s_aL[i] * og) >> 8)); R[i] = Soft((int32_t)(((int64_t)s_aR[i] * og) >> 8)); }
  return true;
}

namespace {
const uint8_t ST_VER = 6;
struct EsStDsp { uint8_t es[3], rs[3], e_lvl, e_fb, e_damp, e_flags, r_lvl, r_size, r_damp, pad; uint16_t e_ms; };
struct EsStSync { uint8_t musvol, dlvl, datt, drel, dmask, evmask, pad[2]; Mark mk[8]; };
struct EsStHdr { char m[3]; uint8_t ver, mvol, g0, g1, g2, opl_addr, t1, t2, tmask, nfx, nsmp, pad[3]; };
struct EsStMus { uint32_t start, end, pos, spt, hz, loops; uint64_t w; uint8_t on, pause, loop, pad; uint8_t b0[12]; };
struct EsStStm { char name[44]; uint8_t flags, vol, pan, pause; uint32_t pos; };
void Es_Drop(void)
{
  for (auto &v : s_v) V_Stop(v);
  Mus_Stop();
  s_evt = __atomic_load_n(&s_evh, __ATOMIC_ACQUIRE);
  for (int i = 0; i < ES_SMP; i++) Smp_Free(__atomic_exchange_n(&s_smp[i], (int32_t *)nullptr, __ATOMIC_ACQ_REL));
  Smp_Free(__atomic_exchange_n(&s_mus, (int32_t *)nullptr, __ATOMIC_ACQ_REL));
  if (s_upl_buf) { Smp_Free(s_upl_buf); s_upl_buf = nullptr; }
  if (s_mupl_buf) { Smp_Free(s_mupl_buf); s_mupl_buf = nullptr; }
  s_upl = s_mupl = false; s_busy = false; s_ignore = false; s_need = s_have = 0;
  s_rh = s_rt = 0; s_err = s_errcmd = 0; s_errbit = false; s_mus_on = false;
  s_t1on = s_t2on = false; s_tflags = 0;
  if (s_spk) { Spk_Stop(*s_spk); s_spk_in = s_spk->rh; }
}
}

bool Es_StateSave(EsPut put, void *ctx)
{
  if (!s_ev || !s_fm) return false;
  EsStHdr h; memset(&h, 0, sizeof h);
  memcpy(h.m, "ES1", 3); h.ver = ST_VER; h.mvol = s_mvol; h.g0 = s_gvol[0]; h.g1 = s_gvol[1]; h.g2 = s_gvol[2];
  h.opl_addr = s_opl_addr; h.t1 = s_t1; h.t2 = s_t2; h.tmask = s_tmask; h.nfx = ES_FX; h.nsmp = ES_SMP;
  bool ok = put(ctx, &h, sizeof h);
  for (int i = 0; ok && i < ES_FX; i++)
  {
    const uint8_t d = s_fxdef[i] ? 1 : 0;
    ok = put(ctx, &d, 1) && (!d || put(ctx, &s_fxd[i], sizeof(FxDesc)));
  }
  ok = ok && put(ctx, s_fm, sizeof(Esfm));
  for (int i = 0; ok && i < ES_SMP; i++)
  {
    const int32_t *b = s_smp[i];
    const uint32_t n = b ? (uint32_t)b[0] : 0u;
    ok = put(ctx, &n, 4) && (!b || (put(ctx, b + 1, 8) && put(ctx, b + 3, n * 2u)));
  }
  const int32_t *mb = s_mus;
  const uint32_t ml = mb ? (uint32_t)mb[1] : 0u;
  ok = ok && put(ctx, &ml, 4) && (!mb || put(ctx, mb + 3, ml));
  EsStMus mp; memset(&mp, 0, sizeof mp);
  if (mb && s_mp.on && s_mp.blk == mb && s_mp.kind == 0)
  {
    mp.start = s_mp.start; mp.end = s_mp.end; mp.pos = s_mp.pos; mp.spt = s_mp.spt; mp.hz = s_mp.hz; mp.loops = s_mp.loops;
    mp.w = s_mp.w; mp.on = 1; mp.pause = s_mp.pause; mp.loop = s_mp.loop; memcpy(mp.b0, s_mp.b0, 9);
  }
  ok = ok && put(ctx, &mp, sizeof mp);
  EsStStm st; memset(&st, 0, sizeof st);
  const uint8_t sa = (s_stm == 1 || s_stm == 2) ? 1 : 0;
  if (sa)
  {
    snprintf(st.name, sizeof st.name, "%s", s_stm_name);
    st.flags = s_sf_loop ? 1 : 0; st.vol = s_stm_vol; st.pan = s_stm_pan; st.pause = s_stm_pause;
    const uint32_t bpf = (uint32_t)s_sf_ch * (s_sf_bits / 8u);
    uint32_t ahead = (s_rhd - s_rtl) * bpf;
    if (s_sf_mp3)
      ahead = (s_mi_n - s_mi_off) + (uint32_t)((uint64_t)(s_rhd - s_rtl + 2u * 1152u) * s_mp3_kbps * 125u / (s_stm_rate ? s_stm_rate : 44100u));
    st.pos = s_sf_pos > s_sf_data + ahead ? s_sf_pos - ahead : s_sf_data;
  }
  ok = ok && put(ctx, &sa, 1) && (!sa || put(ctx, &st, sizeof st));
  EsStSync sy; memset(&sy, 0, sizeof sy);
  sy.musvol = s_musvol; sy.dlvl = s_dk_lvl; sy.datt = s_dk_att; sy.drel = s_dk_rel; sy.dmask = s_dk_mask; sy.evmask = s_evmask;
  memcpy(sy.mk, s_mk, sizeof s_mk);
  ok = ok && put(ctx, &sy, sizeof sy);
  EsStDsp dp; memset(&dp, 0, sizeof dp);
  memcpy(dp.es, s_es, 3); memcpy(dp.rs, s_rs, 3); dp.e_lvl = s_e_lvl; dp.e_fb = s_e_fb; dp.e_damp = s_e_damp; dp.e_flags = s_e_flags;
  dp.r_lvl = s_r_lvl; dp.r_size = s_r_size; dp.r_damp = s_r_damp; dp.e_ms = s_e_ms;
  ok = ok && put(ctx, &dp, sizeof dp);
  const uint8_t mk = (mb && s_modb && s_mp.on && s_mp.blk == mb && s_mp.kind == 1) ? 1 : 0;
  if (mk) { s_modb->m.pause = s_mp.pause; s_modb->m.loop = s_mp.loop; s_modb->m.loops = s_mp.loops; }
  ok = ok && put(ctx, &mk, 1) && (!mk || put(ctx, &s_modb->m, sizeof(EsMod)));
  const uint8_t ms[2] = { s_mod_sep, s_mod_mute };
  ok = ok && put(ctx, ms, 2);
  const uint8_t sk = s_spk ? 1 : 0;
  ok = ok && put(ctx, &sk, 1) && (!sk || put(ctx, s_spk, sizeof(SpkState)));
  const uint8_t kk = s_modb ? 1 : 0;
  ok = ok && put(ctx, &kk, 1) && (!kk || put(ctx, &s_modb->k, sizeof(EsModCtl)));
  return ok;
}

void Es_StatePrepare(void)
{
  if (!s_ev) return;
  for (int i = 0; i < 300 && __atomic_load_n(&s_load_st, __ATOMIC_ACQUIRE) == 1; i++) { Worker_Kick(); Es_Sleep(10); }
  if (__atomic_load_n(&s_load_st, __ATOMIC_ACQUIRE) == 2) for (int i = 0; i < 500 && s_load_st == 2; i++) Es_Sleep(10);
  if (s_stm) { s_stm_stop = true; Worker_Kick(); for (int i = 0; i < 100 && s_stm; i++) Es_Sleep(10); }
  s_load_st = 0;
}

bool Es_StateLoad(EsGet get, void *ctx)
{
  if (!s_ev || !s_fm) return false;
  EsStHdr h;
  if (!get(ctx, &h, sizeof h) || memcmp(h.m, "ES1", 3) || h.ver < 1 || h.ver > ST_VER || h.nfx != ES_FX || h.nsmp != ES_SMP) return false;
  Es_Drop();
  Sync_Reset(); Dsp_Reset(); s_evmask = 0; s_eqt = s_eqh;
  if (s_modb) Mod_CtlReset(s_modb->k);
  s_mvol = h.mvol; s_gvol[0] = h.g0; s_gvol[1] = h.g1; s_gvol[2] = h.g2;
  s_opl_addr = h.opl_addr; s_t1 = h.t1; s_t2 = h.t2; s_tmask = h.tmask;
  bool ok = true;
  s_jobs[0] = s_jobs[1] = 0;
  s_job_freeall = true;
  for (int i = 0; ok && i < ES_FX; i++)
  {
    uint8_t d = 0;
    ok = get(ctx, &d, 1) && (!d || get(ctx, &s_fxd[i], sizeof(FxDesc)));
    s_fxdef[i] = ok && d; s_fxgen[i]++;
    if (s_fxdef[i]) Job(i);
  }
  ok = ok && get(ctx, s_fm, sizeof(Esfm));
  s_fm_hq = s_fm->rate == 48000 ? 1 : 0; s_fmp = false;
  s_fm_hot = true;
  for (int i = 0; ok && i < ES_SMP; i++)
  {
    uint32_t n = 0;
    ok = get(ctx, &n, 4);
    if (!ok || !n) continue;
    int32_t hd[2];
    ok = get(ctx, hd, 8);
    int32_t *b = ok ? Smp_Alloc(n, (uint32_t)hd[0], (uint8_t)hd[1]) : nullptr;
    if (b) ok = get(ctx, b + 3, n * 2u);
    else for (uint32_t k = 0; ok && k < n; k += 512) { int16_t junk[512]; const uint32_t m = n - k < 512 ? n - k : 512; ok = get(ctx, junk, m * 2u); }
    if (ok && b) __atomic_store_n(&s_smp[i], b, __ATOMIC_RELEASE); else if (b) Smp_Free(b);
  }
  uint32_t ml = 0;
  ok = ok && get(ctx, &ml, 4);
  int32_t *mb = nullptr;
  if (ok && ml)
  {
    mb = ml <= MUS_MAX ? Mus_Alloc(ml) : nullptr;
    if (mb) ok = get(ctx, mb + 3, ml);
    else for (uint32_t k = 0; ok && k < ml; k += 256) { uint8_t junk[256]; const uint32_t m = ml - k < 256 ? ml - k : 256; ok = get(ctx, junk, m); }
    if (ok && mb) __atomic_store_n(&s_mus, mb, __ATOMIC_RELEASE); else if (mb) { Smp_Free(mb); mb = nullptr; }
  }
  EsStMus mp;
  ok = ok && get(ctx, &mp, sizeof mp);
  if (ok && mb && mp.on && mp.end <= ml + 2u && mp.pos <= mp.end && mp.spt)
  {
    s_mp.blk = mb; s_mp.d = (const uint8_t *)(mb + 3);
    s_mp.start = mp.start; s_mp.end = mp.end; s_mp.pos = mp.pos; s_mp.spt = mp.spt; s_mp.hz = mp.hz; s_mp.loops = mp.loops;
    s_mp.w = mp.w; s_mp.pause = mp.pause; s_mp.loop = mp.loop; memcpy(s_mp.b0, mp.b0, 9);
    s_mp.on = true; s_mus_on = true;
  }
  uint8_t sa = 0; EsStStm st;
  ok = ok && get(ctx, &sa, 1) && (!sa || get(ctx, &st, sizeof st));
  if (ok && h.ver >= 2)
  {
    EsStSync sy;
    ok = get(ctx, &sy, sizeof sy);
    if (ok)
    {
      s_musvol = sy.musvol; s_dk_lvl = sy.dlvl; s_dk_att = sy.datt; s_dk_rel = sy.drel; s_dk_mask = sy.dmask; s_evmask = sy.evmask;
      s_dk = 255u << 16;
      memcpy(s_mk, sy.mk, sizeof s_mk);
    }
  }
  if (ok && h.ver >= 3)
  {
    EsStDsp dp;
    ok = get(ctx, &dp, sizeof dp);
    if (ok)
    {
      if (dp.e_ms && dp.e_lvl && !s_ebuf) s_ebuf = (int16_t *)Es_Ps(ECHO_N * 4u);
      if (dp.r_lvl && !s_rbuf) s_rbuf = (int16_t *)Es_Ps(Rev_Bytes());
      memcpy(s_es, dp.es, 3); memcpy(s_rs, dp.rs, 3); s_e_lvl = dp.e_lvl; s_e_fb = dp.e_fb; s_e_damp = dp.e_damp; s_e_flags = dp.e_flags;
      s_r_lvl = dp.r_lvl; s_r_size = dp.r_size; s_r_damp = dp.r_damp; s_e_ms = dp.e_ms > 1000 ? 1000 : dp.e_ms;
    }
  }
  if (ok && h.ver >= 4)
  {
    uint8_t mk = 0;
    ok = get(ctx, &mk, 1);
    if (ok && mk)
    {
      EsMod *tp = (EsMod *)Es_Ps(sizeof(EsMod));
      ok = tp && get(ctx, tp, sizeof(EsMod));
      if (ok && mb && s_modb && Mod_Valid(*tp, ml) && tp->on)
      {
        const EsMod &tm = *tp;
        s_modb->m = tm;
        s_mp.kind = 1; s_mp.blk = mb; s_mp.d = (const uint8_t *)(mb + 3); s_mp.hz = 0;
        s_mp.pause = tm.pause; s_mp.loop = tm.loop; s_mp.loops = tm.loops; s_mp.on = true; s_mus_on = true;
      }
      if (tp) Es_Free(tp);
    }
    uint8_t ms[2] = { 128, 0 };
    ok = ok && get(ctx, ms, 2);
    if (ok) { s_mod_sep = ms[0]; s_mod_mute = ms[1]; if (s_modb) { s_modb->m.sep = ms[0]; s_modb->m.mute = ms[1]; } }
  }
  if (s_spk) Spk_Defaults(*s_spk);
  if (ok && h.ver >= 5)
  {
    uint8_t sk = 0;
    ok = get(ctx, &sk, 1);
    if (ok && sk)
    {
      SpkState *tp = (SpkState *)Es_Ps(sizeof(SpkState));
      ok = tp && get(ctx, tp, sizeof(SpkState));
      if (ok && s_spk && Sp_Valid(tp->sp) && tp->grp <= 2 && tp->speed >= 64 && tp->bp <= 16 && tp->bn <= 16 && tp->rh - tp->out <= 256u)
      {
        *s_spk = *tp; s_spk_in = s_spk->rh; s_spk_out = s_spk->out; s_spk_busy = s_spk->on;
      }
      if (tp) Es_Free(tp);
    }
  }
  if (ok && h.ver >= 6)
  {
    uint8_t kk = 0;
    ok = get(ctx, &kk, 1);
    if (ok && kk)
    {
      EsModCtl tk;
      ok = get(ctx, &tk, sizeof tk);
      if (ok && s_modb && Mod_CtlValid(tk)) s_modb->k = tk;
    }
  }
  if (ok && sa)
  {
    LoadJob &j = s_lj;
    memset(&j, 0, sizeof j);
    j.src = 1; j.kind = 3; j.cmd = 0; j.flags = (uint8_t)((st.flags & 1) | (st.pause ? 0x80 : 0)); j.vol = st.vol; j.pan = st.pan;
    st.name[sizeof st.name - 1] = 0;
    snprintf(j.name, sizeof j.name, "%s", st.name);
    j.seek = st.pos;
    __atomic_store_n(&s_load_st, 1, __ATOMIC_RELEASE);
  }
  Worker_Kick();
  if (!ok) { Es_Drop(); Ev(0, EV_RESET); }
  return ok;
}

void Es_StateNone(void)
{
  if (!s_ev) return;
  Es_Drop();
  for (int i = 0; i < ES_FX; i++) { s_fxdef[i] = false; s_fxgen[i]++; }
  s_jobs[0] = s_jobs[1] = 0; s_job_freeall = true;
  s_mvol = 255; s_gvol[0] = s_gvol[1] = s_gvol[2] = 255;
  Sync_Reset(); Dsp_Reset(); s_evmask = 0; s_eqt = s_eqh;
  if (s_modb) Mod_CtlReset(s_modb->k);
  s_fm_hq = 0; Fm_Init();
  s_fm_hot = false;
  Worker_Kick();
}

bool Es_IrqWanted(void) { return s_present && (s_evmask & 0x80) && s_eqt != __atomic_load_n(&s_eqh, __ATOMIC_ACQUIRE); }
void Es_SetOutVolume(uint8_t pct) { s_outvol = pct > 100 ? 100 : (uint8_t)(pct / 10u * 10u); }
uint8_t Es_GetOutVolume(void) { return s_outvol; }
void Es_Report(char *b, size_t n)
{
  int def = 0, ready = 0, smp = 0;
  for (int i = 0; i < ES_FX; i++) { def += s_fxdef[i]; ready += s_fxbuf[i] != nullptr; }
  for (int i = 0; i < ES_SMP; i++) smp += s_smp[i] != nullptr;
  char mp[200] = "";
#ifdef ESP_PLATFORM
  extern uint32_t g_mp3_int, g_mp3_ps;
#else
  const uint32_t g_mp3_int = 0, g_mp3_ps = 0;
#endif
  char md[240] = "";
  if (s_modb && s_mp.on && s_mp.kind == 1)
  {
    const EsMod &m = s_modb->m; const EsModCtl &k = s_modb->k;
    int n = snprintf(md, sizeof md, ", %u voies, position %u/%u, ligne %u, vitesse %u, tempo %u, separation %u, coupees $%02X, rendu %lu us par bloc",
                     m.nch, m.ord, m.len, m.row, m.speed, m.bpm, m.sep, m.mute, (unsigned long)(s_mod_avg / 16u));
    if (n > 0 && n < (int)sizeof md && (k.tempo != 100 || k.semi || k.cents))
      n += snprintf(md + n, sizeof md - n, ", tempo %u %%, transposition %+d/%+d", k.tempo, k.semi, k.cents);
    if (n > 0 && n < (int)sizeof md && k.qon) n += snprintf(md + n, sizeof md - n, ", saut en attente %u/%u (grille %u)", k.qord, k.qrow, k.qgrid);
    bool dv = false; for (int i = 0; i < m.nch; i++) dv |= (k.cur[i] >> 8) != 255 || k.left[i];
    if (dv && n > 0 && n < (int)sizeof md)
    {
      n += snprintf(md + n, sizeof md - n, ", volumes");
      for (int i = 0; i < m.nch && n > 0 && n < (int)sizeof md; i++) n += snprintf(md + n, sizeof md - n, " %u", k.cur[i] >> 8);
    }
  }
  char sk[96] = "";
  if (s_spk) snprintf(sk, sizeof sk, " ; parole %s (ROM %s, file %lu)", s_spk_busy ? "en cours" : "muette",
                      s_sprom_st == 1 ? "lue" : (s_sprom_st == 0 ? "-" : (s_sprom_st == ER_NOFILE ? "absente" : (s_sprom_st == ER_EMPTY ? "pas de SD" : "mauvaise"))), (unsigned long)(s_spk_in - s_spk_out));
  char sy[160] = "";
  snprintf(sy, sizeof sy, " ; SSEE voix %d (%s, %s), phrases %lu (derniere %lu ms, %lu.%02lu s, absents %u)", s_sy_voice == 0xFF ? -1 : (int)s_sy_voice,
           s_sy_bkst == 1 ? s_sy.name : (s_sy_bkst == 0 ? "-" : (s_sy_bkst == ER_NOFILE ? "absente" : (s_sy_bkst == ER_EMPTY ? "pas de SD" : (s_sy_bkst == ER_MEM ? "memoire" : "mauvaise")))),
           s_sy_bkst == 1 ? (s_sy.kind == 0 ? "homme" : (s_sy.kind == 1 ? "femme" : "autre")) : "-", (unsigned long)s_sy_phr, (unsigned long)s_sy_ms,
           (unsigned long)(s_sy.rate ? s_sy_len / s_sy.rate : 0), (unsigned long)(s_sy.rate ? (s_sy_len % s_sy.rate) * 100u / s_sy.rate : 0), (unsigned)s_sy_miss);
  if (s_sf_mp3) snprintf(mp, sizeof mp, ", MP3 %lu kb/s, decodage %lu.%lu %% d'un coeur, trame min %lu us / moy %lu us / pire %lu us, trames rejetees %lu, decodeur %lu o interne + %lu o PSRAM",
                         (unsigned long)s_mp3_kbps, (unsigned long)(s_mp3_load / 10u), (unsigned long)(s_mp3_load % 10u), (unsigned long)s_mp3_us_min, (unsigned long)s_mp3_us_avg,
                         (unsigned long)s_mp3_us_max, (unsigned long)s_mp3_bad, (unsigned long)g_mp3_int, (unsigned long)g_mp3_ps);
  snprintf(b, n, "[ESSOUND] carte %s, volume %u %% ; effets definis %d, calcules %d (%lu Ko, %lu calculs, dernier %lu ms, pire %lu ms) ; echantillons %d (%lu Ko, place %lu Ko, perdus %lu) ; fichiers lus %lu (dernier %lu ms, frequence / %lu) ; flux %s (%lu Hz, anneau %lu trames, sous-alimentations %lu, lectures %lu, SD %lu Ko/s, tampon %s, ecart max %lu ms, pire lecture %lu ms, niveau mini %lu%s) ; musique %s (%s, %lu octets, %lu Hz, boucles %lu%s) ; voix actives %u ; FM %s (%u kHz, etat %s) ; file %lu/%u, perdus %lu ; evenements masque $%02X, en attente %lu, perdus %lu ; ducking %u ; rendu moyen %lu us par bloc de 2667 us (%lu %%), dont FM %lu us, pire %lu us ; echo %u ms niveau %u, reverberation niveau %u, envois E %u/%u/%u R %u/%u/%u, traitement moyen %lu us, pire %lu us%s ; erreur %u (commande $%02X)",
           s_present ? "PRESENTE ($FF74-$FF77)" : "absente", (unsigned)s_outvol, def, ready, (unsigned long)(s_fx_mem / 1024u), (unsigned long)s_fx_renders,
           (unsigned long)s_fx_last_ms, (unsigned long)s_fx_worst_ms, smp, (unsigned long)(s_smp_mem / 1024u), (unsigned long)(Smp_Room() / 1024u), (unsigned long)s_old_lost,
           (unsigned long)s_loads, (unsigned long)s_load_last_ms, (unsigned long)s_load_div,
           s_stm == 1 ? "en cours" : (s_stm == 2 ? "fin" : "arrete"), (unsigned long)s_stm_rate, (unsigned long)s_rcap, (unsigned long)s_stm_under, (unsigned long)s_stm_plays,
           (unsigned long)s_stm_kbs, s_sio_n ? (s_sio_int ? "interne DMA" : "PSRAM") : "-", (unsigned long)s_stm_gap_ms, (unsigned long)s_stm_rd_max, (unsigned long)(s_stm_low == 0xFFFFFFFFu ? 0u : s_stm_low), mp,
           s_mp.on ? (s_mp.pause ? "en pause" : "en cours") : (s_mus ? "chargee" : "aucune"), s_mp.on && s_mp.kind == 1 ? "MOD" : "IMF", (unsigned long)(s_mus ? (uint32_t)s_mus[1] : 0u), (unsigned long)s_mp.hz, (unsigned long)s_mp.loops, md,
           s_vact, s_fm_hot ? "active" : "muette", s_fm_hq ? 48u : 24u, s_fm_internal ? "RAM interne" : "PSRAM",
           (unsigned long)EvFill(), EV_N, (unsigned long)s_ev_drop, s_evmask, (unsigned long)(s_eqh - s_eqt), (unsigned long)s_eq_lost, (unsigned)Duck_G(), (unsigned long)(s_ren_avg / 16u), (unsigned long)(s_ren_avg / 16u * 100u / 2667u), (unsigned long)(s_fm_avg / 16u), (unsigned long)s_ren_max, (unsigned)s_e_ms, s_e_lvl, s_r_lvl, s_es[0], s_es[1], s_es[2], s_rs[0], s_rs[1], s_rs[2], (unsigned long)(s_dsp_avg / 16u), (unsigned long)s_dsp_us, sk, s_err, s_errcmd);
  { const size_t bl = strlen(b); if (bl + 1 < n) strncat(b, sy, n - bl - 1); }
}
