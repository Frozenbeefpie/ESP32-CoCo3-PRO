// (C) 2026 Luc Dion. Tous droits réservés.

#include <Arduino.h>
#include <cstring>
#include <cstdarg>

#include "lwip/netif.h"
#include "lwip/ip6.h"
extern "C" int lwip_hook_ip6_input(struct pbuf *p, struct netif *inp) __attribute__((weak));
extern "C" int lwip_hook_ip6_input(struct pbuf *p, struct netif *inp)
{
  if (ip6_addr_isany_val(inp->ip6_addr[0].u_addr.ip6))
  {
    pbuf_free(p);
    return 1;
  }
  return 0;
}

SET_LOOP_TASK_STACK_SIZE(16 * 1024);
#include "mc6809.hpp"
#include <new>
#include "esp_timer.h"
#include "esp_system.h"

#include "main.h"
#include "modem.h"
#include "webui.h"
#include "autorun.h"
#include "bootscreen.h"
#include "health.h"
#include "gime.h"
#include "gime_video.h"
#include "gime_font.h"
#include "drivewire.h"
#include "audio.h"
#include "essound.h"
#include "essc.h"
#include "cassette.h"
#include "rs232.h"
#include "bitbang.h"
#include "cc3net.h"
#include "netshare.h"
static inline bool Becker_Net(void) { return NetDw_Active() && g_bb_mode != BB_NETDW; }

static portMUX_TYPE s_log_mux = portMUX_INITIALIZER_UNLOCKED;
#define LOG_RTC_TAIL 2048
#define LOG_RTC_MAGIC 0xC0C03A11u
RTC_NOINIT_ATTR static char s_rtc_tail[LOG_RTC_TAIL];
RTC_NOINIT_ATTR static uint32_t s_rtc_head;
RTC_NOINIT_ATTR static uint32_t s_rtc_magic;
RTC_NOINIT_ATTR volatile uint32_t g_rtc_step;
#define STEP_IDLE        0
#define STEP_MENU        1
#define STEP_MENU_EXIT   2
#define STEP_STATE_SAVE  5
#define STEP_STATE_LOAD  6
#define STEP_HOTKEY      7
#define STEP_REBOOT      8
static bool g_boot_after_requested_reboot = false;
static const char *Step_Name(uint32_t s)
{
  switch (s)
  {
    case STEP_IDLE: return "emulation";
    case STEP_MENU: return "menu F12";
    case STEP_MENU_EXIT: return "sortie du menu F12";
    case STEP_STATE_SAVE: return "Save State : sauvegarde";
    case STEP_STATE_LOAD: return "Save State : chargement";
    case STEP_HOTKEY: return "F5 / F8";
    case STEP_REBOOT: return "redemarrage demande";
    default: return "?";
  }
}
static char *g_prev_tail = nullptr;
static size_t g_prev_tail_len = 0;
static volatile bool s_log_pace = false;
static volatile TaskHandle_t s_log_pace_task = nullptr;
struct LogPace
{
  LogPace() { s_log_pace_task = xTaskGetCurrentTaskHandle(); s_log_pace = true; }
  ~LogPace() { s_log_pace = false; }
};
class LogTee : public Print
{
public:
  static constexpr size_t RING = 64 * 1024;
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *b, size_t n) override
  {
    Serial.write(b, n);
    if (!ring_ || !n) return n;
    char ts[16];
    portENTER_CRITICAL(&s_log_mux);
    for (size_t i = 0; i < n; i++)
    {
      if (lineStart_)
      {
        const uint32_t sec = (uint32_t)(esp_timer_get_time() / 1000000ULL);
        const int k = snprintf(ts, sizeof ts, "[%02lu:%02lu:%02lu] ", (unsigned long)(sec / 3600), (unsigned long)(sec / 60 % 60), (unsigned long)(sec % 60));
        for (int j = 0; j < k; j++) put_((uint8_t)ts[j]);
        lineStart_ = false;
      }
      if (b[i] == '\r') continue;
      put_(b[i]);
      if (b[i] == '\n') lineStart_ = true;
    }
    portEXIT_CRITICAL(&s_log_mux);
    if (s_log_pace && xTaskGetCurrentTaskHandle() == s_log_pace_task)
    {
      for (size_t i = 0; i < n; i++) if (b[i] == '\n') paceLines_++;
      if (paceLines_ >= 2) { paceLines_ = 0; vTaskDelay(1); }
    }
    return n;
  }
  void begin(void)
  {
    if (!ring_) ring_ = (uint8_t *)heap_caps_malloc(RING, MALLOC_CAP_SPIRAM);
    if (s_rtc_magic == LOG_RTC_MAGIC && esp_reset_reason() != ESP_RST_POWERON)
    {
      const uint32_t h = s_rtc_head;
      const size_t n = h < LOG_RTC_TAIL ? h : LOG_RTC_TAIL;
      g_prev_tail = (char *)heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM);
      if (g_prev_tail)
      {
        const uint32_t start = h < LOG_RTC_TAIL ? 0 : h % LOG_RTC_TAIL;
        for (size_t i = 0; i < n; i++) g_prev_tail[i] = s_rtc_tail[(start + i) % LOG_RTC_TAIL];
        g_prev_tail[n] = 0;
        g_prev_tail_len = n;
      }
    }
    s_rtc_head = 0;
    s_rtc_magic = LOG_RTC_MAGIC;
  }
  size_t snapshot(uint8_t *dst)
  {
    if (!ring_ || !dst) return 0;
    portENTER_CRITICAL(&s_log_mux);
    const size_t n = full_ ? RING : head_;
    const size_t start = full_ ? head_ : 0;
    if (!full_) memcpy(dst, ring_, n);
    else
    {
      memcpy(dst, ring_ + start, RING - start);
      memcpy(dst + (RING - start), ring_, start);
    }
    portEXIT_CRITICAL(&s_log_mux);
    return n;
  }
private:
  inline void put_(uint8_t c)
  {
    ring_[head_++] = c; if (head_ == RING) { head_ = 0; full_ = true; }
    if (s_rtc_magic == LOG_RTC_MAGIC) s_rtc_tail[(s_rtc_head++) % LOG_RTC_TAIL] = (char)c;
  }
  uint8_t *ring_ = nullptr;
  size_t head_ = 0;
  bool full_ = false;
  bool lineStart_ = true;
  uint8_t paceLines_ = 0;
};
LogTee LogOut;
extern char g_dw_name[DW_DRIVES + 2][256];
bool DW_Mount(uint8_t d, const char *path);
void DW_Unmount(uint8_t d);
extern volatile bool g_dw_boot_request;
bool VHD_Enabled(void);
uint8_t VHD_Read(uint16_t a);
void VHD_Write(uint16_t a, uint8_t v);
uint8_t g_pia_ddr[4] = { 0x00, 0xFF, 0xF8, 0xFE };
static inline uint8_t Pia1A_Out(void);
volatile uint64_t g_bb_ticks = 0;
volatile uint64_t g_emu_ticks = 0;
volatile bool g_audio_realtime = false;
static inline uint32_t Es_Now(void) { return g_audio_realtime ? (uint32_t)((uint64_t)esp_timer_get_time() * 14318180ull / 1000000ull) : (uint32_t)g_emu_ticks; }
uint8_t g_mouse_mode = 0;
static inline uint8_t Mouse_Mask(void)
{
  return g_mouse_mode == 0 ? 0 : (g_mouse_mode <= 2 ? 1 : (g_mouse_mode <= 4 ? 2 : 3));
}
uint8_t Mouse_HiMask(void)
{
  static const uint8_t k[9] = { 0, 0, 1, 0, 2, 0, 3, 1, 2 };
  return g_mouse_mode <= 8 ? k[g_mouse_mode] : 0;
}
uint8_t Mouse_ModeFrom(uint8_t mask, uint8_t hi)
{
  hi &= mask;
  return mask == 0 ? 0 : mask == 1 ? (hi ? 2 : 1) : mask == 2 ? (hi ? 4 : 3) : (uint8_t)(hi == 0 ? 5 : hi == 3 ? 6 : hi == 1 ? 7 : 8);
}
uint8_t g_mouse_sens = 4;
uint8_t g_mouse_hr_range = 0;
bool    g_mouse_hires_pref = false;
uint8_t g_kbjoy_port = 0;
uint8_t g_kbjoy_set  = 0;
uint8_t g_kbjoy_set2 = 0;
void VideoCore(void *);
static void Io_Read(uint16_t address);
static void Io_Write(uint16_t address, uint8_t value);
static void Kbd_Latch(void);
static uint8_t Fdc_DriveOf(uint8_t dskreg);
static void Config_Load(void);
static void Roms_Load(void);
static void Mouse_DacWrite(uint8_t ff20);
static void Mouse_MuxChanged(void);
static bool Mouse_Comparator(uint8_t mux, bool *result);
#include "EmuMenu.h"

#include "VGA.h"

// EspUsbHost 2.7.0 (TANAKA Masayuki, licence MIT, https://github.com/tanakamasayuki/EspUsbHost), copie modifiée dans src/EspUsbHost.

#include "src/EspUsbHost/EspUsbHost.h"
static void Mem_DmaStats(uint32_t &freeB, uint32_t &largestB, uint32_t &minB);

typedef struct
{
  uint8_t USB_CoCo_Key_Array[8];
  uint8_t JOY1_X_AXIS, JOY1_Y_AXIS, JOY1_BUTT1, JOY1_BUTT2;
  uint8_t JOY2_X_AXIS, JOY2_Y_AXIS, JOY2_BUTT1, JOY2_BUTT2;
} USB_DEVICES_CTRL;

USB_DEVICES_CTRL USB_DEV_CONTROL;

EspUsbHost *UsbHost = nullptr;

bool Usb_KeyboardOnline(void) { return UsbHost && UsbHost->cocoKeyboardOnline(); }

static uint8_t s_stall_hub = 0, s_stall_port = 0;
int Usb_StalledPorts(char *desc, size_t n)
{
  static uint32_t s_last = 0;
  static uint8_t s_prevAddr[8], s_prevMask[8];
  static int s_count = 0;
  static char s_desc[96] = "";
  if (!UsbHost) return 0;
  if (s_last && millis() - s_last < 2000) { if (desc && n) snprintf(desc, n, "%s", s_desc); return s_count; }
  s_last = millis() | 1u;
  uint8_t curAddr[8] = {}, curMask[8] = {};
  int count = 0;
  size_t pos = 0;
  s_desc[0] = 0;
  EspUsbHostDeviceInfo dev[8];
  const size_t nd = UsbHost->getDevices(dev, 8);
  for (size_t i = 0, h = 0; i < nd && i < 8; i++)
  {
    if (!dev[i].isHub) continue;
    EspUsbHostHubInfo hub;
    if (!UsbHost->getHubInfo(dev[i].address, hub)) continue;
    uint8_t mask = 0;
    for (uint8_t port = 1; port <= hub.portCount && port <= 8; port++)
    {
      uint16_t st = 0, ch = 0;
      if (UsbHost->getHubPortStatus(dev[i].address, port, st, ch) && (st & 0x0001) && !(st & 0x0002)) mask |= (uint8_t)(1u << (port - 1));
    }
    uint8_t prev = 0;
    for (int k = 0; k < 8; k++) if (s_prevAddr[k] == dev[i].address) prev = s_prevMask[k];
    const uint8_t both = mask & prev;
    for (uint8_t port = 1; port <= 8; port++)
      if ((both >> (port - 1)) & 1)
      {
        if (!count) { s_stall_hub = dev[i].address; s_stall_port = port; }
        count++;
        if (pos < sizeof s_desc - 24) pos += snprintf(s_desc + pos, sizeof s_desc - pos, "%shub adr %u port %u", pos ? " ; " : "", dev[i].address, port);
      }
    if (h < 8) { curAddr[h] = dev[i].address; curMask[h] = mask; h++; }
  }
  memcpy(s_prevAddr, curAddr, sizeof curAddr);
  memcpy(s_prevMask, curMask, sizeof curMask);
  s_count = count;
  if (desc && n) snprintf(desc, n, "%s", s_desc);
  return count;
}

bool Usb_Summary(char *b, size_t n)
{
  if (!UsbHost) { snprintf(b, n, "USB host not started"); return false; }
  EspUsbHostDeviceInfo dev[8];
  const size_t cnt = UsbHost->getDevices(dev, 8);
  unsigned hubs = 0, others = 0;
  for (size_t i = 0; i < cnt && i < 8; i++) { if (dev[i].isHub) hubs++; else others++; }
  const unsigned ch = (unsigned)UsbHost->estimatedHcdChannelCount();
  const unsigned mx = (unsigned)UsbHost->maxEndpointChannelCount();
  if (!cnt) { snprintf(b, n, "NO DEVICE"); return false; }
  int nc = Usb_StalledPorts(nullptr, 0);
  for (size_t i = 0; i < cnt && i < 8; i++)
  {
    if (dev[i].isHub) continue;
    EspUsbHostInterfaceInfo itf[8];
    const size_t ni = UsbHost->getInterfaces(dev[i].address, itf, 8);
    bool miss = false;
    for (size_t k = 0; k < ni && k < 8; k++)
      if (!itf[k].claimed && itf[k].claimAttempted && (itf[k].claimResult == ESP_ERR_NOT_SUPPORTED || itf[k].claimResult == ESP_ERR_NO_MEM)) miss = true;
    if (miss) nc++;
  }
  if (nc) snprintf(b, n, "%s%u DEV, %u/%u CH, %d NOT STARTED", hubs ? "HUB + " : "", others, ch, mx, nc);
  else snprintf(b, n, "%s%u DEVICE%s, %u/%u CH", hubs ? "HUB + " : "", others, others == 1 ? "" : "S", ch, mx);
  return nc != 0;
}

uint8_t USB_JOY1_ADDRESS = 0;
uint8_t USB_JOY2_ADDRESS = 0;

extern USB_DEVICES_CTRL USB_DEV_CONTROL;

extern void Setup_USB(void);

void UpdateKeyMap(uint8_t * Data);
void UpdateJoyMap(uint8_t *Data, uint8_t usbNum);

#include "soc/gpio_reg.h"
#include "soc/gpio_struct.h"

// Voyant du lecteur : une LED à deux fils entre les GPIO 45 (anode) et 46 (cathode).
#define LED_PIN_A 45
#define LED_PIN_K 46
static inline void Led_Disk(bool on)
{
  const uint32_t a = 1u << (LED_PIN_A - 32), k = 1u << (LED_PIN_K - 32);
  REG_WRITE(GPIO_OUT1_W1TS_REG, on ? k : a);
  REG_WRITE(GPIO_OUT1_W1TC_REG, on ? a : k);
}

bool CPU_in_WAIT_STATE = false;
volatile bool g_cpu_parked = false;

volatile bool g_resync_cpu_clock = true;

volatile uint32_t g_vsync_frame_count = 0;
static uint16_t g_gime_div_q8 = 256;
static uint16_t g_gime_div_max = 256;
static constexpr bool g_batch_enabled = true;
uint8_t g_artifact_swap = 0;
volatile uint32_t g_vga_frame_us = 16667;
volatile int64_t  g_vsync_us = 0;
volatile int32_t  g_phase_err_lines = 0;

File file;

uint8_t *MENU_Backup = nullptr;
uint8_t *MENU_BackupPage2 = nullptr;
#define DISK_RAM_CAP_ALLOC (40u * 18u * 256u + 256u)
extern uint8_t *RAM_Disk0, *RAM_Disk1, *RAM_Disk2, *RAM_Disk3;
uint8_t *rom = nullptr;
static inline uint8_t Pia1A_Out(void) { return (uint8_t)(rom[ROM_FF20] | (uint8_t)~g_pia_ddr[3]); }
uint8_t *memory = nullptr;
uint32_t g_ram_capacity = GIME_RAM_SIZE;
uint32_t g_ram_capacity_max = GIME_RAM_SIZE;
uint32_t g_ram_selected = GIME_RAM_SIZE;
uint8_t *cart_rom = nullptr;
SlotConfig g_slotcfg     = { 0, 0, { SLOT_FDC, SLOT_EMPTY, SLOT_EMPTY, SLOT_EMPTY }, { 1, 1, 1, 1 }, { "", "", "", "" } };
SlotConfig g_slotcfg_run = { 0, 0, { SLOT_FDC, SLOT_EMPTY, SLOT_EMPTY, SLOT_EMPTY }, { 1, 1, 1, 1 }, { "", "", "", "" } };
bool    g_cart_clock = false;
bool    g_ff40_fdc   = true;
uint8_t g_mpi_reg    = 0;
bool    g_o90_present = false;
static uint8_t *g_slot_rom[MPI_SLOTS] = { nullptr, nullptr, nullptr, nullptr };
static uint8_t *g_slot_big[MPI_SLOTS]   = { nullptr, nullptr, nullptr, nullptr };
static uint32_t g_slot_bsize[MPI_SLOTS] = { 0, 0, 0, 0 };
static uint8_t  g_slot_bank[MPI_SLOTS]  = { 0, 0, 0, 0 };
static uint8_t  g_scs_slot = 0;
static bool     g_scs_banked = false, g_scs_gmc = false;
bool            g_gmc_present = false;
bool            g_cpsg_present = false;
static bool     g_scs_cpsg = false;
static uint8_t  g_cpsg_bank[2] = { 0, 1 };
static uint8_t  g_cpsg_ctrl = 0, g_cpsg_latch = 0, g_cpsg_reg[16];
#define CART_BANKED_MAX (512u * 1024u)

void Disk_Init(void);
static bool g_rom_internal = false;
void AllocatePSRAMBuffers(void)
{
  MENU_Backup      = (uint8_t *)heap_caps_malloc(640*250, MALLOC_CAP_SPIRAM);
  MENU_BackupPage2 = (uint8_t *)heap_caps_malloc(640*250, MALLOC_CAP_SPIRAM);
  RAM_Disk0        = (uint8_t *)heap_caps_malloc(DISK_RAM_CAP_ALLOC, MALLOC_CAP_SPIRAM);
  RAM_Disk1        = (uint8_t *)heap_caps_malloc(DISK_RAM_CAP_ALLOC, MALLOC_CAP_SPIRAM);
  RAM_Disk2        = (uint8_t *)heap_caps_malloc(DISK_RAM_CAP_ALLOC, MALLOC_CAP_SPIRAM);
  RAM_Disk3        = (uint8_t *)heap_caps_malloc(DISK_RAM_CAP_ALLOC, MALLOC_CAP_SPIRAM);
  Disk_Init();
  rom = nullptr;
  BOOTLOG("[DIAG] RAM interne : plus grand bloc libre %u o avant la ROM\n", (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  if (false)
    rom = (uint8_t *)heap_caps_malloc(32769, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  g_rom_internal = (rom != nullptr);
  if (!rom) rom = (uint8_t *)heap_caps_malloc(32769, MALLOC_CAP_SPIRAM);
  {
    static const uint32_t k_try[3] = { GIME_RAM_MAX, 2u * 1024u * 1024u, GIME_RAM_SIZE };
    for (int i = 0; i < 3 && memory == nullptr; i++)
    {
      memory = (uint8_t *)heap_caps_malloc(GIME_RAM_ALLOC_FOR(k_try[i]), MALLOC_CAP_SPIRAM);
      if (memory) g_ram_capacity = g_ram_capacity_max = k_try[i];
    }
  }
  cart_rom = (uint8_t *)heap_caps_malloc(GIME_CART_ROM_SIZE, MALLOC_CAP_SPIRAM);
  g_slot_rom[0] = cart_rom;
  for (int i = 1; i < MPI_SLOTS; i++)
  {
    g_slot_rom[i] = (uint8_t *)heap_caps_malloc(GIME_CART_ROM_SIZE, MALLOC_CAP_SPIRAM);
    if (g_slot_rom[i]) memset(g_slot_rom[i], 0xFF, GIME_CART_ROM_SIZE);
  }
  gime_video_set_capture_queue((uint8_t *)heap_caps_malloc(32 * 256, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), 32);
  gime_video_set_capture_buffers((uint8_t *)heap_caps_malloc(GIME_CAP_BUF_SIZE, MALLOC_CAP_SPIRAM),
                                 (uint8_t *)heap_caps_malloc(GIME_CAP_BUF_SIZE, MALLOC_CAP_SPIRAM),
                                 (uint8_t *)heap_caps_malloc(GIME_CAP_BUF_SIZE, MALLOC_CAP_SPIRAM));

  const char *names[]    = {"MENU_Backup", "MENU_BackupPage2", "RAM_Disk0", "RAM_Disk1", "RAM_Disk2", "RAM_Disk3", "rom", "memory", "cart_rom"};
  uint8_t   *ptrs[]      = {MENU_Backup, MENU_BackupPage2, RAM_Disk0, RAM_Disk1, RAM_Disk2, RAM_Disk3, rom, memory, cart_rom};
  bool        allOk = true;
  for (uint8_t i = 0; i != 9; i++)
  {
    if (ptrs[i] == nullptr)
    {
      allOk = false;
    }
  }
  if (allOk)
  {
    memset(memory, 0xFF, GIME_RAM_ALLOC_FOR(g_ram_capacity));
    memset(rom, 0x00, 32769);
    memset(cart_rom, 0xFF, GIME_CART_ROM_SIZE);
    gime_init(memory, rom, cart_rom);
  }
  else
  {
    while(1) delay(1);
  }
}

MachineState sf;
#include "gime_video.h"
static const uint8_t k_pal_basic_cmp[16] = { 0x12,0x24,0x0B,0x07,0x3F,0x1F,0x09,0x26, 0x00,0x12,0x00,0x3F, 0x00,0x12,0x00,0x26 };
static const uint8_t k_pal_basic_rgb[16] = { 0x12,0x36,0x09,0x24,0x3F,0x10,0x2D,0x26, 0x00,0x12,0x00,0x3F, 0x00,0x12,0x00,0x26 };
static const uint8_t k_pal_vdg[16] = { 0x1C,0xFC,0x03,0xE0, 0xFF,0x5B,0xE3,0xE8,
                                       0x00,0x1C,0x00,0xFF,
                                       0x00,0x1C,0x00,0xE8 };
static const uint8_t k_pal_vdg_sg[8] = { 0x1C,0xFC,0x03,0xE0,0xFF,0x5B,0xA3,0xF1 };
static uint8_t s_txt_dark = 0x00, s_txt_light = 0x1C;

static constexpr bool g_pia_sync_emulated = true;
static void PIA0_FieldSync(void);
static void PIA0_FieldSyncRise(void);
static void PIA0_HSync(void);
static void PIA0_HSEdge(bool rising);
uint8_t Open_Bus(void);

#include "devtrace.h"
#if CC3_DEV_TRACES
volatile bool g_kbd_trace = false;
#define KTR 16u
static struct { uint8_t mods, keys[5], col7; } s_ktr[KTR];
static volatile uint8_t s_ktr_h = 0;
static uint8_t s_ktr_t = 0;
static volatile uint32_t s_k_col7_rd = 0, s_k_row6_lo = 0, s_k_btn_block = 0;
static void Dbg_TracePoll(void);
#endif

void PollDebugCommands(void)
{
  static char cmdBuf[16];
  static uint8_t cmdLen = 0;
  extern const char *volatile g_cmd_inject;
  if (!Serial.available() && !(g_cmd_inject && *g_cmd_inject)) return;
  LogPace pace;
  while (Serial.available() || (g_cmd_inject && *g_cmd_inject))
  {
    char c = (g_cmd_inject && *g_cmd_inject) ? *g_cmd_inject++ : (char)Serial.read();
    if (c == '\n' || c == '\r')
    {
      if (cmdLen > 0 && (cmdBuf[0] == 'J' || cmdBuf[0] == 'j'))
      {
        extern volatile int16_t g_mouse_x, g_mouse_y; extern volatile uint8_t g_mouse_buttons;
        LogOut.printf("[JOY] mode souris %u ; droite X=%u Y=%u B1=%u B2=%u ; gauche X=%u Y=%u B1=%u B2=%u ; souris x=%d y=%d boutons=%u\n",
                      g_mouse_mode, USB_DEV_CONTROL.JOY1_X_AXIS, USB_DEV_CONTROL.JOY1_Y_AXIS, USB_DEV_CONTROL.JOY1_BUTT1, USB_DEV_CONTROL.JOY1_BUTT2,
                      USB_DEV_CONTROL.JOY2_X_AXIS, USB_DEV_CONTROL.JOY2_Y_AXIS, USB_DEV_CONTROL.JOY2_BUTT1, USB_DEV_CONTROL.JOY2_BUTT2,
                      g_mouse_x, g_mouse_y, g_mouse_buttons);
      }
#if CC3_DEV_TRACES
      else if (cmdLen > 0 && (cmdBuf[0] == 'T' || cmdBuf[0] == 't'))
      {
        if (cmdLen > 1 && (cmdBuf[1] == 'R' || cmdBuf[1] == 'r')) { gime_trace_rearm(); LogOut.println("[TRACE] rearme"); }
        else gime_trace_print([](const char *s) { LogOut.println(s); });
      }
      else if (cmdLen > 0 && (cmdBuf[0] == 'K' || cmdBuf[0] == 'k'))
      {
        g_kbd_trace = !g_kbd_trace;
        s_ktr_t = s_ktr_h;
        LogOut.printf("[KBD] trace %s\n", g_kbd_trace ? "ACTIVE" : "arretee");
      }
      else if (cmdLen > 0 && (cmdBuf[0] == 'P' || cmdBuf[0] == 'p'))
      {
        g_bb_trace = !g_bb_trace;
        LogOut.printf("[BBTRACE] trace %s\n", g_bb_trace ? "ACTIVE" : "arretee");
      }
#endif
      else if (cmdLen > 0 && (cmdBuf[0] == 'U' || cmdBuf[0] == 'u'))
      {
        extern void Usb_Report(bool); Usb_Report(true);
      }
      else if (cmdLen > 0 && (cmdBuf[0] == 'W' || cmdBuf[0] == 'w'))
      {
        const dw_stats_t *st = dw_get_stats();
        LogOut.printf("[DW] port Becker %s, secteurs lus %lu, ecrits %lu, erreurs %lu, commandes inconnues %lu (derniere $%02X)\n",
                      dw_port_enabled() ? "actif" : "inactif", (unsigned long)st->reads, (unsigned long)st->writes,
                      (unsigned long)st->errors, (unsigned long)st->unknown, st->last_op);
        { extern uint32_t g_vd_stat_reads, g_vd_stat_hits, g_vd_stat_sd; extern uint64_t g_vd_stat_sd_us;
          extern uint32_t g_vd_stat_direct;
          LogOut.printf("[VD] lectures %lu, dans le cache %lu, acces SD %lu (dont %lu directs), moyenne %lu us par acces SD\n",
                        (unsigned long)g_vd_stat_reads, (unsigned long)g_vd_stat_hits, (unsigned long)g_vd_stat_sd, (unsigned long)g_vd_stat_direct,
                        (unsigned long)(g_vd_stat_sd ? g_vd_stat_sd_us / g_vd_stat_sd : 0)); }
        extern volatile uint32_t g_perf_load_x10, g_perf_peak_x10, g_perf_lost_ps, g_perf_capped_ps, g_perf_hz, g_perf_target_hz,
                                 g_perf_line_x10, g_perf_io_x10, g_perf_ips, g_perf_cpi, g_perf_wait_x10;
        LogOut.printf("[PERF] coeur CPU : charge %lu.%lu %% (pic %lu.%lu %%), %lu Hz atteints / %lu Hz vises, cycles perdus %lu/s, rafales plafonnees %lu/s, ROM en %s\n",
                      (unsigned long)(g_perf_load_x10 / 10), (unsigned long)(g_perf_load_x10 % 10),
                      (unsigned long)(g_perf_peak_x10 / 10), (unsigned long)(g_perf_peak_x10 % 10),
                      (unsigned long)g_perf_hz, (unsigned long)g_perf_target_hz,
                      (unsigned long)g_perf_lost_ps, (unsigned long)g_perf_capped_ps, g_rom_internal ? "RAM interne" : "PSRAM");
        LogOut.printf("[PERF] dont copies de lignes %lu.%lu %%, E/S %lu.%lu %% ; %lu instructions/s, %lu cycles ESP32 par instruction (hors lignes/E-S) ; RAM interne libre %u o (plus grand bloc %u o)\n",
                      (unsigned long)(g_perf_line_x10 / 10), (unsigned long)(g_perf_line_x10 % 10),
                      (unsigned long)(g_perf_io_x10 / 10), (unsigned long)(g_perf_io_x10 % 10),
                      (unsigned long)g_perf_ips, (unsigned long)g_perf_cpi,
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (g_oc_mode == OC_CPU)
          LogOut.printf("[PERF] Overclock CPU adaptatif : multiplicateur x%.2f (plafond x%.2f)\n", g_gime_div_q8 / 256.0, g_gime_div_max / 256.0);
        LogOut.printf("[PERF] 6809 en attente (SYNC/CWAI) %lu.%lu %% de ses cycles\n",
                      (unsigned long)(g_perf_wait_x10 / 10), (unsigned long)(g_perf_wait_x10 % 10));
        {
          extern volatile uint32_t g_cpu_sleeps, g_cpu_forced_sleeps;
          static uint32_t s_gt0 = 0, s_gn0 = 0, s_gs0 = 0, s_gf0 = 0;
          const uint32_t ms = millis(), nt = gime_raster.n_tmr, ns = g_cpu_sleeps, nf = g_cpu_forced_sleeps, dt = ms - s_gt0;
          const uint32_t tv = ((uint32_t)(gime.reg[GIME_TMR_MSB] & 0x0F) << 8) | gime.reg[GIME_TMR_LSB];
          const bool ok = s_gt0 && dt;
          LogOut.printf("[GIME] version %s (le timer compte valeur + %u) ; timer : valeur %lu, horloge %s, %lu echeances/s ; FIRQ timer %s\n",
                        gime_is_1987() ? "1987" : "1986", (unsigned)gime_timer_adjust, (unsigned long)tv,
                        (gime.reg[GIME_INIT1] & 0x20) ? "279 ns" : "lignes (HSYNC)",
                        ok ? (unsigned long)((uint64_t)(nt - s_gn0) * 1000u / dt) : 0ul,
                        (gime.reg[GIME_FIRQENR] & GIME_INT_TMR) ? "permise" : "non");
          LogOut.printf("[PERF] sommeil du 6809 a l heure : %lu/s, forces (garde-fou) %lu/s (mesure entre deux W)\n",
                        ok ? (unsigned long)((uint64_t)(ns - s_gs0) * 1000u / dt) : 0ul, ok ? (unsigned long)((uint64_t)(nf - s_gf0) * 1000u / dt) : 0ul);
          s_gt0 = ms; s_gn0 = nt; s_gs0 = ns; s_gf0 = nf; }
        g_perf_peak_x10 = 0;
        { extern volatile uint32_t g_vid_frames, g_vid_render_cc, g_vid_render_max, g_vid_drain_cc, g_vsync_frame_count;
          static uint32_t s_vf0 = 0, s_vs0 = 0, s_rc0 = 0, s_dc0 = 0; static uint64_t s_t0 = 0;
          const uint64_t t = esp_timer_get_time(); const uint32_t vf = g_vid_frames, vs = g_vsync_frame_count, rc = g_vid_render_cc, dc = g_vid_drain_cc;
          if (s_t0 && vf != s_vf0)
          {
            const double sec = (double)(t - s_t0) / 1e6, n = (double)(vf - s_vf0);
            LogOut.printf("[VIDEO] coeur video : %.1f images GIME rendues/s pour %.1f VSYNC/s ; rendu moyen %.2f ms, max %.2f ms (trame VGA 16,6 ms) ; dont vidage file %.2f ms/image\n",
                          n / sec, (vs - s_vs0) / sec, (rc - s_rc0) / n / 240000.0, g_vid_render_max / 240000.0, (dc - s_dc0) / n / 240000.0);
          }
          else LogOut.println("[VIDEO] (retaper W : mesure entre deux W, mode GIME seulement)");
          LogOut.printf("[PHASE] ecart trame emulee / trame VGA : %ld ligne(s) (0 = verrouille) ; trame VGA %lu us\n",
                        (long)g_phase_err_lines, (unsigned long)g_vga_frame_us);
          s_t0 = t; s_vf0 = vf; s_vs0 = vs; s_rc0 = rc; s_dc0 = dc; g_vid_render_max = 0; }
        { uint32_t cp, cd, cw, cn; bool qon; gime_video_capture_stats(&cp, &cd, &cw, &cn, &qon);
          LogOut.printf("[CAPT] file %s ; trames capturees %lu, abandonnees %lu, attentes du coeur video %lu, sans tampon libre %lu\n",
                        qon ? "ACTIVE" : "coupee (copie directe)", (unsigned long)cp, (unsigned long)cd, (unsigned long)cw, (unsigned long)cn); }
        { const audio_stats_t *as = Audio_GetStats();
          LogOut.printf("[AUDIO] %s, evenements %lu, perdus %lu, en retard %lu, resynchros %lu, vidages (Turbo) %lu, pire ecart entre blocs %lu us, DMA a sec %lu fois ; sortie : moyenne par echantillon, couplage alternatif, decalage anticipe\n", Audio_UsingI2S() ? (Audio_IsStereo() ? "I2S PDM stereo (GPIO 47 G + 12 D)" : "I2S PDM mono (GPIO 47)") : (Audio_UsingPWM() ? "PWM LEDC" : "broche forcee"),
                        (unsigned long)as->pushed, (unsigned long)as->dropped, (unsigned long)as->late, (unsigned long)as->resyncs, (unsigned long)as->flushes, (unsigned long)as->gap_max_us, (unsigned long)as->gap_n);
          ((audio_stats_t *)as)->gap_max_us = 0; }
        { extern void Sdc_Report(void); Sdc_Report(); }
        if (g_rs_present) { char rb[256]; Rs_Report(rb, sizeof rb); LogOut.println(rb); }
        if (g_ssc_present) { char rb[400]; Ssc_Report(rb, sizeof rb); LogOut.println(rb); }
        { char rb[256]; Bb_Report(rb, sizeof rb); LogOut.println(rb); }
        if ((g_rs_present && g_rs_link == RS_LINK_MODEM) || g_bb_mode == BB_MODEM) { char rb[340]; Modem_Report(rb, sizeof rb); LogOut.println(rb); }
        Net_Report();
        NetShare_Report();
        Web_Report();
        Health_Report();
        { static char eb[1700]; Es_Report(eb, sizeof eb); LogOut.println(eb); }
        { char cb[600]; Cas_Report(cb, sizeof cb); LogOut.println(cb); }
        { extern void Cpu_Report(void); Cpu_Report(); }
        { extern void Stack_Report(void); Stack_Report(); }
        { extern void Usb_Report(bool); Usb_Report(false); }
        for (int i = 0; i < DW_DRIVES + 2; i++) if (g_dw_name[i][0]) LogOut.printf(i < DW_DRIVES ? "[DW]   /x%d = %s\n" : "[VHD]  disque %d = %s\n", i < DW_DRIVES ? i : i - DW_DRIVES, g_dw_name[i]);
      }
      cmdLen = 0;
    }
    else if (cmdLen < sizeof(cmdBuf) - 1)
    {
      cmdBuf[cmdLen++] = c;
    }
  }
}

// Lecteur choisi par $FF40. Écrit tel quel dans les Save States (section « DSKA ») : garder la taille et la place.
struct alignas(4) DriveSelect { uint8_t libre0, drive, libre1[26]; };
static_assert(sizeof(DriveSelect) == 28, "Save States : disposition de DriveSelect");
DriveSelect g_drvsel;

DiskNames Disk_Drive;

struct perf_t;
extern perf_t g_perf;
static inline uint32_t Perf_CCount(void)
{
#ifdef ESP_PLATFORM
  uint32_t c; __asm__ __volatile__("rsr %0, ccount" : "=a"(c)); return c;
#else
  return 0;
#endif
}
static inline void Perf_AddIo(uint32_t cc);

class cpu_t : public mc6809
{
  public:
      uint8_t read8(uint16_t address) const;
      uint8_t read8_io(uint16_t address) const;
      void write8(uint16_t address, uint8_t value) const;
      void write8_io(uint16_t address, uint8_t value) const;
};

static uint32_t g_batch_acc = 0;
static bool     g_batch_io  = false;
static uint32_t g_io_pre    = 0;
static void Batch_Sync(void);
static inline bool Int_RawIrq(void);
static inline bool Int_RawFirq(void);
static void Int_ReadLatch(const mc6809 *c, bool ri0, bool rf0);
static bool Sdc_Read(uint16_t a, uint8_t *v);
static bool Sdc_Write(uint16_t a, uint8_t v);
static inline __attribute__((always_inline)) void Io_Date(const mc6809 *c)
{
  if (g_gime_div_q8 != 256) return;
  const int32_t pos = (int32_t)(const_cast<mc6809 *>(c)->clock_ticks() - c->ins_c0) - 1 - (int32_t)c->io_k;
  if (pos > (int32_t)g_io_pre) { g_batch_acc += (uint32_t)pos - g_io_pre; g_io_pre = (uint32_t)pos; }
}

extern cpu_t *cpu;
void __attribute__((noinline)) VidWr_Hit(uint8_t *p)
{
  if (g_vw_n >= GIME_VW_MAX || g_gime_div_q8 != 256) return;
  const mc6809 *c = cpu;
  const int32_t pos = (int32_t)(const_cast<mc6809 *>(c)->clock_ticks() - c->ins_c0) - 1 - (int32_t)c->io_k;
  int32_t cyc = (int32_t)g_batch_acc + pos - (int32_t)g_io_pre;
  if (cyc < 0) cyc = 0;
  uint32_t t = gime_raster.line_ticks + ((uint32_t)cyc << (sf.cpu_fast ? 3 : 4));
  if (t > 0xFFFFu) t = 0xFFFFu;
  gime_vw_t &w = g_vw_log[g_vw_n++];
  w.off = (uint16_t)((uintptr_t)p - g_vw.base); w.tick = (uint16_t)t; w.old = *p;
}

CC3_HOT uint8_t cpu_t::read8(uint16_t address) const
{
  if (address < 0xFF00)
  {
    return gime_read_mem(address);
  }
  Io_Date(this);
  if (g_batch_acc) Batch_Sync();
  g_batch_io = true;
  const bool ri0 = Int_RawIrq(), rf0 = Int_RawFirq();
  const uint32_t cc0 = Perf_CCount();
  const uint8_t r = read8_io(address);
  if (ri0 || rf0) Int_ReadLatch(this, ri0, rf0);
  Perf_AddIo(Perf_CCount() - cc0);
  return r;
}

CC3_HOT uint8_t cpu_t::read8_io(uint16_t address) const
{
  if (address >= 0xFF80 && address <= 0xFF86 && VHD_Enabled()) return VHD_Read(address);
  if (address >= 0xFF80 && address <= 0xFF8F) return gime_open_bus();
  if (address == 0xFF7F && g_slotcfg_run.mpi) return g_mpi_reg;
  if ((address & 0xFFFC) == 0xFF74 && Es_Present()) return Es_Read(address, Es_Now());
  if (g_scs_cpsg && (address & 0xFFF0) == 0xFF50) { extern uint8_t Cpsg_Read(uint16_t); return Cpsg_Read(address); }
  if (g_rs_present && (address & 0xFFFC) == 0xFF68) return Rs_Read(address);
  if (g_ssc_present && (address == 0xFF7D || address == 0xFF7E)) return Ssc_Read(address, Es_Now());
  if (address < 0xFF40)
  {
    if (address & 0x10) return gime_open_bus();
    address &= 0xFF23;
  }
  else if (address < 0xFF50)
  {
    if ((address == 0xFF41 || address == 0xFF42) && Becker_Net())
    {
      if (address == 0xFF41) return NetDw_Ready() ? 0x02 : 0x00;
      const int b = NetDw_Get(); return b < 0 ? 0 : (uint8_t)b;
    }
    if ((address == 0xFF41 || address == 0xFF42) && dw_port_enabled()) return dw_becker_read(address);
    if (!g_ff40_fdc) return 0xFF;
    { uint8_t sv; if (Sdc_Read(address, &sv)) return sv; }
    address = (address < 0xFF48) ? 0xFF40 : (address & 0xFF4B);
  }
  if ((address == 0xFF00 || address == 0xFF02 || address == 0xFF20 || address == 0xFF22) &&
      (rom[(uint16_t)(address + 1) - ROM_OFFSET] & 0x04) == 0)
  {
    return g_pia_ddr[(address == 0xFF00) ? 0 : (address == 0xFF02 ? 1 : (address == 0xFF22 ? 2 : 3))];
  }
  Io_Read(address);
  uint8_t v;
  if (gime_read_register(address, &v))
  {
    return v;
  }
  if (address == 0xFF22)
    return (uint8_t)((rom[ROM_FF22] & 0xFE) | Bb_InBit() | ((g_pia_ddr[2] & 0x04) ? 0 : 0x04));
  if (address == 0xFF20 && !(g_pia_ddr[3] & 0x01))
    return (uint8_t)((rom[ROM_FF20] & 0xFE) | Cas_InBit((uint32_t)g_emu_ticks));
  return rom[address - ROM_OFFSET];
}

CC3_HOT void cpu_t::write8(uint16_t address, uint8_t value) const
{
  if (address < 0xFF00)
  {
    uint8_t *p = gime_wr_ptr(address);
    if ((uintptr_t)p - g_vw.base < g_vw.len) VidWr_Hit(p);
    *p = value;
    return;
  }
  Io_Date(this);
  if (g_batch_acc) Batch_Sync();
  g_batch_io = true;
  const uint32_t cc0 = Perf_CCount();
  write8_io(address, value);
  Perf_AddIo(Perf_CCount() - cc0);
}

CC3_HOT void cpu_t::write8_io(uint16_t address, uint8_t value) const
{
  if (address >= 0xFF80 && address <= 0xFF86 && VHD_Enabled()) { VHD_Write(address, value); return; }
  if (address == 0xFF7F && g_slotcfg_run.mpi) { extern void Mpi_Write(uint8_t); Mpi_Write(value); return; }
  if ((address & 0xFFFC) == 0xFF74 && Es_Present()) { Es_Write(address, value, Es_Now()); return; }
  if (g_scs_cpsg && (address & 0xFFF0) == 0xFF50) { extern void Cpsg_Write(uint16_t, uint8_t); Cpsg_Write(address, value); return; }
  if ((address == 0xFF7A || address == 0xFF7B) && g_o90_present) { extern void O90_Write(uint16_t, uint8_t); O90_Write(address, value); return; }
  if (g_rs_present && (address & 0xFFFC) == 0xFF68) { Rs_Write(address, value); return; }
  if (g_ssc_present && (address == 0xFF7D || address == 0xFF7E)) { Ssc_Write(address, value, Es_Now()); return; }
  if (address < 0xFF40)
  {
    if (address & 0x10) return;
    address &= 0xFF23;
  }
  else if (address < 0xFF50)
  {
    if (g_scs_banked && address <= 0xFF41)
    {
      extern void Cart_BankWrite(uint8_t); extern void Gmc_PsgWrite(uint8_t);
      if (address == 0xFF40) { Cart_BankWrite(value); return; }
      if (g_scs_gmc) { Gmc_PsgWrite(value); return; }
    }
    if ((address == 0xFF41 || address == 0xFF42) && Becker_Net()) { if (address == 0xFF42) NetDw_Put(value); return; }
    if ((address == 0xFF41 || address == 0xFF42) && dw_port_enabled()) { dw_becker_write(address, value); return; }
    if (!g_ff40_fdc) return;
    if (Sdc_Write(address, value)) return;
    address = (address < 0xFF48) ? 0xFF40 : (address & 0xFF4B);
  }
  Io_Write(address, value);
  gime_write_register(address, value);
}

#define DISK_SIZE      161280u
#define DISK_RAM_CAP   (40u * 18u * 256u + 256u)
#define DISK_MAX_LBA   4096u

struct DiskUnit
{
  uint8_t *ram;
  uint8_t *fixed;
  uint8_t *dyn;
  uint32_t size;
  uint32_t hdr;
  uint8_t  tracks, sides, spt, first;
  bool     loaded;
  bool     dirty_any;
  uint8_t  dirty[DISK_MAX_LBA / 8];
  bool     net;
  char     net_path[192];
  volatile uint32_t net_stamp, net_saved, net_ms;
#ifdef ESP_PLATFORM
  File     f;
  bool     f_open;
  bool     f_rw;
#endif
};
static DiskUnit g_disk[4];

uint8_t *RAM_Disk0 = nullptr;
uint8_t *RAM_Disk1 = nullptr;
uint8_t *RAM_Disk2 = nullptr;
uint8_t *RAM_Disk3 = nullptr;

#ifdef ESP_PLATFORM
#include <freertos/semphr.h>
static SemaphoreHandle_t s_sd_mutex = nullptr;
#define SD_LOCK()   do { if (s_sd_mutex) xSemaphoreTake(s_sd_mutex, portMAX_DELAY); } while (0)
#define SD_UNLOCK() do { if (s_sd_mutex) xSemaphoreGive(s_sd_mutex); } while (0)
#else
#define SD_LOCK()   do { } while (0)
#define SD_UNLOCK() do { } while (0)
#endif

static void Disk_SetGeometry(DiskUnit &d, uint32_t size, const uint8_t *h)
{
  d.size = size;
  d.hdr = size % 256u;
  d.spt = 18; d.sides = 1; d.first = 1;
  if (d.hdr >= 1 && h[0] >= 1)  d.spt = h[0];
  if (d.hdr >= 2 && h[1] >= 1 && h[1] <= 2) d.sides = h[1];
  if (d.hdr >= 4) d.first = h[3];
  const uint32_t trk_bytes = (uint32_t)d.spt * 256u * d.sides;
  uint32_t t = (size - d.hdr + trk_bytes - 1) / trk_bytes;
  if (d.hdr < 2 && d.sides == 1 && t > 42) { d.sides = 2; t = (t + 1) / 2; }
  if (t > 255) t = 255;
  d.tracks = (uint8_t)t;
  d.dirty_any = false;
  memset(d.dirty, 0, sizeof d.dirty);
}

static bool Disk_Lba(const DiskUnit &d, uint8_t track, uint8_t side, uint8_t sector, uint32_t &lba)
{
  if (!d.loaded || track >= d.tracks || side >= d.sides) return false;
  if (sector < d.first || sector >= d.first + d.spt) return false;
  lba = ((uint32_t)track * d.sides + side) * d.spt + (sector - d.first);
  return lba < DISK_MAX_LBA;
}

uint8_t Disk_Sides(uint8_t drv) { return (drv < 4 && g_disk[drv].loaded) ? g_disk[drv].sides : 1; }
uint8_t Disk_Tracks(uint8_t drv) { return (drv < 4 && g_disk[drv].loaded) ? g_disk[drv].tracks : 0; }
uint8_t Disk_Spt(uint8_t drv)    { return (drv < 4 && g_disk[drv].loaded) ? g_disk[drv].spt : 18; }
uint8_t Disk_First(uint8_t drv)  { return (drv < 4 && g_disk[drv].loaded) ? g_disk[drv].first : 1; }

volatile int8_t g_state_last_disk = -1;

bool Disk_ReadSector(uint8_t drv, uint8_t track, uint8_t side, uint8_t sector, uint8_t *buf)
{
  if (drv > 3) return false;
  g_state_last_disk = (int8_t)drv;
  DiskUnit &d = g_disk[drv];
  uint32_t lba;
  if (!Disk_Lba(d, track, side, sector, lba)) return false;
  const uint32_t off = d.hdr + lba * 256u;
  if (d.ram)
  {
    if (off + 256u <= d.size) memcpy(buf, d.ram + off, 256);
    else
    {
      memset(buf, 0xFF, 256);
      if (off < d.size) memcpy(buf, d.ram + off, d.size - off);
    }
    return true;
  }
#ifdef ESP_PLATFORM
  bool ok = false;
  SD_LOCK();
  if (d.f_open && d.f.seek(off))
  {
    const size_t r = d.f.read(buf, 256);
    if (r < 256) memset(buf + r, 0xFF, 256 - r);
    ok = true;
  }
  SD_UNLOCK();
  return ok;
#else
  return false;
#endif
}

bool Disk_WriteSector(uint8_t drv, uint8_t track, uint8_t side, uint8_t sector, const uint8_t *buf)
{
  if (drv > 3) return false;
  DiskUnit &d = g_disk[drv];
  uint32_t lba;
  if (!Disk_Lba(d, track, side, sector, lba)) return false;
  const uint32_t off = d.hdr + lba * 256u;
  if (d.ram)
  {
    if (off + 256u > d.size) return false;
    memcpy(d.ram + off, buf, 256);
    d.dirty[lba >> 3] |= (uint8_t)(1u << (lba & 7));
    d.dirty_any = true;
    sf.disk_flush = true;
    return true;
  }
#ifdef ESP_PLATFORM
  bool ok = false;
  SD_LOCK();
  if (d.f_open && d.f_rw && d.f.seek(off)) { ok = (d.f.write(buf, 256) == 256); d.f.flush(); }
  SD_UNLOCK();
  return ok;
#else
  return false;
#endif
}

static bool Disk_ReadLSN(uint8_t drv, uint32_t lsn, uint8_t *buf)
{
  if (drv > 3 || !g_disk[drv].loaded || lsn >= DISK_MAX_LBA) return false;
  g_state_last_disk = (int8_t)drv;
  DiskUnit &d = g_disk[drv];
  const uint32_t off = d.hdr + lsn * 256u;
  if (off >= d.size) return false;
  if (d.ram)
  {
    memset(buf, 0xFF, 256);
    memcpy(buf, d.ram + off, (off + 256u <= d.size) ? 256u : d.size - off);
    return true;
  }
#ifdef ESP_PLATFORM
  bool ok = false;
  SD_LOCK();
  if (d.f_open && d.f.seek(off))
  {
    const size_t r = d.f.read(buf, 256);
    if (r < 256) memset(buf + r, 0xFF, 256 - r);
    ok = true;
  }
  SD_UNLOCK();
  return ok;
#else
  return false;
#endif
}
static bool Disk_WriteLSN(uint8_t drv, uint32_t lsn, const uint8_t *buf)
{
  if (drv > 3 || !g_disk[drv].loaded || lsn >= DISK_MAX_LBA) return false;
  DiskUnit &d = g_disk[drv];
  const uint32_t off = d.hdr + lsn * 256u;
  if (off + 256u > d.size) return false;
  if (d.ram)
  {
    memcpy(d.ram + off, buf, 256);
    d.dirty[lsn >> 3] |= (uint8_t)(1u << (lsn & 7));
    d.dirty_any = true;
    sf.disk_flush = true;
    return true;
  }
#ifdef ESP_PLATFORM
  bool ok = false;
  SD_LOCK();
  if (d.f_open && d.f_rw && d.f.seek(off)) { ok = (d.f.write(buf, 256) == 256); d.f.flush(); }
  SD_UNLOCK();
  return ok;
#else
  return false;
#endif
}

static struct
{
  bool     cmd_mode;
  uint8_t  flash42;
  uint8_t  p[3];
  uint8_t  status;
  uint8_t  cmd;
  uint8_t  drv;
  uint16_t pos;
  bool     rd, wr;
  bool     result;
  uint8_t  buf[256];
  uint32_t n_rd, n_wr, n_cmd, n_det, n_mode, n_fail;
  uint32_t last_lsn;
  uint8_t  last_cmd, last_status;
} s_sdc;
#define SDC_BUSY   0x01
#define SDC_READY  0x02
#define SDC_FAILED 0x80
volatile bool g_sdc_enabled = true;

void Sdc_Report(void)
{
  LogOut.printf("[SDC] %s ; detections %lu, entrees en mode commandes %lu, commandes %lu (lectures %lu, ecritures %lu, echecs %lu) ; derniere : cmd $%02X LSN %lu etat $%02X ; lecteur 0 %s, lecteur 1 %s%s\n",
                g_sdc_enabled ? (dw_port_enabled() ? "ABSENTE (port DriveWire actif)" : "presente") : "desactivee",
                (unsigned long)s_sdc.n_det, (unsigned long)s_sdc.n_mode, (unsigned long)s_sdc.n_cmd, (unsigned long)s_sdc.n_rd,
                (unsigned long)s_sdc.n_wr, (unsigned long)s_sdc.n_fail, s_sdc.last_cmd, (unsigned long)s_sdc.last_lsn, s_sdc.last_status,
                g_disk[0].loaded ? "monte" : "vide", g_disk[1].loaded ? "monte" : "vide", s_sdc.cmd_mode ? " (en mode commandes)" : "");
}
static uint32_t Sdc_Lsn(void) { return ((uint32_t)s_sdc.p[0] << 16) | ((uint32_t)s_sdc.p[1] << 8) | s_sdc.p[2]; }

static void Sdc_Command(uint8_t v)
{
  s_sdc.cmd = v; s_sdc.drv = v & 1; s_sdc.pos = 0; s_sdc.rd = s_sdc.wr = false; s_sdc.result = false;
  s_sdc.n_cmd++; s_sdc.last_cmd = v; s_sdc.last_lsn = Sdc_Lsn();
  const uint8_t kind = v & 0xE0;
  if (kind == 0x80)
  {
    if (Disk_ReadLSN(s_sdc.drv, Sdc_Lsn(), s_sdc.buf)) { s_sdc.rd = true; s_sdc.status = SDC_BUSY | SDC_READY; s_sdc.n_rd++; }
    else s_sdc.status = SDC_FAILED | 0x10;
  }
  else if (kind == 0xA0 || kind == 0xE0)
  {
    if (kind == 0xA0 && !g_disk[s_sdc.drv].loaded) { s_sdc.status = SDC_FAILED | 0x10; return; }
    s_sdc.wr = true; s_sdc.status = SDC_BUSY | SDC_READY;
  }
  else if (kind == 0xC0)
  {
    s_sdc.status = 0;
    if (s_sdc.p[0] == 'Q')
    {
      const DiskUnit &d = g_disk[s_sdc.drv];
      if (!d.loaded) { s_sdc.status = SDC_FAILED | 0x10; return; }
      const uint32_t n = (d.size - d.hdr) / 256u;
      s_sdc.p[0] = (uint8_t)(n >> 16); s_sdc.p[1] = (uint8_t)(n >> 8); s_sdc.p[2] = (uint8_t)n;
      s_sdc.result = true;
    }
  }
  else s_sdc.status = 0;
}

static bool Sdc_Read(uint16_t a, uint8_t *v)
{
  if (!g_sdc_enabled) return false;
  if (a == 0xFF42 || a == 0xFF43)
  {
    *v = (a == 0xFF43) ? (uint8_t)(s_sdc.flash42 & 0x60) : s_sdc.flash42;
    if (a == 0xFF43) s_sdc.n_det++;
    return true;
  }
  if (!s_sdc.cmd_mode)
  {
    if (s_sdc.result && a >= 0xFF49 && a <= 0xFF4B) { *v = s_sdc.p[a - 0xFF49]; return true; }
    return false;
  }
  switch (a)
  {
    case 0xFF48: *v = s_sdc.status; return true;
    case 0xFF49: *v = s_sdc.p[0]; return true;
    case 0xFF4A:
    case 0xFF4B:
      if (s_sdc.rd)
      {
        *v = s_sdc.buf[s_sdc.pos++];
        if (s_sdc.pos >= 256) { s_sdc.rd = false; s_sdc.status = 0; }
      }
      else *v = s_sdc.p[a - 0xFF49];
      return true;
    default: return a >= 0xFF40 && a <= 0xFF4F;
  }
}

static bool Sdc_Write(uint16_t a, uint8_t v)
{
  if (!g_sdc_enabled) return false;
  if (a == 0xFF42) { s_sdc.flash42 = v; return true; }
  if (a == 0xFF43) return true;
  if (a == 0xFF40)
  {
    if (v == 0x43) { s_sdc.cmd_mode = true; s_sdc.result = false; s_sdc.n_mode++; return true; }
    s_sdc.cmd_mode = false;
    return false;
  }
  if (!s_sdc.cmd_mode) { if (a >= 0xFF48 && a <= 0xFF4B) s_sdc.result = false; return false; }
  switch (a)
  {
    case 0xFF48:
      Sdc_Command(v); s_sdc.last_status = s_sdc.status;
      if (s_sdc.status & SDC_FAILED)
      {
        if (++s_sdc.n_fail <= 5)
          LogOut.printf("[SDC] echec : cmd $%02X LSN %lu (lecteur %u %s)\n", v, (unsigned long)Sdc_Lsn(), v & 1, g_disk[v & 1].loaded ? "monte" : "vide");
      }
      return true;
    case 0xFF49: s_sdc.p[0] = v; return true;
    case 0xFF4A:
    case 0xFF4B:
      if (s_sdc.wr)
      {
        s_sdc.buf[s_sdc.pos++] = v;
        if (s_sdc.pos >= 256)
        {
          s_sdc.wr = false;
          if ((s_sdc.cmd & 0xE0) == 0xA0)
          {
            s_sdc.status = Disk_WriteLSN(s_sdc.drv, Sdc_Lsn(), s_sdc.buf) ? 0 : (SDC_FAILED | 0x20);
            s_sdc.n_wr++;
          }
          else s_sdc.status = 0;
        }
      }
      else s_sdc.p[a - 0xFF49] = v;
      return true;
    default: return true;
  }
}

uint32_t Disk_Flush(uint8_t drv)
{
  if (drv > 3) return 0;
  DiskUnit &d = g_disk[drv];
  if (!d.loaded || !d.ram || !d.dirty_any) return 0;
  d.dirty_any = false;
  if (d.net)
  {
    memset(d.dirty, 0, sizeof d.dirty);
    d.net_ms = millis();
    d.net_stamp++;
    return 0;
  }
  uint32_t n = 0;
#ifdef ESP_PLATFORM
  if (!d.f_open || !d.f_rw) return 0;
  SD_LOCK();
  for (uint32_t i = 0; i < DISK_MAX_LBA / 8; i++)
  {
    if (!d.dirty[i]) continue;
    const uint8_t m = __atomic_exchange_n(&d.dirty[i], (uint8_t)0, __ATOMIC_ACQ_REL);
    for (uint32_t b = 0; b < 8; b++)
    {
      if (!(m & (1u << b))) continue;
      const uint32_t off = d.hdr + (i * 8u + b) * 256u;
      if (d.f.seek(off)) d.f.write(d.ram + off, 256);
      n++;
    }
  }
  d.f.flush();
  SD_UNLOCK();
#else
  memset(d.dirty, 0, sizeof d.dirty);
#endif
  return n;
}

void Disk_FlushAll(void)
{
  for (uint8_t i = 0; i < 4; i++) Disk_Flush(i);
}

static void Disk_Unmount(uint8_t drv)
{
  DiskUnit &d = g_disk[drv];
#ifdef ESP_PLATFORM
  {
    extern volatile int8_t g_ns_sending;
    for (int i = 0; i < 1500 && g_ns_sending == (int8_t)drv; i++) vTaskDelay(pdMS_TO_TICKS(10));
  }
#endif
  Disk_Flush(drv);
  if (d.net)
  {
    if (d.net_stamp != d.net_saved && d.ram)
    {
      const int r = NetShare_Put(d.net_path, d.ram, d.size);
      LogOut.printf("[SHARE] lecteur %u : %s %s avant le changement de disque\n", drv, d.net_path, r == NS_OK ? "renvoye au PC" : "NON renvoye (PC injoignable)");
    }
    d.net = false;
  }
#ifdef ESP_PLATFORM
  SD_LOCK();
  if (d.f_open) { d.f.close(); d.f_open = false; }
  SD_UNLOCK();
#endif
  if (d.dyn) { free(d.dyn); d.dyn = nullptr; }
  d.ram = nullptr;
  d.loaded = false;
}

bool Disk_MountMemory(uint8_t drv, const uint8_t *data, uint32_t size)
{
  if (drv > 3) return false;
  Disk_Unmount(drv);
  DiskUnit &d = g_disk[drv];
  uint8_t *dst = d.fixed;
  if (size > DISK_RAM_CAP)
  {
    d.dyn = (uint8_t *)heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    if (!d.dyn) return false;
    dst = d.dyn;
  }
  memcpy(dst, data, size);
  d.ram = dst;
  d.loaded = true;
  Disk_SetGeometry(d, size, dst);
  return true;
}

bool Disk_MountNet(uint8_t drv, const char *path, const uint8_t *data, uint32_t size)
{
  if (drv > 3 || !Disk_MountMemory(drv, data, size)) return false;
  NetShare_QueueMount(drv, "");
  DiskUnit &d = g_disk[drv];
  d.net = true;
  snprintf(d.net_path, sizeof d.net_path, "%s", path);
  d.net_stamp = d.net_saved = 0;
  d.net_ms = 0;
  LogOut.printf("[DISK] lecteur %u : %s du PC, %u o, %u pistes x %u face(s) x %u sect., PSRAM (renvoi au PC)\n",
                drv, path, (unsigned)size, d.tracks, d.sides, d.spt);
  return true;
}

bool Disk_AdoptNet(uint8_t drv, const char *path, uint8_t *img, uint32_t size)
{
  if (drv > 3 || !img || size < 256) return false;
  DiskUnit &d = g_disk[drv];
#ifdef ESP_PLATFORM
  if (d.f_open) return false;
#endif
  if (d.net || d.dyn) return false;
  d.loaded = false;
  __sync_synchronize();
  d.ram = img;
  d.dyn = img;
  Disk_SetGeometry(d, size, img);
  d.net = true;
  snprintf(d.net_path, sizeof d.net_path, "%s", path);
  d.net_stamp = d.net_saved = 0;
  d.net_ms = 0;
  __sync_synchronize();
  d.loaded = true;
  LogOut.printf("[DISK] lecteur %u : %s du PC monte (%u o, %u pistes x %u face(s))\n", drv, path, (unsigned)size, d.tracks, d.sides);
  return true;
}

bool Disk_NetDirty(uint8_t drv, const uint8_t **data, uint32_t *size, const char **path, uint32_t *stamp, uint32_t *last_ms)
{
  if (drv > 3) return false;
  DiskUnit &d = g_disk[drv];
  if (!d.loaded || !d.net || !d.ram || d.net_stamp == d.net_saved) return false;
  *data = d.ram; *size = d.size; *path = d.net_path; *stamp = d.net_stamp; *last_ms = d.net_ms;
  return true;
}

void Disk_NetSaved(uint8_t drv, uint32_t stamp, bool ok)
{
  if (drv > 3 || !ok) return;
  g_disk[drv].net_saved = stamp;
}

void Disk_Init(void)
{
#ifdef ESP_PLATFORM
  if (!s_sd_mutex) s_sd_mutex = xSemaphoreCreateMutex();
#endif
  uint8_t *fx[4] = { RAM_Disk0, RAM_Disk1, RAM_Disk2, RAM_Disk3 };
  for (int i = 0; i < 4; i++)
  {
    DiskUnit &d = g_disk[i];
    d.fixed = fx[i];
    d.dyn = nullptr;
#ifdef ESP_PLATFORM
    d.f_open = false; d.f_rw = false;
#endif
    if (d.fixed) memset(d.fixed, 0xFF, DISK_SIZE);
    d.ram = d.fixed;
    d.loaded = (d.fixed != nullptr);
    Disk_SetGeometry(d, DISK_SIZE, d.fixed);
  }
}

bool ReadCoCoFile(const char* filename, uint8_t DriveNumber)
{
  if (DriveNumber > 3) return false;
  NetShare_QueueMount(DriveNumber, "");
  DiskUnit &d = g_disk[DriveNumber];
#ifdef ESP_PLATFORM
  Disk_Unmount(DriveNumber);
  SD_LOCK();
  File f = SD_MMC.open(filename, "r+");
  bool rw = true;
  if (!f) { f = SD_MMC.open(filename, FILE_READ); rw = false; }
  if (!f || f.isDirectory())
  {
    if (f) f.close();
    SD_UNLOCK();
    if (d.fixed)
    {
      memset(d.fixed, 0xFF, DISK_SIZE);
      d.ram = d.fixed;
      d.loaded = true;
      Disk_SetGeometry(d, DISK_SIZE, d.fixed);
    }
    if (strncmp(filename, "/PC:", 4) == 0)
    {
      LogOut.printf("[DISK] lecteur %u : %s est sur le PC : monte des que le Wi-Fi et le partage repondent\n", DriveNumber, filename + 1);
      NetShare_QueueMount(DriveNumber, filename + 4);
    }
    else if (!filename[0])
    LogOut.printf("[DISK] lecteur %u : vide (disquette vierge en memoire)\n", DriveNumber);
    else
    LogOut.printf("[DISK] lecteur %u : impossible d'ouvrir %s (disquette vierge en memoire)\n", DriveNumber, filename);
    return false;
  }
  const uint32_t size = f.size();
  uint8_t hdrb[8] = { 0 };
  const uint32_t hdr = size % 256u;
  if (hdr) { f.seek(0); f.read(hdrb, hdr < 8 ? hdr : 8); }
  uint8_t *dst = nullptr;
  if (size <= DISK_RAM_CAP) dst = d.fixed;
  else
  {
    d.dyn = (uint8_t *)heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    dst = d.dyn;
  }
  if (dst)
  {
    f.seek(0);
    uint32_t got = 0;
    while (got < size)
    {
      const size_t r = f.read(dst + got, (size - got) > 32768u ? 32768u : (size - got));
      if (r == 0) break;
      got += r;
    }
    if (got != size && d.dyn) { free(d.dyn); d.dyn = nullptr; dst = nullptr; }
  }
  d.f = f; d.f_open = true; d.f_rw = rw;
  SD_UNLOCK();
  d.ram = dst;
  d.loaded = true;
  Disk_SetGeometry(d, size, hdrb);
  BOOTLOG("[DISK] lecteur %u : %s, %u o, %u pistes x %u face(s) x %u sect., %s%s\n",
                DriveNumber, filename, (unsigned)size, d.tracks, d.sides, d.spt,
                dst ? "PSRAM" : "lecture a la volee (SD)", rw ? "" : ", lecture seule");
  return true;
#else
  (void)filename;
  return d.loaded;
#endif
}

#define VD_UNITS (DW_DRIVES + 2)
#define VHD_UNIT0 DW_DRIVES
char g_dw_name[VD_UNITS][256];
struct DwUnit
{
  bool     mounted;
  uint32_t size;
#ifdef ESP_PLATFORM
  File     f;
  bool     rw;
#else
  FILE    *fp;
#endif
};
static DwUnit g_dw[VD_UNITS];
volatile bool g_dw_boot_request = false;

static bool Dw_Present(uint8_t d) { return d < DW_DRIVES && g_dw[d].mounted; }

#define VD_CACHE_LINES  48
#define VD_CACHE_SECT   16
struct VdCacheLine { uint8_t unit; bool valid; uint32_t block; uint32_t stamp; uint8_t *data; };
static VdCacheLine s_vdc[VD_CACHE_LINES];
static uint32_t s_vdc_clock = 0;
uint32_t g_vd_stat_reads = 0, g_vd_stat_hits = 0, g_vd_stat_sd = 0;
uint64_t g_vd_stat_sd_us = 0;
uint32_t g_vd_stat_direct = 0;
volatile uint64_t g_vd_led_off_at = 0;

static inline void Vd_LedPulse(void)
{
  Led_Disk(true);
  g_vd_led_off_at = esp_timer_get_time() + 40000;
}

static void Vd_CacheInvalidate(uint8_t d)
{
  for (int i = 0; i < VD_CACHE_LINES; i++) if (s_vdc[i].unit == d) s_vdc[i].valid = false;
}

#ifdef ESP_PLATFORM
#include "ff.h"
#include "diskio.h"
struct VdExtent { uint32_t fclu, lclu, n; };
struct VdMap
{
  bool ok; uint8_t pdrv;
  uint32_t database, csize, ssize, clubytes, covered;
  uint32_t n_ext, hint;
  VdExtent *ext;
};
static VdMap s_vdmap[VD_UNITS];

static void Vd_MapFree(uint8_t d)
{
  VdMap &m = s_vdmap[d];
  if (m.ext) free(m.ext);
  memset(&m, 0, sizeof m);
}

static void Vd_MapBuild(uint8_t d, const char *path, uint32_t size)
{
  Vd_MapFree(d);
  if (!size || !path || path[0] != '/') return;
  FIL *filp = (FIL *)heap_caps_malloc(sizeof(FIL), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!filp) { LogOut.printf("[VD] carte des clusters : memoire insuffisante, acces par le fichier\n"); return; }
  FIL &fil = *filp;
  char fp[300];
  FRESULT r = FR_NO_FILE;
  for (int drv = 0; drv < FF_VOLUMES && r != FR_OK; drv++)
  {
    snprintf(fp, sizeof fp, "%d:%s", drv, path);
    r = f_open(&fil, fp, FA_READ);
    if (r == FR_OK && f_size(&fil) != size) { f_close(&fil); r = FR_NO_FILE; }
  }
  if (r != FR_OK) { free(filp); LogOut.printf("[VD] carte des clusters impossible (%d) : acces par le fichier\n", (int)r); return; }
  FATFS *fs = fil.obj.fs;
  VdMap &m = s_vdmap[d];
  m.pdrv = fs->pdrv;
  m.database = (uint32_t)fs->database;
  m.csize = fs->csize;
#if FF_MAX_SS != FF_MIN_SS
  m.ssize = fs->ssize;
#else
  m.ssize = FF_MAX_SS;
#endif
  m.clubytes = m.csize * m.ssize;
  const uint8_t type = fs->fs_type;
  const uint32_t nfat = fs->n_fatent, fatbase = (uint32_t)fs->fatbase;
  uint32_t c = fil.obj.sclust;
  f_close(&fil);
  free(filp); filp = nullptr;
  if ((type != FS_FAT16 && type != FS_FAT32) || !m.clubytes || c < 2) { Vd_MapFree(d); return; }
  const uint32_t ncl = (uint32_t)(((uint64_t)size + m.clubytes - 1) / m.clubytes);
  uint32_t cap = 64;
  m.ext = (VdExtent *)heap_caps_malloc(cap * sizeof(VdExtent), MALLOC_CAP_SPIRAM);
  uint8_t *sec = (uint8_t *)heap_caps_malloc(m.ssize, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  bool ok = m.ext && sec;
  uint32_t cur_sec = 0xFFFFFFFFu;
  const uint32_t esz = (type == FS_FAT32) ? 4u : 2u;
  const uint32_t per = m.ssize / esz;
  for (uint32_t i = 0; ok && i < ncl; i++)
  {
    if (c < 2 || c >= nfat) { ok = false; break; }
    if (m.n_ext && m.ext[m.n_ext - 1].lclu + m.ext[m.n_ext - 1].n == c) m.ext[m.n_ext - 1].n++;
    else
    {
      if (m.n_ext == cap)
      {
        if (cap >= 8192) { ok = false; break; }
        VdExtent *ne = (VdExtent *)heap_caps_realloc(m.ext, cap * 2 * sizeof(VdExtent), MALLOC_CAP_SPIRAM);
        if (!ne) { ok = false; break; }
        m.ext = ne; cap *= 2;
      }
      m.ext[m.n_ext].fclu = i; m.ext[m.n_ext].lclu = c; m.ext[m.n_ext].n = 1;
      m.n_ext++;
    }
    if (i + 1 == ncl) break;
    const uint32_t s = fatbase + c / per;
    if (s != cur_sec)
    {
      if (disk_read(m.pdrv, sec, s, 1) != RES_OK) { ok = false; break; }
      cur_sec = s;
    }
    const uint32_t o = (c % per) * esz;
    c = (type == FS_FAT32) ? (((uint32_t)sec[o] | ((uint32_t)sec[o + 1] << 8) | ((uint32_t)sec[o + 2] << 16) | ((uint32_t)sec[o + 3] << 24)) & 0x0FFFFFFFu)
                           : ((uint32_t)sec[o] | ((uint32_t)sec[o + 1] << 8));
  }
  if (sec) free(sec);
  if (!ok)
  {
    LogOut.printf("[VD] carte des clusters impossible (chaine) : acces par le fichier\n");
    Vd_MapFree(d);
    return;
  }
  m.covered = size;
  m.ok = true;
  LogOut.printf("[VD] carte des clusters : %lu plage(s), %lu clusters de %lu o (lecture directe)\n",
                (unsigned long)m.n_ext, (unsigned long)ncl, (unsigned long)m.clubytes);
}

static bool Vd_ReadMapped(uint8_t d, uint32_t off, uint8_t *buf, uint32_t len)
{
  if (d >= VD_UNITS) return false;
  VdMap &m = s_vdmap[d];
  if (!m.ok || (off % m.ssize) || (len % m.ssize) || (uint64_t)off + len > m.covered) return false;
  while (len)
  {
    const uint32_t ci = off / m.clubytes;
    uint32_t k = m.hint < m.n_ext ? m.hint : 0;
    if (!(m.ext[k].fclu <= ci && ci < m.ext[k].fclu + m.ext[k].n))
    {
      uint32_t lo = 0, hi = m.n_ext;
      while (hi - lo > 1) { const uint32_t mid = (lo + hi) / 2; if (m.ext[mid].fclu <= ci) lo = mid; else hi = mid; }
      k = lo;
      if (!(m.ext[k].fclu <= ci && ci < m.ext[k].fclu + m.ext[k].n)) return false;
    }
    m.hint = k;
    const VdExtent &e = m.ext[k];
    const uint32_t in = off % m.clubytes;
    const uint32_t lba = m.database + (e.lclu + (ci - e.fclu) - 2u) * m.csize + in / m.ssize;
    const uint32_t avail = (e.fclu + e.n - ci) * m.clubytes - in;
    const uint32_t n = len < avail ? len : avail;
    if (disk_read(m.pdrv, buf, lba, n / m.ssize) != RES_OK) return false;
    buf += n; off += n; len -= n;
  }
  g_vd_stat_direct++;
  return true;
}
#endif

extern bool SD_MMC_MountOK;
void Sd_Report(void)
{
#ifdef ESP_PLATFORM
  if (!SD_MMC_MountOK) { LogOut.println("[SD] carte non montee"); return; }
  const uint8_t ct = SD_MMC.cardType();
  FATFS *fs = nullptr; DWORD fre = 0;
  const char *fst = "?";
  uint32_t clu = 0;
  for (int drv = 0; drv < FF_VOLUMES; drv++)
  {
    char dn[4] = { (char)('0' + drv), ':', 0, 0 };
    FATFS *f2 = nullptr; DWORD fr2 = 0;
    if (f_getfree(dn, &fr2, &f2) != FR_OK || !f2) continue;
    const uint64_t tot = (uint64_t)(f2->n_fatent - 2) * f2->csize * 512u;
    if (!fs || (tot + (64ull << 20) >= SD_MMC.totalBytes() && tot <= SD_MMC.totalBytes() + (64ull << 20))) { fs = f2; fre = fr2; }
  }
  if (fs)
  {
    fst = fs->fs_type == FS_FAT32 ? "FAT32" : fs->fs_type == FS_FAT16 ? "FAT16" : fs->fs_type == FS_FAT12 ? "FAT12" : "exFAT";
    clu = (uint32_t)fs->csize * 512u;
  }
  struct stat st;
  const bool dir = stat("/sdcard/ESP-CONFIG", &st) == 0 && S_ISDIR(st.st_mode);
  long c1 = -1, c2 = -1;
  if (stat("/sdcard/ESP-CONFIG" "/config.cfg", &st) == 0) c1 = (long)st.st_size;
  if (stat("/sdcard/ESP-CONFIG" "/joyconfig.cfg", &st) == 0) c2 = (long)st.st_size;
  LogOut.printf("[SD] carte %s, %llu Mo, %s, clusters %lu o, libre %lu Mo ; %s %s ; config.cfg %ld o, joyconfig.cfg %ld o (-1 = absent)\n",
                ct == CARD_SDHC ? "SDHC/SDXC" : ct == CARD_SD ? "SDSC" : ct == CARD_MMC ? "MMC" : "?",
                (unsigned long long)(SD_MMC.cardSize() / (1024ull * 1024ull)), fst, (unsigned long)clu,
                (unsigned long)((uint64_t)fre * clu / (1024ull * 1024ull)), "/ESP-CONFIG", dir ? "present" : "ABSENT", c1, c2);
#endif
}

static bool Vd_ReadRaw(DwUnit &u, uint32_t off, uint8_t *buf, uint32_t len)
{
  memset(buf, 0, len);
  if (off >= u.size) return true;
  if (off + len > u.size) len = u.size - off;
  bool ok = false;
  const uint64_t t0 = esp_timer_get_time();
  SD_LOCK();
#ifdef ESP_PLATFORM
  if (Vd_ReadMapped((uint8_t)(&u - g_dw), off, buf, len)) ok = true;
  else if (u.f.seek(off)) { u.f.read(buf, len); ok = true; }
#else
  if (u.fp && fseek(u.fp, off, SEEK_SET) == 0) { size_t r = fread(buf, 1, len, u.fp); (void)r; ok = true; }
#endif
  SD_UNLOCK();
  g_vd_stat_sd++;
  g_vd_stat_sd_us += esp_timer_get_time() - t0;
  return ok;
}

static bool Dw_Read(uint8_t d, uint32_t lsn, uint8_t *buf)
{
  g_state_last_disk = (int8_t)(4 + d);
  DwUnit &u = g_dw[d];
  g_vd_stat_reads++;
  Vd_LedPulse();
  const uint32_t block = lsn / VD_CACHE_SECT;
  int victim = -1;
  for (int i = 0; i < VD_CACHE_LINES; i++)
  {
    VdCacheLine &c = s_vdc[i];
    if (c.valid && c.unit == d && c.block == block)
    {
      c.stamp = ++s_vdc_clock;
      memcpy(buf, c.data + (lsn % VD_CACHE_SECT) * 256u, 256);
      g_vd_stat_hits++;
      return true;
    }
    if (victim < 0) victim = i;
    else if (s_vdc[victim].valid && (!c.valid || c.stamp < s_vdc[victim].stamp)) victim = i;
  }
  VdCacheLine &c = s_vdc[victim];
  if (!c.data)
  {
#ifdef ESP_PLATFORM
    c.data = (uint8_t *)heap_caps_malloc(VD_CACHE_SECT * 256u, MALLOC_CAP_SPIRAM);
#else
    c.data = (uint8_t *)malloc(VD_CACHE_SECT * 256u);
#endif
  }
  if (!c.data)
    return Vd_ReadRaw(u, lsn * 256u, buf, 256);
  c.valid = false;
  if (!Vd_ReadRaw(u, block * VD_CACHE_SECT * 256u, c.data, VD_CACHE_SECT * 256u)) return false;
  c.unit = d; c.block = block; c.valid = true; c.stamp = ++s_vdc_clock;
  memcpy(buf, c.data + (lsn % VD_CACHE_SECT) * 256u, 256);
  return true;
}

static bool Dw_Write(uint8_t d, uint32_t lsn, const uint8_t *buf)
{
  DwUnit &u = g_dw[d];
  const uint32_t off = lsn * 256u;
  bool ok = false;
  static const uint8_t zero[256] = { 0 };
  SD_LOCK();
#ifdef ESP_PLATFORM
  if (u.rw)
  {
    ok = true;
    if (off > u.size && u.f.seek(u.size))
    {
      uint32_t gap = off - u.size;
      while (gap && ok) { const uint32_t n = gap > 256u ? 256u : gap; ok = (u.f.write(zero, n) == n); gap -= n; }
    }
    ok = ok && u.f.seek(off) && (u.f.write(buf, 256) == 256);
    u.f.flush();
  }
#else
  if (u.fp)
  {
    ok = true;
    if (off > u.size) { fseek(u.fp, u.size, SEEK_SET); uint32_t gap = off - u.size; while (gap) { const uint32_t n = gap > 256u ? 256u : gap; fwrite(zero, 1, n, u.fp); gap -= n; } }
    ok = (fseek(u.fp, off, SEEK_SET) == 0) && (fwrite(buf, 1, 256, u.fp) == 256);
    fflush(u.fp);
  }
#endif
  if (ok && off + 256u > u.size) u.size = off + 256u;
  SD_UNLOCK();
  Vd_LedPulse();
  if (ok)
  {
    const uint32_t block = lsn / VD_CACHE_SECT;
    for (int i = 0; i < VD_CACHE_LINES; i++)
      if (s_vdc[i].valid && s_vdc[i].unit == d && s_vdc[i].block == block)
        memcpy(s_vdc[i].data + (lsn % VD_CACHE_SECT) * 256u, buf, 256);
  }
  return ok;
}

static void Dw_Time(uint8_t t[6])
{
  struct tm lt;
  if (Net_LocalTime(&lt))
  {
    t[0] = (uint8_t)lt.tm_year; t[1] = (uint8_t)(lt.tm_mon + 1); t[2] = (uint8_t)lt.tm_mday;
    t[3] = (uint8_t)lt.tm_hour; t[4] = (uint8_t)lt.tm_min; t[5] = (uint8_t)lt.tm_sec;
    return;
  }
  static const char *mon = "JanFebMarAprMayJunJulAugSepOctNovDec";
  const char *d = __DATE__, *tm = __TIME__;
  int month = 1;
  for (int i = 0; i < 12; i++) if (!strncmp(d, mon + i * 3, 3)) month = i + 1;
  int day = atoi(d + 4), year = atoi(d + 7);
  uint32_t secs = (uint32_t)atoi(tm) * 3600u + (uint32_t)atoi(tm + 3) * 60u + (uint32_t)atoi(tm + 6)
                + (uint32_t)(esp_timer_get_time() / 1000000);
  static const uint8_t mdays[12] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
  while (secs >= 86400u)
  {
    secs -= 86400u;
    int ml = mdays[month - 1] + ((month == 2 && (year % 4) == 0) ? 1 : 0);
    if (++day > ml) { day = 1; if (++month > 12) { month = 1; year++; } }
  }
  t[0] = (uint8_t)(year - 1900); t[1] = (uint8_t)month; t[2] = (uint8_t)day;
  t[3] = (uint8_t)(secs / 3600u); t[4] = (uint8_t)((secs / 60u) % 60u); t[5] = (uint8_t)(secs % 60u);
}

static const dw_backend_t s_dw_backend = { Dw_Present, Dw_Read, Dw_Write, Dw_Time };

static void Dw_UpdatePort(void)
{
  bool any = false;
  for (int i = 0; i < DW_DRIVES; i++) any = any || g_dw[i].mounted;
  dw_set_port_enabled(any);
}

void DW_Unmount(uint8_t d)
{
  if (d >= VD_UNITS) return;
  DwUnit &u = g_dw[d];
  SD_LOCK();
#ifdef ESP_PLATFORM
  if (u.mounted) u.f.close();
  Vd_MapFree(d);
#else
  if (u.fp) { fclose(u.fp); u.fp = nullptr; }
#endif
  u.mounted = false;
  u.size = 0;
  SD_UNLOCK();
  Vd_CacheInvalidate(d);
  g_dw_name[d][0] = 0;
  Dw_UpdatePort();
}

bool DW_Mount(uint8_t d, const char *path)
{
  static bool s_init = false;
  if (!s_init) { dw_init(&s_dw_backend); s_init = true; }
  if (d >= VD_UNITS) return false;
  DW_Unmount(d);
  if (!path || !path[0]) return false;
  DwUnit &u = g_dw[d];
  bool rw = true;
  SD_LOCK();
#ifdef ESP_PLATFORM
  u.f = SD_MMC.open(path, "r+");
  if (!u.f) { u.f = SD_MMC.open(path, FILE_READ); rw = false; }
  if (u.f && u.f.isDirectory()) u.f.close();
  u.mounted = (bool)u.f;
  u.rw = rw;
  u.size = u.mounted ? (uint32_t)u.f.size() : 0;
  if (u.mounted) Vd_MapBuild(d, path, u.size);
#else
  u.fp = fopen(path, "r+b");
  if (!u.fp) { u.fp = fopen(path, "rb"); rw = false; }
  u.mounted = (u.fp != nullptr);
  if (u.mounted) { fseek(u.fp, 0, SEEK_END); u.size = (uint32_t)ftell(u.fp); }
#endif
  SD_UNLOCK();
  if (!u.mounted)
  {
    if (d >= VHD_UNIT0) LogOut.printf("[VHD] disque %u : impossible d'ouvrir %s\n", d - VHD_UNIT0, path);
    else LogOut.printf("[DW] /x%u : impossible d'ouvrir %s\n", d, path);
    return false;
  }
  snprintf(g_dw_name[d], sizeof g_dw_name[d], "%s", path);
  uint8_t l0[256];
  const int8_t keep_last = g_state_last_disk;
  Dw_Read(d, 0, l0);
  g_state_last_disk = keep_last;
  const uint32_t tot = ((uint32_t)l0[0] << 16) | ((uint32_t)l0[1] << 8) | l0[2];
  BOOTLOG("[%s] %s%u <- %s : fichier %u o, volume OS-9 de %u secteurs (%u Ko)%s\n",
                d >= VHD_UNIT0 ? "VHD" : "DW", d >= VHD_UNIT0 ? "disque " : "/x", d >= VHD_UNIT0 ? d - VHD_UNIT0 : d,
                path, (unsigned)u.size, (unsigned)tot, (unsigned)(tot / 4u), rw ? "" : ", lecture seule");
  Dw_UpdatePort();
  return true;
}

// Disque dur virtuel VHD : protocole de VCC / MAME coco_vhd.cpp (BSD-3-Clause).
static uint32_t s_vhd_lsn = 0;
static uint16_t s_vhd_buf = 0;
static uint8_t  s_vhd_status = 0xFF;
static uint8_t  s_vhd_sel = 0;
bool VHD_Enabled(void) { return g_dw[VHD_UNIT0].mounted || g_dw[VHD_UNIT0 + 1].mounted; }
uint8_t VHD_Read(uint16_t a)
{
  return (a == 0xFF83) ? s_vhd_status : 0x00;
}
void VHD_Write(uint16_t a, uint8_t v)
{
  switch (a)
  {
    case 0xFF80: s_vhd_lsn = (s_vhd_lsn & 0x00FFFF) | ((uint32_t)v << 16); break;
    case 0xFF81: s_vhd_lsn = (s_vhd_lsn & 0xFF00FF) | ((uint32_t)v << 8);  break;
    case 0xFF82: s_vhd_lsn = (s_vhd_lsn & 0xFFFF00) | v;                   break;
    case 0xFF84: s_vhd_buf = (uint16_t)((s_vhd_buf & 0x00FF) | (v << 8));  break;
    case 0xFF85: s_vhd_buf = (uint16_t)((s_vhd_buf & 0xFF00) | v);         break;
    case 0xFF86: s_vhd_sel = v;                                            break;
    case 0xFF83:
    {
      const uint8_t unit = VHD_UNIT0 + s_vhd_sel;
      if (s_vhd_sel > 1 || !g_dw[unit].mounted) { s_vhd_status = 0x02; break; }
      uint8_t b[256];
      if (v == 0)
      {
        if (!Dw_Read(unit, s_vhd_lsn, b)) { s_vhd_status = 0x05; break; }
        for (uint16_t i = 0; i < 256; i++) gime_poke((uint16_t)(s_vhd_buf + i), b[i]);
        s_vhd_status = 0x00;
      }
      else if (v == 1)
      {
        for (uint16_t i = 0; i < 256; i++) b[i] = gime_peek((uint16_t)(s_vhd_buf + i));
        s_vhd_status = Dw_Write(unit, s_vhd_lsn, b) ? 0x00 : 0x05;
      }
      else if (v == 2) s_vhd_status = 0x00;
      else             s_vhd_status = 0xFE;
      break;
    }
    default: break;
  }
}

extern cpu_t *cpu;
static void Dw_BootNow(void)
{
  g_dw_boot_request = false;
  if (!Dw_Present(0)) { LogOut.println("[DW] amorcage : aucun disque en /x0"); return; }
  uint8_t sec[256];
  Dw_Read(0, 612, sec);
  if (sec[0] != 'O' || sec[1] != 'S')
  {
    LogOut.println("[DW] amorcage : pas de piste noyau (signature OS absente au LSN 612)");
    return;
  }
  gime_write_register(0xFF90, 0xCC);
  gime_write_register(0xFF91, 0x00);
  for (uint16_t i = 0; i < 8; i++)
  {
    gime_write_register(0xFFA0 + i, 0x38 + i);
    gime_write_register(0xFFA8 + i, 0x38 + i);
  }
  gime_set_ty(true);
  for (uint16_t s = 0; s < 18; s++)
  {
    Dw_Read(0, 612u + s, sec);
    for (uint16_t i = 0; i < 256; i++) gime_poke(0x2600 + s * 256 + i, sec[i]);
  }
  dw_reset();
  cpu->set_cc(cpu->get_cc() | 0x50);
  cpu->set_pc(0x2602);
  LogOut.println("[DW] amorcage NitrOS-9 : piste noyau chargee en $2600, saut en $2602");
}

static bool g_cfg_video_loaded = false;
static bool g_cfg_monitor_rgb  = false;
static bool g_cfg_artefact     = true;
static bool g_cfg_artifact_swap = false;
static uint8_t g_cfg_overclock = OC_OFF;
static uint32_t g_cfg_ram      = 0;
static char g_cfg_dw_name[4][256];
bool g_pc_caps = false;
volatile uint32_t g_caps_save_ms = 0;
bool g_lowercase_t1 = false;
bool g_cpu6309_sel = false;
bool g_cpu6309_run = false;

#define CFG_DIR "/ESP-CONFIG"
static bool s_cfg_legacy_used = false;
static File Cfg_TryOpen(const char *path)
{
  File f = SD_MMC.open(path, FILE_READ);
  if (f && f.size() > 0) return f;
  if (f) f.close();
  return File();
}
static File Cfg_OpenRead(const char *name, const char *legacy)
{
  char p[48];
  snprintf(p, sizeof p, CFG_DIR "/%s", name);
  File f = Cfg_TryOpen(p);
  if (f) return f;
  snprintf(p, sizeof p, CFG_DIR "/%s.tmp", name);
  f = Cfg_TryOpen(p);
  if (f) { LogOut.printf("[CONFIG] %s absent : fichier .tmp utilise\n", name); return f; }
  snprintf(p, sizeof p, CFG_DIR "/%s.bak", name);
  f = Cfg_TryOpen(p);
  if (f) { LogOut.printf("[CONFIG] %s illisible : copie de secours utilisee\n", name); return f; }
  const char *k_fmt[3] = { CFG_DIR "/%s", CFG_DIR "/%s.bak", "/%s" };
  for (int i = 0; i < 3; i++)
  {
    snprintf(p, sizeof p, k_fmt[i], legacy);
    f = Cfg_TryOpen(p);
    if (f)
    {
      LogOut.printf("[CONFIG] ancien fichier %s lu : converti en %s\n", p, name);
      s_cfg_legacy_used = true;
      return f;
    }
  }
  return File();
}
static File Cfg_OpenWrite(const char *name)
{
  char p[48];
  if (!SD_MMC.exists(CFG_DIR)) SD_MMC.mkdir(CFG_DIR);
  snprintf(p, sizeof p, CFG_DIR "/%s", name);
  File f = SD_MMC.open(p, "r+");
  if (f && !f.isDirectory()) { f.seek(0); return f; }
  if (f) f.close();
  return SD_MMC.open(p, FILE_WRITE);
}
static bool Cfg_SafeWrite(const char *name, const uint8_t *buf, size_t len);
static void Cfg_Backup(const char *name)
{
  char p[48], b[48];
  snprintf(p, sizeof p, CFG_DIR "/%s", name);
  snprintf(b, sizeof b, CFG_DIR "/%s.bak", name);
  File src = Cfg_TryOpen(p);
  if (!src) return;
  const size_t n = src.size();
  uint8_t *buf = (n <= 16384) ? (uint8_t *)heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : nullptr;
  const bool ok = buf && src.read(buf, n) == n;
  src.close();
  if (ok)
  {
    char nb[40];
    snprintf(nb, sizeof nb, "%s.bak", name);
    Cfg_SafeWrite(nb, buf, n);
  }
  free(buf);
}

#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef ESP_PLATFORM
static const char *Cfg_VfsRoot(void) { return "/sdcard"; }
#else
static const char *Cfg_VfsRoot(void) { const char *r = getenv("SDROOT"); return r ? r : "/tmp/claude-0/sdroot"; }
#endif
static bool Cfg_ReadBackEq(const char *vpath, const uint8_t *buf, size_t len)
{
  FILE *r = fopen(vpath, "rb");
  if (!r) return false;
  uint8_t tmp[64];
  size_t done = 0; bool same = true;
  while (done < len && same)
  {
    const size_t k = (len - done) < sizeof tmp ? (len - done) : sizeof tmp;
    if (fread(tmp, 1, k, r) != k || memcmp(tmp, buf + done, k) != 0) same = false;
    done += k;
  }
  if (same && fgetc(r) != EOF) same = false;
  fclose(r);
  return same;
}
static bool Cfg_ReadBackPath(const char *name, const uint8_t *buf, size_t len)
{
  char vp[192];
  snprintf(vp, sizeof vp, "%s" CFG_DIR "/%s", Cfg_VfsRoot(), name);
  return Cfg_ReadBackEq(vp, buf, len);
}
static bool Cfg_SafeWrite(const char *name, const uint8_t *buf, size_t len)
{
  char vp[192], vt[192], vd[160];
  snprintf(vd, sizeof vd, "%s" CFG_DIR, Cfg_VfsRoot());
  snprintf(vp, sizeof vp, "%s" CFG_DIR "/%s", Cfg_VfsRoot(), name);
  snprintf(vt, sizeof vt, "%s" CFG_DIR "/%s.tmp", Cfg_VfsRoot(), name);
  struct stat st;
  if (stat(vd, &st) != 0 || !S_ISDIR(st.st_mode))
  {
    errno = 0;
    const int r = mkdir(vd, 0777);
    LogOut.printf("[CONFIG] dossier %s absent : creation %s (errno %d)\n", CFG_DIR, r == 0 ? "OK" : "ECHEC", r == 0 ? 0 : errno);
  }
  bool ok = false;
  for (int attempt = 1; attempt <= 3 && !ok; attempt++)
  {
    int e_open = 0, e_wr = 0, e_fl = 0, e_sy = 0, e_cl = 0, e_rn = 0;
    unlink(vt);
    errno = 0;
    FILE *f = fopen(vt, "wb");
    if (!f) e_open = errno ? errno : -1;
    else
    {
      if (fwrite(buf, 1, len, f) != len) e_wr = errno ? errno : -1;
      if (fflush(f) != 0) e_fl = errno ? errno : -1;
      if (fsync(fileno(f)) != 0) e_sy = errno ? errno : -1;
      if (fclose(f) != 0) e_cl = errno ? errno : -1;
    }
    const bool tmpOk = f && !e_wr && !e_fl && !e_sy && !e_cl && Cfg_ReadBackEq(vt, buf, len);
    if (tmpOk)
    {
      unlink(vp);
      if (rename(vt, vp) != 0) e_rn = errno ? errno : -1;
      ok = !e_rn && Cfg_ReadBackEq(vp, buf, len);
    }
    if (!ok) LogOut.printf("[CONFIG] %s : ecriture sure %s, essai %d (ouverture %d, ecriture %d, vidage %d, fsync %d, fermeture %d, relu .tmp %s, renommage %d)\n",
                  name, ok ? "OK" : "ECHEC", attempt, e_open, e_wr, e_fl, e_sy, e_cl, tmpOk ? "OK" : "NON", e_rn);
    if (!ok) unlink(vt);
    if (e_open) break;
  }
  return ok;
}

struct CfgBuf
{
  uint8_t *buf; size_t len = 0, cap = 4096; bool over = false;
  CfgBuf() { buf = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
  ~CfgBuf() { free(buf); }
  bool ok() const { return buf != nullptr; }
  size_t write(const uint8_t *d, size_t n) { if (!buf || len + n > cap) { over = true; return 0; } memcpy(buf + len, d, n); len += n; return n; }
  size_t write(const char *d, size_t n) { return write((const uint8_t *)d, n); }
  void close() {}
};

bool SaveConfigToSD(void)
{
    const uint32_t t0 = millis();
    CfgBuf f;
    if (!f.ok()) {
        LogOut.println("config.cfg : memoire insuffisante, non sauvegarde");
        return false;
    }

    if (f.write(Disk_Drive.Name_Disk[0], sizeof Disk_Drive.Name_Disk) != sizeof Disk_Drive.Name_Disk)
    {
        LogOut.println("config.cfg : noms des disques non sauvegardes");
        return false;
    }

    uint8_t video[16] = { 'C', 'C', '3', 'V', 2,
                         (uint8_t)(gime_video_monitor_rgb() ? 1 : 0),
                         (uint8_t)(sf.artifacts ? (g_artifact_swap ? 2 : 1) : 0),
                         (uint8_t)(g_oc_mode == OC_MACHINE ? 1 : (g_oc_mode == OC_CPU ? 2 : 0)),
                         (uint8_t)(g_ram_selected / (512u * 1024u)),
                         (uint8_t)(g_lowercase_t1 ? 1 : 0),
                         g_mouse_mode,
                         (uint8_t)(g_mouse_sens | (g_mouse_hires_pref ? 0x10 : 0) | ((g_mouse_hr_range & 3) << 5)),
                         (uint8_t)(0xC0 | (g_kbjoy_port & 3) | ((g_kbjoy_set2 & 3) << 2) | ((g_kbjoy_set & 3) << 4)),
                         (uint8_t)(0x80 | (gime_is_1987() ? 1 : 0)),
                         (uint8_t)(0x80 | (g_pc_caps ? 1 : 0)),
                         (uint8_t)(0x80 | (g_cpu6309_sel ? 1 : 0)) };
    f.write(video, sizeof(video));

    const uint8_t tag[4] = { 'C', 'C', '3', 'W' };
    f.write(tag, sizeof(tag));
    f.write((const uint8_t *)g_dw_name[0], 256);
    f.write((const uint8_t *)g_dw_name[1], 256);
    const uint8_t tagh[4] = { 'C', 'C', '3', 'H' };
    f.write(tagh, sizeof(tagh));
    f.write((const uint8_t *)g_dw_name[VHD_UNIT0], 256);
    f.write((const uint8_t *)g_dw_name[VHD_UNIT0 + 1], 256);
    const uint8_t tags[8] = { 'C', 'C', '3', 'S', g_slotcfg.mode[0], (uint8_t)(g_slotcfg.autostart[0] ? 1 : 0), g_rs_link, g_rs_speed };
    f.write(tags, sizeof(tags));
    f.write((const uint8_t *)g_slotcfg.name[0], 256);
    const uint8_t tagm[12] = { 'C', 'C', '3', 'M', g_slotcfg.mpi, g_slotcfg.sw,
                               g_slotcfg.mode[1], g_slotcfg.mode[2], g_slotcfg.mode[3],
                               g_slotcfg.autostart[1], g_slotcfg.autostart[2], g_slotcfg.autostart[3] };
    f.write(tagm, sizeof(tagm));
    for (int i = 1; i < MPI_SLOTS; i++) f.write((const uint8_t *)g_slotcfg.name[i], 256);
    const uint8_t taga[8] = { 'C', 'C', '3', 'A', (uint8_t)(Audio_GetStereo() ? 1 : 0), (uint8_t)(g_bb_mode + 1), g_bb_speed, (uint8_t)(Es_Present() ? 1 : 0) };
    f.write(taga, sizeof(taga));
    const uint8_t tagk[8] = { 'C', 'C', '3', 'K', (uint8_t)(Cas_GetFast() ? 1 : 0), Cas_GetFormat(), (uint8_t)(Cas_Mode() == CAS_PLAY ? 1 : 0), 0 };
    f.write(tagk, sizeof(tagk));
    { char nm[256]; memset(nm, 0, sizeof nm); if (Cas_Mode() == CAS_PLAY) snprintf(nm, sizeof nm, "%s", Cas_Name()); f.write((const uint8_t *)nm, 256); }
    const uint8_t tage[8] = { 'C', 'C', '3', 'E', Es_GetOutVolume(), 0, 0, 0 };
    f.write(tage, sizeof(tage));

    bool ok = !f.over && Cfg_SafeWrite("config.cfg", f.buf, f.len);
    if (!ok && !f.over)
    {
      File w = Cfg_OpenWrite("config.cfg");
      if (w) { w.write(f.buf, f.len); w.close(); }
      ok = w && Cfg_ReadBackPath("config.cfg", f.buf, f.len);
    }
    if (!ok) LogOut.println("Configuration NOT SAVED : SD write lost (check the card on a PC)");
    return ok;
}

bool LoadConfigFromSD(void)
{
    File f = Cfg_OpenRead("config.cfg", "config.ccc");
    if (!f)
    {
        LogOut.println("No " CFG_DIR "/config.cfg yet, using defaults");
        return false;
    }

    if (f.read(Disk_Drive.Name_Disk[0], sizeof Disk_Drive.Name_Disk) != sizeof Disk_Drive.Name_Disk)
    {
        LogOut.println("config.cfg : fichier trop court, reglages par defaut");
        f.close();
        return false;
    }

    uint8_t video[8];
    if (f.read(video, sizeof(video)) == sizeof(video) &&
        video[0] == 'C' && video[1] == 'C' && video[2] == '3' && video[3] == 'V')
    {
      g_cfg_video_loaded = true;
      g_cfg_monitor_rgb  = video[5] != 0;
      g_cfg_artefact     = video[6] != 0;
      g_cfg_artifact_swap = video[6] == 2;
      g_cfg_overclock    = (video[7] == 1) ? OC_MACHINE : (video[7] == 2 ? OC_CPU : OC_OFF);
      uint8_t v2[8] = { 0 };
      if (video[4] >= 2 && f.read(v2, sizeof(v2)) == sizeof(v2) &&
          (v2[0] == 1 || v2[0] == 4 || v2[0] == 8))
      {
        g_cfg_ram = (uint32_t)v2[0] * 512u * 1024u;
      }
      if (video[4] >= 2) g_lowercase_t1 = (v2[1] == 1);
      if (video[4] >= 2 && v2[2] <= 8) g_mouse_mode = v2[2];
      if (video[4] >= 2 && (v2[3] & 0x0F) >= 1 && (v2[3] & 0x0F) <= 8)
      {
        g_mouse_sens = v2[3] & 0x0F;
        g_mouse_hires_pref = (v2[3] & 0x10) != 0;
        g_mouse_hr_range = (uint8_t)((v2[3] >> 5) & 3);
      }
      if (video[4] >= 2 && (v2[4] & 0xC0) == 0xC0)
      {
        g_kbjoy_port = v2[4] & 3;
        g_kbjoy_set2 = (v2[4] >> 2) & 3; if (g_kbjoy_set2 > 2) g_kbjoy_set2 = 0;
        g_kbjoy_set  = (v2[4] >> 4) & 3; if (g_kbjoy_set > 2) g_kbjoy_set = 0;
      }
      else if (video[4] >= 2 && (v2[4] & 0x80) && (v2[4] & 0x0F) <= 2 && ((v2[4] >> 4) & 0x07) <= 2)
      {
        g_kbjoy_port = v2[4] & 0x0F;
        g_kbjoy_set  = (v2[4] >> 4) & 0x07;
        g_kbjoy_set2 = g_kbjoy_set;
      }
      if (video[4] >= 2 && (v2[5] & 0x80)) gime_set_1987((v2[5] & 1) != 0);
      if (video[4] >= 2 && (v2[6] & 0x80)) g_pc_caps = (v2[6] & 1) != 0;
      if (video[4] >= 2 && (v2[7] & 0x80)) g_cpu6309_sel = (v2[7] & 1) != 0;
      uint8_t tag[4];
      if (video[4] >= 2 && f.read(tag, 4) == 4 && tag[0] == 'C' && tag[1] == 'C' && tag[2] == '3' && tag[3] == 'W')
      {
        f.read((uint8_t *)g_cfg_dw_name[0], 256);
        f.read((uint8_t *)g_cfg_dw_name[1], 256);
        g_cfg_dw_name[0][255] = g_cfg_dw_name[1][255] = 0;
        uint8_t tagh[4];
        if (f.read(tagh, 4) == 4 && tagh[0] == 'C' && tagh[1] == 'C' && tagh[2] == '3' && tagh[3] == 'H')
        {
          f.read((uint8_t *)g_cfg_dw_name[2], 256);
          f.read((uint8_t *)g_cfg_dw_name[3], 256);
          g_cfg_dw_name[2][255] = g_cfg_dw_name[3][255] = 0;
          uint8_t tags[8];
          if (f.read(tags, 8) == 8 && tags[0] == 'C' && tags[1] == 'C' && tags[2] == '3' && tags[3] == 'S' &&
              tags[4] <= SLOT_LAST && f.read((uint8_t *)g_slotcfg.name[0], 256) == 256)
          {
            g_slotcfg.name[0][255] = 0;
            g_slotcfg.mode[0] = tags[4];
            LogOut.printf("[CONFIG] lu : port d'extension %u%s%s\n", tags[4], g_slotcfg.name[0][0] ? ", " : "", g_slotcfg.name[0]);
            g_slotcfg.autostart[0] = (tags[5] & 1);
            g_rs_link  = (tags[6] < RS_LINK_COUNT) ? tags[6] : RS_LINK_UART;
            g_rs_speed = (tags[7] < RS_SPEED_COUNT) ? tags[7] : 0;
            if (tags[6] == 0 && tags[7] == 0) g_rs_link = RS_LINK_UART;
            uint8_t tagm[12];
            if (f.read(tagm, 12) == 12 && tagm[0] == 'C' && tagm[1] == 'C' && tagm[2] == '3' && tagm[3] == 'M')
            {
              g_slotcfg.mpi = tagm[4] & 1;
              g_slotcfg.sw  = tagm[5] & 3;
              for (int i = 1; i < MPI_SLOTS; i++)
              {
                g_slotcfg.mode[i] = (tagm[5 + i] <= SLOT_LAST) ? tagm[5 + i] : SLOT_EMPTY;
                g_slotcfg.autostart[i] = tagm[8 + i] & 1;
                if (f.read((uint8_t *)g_slotcfg.name[i], 256) != 256) g_slotcfg.name[i][0] = 0;
                g_slotcfg.name[i][255] = 0;
              }
              uint8_t taga[8] = { 0 };
              if (f.read(taga, 8) == 8 && taga[0] == 'C' && taga[1] == 'C' && taga[2] == '3' && taga[3] == 'A')
              {
                Audio_SetStereo(taga[4] & 1);
                if (taga[5] >= 1 && taga[5] <= BB_MODE_COUNT) g_bb_mode = (uint8_t)(taga[5] - 1);
                if (taga[6] < BB_SPEED_COUNT) g_bb_speed = taga[6];
                Es_SetPresent(taga[7] & 1);
              }
              uint8_t tagk[8] = { 0 }; char knm[256];
              if (f.read(tagk, 8) == 8 && tagk[0] == 'C' && tagk[1] == 'C' && tagk[2] == '3' && tagk[3] == 'K' && f.read((uint8_t *)knm, 256) == 256)
              {
                knm[255] = 0;
                Cas_SetFast(tagk[4] & 1); Cas_SetFormat(tagk[5]);
                if ((tagk[6] & 1) && knm[0] == '/') { const bool ok = Cas_Insert(knm); BOOTLOG("[CAS] bande %s : %s\n", knm, ok ? "remise en place (au debut)" : "introuvable"); }
                uint8_t tage[8] = { 0 };
                if (f.read(tage, 8) == 8 && tage[0] == 'C' && tage[1] == 'C' && tage[2] == '3' && tage[3] == 'E' && tage[4] <= 100)
                  Es_SetOutVolume(tage[4]);
              }
            }
          }
        }
      }
    }

    f.close();
    BOOTLOG("Configuration loaded from SD (video: %s, overclock: %s)\n",
                  g_cfg_video_loaded ? (g_cfg_monitor_rgb ? "RGB" : "CMP") : "defaut",
                  g_cfg_video_loaded ? (g_cfg_overclock == OC_MACHINE ? "MACHINE" : (g_cfg_overclock == OC_CPU ? "CPU" : "OFF")) : "defaut");
    return true;
}

JoystickDeviceConfig JoystickCfg[2] = {};

struct JoystickBuiltinDefault
{
  uint16_t vid, pid;
  uint8_t xByte, yByte, btnByte, fire1Mask, fire2Mask;
};
static const JoystickBuiltinDefault JoystickBuiltins[] = {
  {0x0810, 0x0001, 3, 4, 5, 0x10, 0x20},
  {0x081f, 0xe401, 0, 1, 5, 0x10, 0x20},
};
#define JOYSTICK_BUILTIN_COUNT (sizeof(JoystickBuiltins)/sizeof(JoystickBuiltins[0]))

static void Joy_LogConfig(const char *what)
{
  for (uint8_t s = 0; s != 2; s++)
  {
    const JoystickDeviceConfig &c = JoystickCfg[s];
    if (!c.configured) { LogOut.printf("[JOY] %s : port %s non regle\n", what, s == JOY_SLOT_RIGHT ? "droit (R)" : "gauche (L)"); continue; }
    const uint8_t n = c.mode >> 4;
    char pad[16];
    if (n) snprintf(pad, sizeof pad, "manette %u", n); else snprintf(pad, sizeof pad, "toute interface");
    LogOut.printf("[JOY] %s : port %s = %04x:%04x %s, %s, X octet %u, Y octet %u, tir 1 octet %u/$%02X, tir 2 octet %u/$%02X\n", what,
                  s == JOY_SLOT_RIGHT ? "droit (R)" : "gauche (L)", c.vid, c.pid, pad, (c.mode & JOY_MODE_HAT) ? "numerique (D-pad hat)" : ((c.mode & 0x0F) ? "analogique" : "numerique"),
                  c.xByte, c.yByte, c.fire1Byte, c.fire1Mask, c.fire2Byte, c.fire2Mask);
  }
}

bool SaveJoystickConfigToSD(void)
{
    Joy_LogConfig("sauvegarde");
    if (Cfg_SafeWrite("joyconfig.cfg", (const uint8_t *)&JoystickCfg[0], sizeof(JoystickCfg)))
    {
        LogOut.println("Joystick configuration saved to SD");
        return true;
    }
    File f = Cfg_OpenWrite("joyconfig.cfg");
    if (!f)
    {
        LogOut.println("Failed to open " CFG_DIR "/joyconfig.cfg for writing");
        return false;
    }
    size_t written = f.write((uint8_t*)&JoystickCfg[0], sizeof(JoystickCfg));
    f.close();
    const bool ok = written == sizeof(JoystickCfg) &&
                    Cfg_ReadBackPath("joyconfig.cfg", (const uint8_t *)&JoystickCfg[0], sizeof(JoystickCfg));
    if (!ok) LogOut.println("Joystick configuration NOT SAVED : SD write lost (check the card on a PC)");
    return ok;
}

bool LoadJoystickConfigFromSD(void)
{
    File f = Cfg_OpenRead("joyconfig.cfg", "joyconfig.ccc");
    if (!f)
    {
        memset(JoystickCfg, 0, sizeof(JoystickCfg));
        LogOut.println("No joyconfig.cfg yet, using builtin joystick defaults");
        return false;
    }
    size_t readBytes = f.read((uint8_t*)&JoystickCfg[0], sizeof(JoystickCfg));
    f.close();
    if (readBytes != sizeof(JoystickCfg))
    {
        LogOut.println("Read failed for joyconfig.cfg, using builtin joystick defaults");
        memset(JoystickCfg, 0, sizeof(JoystickCfg));
        return false;
    }
    BOOTLOGLN("Joystick configuration loaded from SD");
    Joy_LogConfig("lu");
    return true;
}

cpu_t *cpu = nullptr;

void Cpu_Report(void)
{
  if (!cpu) return;
  if (!cpu->is_6309())
  {
    LogOut.printf("[CPU] MC6809%s\n", g_cpu6309_sel ? " (HD6309 choisi : R pour redemarrer)" : "");
    return;
  }
  LogOut.printf("[CPU] HD6309 mode %s, MD=$%02X ; pieges $FFF0 (opcode illegal / division par 0) : %lu, dernier PC empile $%04X%s\n",
                cpu->is_native() ? "NATIF" : "emulation", cpu->get_md(), (unsigned long)cpu->traps63, cpu->trap_pc63,
                g_cpu6309_sel ? "" : " (MC6809 choisi : R pour redemarrer)");
}

static TaskHandle_t s_video_task = nullptr, s_cpu_task = nullptr, s_loop_task = nullptr;
void Stack_Report(void)
{
  TaskHandle_t audio = xTaskGetHandle("Audio");
  LogOut.printf("[PILES] marge minimale (octets) : SystemCore %u / 7168, CPUCore %u / 4096, loopTask %u / 16384, Audio %u / 3072\n",
                s_video_task ? (unsigned)uxTaskGetStackHighWaterMark(s_video_task) : 0u,
                s_cpu_task ? (unsigned)uxTaskGetStackHighWaterMark(s_cpu_task) : 0u,
                s_loop_task ? (unsigned)uxTaskGetStackHighWaterMark(s_loop_task) : 0u,
                audio ? (unsigned)uxTaskGetStackHighWaterMark(audio) : 0u);
}

bool cpu_irq_line  = true;
bool cpu_firq_line = true;

static bool     s_raw_irq = false, s_raw_firq = false;
static uint32_t s_irq_t0 = 0, s_firq_t0 = 0;
#define INT_LAG_CYC 4u
#define INT_TAKE_CYC 2u
static inline uint32_t Int_LagCyc(void) { return cpu->get_waiting() ? INT_LAG_CYC : INT_TAKE_CYC; }
static bool     s_irq_latch = false, s_firq_latch = false;
static inline bool Int_RawIrq(void)  { return !sf.irq_pin  || gime_irq_active(); }
static inline bool Int_RawFirq(void) { return !sf.firq_pin || gime_firq_active(); }
static CC3_HOT void Int_ReadLatch(const mc6809 *c, bool ri0, bool rf0)
{
  if (g_gime_div_q8 != 256) return;
  const bool dri = ri0 && !Int_RawIrq(), drf = rf0 && !Int_RawFirq();
  if (!dri && !drf) return;
  const bool fast = (sf.cpu_fast);
  const uint32_t sh = fast ? 3u : 4u, cyc = 1u << sh;
  const uint32_t tc = gime_abs;
  const uint32_t s0 = tc - (g_io_pre << sh);
  const uint8_t  cc = const_cast<mc6809 *>(c)->get_cc();
  const bool last = (c->io_k == 0);
  const uint32_t tn = gime_int_evt_new ? gime_int_evt : tc;
  auto seen = [&](uint32_t t) -> bool {
    const int32_t a = (int32_t)(tc - t);
    if (a < 0) return false;
    if ((int32_t)(s0 - t) >= (int32_t)(2u * cyc)) return true;
    if (last && a >= (int32_t)cyc) return true;
    return false;
  };
  if (dri && !(cc & 0x10)) { const uint32_t t = s_raw_irq ? s_irq_t0 : tn;
    if (seen(t)) { s_irq_latch = true; s_irq_t0 = t; } }
  if (drf && !(cc & 0x40)) { const uint32_t t = s_raw_firq ? s_firq_t0 : tn;
    if (seen(t)) { s_firq_latch = true; s_firq_t0 = t; } }
}
static CC3_HOT void Cpu_Lines(void)
{
  const bool ri = !sf.irq_pin  || gime_irq_active();
  const bool rf = !sf.firq_pin || gime_firq_active();
  const uint32_t now = gime_abs;
  const uint32_t t0 = gime_int_evt_new ? gime_int_evt : now;
  gime_int_evt_new = false;
  if (ri && !s_raw_irq)  s_irq_t0  = t0;
  if (rf && !s_raw_firq) s_firq_t0 = t0;
  s_raw_irq = ri; s_raw_firq = rf;
  { const uint8_t cc = cpu->get_cc();
    if (cc & 0x10) s_irq_latch = false;
    if (cc & 0x40) s_firq_latch = false; }
  const uint32_t lag = (g_gime_div_q8 == 256) ? (Int_LagCyc() << ((sf.cpu_fast) ? 3 : 4)) : 0u;
  cpu_irq_line  = !((ri || s_irq_latch)  && (uint32_t)(now - s_irq_t0)  >= lag);
  cpu_firq_line = !((rf || s_firq_latch) && (uint32_t)(now - s_firq_t0) >= lag);
}
static inline uint32_t Lag_Left(uint32_t pend, bool fast)
{
  if (g_gime_div_q8 != 256) return 0;
  const uint32_t sh = fast ? 3u : 4u, lag = Int_LagCyc() << sh, now = gime_abs + pend;
  uint32_t best = 0;
  if ((s_raw_irq || s_irq_latch) && cpu_irq_line)
  {
    const int32_t d = (int32_t)(s_irq_t0 + lag - now);
    best = d > 0 ? ((uint32_t)d + (1u << sh) - 1u) >> sh : 1u;
  }
  if ((s_raw_firq || s_firq_latch) && cpu_firq_line)
  {
    const int32_t d = (int32_t)(s_firq_t0 + lag - now);
    const uint32_t c = d > 0 ? ((uint32_t)d + (1u << sh) - 1u) >> sh : 1u;
    if (!best || c < best) best = c;
  }
  return best;
}

uint8_t  g_oc_mode = OC_OFF;
static uint16_t g_last_gime_cycles = 0;
#define OC_CPU_DIV_SLOW_Q8  1430
#define OC_CPU_DIV_FAST_Q8  715
static void Oc_UpdateDivider(void)
{
  if (g_oc_mode == OC_CPU)
    g_gime_div_max = (sf.cpu_fast) ? OC_CPU_DIV_FAST_Q8 : OC_CPU_DIV_SLOW_Q8;
  else
    g_gime_div_max = 256;
  g_gime_div_q8 = g_gime_div_max;
}
static volatile uint32_t g_oc_busy_cc = 0;
static void Oc_Adapt(int32_t carry)
{
  static uint32_t s_b0 = 0, s_t0 = 0;
  const uint32_t b = g_oc_busy_cc, t = Perf_CCount();
  const uint32_t db = b - s_b0, dt = t - s_t0;
  s_b0 = b; s_t0 = t;
  if (g_oc_mode != OC_CPU || dt < 1000000u || dt > 40000000u) return;
  const uint32_t load_q8 = (uint32_t)(((uint64_t)db << 8) / dt);
  uint32_t d = g_gime_div_q8;
  if (carry > 2000)        d -= d / 8;
  else if (load_q8 > 235)  d -= d / 32;
  else if (load_q8 < 210)  d += d / 64 + 1;
  if (d < 256) d = 256;
  if (d > g_gime_div_max) d = g_gime_div_max;
  g_gime_div_q8 = (uint16_t)d;
}
void SetOverclockMode(uint8_t mode)
{
  g_oc_mode = (mode > OC_MACHINE) ? OC_OFF : mode;
  sf.cycle_exact = (g_oc_mode != OC_MACHINE);
  { const bool rt = (g_oc_mode == OC_MACHINE);
    if (rt != g_audio_realtime) Audio_Flush();
    g_audio_realtime = rt; }
  Oc_UpdateDivider();
  g_resync_cpu_clock = true;
}
static inline void Fdc_Tick(uint16_t c);
static void Fdc_Reset(void);
static inline bool Fdc_HaltLine(void);
volatile uint32_t g_cpu_wait_cycles = 0;
struct TrcE { uint32_t t; uint16_t pc, pc2, x, y, u, s, line, tick, c; uint8_t a, b, dp, cc, op[4], fl; };
volatile uint8_t g_trc_state = 0;
static TrcE *s_trc = nullptr;
static uint32_t s_trc_n = 0, s_trc_cap = 0, s_trc_f0 = 0;
static uint64_t s_trc_t0 = 0;
static TrcE *Trace_Hook(void)
{
  if (g_trc_state == 1)
  {
    if (gime_raster.frame == s_trc_f0) return nullptr;
    s_trc_f0 = gime_raster.frame;
    s_trc_t0 = g_emu_ticks;
    g_trc_state = 2;
  }
  if (g_trc_state != 2) return nullptr;
  if (gime_raster.frame - s_trc_f0 >= 2u || s_trc_n >= s_trc_cap) { g_trc_state = 3; return nullptr; }
  TrcE &e = s_trc[s_trc_n++];
  e.t = (uint32_t)(g_emu_ticks - s_trc_t0);
  e.pc = cpu->get_pc(); e.x = cpu->get_xr(); e.y = cpu->get_yr(); e.u = cpu->get_us(); e.s = cpu->get_sp();
  e.a = cpu->get_ac(); e.b = cpu->get_br(); e.dp = cpu->get_dp(); e.cc = cpu->get_cc();
  e.line = gime_raster.line; e.tick = (uint16_t)gime_raster.line_ticks;
  for (int k = 0; k < 4; k++) e.op[k] = gime_peek((uint16_t)(e.pc + k));
  e.fl = (uint8_t)((gime_raster.frame - s_trc_f0) | (sf.cpu_fast ? 0x80 : 0));
  return &e;
}
static void Trace_Post(TrcE *e, uint16_t ce, uint16_t c)
{
  e->pc2 = cpu->get_pc();
  if (ce == 0)
  {
    e->fl |= 0x40;
    if (s_trc_n >= 2)
    {
      TrcE &p = s_trc[s_trc_n - 2];
      if ((p.fl & 0x40) && p.pc == e->pc && p.pc2 == e->pc2)
      {
        const uint32_t w = (uint32_t)p.c + c;
        p.c = (uint16_t)(w > 0xFFFF ? 0xFFFF : w);
        s_trc_n--;
        return;
      }
    }
  }
  e->c = c;
}
static inline __attribute__((always_inline)) uint16_t StepCPU(void)
{
  static bool s_halt_prev = false;
  if (g_dw_boot_request) Dw_BootNow();
  const bool halt_now = Fdc_HaltLine();
  uint16_t c;
  if (halt_now && s_halt_prev)
  {
    c = 4;
  }
  else
  {
    TrcE *te = g_trc_state ? Trace_Hook() : nullptr;
    c = cpu->execute();
    const uint16_t ce = c;
    if (c == 0)
    {
      c = (uint16_t)gime_wait_step(sf.cpu_fast);
      { const uint32_t ll = Lag_Left(0, sf.cpu_fast); if (ll && ll < c) c = (uint16_t)ll; }
      g_cpu_wait_cycles += c;
    }
    if (te) Trace_Post(te, ce, c);
  }
  s_halt_prev = halt_now;
  const uint16_t pre = (uint16_t)(g_io_pre < c ? g_io_pre : c);
  g_io_pre = 0;
  Fdc_Tick(c - pre);
  if (g_gime_div_q8 == 256)
  {
    const bool fast = (sf.cpu_fast);
    gime_tick_inline(c - pre, fast);
    g_last_gime_cycles = c;
    g_emu_ticks += (uint64_t)(c - pre) << (fast ? 3 : 4);
    g_bb_ticks  += (uint64_t)(c - pre) << (fast ? 3 : 4);
  }
  else
  {
    static uint32_t s_acc = 0;
    s_acc += (uint32_t)c << 8;
    const uint32_t gc = s_acc / g_gime_div_q8;
    s_acc -= gc * g_gime_div_q8;
    if (gc) gime_tick(gc, sf.cpu_fast);
    g_last_gime_cycles = (uint16_t)gc;
    g_emu_ticks += (uint64_t)gc << ((sf.cpu_fast) ? 3 : 4);
    g_bb_ticks  += (uint64_t)c << ((sf.cpu_fast) ? 3 : 4);
  }
  Cpu_Lines();
  return c;
}

static inline void Fdc_AddIndex(uint32_t c);
static inline bool Fdc_IsBusy(void);
static CC3_HOT void Batch_Sync(void)
{
  const uint32_t a = g_batch_acc;
  g_batch_acc = 0;
  const bool fast = (sf.cpu_fast);
  if (Fdc_IsBusy()) Fdc_Tick((uint16_t)a); else Fdc_AddIndex(a);
  gime_tick(a, fast);
  g_emu_ticks += (uint64_t)a << (fast ? 3 : 4);
  g_bb_ticks  += (uint64_t)a << (fast ? 3 : 4);
}

static inline __attribute__((always_inline)) uint32_t Cpu_Batch(uint32_t limit, uint32_t *n)
{
  if (!g_batch_enabled || g_gime_div_q8 != 256 || Fdc_IsBusy() || g_dw_boot_request || g_trc_state)
  {
    *n = 1;
    return StepCPU();
  }
  const bool fast = (sf.cpu_fast);
  const uint32_t sh = fast ? 3u : 4u, rnd = (1u << sh) - 1u;
  uint32_t budget = (GIME_TICKS_PER_LINE - gime_raster.line_ticks + rnd) >> sh;
  if ((gime.reg[GIME_INIT1] & 0x20) && gime_raster.timer_count)
  {
    const uint32_t need = (gime_raster.timer_count << 2) - gime_raster.timer_ticks;
    const uint32_t b2 = (need + rnd) >> sh;
    if (b2 < budget) budget = b2;
  }
  if ((rom[ROM_FF01] & 0x01 || (!(gime.reg[GIME_INIT1] & 0x20) && gime_raster.timer_count == 1u)) &&
      !gime_hs_done && gime_raster.line_ticks < gime_hs_tick())
  {
    const uint32_t b3 = (gime_hs_tick() - gime_raster.line_ticks + rnd) >> sh;
    if (b3 < budget) budget = b3;
  }
  if ((rom[ROM_FF01] & 0x03) == 0x03 && !gime_hr_done && gime_raster.line_ticks < gime_hs_tick() + GIME_HS_RISE_TICKS)
  {
    const uint32_t b5 = (gime_hs_tick() + GIME_HS_RISE_TICKS - gime_raster.line_ticks + rnd) >> sh;
    if (b5 < budget) budget = b5;
  }
  if (!gime_ph_done && gime_raster.line_ticks < gime_ph_tick())
  {
    const uint32_t b4 = (gime_ph_tick() - gime_raster.line_ticks + rnd) >> sh;
    if (b4 < budget) budget = b4;
  }
  { const uint32_t ll = Lag_Left(0, fast); if (ll && ll < budget) budget = ll; }
  if (budget > limit) budget = limit;
  if (budget == 0) budget = 1;
  g_batch_io = false;
  uint32_t total = 0, k = 0;
  do
  {
    uint32_t c = cpu->execute();
    k++;
    if (c == 0)
    {
      g_io_pre = 0;
      c = gime_wait_step(fast);
      { const uint32_t ll = Lag_Left(g_batch_acc << sh, fast); if (ll && ll < c) c = ll; }
      g_cpu_wait_cycles += c;
      g_batch_acc += c; total += c;
      break;
    }
    g_batch_acc += c - (g_io_pre < c ? g_io_pre : c); g_io_pre = 0;
    total += c;
  } while (total < budget && !g_batch_io);
  Batch_Sync();
  g_last_gime_cycles = (uint16_t)total;
  Cpu_Lines();
  *n = k;
  return total;
}

static inline bool WaitStateIdleTick(void)
{
  {
    const bool fast = (sf.cpu_fast);
    uint32_t c = gime_wait_step(fast);
    const uint32_t ll = Lag_Left(0, fast); if (ll && ll < c) c = ll;
    gime_tick(c, fast);
  }
  Cpu_Lines();
  return (!cpu_irq_line || !cpu_firq_line || !sf.nmi_pin ||
          gpio_get_level(VSYNC_PORT) == 0);
}

// Remonte les disquettes, les disques DriveWire et les disques VHD de la dernière session.
static void Disks_Load(void)
{
  for (uint8_t d = 0; d < 4; d++) ReadCoCoFile((const char *)Disk_Drive.Name_Disk[d], d);
  for (uint8_t i = 0; i < 2; i++) if (g_cfg_dw_name[i][0]) DW_Mount(i, g_cfg_dw_name[i]);
  for (uint8_t i = 0; i < 2; i++) if (g_cfg_dw_name[2 + i][0]) DW_Mount(VHD_UNIT0 + i, g_cfg_dw_name[2 + i]);
}

// VGA : rouge 8 et 9, vert 6 et 7, bleu 4 et 5, synchro horizontale 2, synchro verticale 1 (-1 = bit non câblé).
const PinConfig pins(-1, -1, 8, 9, -1,   -1, -1, -1, 6, 7, -1,   -1, -1, -1, 4, 5,   2, 1);

VGA *vga;
Mode mode1;

// Touches tenues, une colonne du clavier du CoCo par octet, un bit par ligne ; copiées une fois par image.
static uint8_t s_kbd_col[8];

// Boutons 1 des manettes droite (bit 0) et gauche (bit 1) : 1 = relâché.
static inline uint8_t Joy_Buttons(void)
{
  return (uint8_t)(USB_DEV_CONTROL.JOY1_BUTT1 | (USB_DEV_CONTROL.JOY2_BUTT1 << 1));
}

extern bool SD_MMC_MountOK;

extern void flashFromSD(const char *path);
static void FlashNow_Check(void);
// Le menu copie le nouveau firmware dans /qprcx.rty puis redémarre : il est installé ici.
static void Fw_InstallPending(void)
{
  if (SD_MMC_MountOK) flashFromSD("/qprcx.rty");
}

static void Overlay_Request(const char *l1, const char *l2, uint32_t ms, const char *l3, const char *l4);
#ifdef ESP_PLATFORM
#include <Update.h>
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_flash.h"
#include <Preferences.h>
extern "C" bool verifyRollbackLater() { return true; }

static void FlashNow_Rename(const char *src, const char *suffix)
{
  char dst[160];
  snprintf(dst, sizeof dst, "%s%s", src, suffix);
  if (SD_MMC.exists(dst)) SD_MMC.remove(dst);
  SD_MMC.rename(src, dst);
}

extern void DrawText(const char *text, uint8_t Xpos, uint8_t Ypos, uint8_t XpixOffset, uint8_t YpixOffset, uint8_t ForeColor, uint8_t BackColor);
static bool s_fn_internal = false;
static void FlashNow_VideoInternal(bool on)
{
  if (!vga || on == s_fn_internal) return;
  vga->stop();
  vga->usePsram = !on;
  vga->bufferCount = on ? 1 : 2;
  bool ok = vga->Reinit(pins, mode1, 8);
  if (!ok && on)
  {
    vga->usePsram = true; vga->bufferCount = 2;
    ok = vga->Reinit(pins, mode1, 8);
    on = false;
  }
  vga->start();
  s_fn_internal = on;
  LogOut.printf("[FLASHNOW] ecran en %s\n", on ? "RAM interne (stable pendant l'ecriture)" : "PSRAM");
  if (!on) SetVideoMode(VIDEO_320);
}

static void FlashNow_Screen(const char *name, const char *status, uint8_t status_color)
{
  if (!vga) return;
  for (int pass = 0; pass < 2; pass++)
  {
    vga->clear(0);
    DrawText("FIRMWARE UPDATE (FLASHNOW FOLDER)", 0, 2, 0, 0, 255, 0);
    char nb[54]; snprintf(nb, sizeof nb, "%s", name);
    DrawText(nb, 0, 4, 0, 0, 28, 0);
    DrawText("DO NOT POWER OFF!", 0, 7, 0, 0, 224, 0);
    DrawText("This takes about 30 seconds. The LED blinks", 0, 9, 0, 0, 255, 0);
    DrawText("while writing; the screen may flicker or go", 0, 10, 0, 0, 255, 0);
    DrawText("dark. The ESP32 restarts by itself when done.", 0, 11, 0, 0, 255, 0);
    if (status) DrawText(status, 0, 14, 0, 0, status_color, 0);
    vga->show();
  }
}

static void FlashNow_Check(void)
{
  if (!SD_MMC.exists("/FLASHNOW")) { SD_MMC.mkdir("/FLASHNOW"); return; }
  File dir = SD_MMC.open("/FLASHNOW");
  if (!dir || !dir.isDirectory()) return;
  char name[112] = "";
  for (File f = dir.openNextFile(); f; f = dir.openNextFile())
  {
    if (f.isDirectory()) continue;
    const char *n = f.name();
    const char *b = strrchr(n, '/'); b = b ? b + 1 : n;
    const size_t l = strlen(b);
    if (l < 5 || b[0] == '.') continue;
    if (strcasecmp(b + l - 4, ".FLH") != 0 && strcasecmp(b + l - 4, ".BIN") != 0) continue;
    snprintf(name, sizeof name, "%s", b);
    break;
  }
  dir.close();
  if (!name[0]) return;
  char src[128];
  snprintf(src, sizeof src, "/FLASHNOW/%s", name);
  LogOut.printf("[FLASHNOW] firmware trouve : %s\n", src);
  File f = SD_MMC.open(src, FILE_READ);
  const size_t fsize = f ? f.size() : 0;
  uint8_t *buf = (uint8_t *)malloc(4096);
  bool ok = f && buf && fsize > 1024;
  uint32_t want = 0, sum = 0;
  size_t hdr = 0;
  int n = ok ? f.read(buf, 4096) : 0;
  const bool is_bin = strcasecmp(name + strlen(name) - 4, ".BIN") == 0;
  if (ok && is_bin)
    ok = fsize > 65536 && n > 0 && buf[0] == 0xE9;
  else if (ok)
  {
    size_t i = 0;
    while (i < (size_t)n && buf[i] >= '0' && buf[i] <= '9' && i < 14) want = want * 10u + (uint32_t)(buf[i++] - '0');
    ok = i > 0 && i < (size_t)n && buf[i] == '-';
    size_t j = i + 1;
    while (ok && j < (size_t)n && buf[j] != '~') j++;
    ok = ok && j < (size_t)n;
    hdr = j + 1;
    for (size_t k = i; ok && k < (size_t)n; k++) sum += buf[k];
    ok = ok && hdr < (size_t)n && buf[hdr] == 0xE9;
  }
  if (!ok)
  {
    if (f) f.close();
    free(buf);
    FlashNow_Rename(src, ".bad");
    FlashNow_Screen(name, is_bin ? "NOT A VALID .BIN FILE: ignored." : "NOT A VALID .FLH FILE: ignored.", 224); delay(4000);
    LogOut.printf("[FLASHNOW] fichier invalide : renomme %s.bad (demarrage normal)\n", src);
    return;
  }
  const size_t img = fsize - hdr;
  FlashNow_VideoInternal(true);
  FlashNow_Screen(name, "Checking and writing...", 252);
  delay(1500);
  pinMode(LED_PIN_A, OUTPUT); pinMode(LED_PIN_K, OUTPUT);
  digitalWrite(LED_PIN_K, LOW); digitalWrite(LED_PIN_A, HIGH);
  if (!Update.begin(img))
  {
    f.close(); free(buf);
    digitalWrite(LED_PIN_A, LOW);
    FlashNow_Rename(src, ".failed");
    FlashNow_Screen(name, "FIRMWARE TOO BIG for this board (USB needed).", 224); delay(4000);
    FlashNow_VideoInternal(false);
    LogOut.printf("[FLASHNOW] firmware de %u octets trop gros pour la partition : renomme %s.failed\n", (unsigned)img, src);
    return;
  }
  LogOut.printf("[FLASHNOW] ecriture de %u octets en flash (ecran noir ~20 s, DEL clignotante : NE PAS COUPER LE COURANT)\n", (unsigned)img);
  ok = Update.write(buf + hdr, (size_t)n - hdr) == (size_t)n - hdr;
  size_t done = (size_t)n;
  uint32_t blink = 0;
  int pct_shown = 0;
  while (ok && done < fsize)
  {
    n = f.read(buf, 4096);
    if (n <= 0) { ok = false; break; }
    for (int k = 0; k < n; k++) sum += buf[k];
    ok = Update.write(buf, (size_t)n) == (size_t)n;
    done += (size_t)n;
    if (++blink % 8 == 0) digitalWrite(LED_PIN_A, (blink / 8) & 1 ? LOW : HIGH);
    const int pct = (int)((uint64_t)done * 100u / fsize);
    if (pct >= pct_shown + 10)
    {
      pct_shown = pct - pct % 10;
      LogOut.printf("[FLASHNOW] %d %%\n", pct_shown);
      char st[40]; snprintf(st, sizeof st, "Writing... %d %%   ", pct_shown);
      FlashNow_Screen(name, st, 252);
    }
  }
  f.close();
  free(buf);
  if (ok && !is_bin && sum != want)
  {
    Update.abort();
    digitalWrite(LED_PIN_A, LOW);
    FlashNow_Rename(src, ".bad");
    FlashNow_Screen(name, "BAD FILE (checksum): not installed. Starting.", 224); delay(4000);
    FlashNow_VideoInternal(false);
    LogOut.printf("[FLASHNOW] somme de controle fausse (%lu / %lu) : renomme %s.bad, version actuelle conservee\n", (unsigned long)sum, (unsigned long)want, src);
    return;
  }
  if (!ok || !Update.end(true))
  {
    Update.abort();
    digitalWrite(LED_PIN_A, LOW);
    FlashNow_Rename(src, ".failed");
    FlashNow_Screen(name, "WRITE FAILED: not installed. Starting.", 224); delay(4000);
    FlashNow_VideoInternal(false);
    LogOut.printf("[FLASHNOW] ECHEC de l'ecriture en flash : renomme %s.failed, version actuelle conservee\n", src);
    return;
  }
  FlashNow_Rename(src, ".done");
  LogOut.printf("[FLASHNOW] termine : %s.done ; redemarrage sur la nouvelle version\n", src);
  FlashNow_Screen(name, "DONE! Restarting with the new firmware...", 28);
  delay(1500);
  digitalWrite(LED_PIN_A, LOW);
  delay(100);
  esp_restart();
}

void Fw_BootReport(void)
{
  const esp_partition_t *run = esp_ota_get_running_partition();
  esp_ota_img_states_t st;
  const bool pending = run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
  const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
  LogOut.printf("[FIRMWARE] partition %s%s\n", run ? run->label : "?", pending ? " (nouvelle version, validee apres 15 s de marche)" : "");
  {
    uint32_t fsz = 0; esp_flash_get_size(NULL, &fsz);
    char t[200]; size_t k = (size_t)snprintf(t, sizeof t, "[FIRMWARE] flash %lu Ko ;", (unsigned long)(fsz / 1024));
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it && k < sizeof t - 32; it = esp_partition_next(it))
    {
      const esp_partition_t *p = esp_partition_get(it);
      k += (size_t)snprintf(t + k, sizeof t - k, " %s %lu Ko", p->label, (unsigned long)(p->size / 1024));
    }
    if (it) esp_partition_iterator_release(it);
    LogOut.println(t);
  }
  if (bad)
  {
    uint8_t sha[32] = { 0 };
    esp_partition_get_sha256(bad, sha);
    uint32_t id; memcpy(&id, sha, 4);
    Preferences p;
    const bool open = p.begin("cc3f", false);
    const bool seen = open && p.getUInt("badfw", 0) == id;
    if (open && !seen) p.putUInt("badfw", id);
    if (open) p.end();
    LogOut.printf("[FIRMWARE] la version de la partition %s n'a pas demarre correctement : retour a la version precedente%s\n", bad->label, seen ? " (deja signale)" : "");
    if (!seen) Overlay_Request("NEW FIRMWARE FAILED", "Back to the previous version", 6000, nullptr, nullptr);
  }
  if (run)
  {
    Preferences p;
    if (p.begin("cc3f", false))
    {
      if (p.getString(run->label, "") != FW_VERSION_SHORT) p.putString(run->label, FW_VERSION_SHORT);
      p.end();
    }
  }
}

void Fw_ValidateIfDue(bool now)
{
  static bool done = false;
  if (done || (!now && millis() < 15000)) return;
  done = true;
  const esp_partition_t *run = esp_ota_get_running_partition();
  esp_ota_img_states_t st;
  if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY)
  {
    esp_ota_mark_app_valid_cancel_rollback();
    LogOut.println("[FIRMWARE] nouvelle version validee (plus de retour automatique)");
  }
}

bool Fw_OtherVersion(char *out, size_t n)
{
  out[0] = 0;
  const esp_partition_t *other = esp_ota_get_next_update_partition(nullptr);
  if (!other) return false;
  esp_app_desc_t d;
  if (esp_ota_get_partition_description(other, &d) != ESP_OK) return false;
  esp_ota_img_states_t st;
  if (esp_ota_get_state_partition(other, &st) == ESP_OK && (st == ESP_OTA_IMG_INVALID || st == ESP_OTA_IMG_ABORTED)) return false;
  Preferences p;
  String v;
  if (p.begin("cc3f", true)) { v = p.getString(other->label, ""); p.end(); }
  snprintf(out, n, "%s", v.length() ? (String(strchr(v.c_str(), '.') ? "v" : "v0.") + v).c_str() : "(unknown version)");
  return true;
}
bool Fw_BootOther(void)
{
  const esp_partition_t *other = esp_ota_get_next_update_partition(nullptr);
  if (!other || esp_ota_set_boot_partition(other) != ESP_OK) return false;
  LogOut.printf("[FIRMWARE] redemarrage sur la partition %s (version precedente)\n", other->label);
  extern void Sys_Restart(void);
  Sys_Restart();
  return true;
}
#else
static void FlashNow_Check(void) {}
void Fw_BootReport(void) {}
void Fw_ValidateIfDue(bool) {}
bool Fw_OtherVersion(char *out, size_t n) { if (n) out[0] = 0; return false; }
bool Fw_BootOther(void) { return false; }
#endif

bool SD_MMC_MountOK = false;

static void Sd_Mount(void)
{
  SD_MMC.setPins(SD_PIN_CLK, SD_PIN_CMD, SD_PIN_DATA);
  SD_MMC_MountOK = SD_MMC.begin("/sdcard", true, false, SDMMC_FREQ_DEFAULT, 12) && SD_MMC.cardType() != CARD_NONE;
  if (SD_MMC_MountOK) BOOTLOG("[SD] carte de type %u\n", (unsigned)SD_MMC.cardType());
  else LogOut.println("[SD] pas de carte, ou carte illisible");
}

static bool s_rom_ok = false;    // ROM du CoCo 3 lue sur la carte SD
void Fw_ValidateIfDue(bool now);

// Sans la ROM du CoCo 3, rien a emuler : message permanent. FLASHNOW est deja passe, et la nouvelle version
// est validee apres 15 s pour que le redemarrage ne ramene pas l'ancienne.
static void Rom_Missing(void)
{
  LogOut.println("[ROM] pas de ROM du CoCo 3 : demarrage arrete");
  for (int pass = 0; pass < 2; pass++)
  {
    vga->clear(0);
    DrawText("COCO 3 ROM NOT FOUND", 0, 2, 0, 0, 224, 0);
    if (!SD_MMC_MountOK) DrawText("No SD card, or the card cannot be read.", 0, 4, 0, 0, 252, 0);
    DrawText("Copy your own ROM files to the SD card:", 0, 6, 0, 0, 255, 0);
    DrawText("/ROMS/coco3.rom    32768 bytes, required", 0, 8, 0, 0, 28, 0);
    DrawText("/ROMS/disk11.rom    8192 bytes, Disk BASIC", 0, 9, 0, 0, 28, 0);
    DrawText("Then restart the ESP32.", 0, 11, 0, 0, 255, 0);
    DrawText("ESP32-CoCo3-Pro v" FW_VERSION_SHORT, 0, 27, 0, 0, 28, 0);
    vga->show();
  }
  for (;;)
  {
#ifdef ESP_PLATFORM
    Fw_ValidateIfDue(false);
#endif
    delay(100);
  }
}

static void Machine_Init(void)
{
  memset(memory, 0xFF, GIME_RAM_ALLOC_FOR(g_ram_capacity));
  gime_reset();

  Serial.begin(921600);
  delay(10);

  Sd_Mount();
  Fw_InstallPending();
  Config_Load();

  cpu->assign_nmi_line(&sf.nmi_pin);
  cpu->assign_firq_line(&cpu_firq_line);
  cpu->assign_irq_line(&cpu_irq_line);

  sf = MachineState();
  sf.nmi_pin = sf.firq_pin = sf.irq_pin = true;
  sf.vdg_page = 0x02;
  sf.screen_w = 320;
  sf.artifacts = true;
  sf.cycle_exact = true;
  if (g_cfg_video_loaded)
  {
    sf.artifacts = g_cfg_artefact;
    g_artifact_swap = g_cfg_artifact_swap ? 1 : 0;
    gime_video_set_monitor_rgb(g_cfg_monitor_rgb);
    SetOverclockMode(g_cfg_overclock);
  }
  g_ram_selected = g_cfg_ram ? g_cfg_ram : GIME_RAM_SIZE;
  if (g_ram_selected > g_ram_capacity) g_ram_selected = g_ram_capacity;
  if (g_ram_selected < g_ram_capacity)
  {
    uint8_t *m = (uint8_t *)heap_caps_realloc(memory, GIME_RAM_ALLOC_FOR(g_ram_selected), MALLOC_CAP_SPIRAM);
    if (m)
    {
      if (m != memory) { memory = m; gime_init(memory, rom, cart_rom); }
      g_ram_capacity = g_ram_selected;
    }
  }
  gime_set_ram_size(g_ram_selected);
  BOOTLOG("[RAM] %u Ko utilises (capacite allouee %u Ko)\n",
                (unsigned)(g_ram_selected / 1024), (unsigned)(g_ram_capacity / 1024));
  Fdc_Reset();

  if (Audio_Init(47)) BOOTLOGLN("[AUDIO] sortie I2S PDM 48 kHz, horodatee (retard 20 ms)");
  else LogOut.println("[AUDIO] I2S indisponible : PWM LEDC direct");
  Roms_Load();
  gime_video_init(font_gimeChip);
  gime_video_set_vdg_font(font_gimeChip);
  gime_vdg_source(&sf.vdg_mode, &sf.vdg_page);
  gime_field_sync_cb = PIA0_FieldSync;
  gime_field_sync_rise_cb = PIA0_FieldSyncRise;
  gime_hsync_cb      = PIA0_HSync;
  gime_hs_edge_cb    = PIA0_HSEdge;
  gime_open_bus_cb   = Open_Bus;
  gime_reset();
  gime_set_cart_clock(g_cart_clock);
  Disks_Load();

  vga = new VGA();
  vga->bufferCount = 2;
  if (!vga->init(pins, mode1, 8))
    for (;;) delay(1);

  SetVideoMode(VIDEO_320);

  if (SD_MMC_MountOK) FlashNow_Check();
  if (!s_rom_ok) Rom_Missing();
}

static const Mode MODE_GIME_640x240
(
    17,
    80,
    48,
    652,
    16,
    2,
    29,
    240,
    25263158,
    0, 0, 2
);

static const Mode MODE_COCO_320x240
(
    8, 40, 24, 320 + 6,
    16, 2, 29, 240,
    12587500, 0, 0, 2
);

static void ClearVGABuffers(void)
{
  for (int b = 0; b < vga->bufferCount; b++)
  {
    for (int y = 0; y < vga->mode.vRes; y++)
    {
      memset(vga->dmaBuffer->getLineAddr8(y, b), 0, vga->mode.hRes);
    }
    vga->dmaBuffer->flush(b);
  }
}

static uint8_t s_currentVideoMode = 0xFF;

static void WaitVSyncFallingEdge(void)
{
  while (gpio_get_level(VSYNC_PORT) == 0) { }
  while (gpio_get_level(VSYNC_PORT) != 0) { }
}

void SetVideoMode(uint8_t VideoMode)
{
  const bool pair_now    = (s_currentVideoMode == VIDEO_320 || s_currentVideoMode == VIDEO_640);
  const bool pair_target = (VideoMode == VIDEO_320 || VideoMode == VIDEO_640);
  if (pair_now && pair_target)
  {
    if (VideoMode == s_currentVideoMode)
    {
      return;
    }
    const Mode &target = (VideoMode == VIDEO_640) ? MODE_GIME_640x240 : mode1;
    const uint64_t t0 = esp_timer_get_time();
    if (vga->hasAlternate(target) && vga->switchToAlternate(WaitVSyncFallingEdge))
    {
      sf.screen_w = (VideoMode == VIDEO_640) ? 652 : 380;
      s_currentVideoMode = VideoMode;
      BOOTLOG("[VGA] bascule rapide -> %s en %u us\n",
                    (VideoMode == VIDEO_640) ? "640" : "320",
                    (unsigned)(esp_timer_get_time() - t0));
      return;
    }
    BOOTLOG("[VGA] bascule rapide impossible (jumeau pret=%d) : Reinit complet\n",
                  vga->hasAlternate(target));
  }
  const uint64_t t_full = esp_timer_get_time();

  vga->stop();
  const bool wide = VideoMode == VIDEO_640;
  if (!vga->Reinit(pins, wide ? MODE_GIME_640x240 : mode1, 8))
    for (;;) delay(1);
  sf.screen_w = wide ? 652 : 380;
  ClearVGABuffers();
  vga->start();
  s_currentVideoMode = VideoMode;
  bool altOk = false;
  if (VideoMode == VIDEO_320)
  {
    altOk = vga->prepareAlternate(MODE_GIME_640x240);
  }
  else if (VideoMode == VIDEO_640)
  {
    altOk = vga->prepareAlternate(mode1);
  }
  BOOTLOG("[VGA] Reinit complet mode %u en %u us, jumeau prepare=%d\n",
                VideoMode, (unsigned)(esp_timer_get_time() - t_full), altOk);

}

const int Field_Synch_Interrupt_PIN = VSYNC_PORT;

static inline void PIA0_UpdateIRQ(void)
{
  const bool fs = (rom[ROM_FF03] & 0x81) == 0x81;
  const bool hs = (rom[ROM_FF01] & 0x81) == 0x81;
  sf.irq_pin = !(fs || hs);
}

static void GIME_PollKeyboardLine(void)
{
  const uint8_t cols = (uint8_t)~rom[ROM_FF02];
  bool any = (Joy_Buttons() != 3);
  for (uint8_t c = 0; c < 8 && !any; c++) any = (cols >> c & 1) && s_kbd_col[c];
  gime_set_ext_line(GIME_INT_EI1, any);
}

static uint32_t s_fs_flag_t = 0;
static void PIA0_FieldSyncEdge(void)
{
  if (!g_pia_sync_emulated) return;
  s_fs_flag_t = gime_int_evt_new ? gime_int_evt : gime_abs;
  rom[ROM_FF03] |= 0x80;
  PIA0_UpdateIRQ();
}
static void PIA0_FieldSync(void)
{
  GIME_PollKeyboardLine();
  if (!(rom[ROM_FF03] & 0x02)) PIA0_FieldSyncEdge();
}
static void PIA0_FieldSyncRise(void)
{
  if (rom[ROM_FF03] & 0x02) PIA0_FieldSyncEdge();
}

#ifndef ESP_PLATFORM
void (*g_snd_hook)(uint8_t) = nullptr;
void (*g_psg_hook)(uint8_t) = nullptr;
void (*g_ay_hook)(uint8_t, uint8_t) = nullptr;
#endif
static uint8_t g_o90_l = 128, g_o90_r = 128;
static void UpdateSoundOutput(void)
{
  static int32_t s_last = -1;
  static uint16_t s_dac = 0x80;
  const bool snden  = (rom[ROM_FF23] & 0x08) != 0;
  const bool mux_dac = ((rom[ROM_FF01] | rom[ROM_FF03]) & 0x08) == 0;
  if (snden && mux_dac)
  {
    s_dac = Pia1A_Out() & 0xFC;
  }
  else if (snden && (rom[ROM_FF01] & 0x08) && !(rom[ROM_FF03] & 0x08) && Cas_MotorOn())
  {
    s_dac = Cas_Level((uint32_t)g_emu_ticks) ? 0xC0 : 0x40;
  }
  uint16_t out = s_dac;
  if (rom[ROM_FF22] & 0x02)
  {
    out += 0x80;
  }
  if (out > 255) out = 255;
  uint16_t outL = out, outR = out;
  if (g_o90_present) { outL = (uint16_t)((out + g_o90_l) >> 1); outR = (uint16_t)((out + g_o90_r) >> 1); }
  const int32_t key = (int32_t)((outL << 8) | outR);
  if (key != s_last)
  {
    s_last = key;
    const uint8_t mono = (uint8_t)((outL + outR) >> 1);
#ifndef ESP_PLATFORM
    if (g_snd_hook) g_snd_hook(mono);
#endif
    if (Audio_UsingI2S())
      Audio_PushLR(g_audio_realtime ? (uint32_t)((uint64_t)esp_timer_get_time() * 14318180ull / 1000000ull) : (uint32_t)g_emu_ticks,
                   (uint8_t)outL, (uint8_t)outR);
    else                  Audio_PwmWrite(mono);
  }
}

void O90_Write(uint16_t a, uint8_t v)
{
  if (a == 0xFF7A) g_o90_l = v; else g_o90_r = v;
  UpdateSoundOutput();
}

static inline void Perf_AddLine(uint32_t cc);
static CC3_HOT void PIA0_HSync(void)
{
  if (Cas_MotorOn() && (rom[ROM_FF01] & 0x08) && !(rom[ROM_FF03] & 0x08) && (rom[ROM_FF23] & 0x08)) UpdateSoundOutput();
  if (!g_pia_sync_emulated) return;
  const uint32_t cc0 = Perf_CCount();
  gime_video_capture_line(memory, gime_raster.line);
  Perf_AddLine(Perf_CCount() - cc0);
}
static CC3_HOT void PIA0_HSEdge(bool rising)
{
  if (!g_pia_sync_emulated) return;
  if (((rom[ROM_FF01] & 0x02) != 0) != rising) return;
  rom[ROM_FF01] |= 0x80;
  if (rom[ROM_FF01] & 0x01)
  {
    PIA0_UpdateIRQ();
  }
}

void IRAM_ATTR Field_Synch_Interrupt_Flag()
{

  if (!g_pia_sync_emulated)
  {
    rom[ROM_FF03] |= 0x80;
    if (rom[ROM_FF03] & 0x01) sf.irq_pin = false;
  }

    g_vsync_frame_count++;
    {
      static int64_t s_last_us = 0;
      const int64_t now = esp_timer_get_time();
      const int64_t d = now - s_last_us;
      s_last_us = now;
      if (d > 14000 && d < 20000)
      {
        static uint32_t s_acc16 = 16667u * 16u;
        s_acc16 = s_acc16 - (s_acc16 >> 4) + (uint32_t)d;
        g_vga_frame_us = (s_acc16 + 8u) >> 4;
      }
      g_vsync_us = now;
    }

}

volatile int16_t g_mouse_x = 512, g_mouse_y = 512;
volatile uint8_t g_mouse_buttons = 0;
static bool     s_hr_low = false;
static uint64_t s_hr_start = 0;

static inline bool Mouse_Hires(void)    { return Mouse_HiMask() != 0; }
static inline uint64_t Mouse_ChargeTicks(uint8_t axis)
{
  const int32_t v = axis ? g_mouse_y : g_mouse_x;
  const uint32_t us = (uint32_t)v * 4856u * (10u + g_mouse_hr_range) / (1023u * 10u) + 560u;
  return (uint64_t)us * 14318u / 1000u;
}
static inline uint8_t Mouse_CurrentAxis(void)
{
  return (uint8_t)(((rom[ROM_FF01] & 0x08) >> 3));
}
static void Mouse_Retrigger(void)
{
  if (s_hr_low && g_emu_ticks >= s_hr_start + Mouse_ChargeTicks(Mouse_CurrentAxis()))
    s_hr_start = g_emu_ticks;
}
static void Mouse_DacWrite(uint8_t ff20)
{
  if (!Mouse_Hires()) return;
  const bool low = (ff20 & 0xFC) == 0;
  if (low && !s_hr_low) s_hr_start = g_emu_ticks;
  s_hr_low = low;
  if (low) Mouse_Retrigger();
}
static void Mouse_MuxChanged(void)
{
  if (Mouse_Hires()) Mouse_Retrigger();
}
static bool Mouse_Comparator(uint8_t mux, bool *result)
{
  if (!((Mouse_HiMask() >> ((mux >> 1) & 1)) & 1)) return false;
  if (!s_hr_low) { *result = false; return true; }
  *result = g_emu_ticks >= s_hr_start + Mouse_ChargeTicks(mux & 1);
  return true;
}
volatile uint32_t g_input_events = 0;
void Mouse_UsbEvent(int16_t dx, int16_t dy, uint8_t buttons)
{
  if (dx || dy || buttons) g_input_events++;
  if (g_mouse_mode == 0) return;
  static int32_t s_fx = 0, s_fy = 0;
  s_fx += (int32_t)dx * g_mouse_sens; s_fy += (int32_t)dy * g_mouse_sens;
  const int32_t mx = s_fx / 2, my = s_fy / 2;
  s_fx -= mx * 2; s_fy -= my * 2;
  int32_t x = g_mouse_x + mx, y = g_mouse_y + my;
  if (x < 0) x = 0; if (x > 1023) x = 1023;
  if (y < 0) y = 0; if (y > 1023) y = 1023;
  g_mouse_x = (int16_t)x; g_mouse_y = (int16_t)y;
  g_mouse_buttons = buttons & 3;
  const uint8_t ax = (uint8_t)(x >> 2), ay = (uint8_t)(y >> 2);
  const uint8_t b1 = (buttons & 1) ? 0 : 1, b2 = (buttons & 2) ? 0 : 1;
  if (Mouse_Mask() & 1)
  {
    USB_DEV_CONTROL.JOY1_X_AXIS = ax; USB_DEV_CONTROL.JOY1_Y_AXIS = ay;
    USB_DEV_CONTROL.JOY1_BUTT1 = b1;  USB_DEV_CONTROL.JOY1_BUTT2 = b2;
  }
  if (Mouse_Mask() & 2)
  {
    USB_DEV_CONTROL.JOY2_X_AXIS = ax; USB_DEV_CONTROL.JOY2_Y_AXIS = ay;
    USB_DEV_CONTROL.JOY2_BUTT1 = b1;  USB_DEV_CONTROL.JOY2_BUTT2 = b2;
  }
}

// Axe choisi par le sélecteur du CoCo : 0-1 = manette droite X, Y ; 2-3 = manette gauche X, Y.
static inline uint8_t Joy_Axis(uint8_t sel)
{
  const USB_DEVICES_CTRL &j = USB_DEV_CONTROL;
  if (sel & 2) return (sel & 1) ? j.JOY2_Y_AXIS : j.JOY2_X_AXIS;
  return (sel & 1) ? j.JOY1_Y_AXIS : j.JOY1_X_AXIS;
}

constexpr uint32_t CPU_HZ_SLOW = 894886;
constexpr uint32_t CPU_HZ_FAST = 1789772;

const char *volatile g_cmd_inject = nullptr;
volatile bool g_req_trace = false;
volatile bool g_req_log = false, g_req_snap = false, g_req_reboot = false, g_req_secret = false;
#define OVL_LINES 4
#define OVL_COLS  30
volatile bool g_overlay_req = false;
volatile bool g_menu_open = false;
// 1.1.88 : aucun clavier actif (Usb_RecoverPoll) : message 1 permanent, menu et émulation
volatile bool g_nokbd = false;
char g_overlay_l[OVL_LINES][OVL_COLS + 1];
uint32_t g_overlay_ms = 0;
static void Overlay_Set(int i, const char *t)
{
  strncpy(g_overlay_l[i], t ? t : "", OVL_COLS);
  g_overlay_l[i][OVL_COLS] = 0;
}
static void Overlay_Request(const char *l1, const char *l2, uint32_t ms, const char *l3, const char *l4);
void Cas_Notify(const char *l1, const char *l2) { Overlay_Request(l1, l2, 3000, nullptr, nullptr); }
void Cas_SetTurbo(bool on)
{
  static uint8_t s_saved = OC_OFF; static bool s_act = false;
  if (on) { if (!s_act && g_oc_mode != OC_MACHINE) { s_saved = g_oc_mode; s_act = true; SetOverclockMode(OC_MACHINE); } }
  else if (s_act) { s_act = false; SetOverclockMode(s_saved); }
}
static void Overlay_Request(const char *l1, const char *l2, uint32_t ms, const char *l3 = nullptr, const char *l4 = nullptr)
{
  if (g_menu_open)
  {
    extern void Menu_Toast(const char *, const char *); extern void Menu_ToastLater(const char *, const char *);
    // 1.1.86 : le menu n'a que 2 lignes de 53 colonnes : lignes 1+2 et 3+4 jointes quand elles tiennent
    char a[54], b[54];
    const bool four = l3 && *l3;
    const char *x1 = l1 ? l1 : "", *x2 = l2 ? l2 : "", *x3 = l3 ? l3 : "", *x4 = l4 ? l4 : "";
    if (four && strlen(x1) + 1 + strlen(x2) <= 53) snprintf(a, sizeof a, "%s%s%s", x1, *x2 ? " " : "", x2); else snprintf(a, sizeof a, "%s", x1);
    if (four) { if (strlen(x3) + 1 + strlen(x4) <= 53) snprintf(b, sizeof b, "%s%s%s", x3, *x4 ? " " : "", x4); else snprintf(b, sizeof b, "%s", x3); }
    else snprintf(b, sizeof b, "%s", x2);
    if (xTaskGetCurrentTaskHandle() == s_video_task) Menu_Toast(a, b); else Menu_ToastLater(a, b);
    return;
  }
  Overlay_Set(0, l1); Overlay_Set(1, l2); Overlay_Set(2, l3); Overlay_Set(3, l4);
  g_overlay_ms = ms;
  g_overlay_req = true;
}

#define DEBUG_DIR "/ESP-DEBUG"
static bool Sd_NextName(const char *dir, const char *pref, const char *ext, char *out, size_t outsz, uint16_t &last)
{
  if (!SD_MMC_MountOK) return false;
  if (!SD_MMC.exists(DEBUG_DIR)) SD_MMC.mkdir(DEBUG_DIR);
  if (!SD_MMC.exists(dir)) SD_MMC.mkdir(dir);
  for (uint16_t n = (uint16_t)(last + 1); n != 0 && n <= 9999; n++)
  {
    snprintf(out, outsz, "%s/%s%04u.%s", dir, pref, (unsigned)n, ext);
    if (!SD_MMC.exists(out)) { last = n; return true; }
  }
  return false;
}

static void Report_Config(void)
{
  extern uint32_t g_ram_selected; extern uint8_t g_mouse_mode, g_kbjoy_port, g_oc_mode;
  extern bool g_cpu6309_run, g_lowercase_t1; extern uint32_t g_fdc_rnf[4];
  static const char *k_oc[] = { "OFF (au cycle pres)", "CPU", "MACHINE" };
  static const char *k_mouse[] = { "aucune", "droite basse res.", "droite haute res.", "gauche basse res.", "gauche haute res." };
  LogOut.printf("[CONFIG] CPU %s ; RAM %lu Ko ; Overclock %s ; GIME %s ; moniteur %s ; souris %s ; manette au clavier %s ; minuscules (L) %s\n",
                g_cpu6309_run ? "HD6309" : "MC6809", (unsigned long)(g_ram_selected / 1024),
                k_oc[g_oc_mode <= 2 ? g_oc_mode : 0], gime_is_1987() ? "1987" : "1986",
                gime_video_monitor_rgb() ? "RGB" : "composite", (g_mouse_mode == 5 ? "deux ports, basse res." : g_mouse_mode == 6 ? "deux ports, haute res." : g_mouse_mode == 7 ? "droite haute res., gauche basse res." : g_mouse_mode == 8 ? "droite basse res., gauche haute res." : k_mouse[g_mouse_mode <= 4 ? g_mouse_mode : 0]),
                g_kbjoy_port == 1 ? "droite" : (g_kbjoy_port == 2 ? "gauche" : (g_kbjoy_port == 3 ? "les deux" : "non")), g_lowercase_t1 ? "oui" : "non");
  { extern void Slots_Report(const char *); Slots_Report("[CONFIG]"); }
  for (int i = 0; i < 4; i++)
    LogOut.printf("[CONFIG] lecteur %d : %s ; RECORD NOT FOUND : %lu\n", i,
                  Disk_Drive.Name_Disk[i][0] ? (const char *)Disk_Drive.Name_Disk[i] : "(vide)", (unsigned long)g_fdc_rnf[i]);
  for (int i = 0; i < DW_DRIVES + 2; i++)
    if (g_dw_name[i][0]) LogOut.printf(i < DW_DRIVES ? "[CONFIG] DriveWire /x%d : %s\n" : "[CONFIG] VHD %d : %s\n", i < DW_DRIVES ? i : i - DW_DRIVES, g_dw_name[i]);
}

static uint8_t *Snap_Capture(int &w, int &h)
{
  if (!vga || !vga->dmaBuffer) return nullptr;
  w = vga->mode.hRes; h = vga->mode.vRes;
  const int front = (vga->backBuffer + vga->bufferCount - 1) % (vga->bufferCount > 0 ? vga->bufferCount : 1);
  uint8_t *img = (uint8_t *)heap_caps_malloc((size_t)w * h, MALLOC_CAP_SPIRAM);
  if (!img) return nullptr;
  for (int y = 0; y < h; y++) memcpy(img + (size_t)y * w, vga->dmaBuffer->getLineAddr8(y, front), w);
  return img;
}
static bool Snap_WriteBMP(const char *path, const uint8_t *img, int w, int h)
{
  const int rep = (w >= 640) ? 2 : 1;
  const int oh = h * rep;
  const uint32_t rowsz = (uint32_t)((w + 3) & ~3);
  const uint32_t imgsz = rowsz * oh, off = 14 + 40 + 1024;
  uint8_t hdr[54] = {0};
  auto put32 = [&](int o, uint32_t v) { hdr[o] = v; hdr[o + 1] = v >> 8; hdr[o + 2] = v >> 16; hdr[o + 3] = v >> 24; };
  hdr[0] = 'B'; hdr[1] = 'M'; put32(2, off + imgsz); put32(10, off);
  put32(14, 40); put32(18, (uint32_t)w); put32(22, (uint32_t)oh);
  hdr[26] = 1; hdr[28] = 8; put32(34, imgsz); put32(38, 2835); put32(42, 2835); put32(46, 256); put32(50, 0);
  File f = SD_MMC.open(path, FILE_WRITE);
  if (!f) return false;
  f.write(hdr, sizeof hdr);
  uint8_t pal[1024];
  for (int i = 0; i < 256; i++)
  {
    pal[i * 4 + 0] = (uint8_t)((i & 3) * 85);
    pal[i * 4 + 1] = (uint8_t)(((i >> 3) & 3) * 85);
    pal[i * 4 + 2] = (uint8_t)(((i >> 6) & 3) * 85);
    pal[i * 4 + 3] = 0;
  }
  f.write(pal, sizeof pal);
  uint8_t pad[4] = {0};
  for (int y = h - 1; y >= 0; y--)
    for (int r = 0; r < rep; r++)
    {
      f.write(img + (size_t)y * w, w);
      if (rowsz != (uint32_t)w) f.write(pad, rowsz - w);
    }
  f.close();
  return true;
}

char g_log_note[96] = "";
volatile bool g_log_note_ready = false;
extern bool State_WaitParkedPublic(void);
void Sys_Restart(void)
{
  g_rtc_step = STEP_REBOOT;
  CPU_in_WAIT_STATE = true;
  sf.cpu_halted = true;
  State_WaitParkedPublic();
  Audio_SetPaused(true);
  for (uint8_t i = 0; i < 4; i++) Disk_Unmount(i);
  detachInterrupt(digitalPinToInterrupt(VSYNC_PORT));
  NetDw_Shutdown();
  if (vga) vga->stop();
  if (SD_MMC_MountOK) { SD_LOCK(); SD_MMC.end(); SD_MMC_MountOK = false; }
  Serial.flush();
  delay(50);
  esp_restart();
}
static bool s_crash_boot = false;

static void Log_WriteText(File &f, const uint8_t *buf, size_t n, size_t lineStart)
{
  for (size_t i = lineStart; i < n; i++)
    if (buf[i] == '\n')
    {
      f.write(buf + lineStart, i - lineStart);
      f.write((const uint8_t *)"\r\n", 2);
      lineStart = i + 1;
    }
  if (lineStart < n) f.write(buf + lineStart, n - lineStart);
}

struct SdGuard { SdGuard() { SD_LOCK(); } ~SdGuard() { SD_UNLOCK(); } };
static void Tester_SaveLog(int kind)
{
  static uint16_t s_last = 0;
  char path[48], bmp[48];
  int w = 0, h = 0;
  uint8_t *img = Snap_Capture(w, h);
  const uint32_t sec = (uint32_t)(esp_timer_get_time() / 1000000ULL);
  LogOut.printf("\n===== %s : journal ESP32-CoCo3-Pro v" FW_VERSION_SHORT " (" FW_VERSION_DATE "), en marche depuis %02lu:%02lu:%02lu =====\n",
                kind == 2 ? "AUTO (apres plantage)" : (kind == 1 ? "Maj+F9" : "F9"),
                (unsigned long)(sec / 3600), (unsigned long)(sec / 60 % 60), (unsigned long)(sec % 60));
  if (kind == 1 && g_log_note[0]) LogOut.printf("[NOTE] %s\n", g_log_note);
  Report_Config();
  g_cmd_inject = "W\nU\nJ\n";
  PollDebugCommands();
  SdGuard sd_guard;
  if (!Sd_NextName(DEBUG_DIR "/LOGS", "LOG", "TXT", path, sizeof path, s_last))
  {
    if (img) free(img);
    LogOut.println("[LOG] carte SD absente ou pleine : journal non enregistre");
    Overlay_Request("LOG NOT SAVED", "SD card missing or full", 2500);
    return;
  }
  uint8_t *buf = (uint8_t *)heap_caps_malloc(LogTee::RING, MALLOC_CAP_SPIRAM);
  File f = SD_MMC.open(path, FILE_WRITE);
  if (!buf || !f)
  {
    if (buf) free(buf);
    if (img) free(img);
    if (f) f.close();
    LogOut.printf("[LOG] impossible d'ecrire %s\n", path);
    Overlay_Request("LOG NOT SAVED", path, 2500);
    return;
  }
  f.printf("ESP32-CoCo3-Pro firmware v%s (%s) - log %s - uptime %02lu:%02lu:%02lu\r\n",
           FW_VERSION_SHORT, FW_VERSION_DATE, path, (unsigned long)(sec / 3600), (unsigned long)(sec / 60 % 60), (unsigned long)(sec % 60));
  { struct tm lt; if (Net_LocalTime(&lt)) f.printf("Date : %04d-%02d-%02d %02d:%02d:%02d\r\n", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec); }
  if (kind == 1 && g_log_note[0]) f.printf("NOTE DU TESTEUR / TESTER NOTE : %s\r\n", g_log_note);
  if (kind == 2) f.print("JOURNAL AUTOMATIQUE APRES UN PLANTAGE / AUTOMATIC LOG AFTER A CRASH\r\n");
  f.print("\r\n");
  if (g_prev_tail && g_prev_tail_len)
  {
    f.print("===== Dernieres lignes avant le redemarrage / Last lines before the restart =====\r\n");
    Log_WriteText(f, (const uint8_t *)g_prev_tail, g_prev_tail_len, 0);
    f.print("\r\n===== Demarrage actuel / Current boot =====\r\n");
  }
  const size_t n = LogOut.snapshot(buf);
  size_t lineStart = 0;
  if (n == LogTee::RING)
  {
    while (lineStart < n && buf[lineStart] != '\n') lineStart++;
    if (lineStart < n) lineStart++;
    f.print("[...] (debut du journal ecrase : anneau de 64 Ko plein)\r\n");
  }
  Log_WriteText(f, buf, n, lineStart);
  f.close();
  free(buf);
  bool bmpOk = false;
  if (img)
  {
    strncpy(bmp, path, sizeof bmp); bmp[sizeof bmp - 1] = 0;
    char *dot = strrchr(bmp, '.');
    if (dot) strcpy(dot, ".BMP");
    bmpOk = Snap_WriteBMP(bmp, img, w, h);
    free(img);
  }
  LogOut.printf("[LOG] journal enregistre : %s%s\n", path, bmpOk ? " (+ capture .BMP)" : "");
  if (kind == 2) Overlay_Request("CRASH LOG SAVED", "Please send this file:", 5000, path);
  else Overlay_Request("LOG SAVED", path, 2000);
}

static void Tester_Snapshot(void)
{
  static uint16_t s_last = 0;
  char path[48];
  int w = 0, h = 0;
  uint8_t *img = Snap_Capture(w, h);
  if (!img) return;
  SdGuard sd_guard;
  if (!Sd_NextName(DEBUG_DIR "/SNAPS", "SNAP", "BMP", path, sizeof path, s_last) || !Snap_WriteBMP(path, img, w, h))
  {
    free(img);
    LogOut.println("[SNAP] carte SD absente ou pleine : capture non enregistree");
    Overlay_Request("SNAPSHOT NOT SAVED", "SD card missing or full", 2500);
    return;
  }
  free(img);
  LogOut.printf("[SNAP] capture enregistree : %s (%d x %d)\n", path, w, w >= 640 ? h * 2 : h);
  Overlay_Request("SNAPSHOT SAVED", path, 1500);
}

static void Trace_Arm(void)
{
  if (g_trc_state) return;
  if (!SD_MMC_MountOK) { Overlay_Request("TRACE NOT STARTED", "SD card missing", 2500); return; }
  for (uint32_t cap = 32768; cap >= 4096 && !s_trc; cap >>= 1)
  {
    s_trc = (TrcE *)heap_caps_malloc(cap * sizeof(TrcE), MALLOC_CAP_SPIRAM);
    if (s_trc) s_trc_cap = cap;
  }
  if (!s_trc) { Overlay_Request("TRACE NOT STARTED", "Not enough PSRAM", 2500); return; }
  s_trc_n = 0;
  s_trc_f0 = gime_raster.frame;
  g_trc_state = 1;
  LogOut.printf("[TRACE] armee : 2 images, %lu instructions max\n", (unsigned long)s_trc_cap);
  Overlay_Request("TRACE ARMED", "2 frames from next frame start", 1500);
}

static void Trace_Write(void)
{
  static uint16_t s_last = 0;
  char path[48];
  const uint32_t n = s_trc_n;
  const bool full = n >= s_trc_cap;
  bool ok;
  {
    SdGuard sd_guard;
    ok = Sd_NextName(DEBUG_DIR "/TRACES", "TRC", "TXT", path, sizeof path, s_last);
    File f;
    if (ok) { f = SD_MMC.open(path, FILE_WRITE); ok = (bool)f; }
    if (ok)
    {
      f.printf("ESP32-CoCo3-PRO %s instruction trace - (C) 2026 Luc Dion\r\n", FW_VERSION_SHORT);
      f.printf("GIME %s, CPU %s, %s speed at start, %lu instructions%s\r\n",
               gime_is_1987() ? "1987" : "1986", cpu->is_6309() ? "6309" : "6809",
               (n && (s_trc[0].fl & 0x80)) ? "fast" : "slow", (unsigned long)n, full ? " (buffer full, trace cut)" : "");
      f.print("Starts with the first instruction of a new frame and covers 2 frames (FR 0 and 1).\r\n"
              "LINE = GIME raster line (0 = line where VBORD rises), TICK = position in the line in 14.318 MHz\r\n"
              "ticks (0..911, 0 = HBORD; 1 slow cycle = 16 ticks, 1 fast cycle = 8), T = ticks since trace start.\r\n"
              "Columns LINE/TICK/T and registers are taken BEFORE the instruction. CY = cycles used by the\r\n"
              "instruction (an interrupt taken there adds its stacking cycles; NEXT then shows the vector target).\r\n"
              "WAIT lines = CPU halted in SYNC/CWAI, CY = total wait cycles. Speed: F = fast, S = slow.\r\n\r\n"
              "FR LINE TICK        T     CY SPD  INSTRUCTION                           A  B  X    Y    U    S    DP CC       NEXT\r\n");
      char *buf = (char *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
      const size_t bsz = buf ? 4096 : 0;
      size_t bl = 0;
      for (uint32_t i = 0; i < n; i++)
      {
        const TrcE &e = s_trc[i];
        char d[96];
        if (e.fl & 0x40) snprintf(d, sizeof d, "%04X  WAIT (SYNC/CWAI)", e.pc);
        else
        {
          bool same = true;
          for (int k = 0; k < 4; k++) if (gime_peek((uint16_t)(e.pc + k)) != e.op[k]) same = false;
          if (same)
          {
            cpu->disassemble_instruction(d, sizeof d, e.pc);
            int L = (int)strlen(d);
            while (L > 0 && d[L - 1] == ' ') d[--L] = 0;
          }
          else snprintf(d, sizeof d, "%04X %02X %02X %02X %02X  (code changed since)", e.pc, e.op[0], e.op[1], e.op[2], e.op[3]);
        }
        char cc[9];
        for (int k = 0; k < 8; k++) cc[k] = (e.cc & (0x80 >> k)) ? "EFHINZVC"[k] : '.';
        cc[8] = 0;
        if (!buf) break;
        if (bl > bsz - 200) { f.write((const uint8_t *)buf, bl); bl = 0; }
        bl += (size_t)snprintf(buf + bl, bsz - bl, "%2u %4u %4u %8lu %6u  %c   %-37s %02X %02X %04X %04X %04X %04X %02X %s %04X\r\n",
                               (unsigned)(e.fl & 0x3F), e.line, e.tick, (unsigned long)e.t, e.c, (e.fl & 0x80) ? 'F' : 'S', d,
                               e.a, e.b, e.x, e.y, e.u, e.s, e.dp, cc, e.pc2);
      }
      if (bl) f.write((const uint8_t *)buf, bl);
      heap_caps_free(buf);
      f.close();
    }
  }
  heap_caps_free(s_trc);
  s_trc = nullptr; s_trc_n = 0; s_trc_cap = 0;
  g_trc_state = 0;
  if (!ok)
  {
    LogOut.println("[TRACE] carte SD absente ou pleine : trace non enregistree");
    Overlay_Request("TRACE NOT SAVED", "SD card missing or full", 2500);
    return;
  }
  LogOut.printf("[TRACE] trace enregistree : %s (%lu instructions)\n", path, (unsigned long)n);
  Overlay_Request("TRACE SAVED", path, 2500);
}

static void Tester_WriteReadme(void)
{
  if (!SD_MMC_MountOK) return;
  if (!SD_MMC.exists(DEBUG_DIR)) SD_MMC.mkdir(DEBUG_DIR);
  if (!SD_MMC.exists(DEBUG_DIR "/LISEZMOI-TESTEURS.TXT"))
  {
    File f = SD_MMC.open(DEBUG_DIR "/LISEZMOI-TESTEURS.TXT", FILE_WRITE);
    if (f)
    {
      f.print("ESP32-CoCo3-Pro - touches pour les testeurs\r\n\r\n"
              "F12                 Menu de l'emulateur (Echap pour revenir)\r\n"
              "F10                 Aide : touches et options (2 pages)\r\n"
              "F9                  Journal + capture -> /ESP-DEBUG/LOGS/LOGnnnn.TXT et .BMP\r\n"
              "Maj+F9              Idem, avec une note tapee a l'ecran (3 lignes ; Entree = OK, Echap = annuler)\r\n"
              "Impr. ecran         Capture d'ecran -> /ESP-DEBUG/SNAPS/SNAPnnnn.BMP\r\n"
              "F11                 Trace des instructions (2 images) -> /ESP-DEBUG/TRACES/TRCnnnn.TXT\r\n"
              "Insert (maintenu)   Turbo : Overclock Machine tant que la touche est enfoncee\r\n"
              "Ctrl+Alt+Suppr      Redemarrage de l'ESP32\r\n\r\n"
              "Apres un plantage, un journal est enregistre automatiquement au redemarrage.\r\n"
              "Pour signaler un probleme : envoyez le fichier LOGnnnn.TXT (et .BMP),\r\n"
              "le nom de l'image disque et ce que vous avez fait.\r\n");
      f.close();
    }
  }
  if (!SD_MMC.exists(DEBUG_DIR "/README-TESTERS.TXT"))
  {
    File f = SD_MMC.open(DEBUG_DIR "/README-TESTERS.TXT", FILE_WRITE);
    if (f)
    {
      f.print("ESP32-CoCo3-Pro - keys for testers\r\n\r\n"
              "F12                 Emulator menu (Esc to go back)\r\n"
              "F10                 Help: keys and options (2 pages)\r\n"
              "F9                  Log + screenshot -> /ESP-DEBUG/LOGS/LOGnnnn.TXT and .BMP\r\n"
              "Shift+F9            Same, with a note typed on screen (3 lines; Enter = OK, Esc = cancel)\r\n"
              "Print Screen        Screenshot -> /ESP-DEBUG/SNAPS/SNAPnnnn.BMP\r\n"
              "F11                 Instruction trace (2 frames) -> /ESP-DEBUG/TRACES/TRCnnnn.TXT\r\n"
              "Insert (held)       Turbo: Machine overclock while the key is held\r\n"
              "Ctrl+Alt+Delete     Reboot the ESP32\r\n\r\n"
              "After a crash, a log is saved automatically at the next boot.\r\n"
              "To report a problem: send the LOGnnnn.TXT file (and .BMP),\r\n"
              "the disk image name and what you did.\r\n");
      f.close();
    }
  }
}

volatile bool g_req_note = false;
static void Tester_Poll(void)
{
  static bool s_init = false, s_auto_done = false;
  if (!s_init)
  {
    s_init = true;
    const esp_reset_reason_t rr = esp_reset_reason();
    s_crash_boot = !g_boot_after_requested_reboot && (rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT || rr == ESP_RST_TASK_WDT ||
                    rr == ESP_RST_WDT || rr == ESP_RST_BROWNOUT);
    Tester_WriteReadme();
  }
  if (g_req_reboot)
  {
    LogOut.println("[BOOT] Ctrl+Alt+Suppr : redemarrage");
    Sys_Restart();
  }
  if (s_crash_boot && !s_auto_done && millis() > 10000)
  {
    s_auto_done = true;
    Tester_SaveLog(2);
  }
  if (g_req_snap) { g_req_snap = false; Tester_Snapshot(); }
  if (g_req_trace) { g_req_trace = false; Trace_Arm(); }
  if (g_trc_state == 3) Trace_Write();
  if (g_req_log)  { g_req_log = false;  Tester_SaveLog(0); }
  if (g_log_note_ready)
  {
    g_log_note_ready = false;
    vTaskDelay(pdMS_TO_TICKS(150));
    Tester_SaveLog(1);
  }
  if (g_req_secret)
  {
    g_req_secret = false;
    Overlay_Request("(C) 2026 Luc Dion", "ESP32-CoCo3-Pro v" FW_VERSION_SHORT, 5000);
  }
}

static void Tester_Keys(uint8_t *Data)
{
  extern uint8_t g_oc_mode; extern void SetOverclockMode(uint8_t);
  static bool s_f11 = false;
  static bool s_f9 = false, s_prt = false, s_ins = false, s_cad = false, s_cab = false;
  static uint8_t s_oc_saved = 0;
  const bool ctrl = (Data[0] & 0x11) != 0, alt = (Data[0] & 0x44) != 0;
  bool f11 = false;
  bool f9 = false, prt = false, ins = false, del = false, bks = false;
  for (uint8_t k = 2; k != 7; k++)
  {
    switch (Data[k])
    {
    case 0x42: f9 = true;  Data[k] = 0; break;
    case 0x44: f11 = true; Data[k] = 0; break;
    case 0x46: prt = true; Data[k] = 0; break;
    case 0x49: ins = true; Data[k] = 0; break;
    case 0x4C: del = true; if (ctrl && alt) Data[k] = 0; break;
    case 0x2A: bks = true; if (ctrl && alt) Data[k] = 0; break;
    default: break;
    }
  }
  extern volatile bool g_req_note;
  if (f9 && !s_f9)
  {
    if (Data[0] & 0x22) g_req_note = true;
    else g_req_log = true;
  }
  if (prt && !s_prt) g_req_snap = true;
  if (f11 && !s_f11) g_req_trace = true;
  s_f11 = f11;
  if (ins != s_ins)
  {
    if (ins) { s_oc_saved = g_oc_mode; SetOverclockMode(OC_MACHINE); }
    else SetOverclockMode(s_oc_saved);
  }
  const bool cad = ctrl && alt && del, cab = ctrl && alt && bks;
  if (cad && !s_cad) g_req_reboot = true;
  if (cab && !s_cab) g_req_secret = true;
  s_f9 = f9; s_prt = prt; s_ins = ins; s_cad = cad; s_cab = cab;
}

extern void DrawText(const char *text, uint8_t Xpos, uint8_t Ypos, uint8_t XpixOffset, uint8_t YpixOffset, uint8_t ForeColor, uint8_t BackColor);
static void Overlay_DrawLines(const char (*ln)[OVL_COLS + 1], uint8_t c0)
{
  const int w = vga->mode.hRes, h = vga->mode.vRes;
  int nl = 0, maxc = 0;
  for (int i = 0; i < OVL_LINES; i++)
  {
    const int l = (int)strlen(ln[i]);
    if (l) nl = i + 1;
    if (l > maxc) maxc = l;
  }
  if (!nl) return;
  const int bw = 6 * maxc + 16, bh = 10 * nl + 12;
  const int bx = (w - bw) / 2, by = (h - bh) / 2;
  for (int pass = 0; pass < 2; pass++)
  {
    for (int y = by; y < by + bh; y++)
      for (int x = bx; x < bx + bw; x++)
      {
        const bool border = (y == by || y == by + bh - 1 || x == bx || x == bx + bw - 1);
        vga->dot(x, y, border ? 0xDB : 0x01);
      }
    for (int i = 0; i < nl; i++)
    {
      const int l = (int)strlen(ln[i]);
      if (!l) continue;
      const int x = bx + (bw - 6 * l) / 2, y = by + 7 + 10 * i;
      DrawText(ln[i], (uint8_t)(x / 6), (uint8_t)(y / 8), (uint8_t)(x % 6), (uint8_t)(y % 8), i == 0 ? c0 : 0xDB, 0x01);
    }
    vga->show();
  }
}
static void Overlay_Draw(void) { Overlay_DrawLines(g_overlay_l, 0xD8); }
// 1.1.88 : message 1 hors menu : émulation et son en pause tant qu'aucun clavier n'est actif, titre clignotant
static void Emu_Halt(void);
static void Emu_Resume(bool wait_state, bool resync);
static void NoKbd_Screen(void)
{
  static const char ln[OVL_LINES][OVL_COLS + 1] = { "*** NO KEYBOARD DETECTED ***", "Unplug all USB devices", "except the keyboard", "and reboot." };
  Emu_Halt();
  Audio_SetPaused(true);
  bool on = true;
  uint32_t t = 0;
  while (g_nokbd)
  {
    const uint32_t now = millis();
    if (!t || now - t >= 500u) { t = now; Overlay_DrawLines(ln, on ? 0xD8 : 0x01); on = !on; }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  Audio_SetPaused(false);
  Emu_Resume(false, true);
}

char Note_HidToChar(uint8_t k, bool shift)
{
  if (k >= 0x04 && k <= 0x1D) return (char)((shift ? 'A' : 'a') + (k - 0x04));
  if (k >= 0x1E && k <= 0x27)
  {
    static const char n[] = "1234567890", sn[] = "!@#$%^&*()";
    return shift ? sn[k - 0x1E] : n[k - 0x1E];
  }
  switch (k)
  {
  case 0x2C: return ' ';
  case 0x2D: return shift ? '_' : '-';
  case 0x2E: return shift ? '+' : '=';
  case 0x2F: return shift ? '{' : '[';
  case 0x30: return shift ? '}' : ']';
  case 0x31: return shift ? '|' : '\\';
  case 0x35: return shift ? '~' : '`';
  case 0x33: return shift ? ':' : ';';
  case 0x34: return shift ? '"' : '\'';
  case 0x36: return shift ? '<' : ',';
  case 0x37: return shift ? '>' : '.';
  case 0x38: return shift ? '?' : '/';
  default: return 0;
  }
}
static void Note_Input(void)
{
  extern uint8_t HID_ModifierByte;
  char txt[90] = "";
  size_t len = 0;
  uint8_t prev = sf.menu_key;
  const uint32_t t0 = millis();
  bool dirty = true;
  while (millis() - t0 < 120000)
  {
    if (dirty)
    {
      dirty = false;
      char tmp[92];
      snprintf(tmp, sizeof tmp, "%s_", txt);
      const size_t tl = strlen(tmp);
      Overlay_Set(0, "TESTER NOTE  ENTER:OK ESC:EXIT");
      for (int i = 0; i < 3; i++)
      {
        char line[OVL_COLS + 1];
        const size_t st = (size_t)i * OVL_COLS;
        size_t n = st < tl ? tl - st : 0;
        if (n > OVL_COLS) n = OVL_COLS;
        memcpy(line, tmp + (st < tl ? st : tl), n);
        memset(line + n, ' ', OVL_COLS - n);
        line[OVL_COLS] = 0;
        Overlay_Set(i + 1, line);
      }
      Overlay_Draw();
    }
    const uint8_t k = sf.menu_key;
    if (k != prev && k != 0)
    {
      if (k == MENU_ENTER)
      {
        strncpy(g_log_note, txt, sizeof g_log_note - 1);
        g_log_note[sizeof g_log_note - 1] = 0;
        g_log_note_ready = true;
        break;
      }
      if (k == MENU_ESC) break;
      if (k == 0x2A) { if (len) txt[--len] = 0; dirty = true; }
      else
      {
        const char c = Note_HidToChar(k, (HID_ModifierByte & 0x22) != 0);
        if (c && len < sizeof txt - 1) { txt[len++] = c; txt[len] = 0; dirty = true; }
      }
    }
    prev = k;
    vTaskDelay(pdMS_TO_TICKS(15));
  }
  vTaskDelay(pdMS_TO_TICKS(150));
}

#define PRN_PRE_MIN 16
#define PRN_PRE_MAX 64
static bool Prn_IsText(uint8_t b) { return (b >= 0x20 && b < 0x7F) || b == 13 || b == 10 || b == 9 || b == 12; }
static void Prn_Service(bool force_close = false)
{
  static File s_f;
  static bool s_open = false, s_cr = false, s_err_shown = false;
  static char s_path[48];
  static uint16_t s_last = 0;
  static uint8_t s_pre[PRN_PRE_MAX];
  static uint8_t s_npre = 0;
  static uint32_t s_bytes = 0;
  static uint32_t s_rej = 0;
  uint8_t out[300];
  size_t n = 0;
  int c;
  auto all_same = [](void) -> bool
  {
    for (uint8_t i = 1; i < s_npre; i++) if (s_pre[i] != s_pre[0]) return false;
    return true;
  };
  auto put = [&](uint8_t p)
  {
    if (p == 13) { out[n++] = 13; out[n++] = 10; s_cr = true; }
    else if (p == 10 && s_cr) s_cr = false;
    else { out[n++] = p; s_cr = false; }
  };
  auto open_now = [&](const char *why) -> bool
  {
    bool ok;
    SD_LOCK();
    ok = Sd_NextName("/PRINTS", "PRT", "TXT", s_path, sizeof s_path, s_last);
    if (ok) { s_f = SD_MMC.open(s_path, FILE_WRITE); ok = (bool)s_f; }
    SD_UNLOCK();
#ifndef ESP_PLATFORM
    if (getenv("BBDBG")) fprintf(stderr, "[PRINT] ouverture %s : %d\n", s_path, (int)ok);
#endif
    if (!ok)
    {
      s_npre = 0;
      if (!s_err_shown) { s_err_shown = true; LogOut.println("[PRINT] carte SD absente ou pleine : impression perdue"); Overlay_Request("PRINT NOT SAVED", "SD card missing or full", 2500); }
      return false;
    }
    s_open = true; s_cr = false; s_bytes = 0;
    LogOut.printf("[PRINT] impression -> %s (%s)\n", s_path, why);
#if CC3_DEV_TRACES
    if (g_bb_trace)
    {
      LogOut.printf("[BBTRACE] ouverture de %s : %u octets en attente, %lu bauds, debuts rejetes %lu ; derniers octets :\n",
                    s_path, s_npre, (unsigned long)Bb_CurrentBaud(), (unsigned long)s_rej);
      Bb_TraceLast([](const char *l) { LogOut.println(l); }, s_npre < 24 ? s_npre : 24);
    }
#endif
    for (uint8_t i = 0; i < s_npre; i++) put(s_pre[i]);
    s_npre = 0;
    return true;
  };
  while (n < sizeof out - 2 && (c = Bb_PrnGet()) >= 0)
  {
    const uint8_t b = (uint8_t)c;
    if (!s_open)
    {
      if (!Prn_IsText(b))
      {
        if (s_npre)
        {
          s_rej++;
#if CC3_DEV_TRACES
          if (g_bb_trace)
          {
            LogOut.printf("[BBTRACE] rejete : %u octet(s) texte puis $%02X (%lu bauds) ; derniers octets :\n", s_npre, b, (unsigned long)Bb_CurrentBaud());
            Bb_TraceLast([](const char *l) { LogOut.println(l); }, s_npre + 1 < 8 ? s_npre + 1 : 8);
          }
#endif
        }
        s_npre = 0;
        continue;
      }
      if (s_npre == PRN_PRE_MAX)
      {
        memmove(s_pre, s_pre + 1, PRN_PRE_MAX - 1);
        s_npre--;
      }
      s_pre[s_npre++] = b;
      if (s_npre < PRN_PRE_MIN || all_same()) continue;
      if (!open_now("16 octets texte")) continue;
      continue;
    }
    put(b);
  }
  const uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
  if (!s_open && s_npre && (uint32_t)(ms - Bb_PrnLastMs()) > 300 && !(s_npre >= 4 && all_same()))
    open_now("texte court");
  if (n && s_open)
  {
    SD_LOCK();
    s_f.write(out, n);
    SD_UNLOCK();
    s_bytes += n;
  }
  if (force_close || (uint32_t)(ms - Bb_PrnLastMs()) > 5000)
  {
    s_npre = 0;
    if (s_open)
    {
      SD_LOCK();
      s_f.close();
      SD_UNLOCK();
      s_open = false;
      s_err_shown = false;
      LogOut.printf("[PRINT] %s ferme (%lu octets)\n", s_path, (unsigned long)s_bytes);
      Overlay_Request("PRINTED TO SD CARD", s_path, 2000);
    }
  }
}

#if CC3_DEV_TRACES
static void Dbg_TracePoll(void)
{
  while (s_ktr_t != s_ktr_h)
  {
    const auto &e = s_ktr[s_ktr_t];
    LogOut.printf("[KBD] USB mods $%02X (SHIFT %s) touches %02X %02X %02X %02X %02X -> CoCo colonne 7 = $%02X (SHIFT %s)\n",
                  e.mods, (e.mods & 0x22) ? "oui" : "non", e.keys[0], e.keys[1], e.keys[2], e.keys[3], e.keys[4],
                  e.col7, (e.col7 & 0x40) ? "oui" : "non");
    s_ktr_t = (uint8_t)((s_ktr_t + 1u) % KTR);
  }
  static uint32_t s_t = 0, s_rd = 0, s_lo = 0, s_bl = 0, s_wr = 0, s_ed = 0, s_by = 0;
  const uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
  if ((uint32_t)(ms - s_t) < 1000) return;
  s_t = ms;
  if (g_kbd_trace)
  {
    const uint32_t rd = s_k_col7_rd, lo = s_k_row6_lo, bl = s_k_btn_block;
    if (rd != s_rd || (USB_DEV_CONTROL.USB_CoCo_Key_Array[7] & 0x40))
      LogOut.printf("[KBD] 1 s : lectures $FF00 colonne 7 = %lu, rangee 6 (SHIFT) basse = %lu, clavier ignore (bouton manette tenu) = %lu ; SHIFT tenu maintenant : %s\n",
                    (unsigned long)(rd - s_rd), (unsigned long)(lo - s_lo), (unsigned long)(bl - s_bl),
                    (USB_DEV_CONTROL.USB_CoCo_Key_Array[7] & 0x40) ? "oui" : "non");
    s_rd = rd; s_lo = lo; s_bl = bl;
  }
  if (g_bb_trace)
  {
    uint32_t wr, ed, by;
    Bb_TraceCounters(&wr, &ed, &by);
    if (ed != s_ed)
      LogOut.printf("[BBTRACE] 1 s : ecritures $FF20 %lu, fronts du bit 1 %lu, octets decodes %lu, %lu bauds\n",
                    (unsigned long)(wr - s_wr), (unsigned long)(ed - s_ed), (unsigned long)(by - s_by), (unsigned long)Bb_CurrentBaud());
    s_wr = wr; s_ed = ed; s_by = by;
  }
}
#endif

void Log_Line(const char *s) { LogOut.println(s); }
extern const char *const g_fw_version_short = FW_VERSION_SHORT;

void loop()
{
  PollDebugCommands();
  { extern void Mem_PrintFailures(void); Mem_PrintFailures(); }
  { extern void Usb_RecoverPoll(void); Usb_RecoverPoll(); }
  Tester_Poll();
  Prn_Service();
#if CC3_DEV_TRACES
  Dbg_TracePoll();
#endif
  Net_Poll();
  Modem_MainPoll();
  NetShare_Poll();
  Web_Poll();
  Autorun_Poll();
  Health_Sample();
  Cas_Service();
  Fw_ValidateIfDue(false);
  vTaskDelay(1);
}

struct perf_t { uint32_t busy_cc, bursts, capped, lost, line_cc, io_cc, instr; };
perf_t g_perf;
volatile uint32_t g_perf_load_x10 = 0, g_perf_peak_x10 = 0, g_perf_lost_ps = 0, g_perf_capped_ps = 0,
                  g_perf_hz = 0, g_perf_target_hz = 0,
                  g_perf_line_x10 = 0, g_perf_io_x10 = 0, g_perf_ips = 0, g_perf_cpi = 0,
                  g_perf_wait_x10 = 0;
static inline void Perf_AddIo(uint32_t cc) { g_perf.io_cc += cc; }
static inline void Perf_AddLine(uint32_t cc) { g_perf.line_cc += cc; }
static void Perf_CloseWindow(uint32_t us, uint32_t cpu_cycles, uint32_t target_hz)
{
  if (!us) return;
#ifdef ESP_PLATFORM
  const uint32_t mhz = getCpuFrequencyMhz();
#else
  const uint32_t mhz = 240;
#endif
  const uint32_t load = (uint32_t)((uint64_t)g_perf.busy_cc * 1000ull / ((uint64_t)us * mhz));
  g_perf_load_x10 = load;
  if (load > g_perf_peak_x10) g_perf_peak_x10 = load;
  g_perf_lost_ps = (uint32_t)((uint64_t)g_perf.lost * 1000000ull / us);
  g_perf_capped_ps = (uint32_t)((uint64_t)g_perf.capped * 1000000ull / us);
  g_perf_hz = (uint32_t)((uint64_t)cpu_cycles * 1000000ull / us);
  g_perf_target_hz = target_hz;
  g_perf_line_x10 = (uint32_t)((uint64_t)g_perf.line_cc * 1000ull / ((uint64_t)us * mhz));
  g_perf_io_x10   = (uint32_t)((uint64_t)g_perf.io_cc * 1000ull / ((uint64_t)us * mhz));
  g_perf_ips      = (uint32_t)((uint64_t)g_perf.instr * 1000000ull / us);
  { extern volatile uint32_t g_cpu_wait_cycles; static uint32_t s_w0 = 0;
    const uint32_t w = g_cpu_wait_cycles; g_perf_wait_x10 = cpu_cycles ? (uint32_t)((uint64_t)(w - s_w0) * 1000ull / cpu_cycles) : 0; s_w0 = w; }
  g_perf_cpi      = g_perf.instr ? (uint32_t)(((uint64_t)g_perf.busy_cc - g_perf.line_cc - g_perf.io_cc) / g_perf.instr) : 0;
  memset(&g_perf, 0, sizeof g_perf);
}
void Es_IrqPoll(void);
static CC3_HOT __attribute__((noinline)) uint32_t Cpu_RunBurst(int32_t need, uint32_t *cpu_cyc_out)
{
  uint32_t burst = 0, cpu_cyc = 0, n = 0;
  do
  {
    uint32_t k;
    const int32_t left = need - (int32_t)burst;
    cpu_cyc += Cpu_Batch(left > 0 ? (uint32_t)left : 1u, &k);
    burst += g_last_gime_cycles;
    n += k;
  } while ((int32_t)burst < need && cpu_cyc < 12000);
  g_perf.instr += n;
  *cpu_cyc_out = cpu_cyc;
  return burst;
}

#define PHASE_TARGET_LINE 108
#define CPU_SLEEP_WHEN_AHEAD 1
#define CPU_SLEEP_GUARD_US   1300
#define CPU_SLEEP_MAX_MS     20
volatile uint32_t g_cpu_sleeps = 0, g_cpu_forced_sleeps = 0;
void CPUCore_Task(void *pvParameters)
{
    uint64_t t_ref_us = esp_timer_get_time();
    int32_t  total_cycles_since_ref = 0;
    uint32_t last_seen_frame = 0;
    uint32_t diag_cumulative_cycles = 0;
#if CPU_SLEEP_WHEN_AHEAD
    UBaseType_t prio_now = 1;
    uint32_t last_sleep_ms = millis();
#endif

    for (;;)
    {
#if CPU_SLEEP_WHEN_AHEAD
        {
            const UBaseType_t want = sf.cycle_exact ? 2 : 1;
            if (want != prio_now) { prio_now = want; vTaskPrioritySet(NULL, want); }
            const uint32_t ms = millis();
            if (prio_now == 2 && (uint32_t)(ms - last_sleep_ms) >= CPU_SLEEP_MAX_MS)
            {
                vTaskDelay(1); g_cpu_forced_sleeps++; last_sleep_ms = millis();
            }
        }
#endif
        if (g_resync_cpu_clock || g_vsync_frame_count != last_seen_frame)
        {
            const uint64_t now_us = esp_timer_get_time();
            int32_t carry = 0;
            if (!g_resync_cpu_clock && sf.cycle_exact)
            {
                const uint32_t shift_c = (sf.cpu_fast) ? 3 : 4;
                const uint32_t k_c = (uint32_t)((((uint64_t)GIME_TICKS_PER_LINE * GIME_LINES_PER_FRAME) << 16) /
                                                ((uint64_t)g_vga_frame_us << shift_c));
                const int32_t target_now = (int32_t)(((uint64_t)(uint32_t)(now_us - t_ref_us) * k_c) >> 16);
                carry = target_now - total_cycles_since_ref;
                Oc_Adapt(carry);
                if (carry >  2000) { g_perf.lost += (uint32_t)(carry - 2000); carry =  2000; }
                if (carry < -2000) carry = -2000;

                {
                    const int32_t cpl   = (int32_t)(GIME_TICKS_PER_LINE >> shift_c);
                    const int32_t frame = cpl * (int32_t)GIME_LINES_PER_FRAME;
                    int32_t since_vs = (int32_t)(((uint64_t)(uint32_t)(now_us - g_vsync_us) * k_c) >> 16);
                    if (since_vs < 0 || since_vs > frame) since_vs = 0;
                    int32_t pos = (int32_t)gime_raster.line * cpl + (int32_t)(gime_raster.line_ticks >> shift_c)
                                  + carry - since_vs;
                    int32_t e = pos - PHASE_TARGET_LINE * cpl;
                    e %= frame; if (e < -frame / 2) e += frame; else if (e >= frame / 2) e -= frame;
                    g_phase_err_lines = e / cpl;
                    int32_t corr = e / 16;
                    if (gime_frame_lines != GIME_LINES_PER_FRAME) corr = 0;
                    if (corr >  2 * cpl) corr =  2 * cpl;
                    if (corr < -2 * cpl) corr = -2 * cpl;
                    carry -= corr;
                }
            }
            last_seen_frame = g_vsync_frame_count;
            t_ref_us = now_us;
            total_cycles_since_ref = -carry;
            g_resync_cpu_clock = false;
        }
                static uint64_t last_report_us = 0;
        static uint32_t last_report_cycles = 0;
        static uint32_t last_report_frame = 0;
        uint64_t now_report_us = esp_timer_get_time();
        if (now_report_us - last_report_us > 2000000ULL)
        {
            uint32_t target_hz_dbg = (uint32_t)((((uint64_t)GIME_TICKS_PER_LINE * GIME_LINES_PER_FRAME) * 1000000ULL) /
                                                ((uint64_t)g_vga_frame_us << ((sf.cpu_fast) ? 3 : 4)));
            Perf_CloseWindow((uint32_t)(now_report_us - last_report_us), diag_cumulative_cycles - last_report_cycles, target_hz_dbg);
            last_report_us = now_report_us;
            last_report_cycles = diag_cumulative_cycles;
            last_report_frame = g_vsync_frame_count;

        }
        if (g_rs_present && !sf.cpu_halted) Rs_Poll();
        if (g_ssc_present && !sf.cpu_halted) Ssc_Poll(Es_Now());
        if (g_bb_mode != BB_OFF && !sf.cpu_halted) Bb_Poll();
        if (CPU_in_WAIT_STATE)
        {
            if (sf.cpu_halted)
            {
                g_cpu_parked = true;
#if CPU_SLEEP_WHEN_AHEAD
                vTaskDelay(1); last_sleep_ms = millis();
#else
                                taskYIELD();
#endif
                continue;
            }
            if (!WaitStateIdleTick())
            {
                                taskYIELD();
                continue;
            }
            else
            {
                CPU_in_WAIT_STATE = false;
            }
        }

         if (sf.cycle_exact)
        {
            const uint32_t shift = (sf.cpu_fast) ? 3 : 4;
            const uint32_t k_q16 = (uint32_t)((((uint64_t)GIME_TICKS_PER_LINE * GIME_LINES_PER_FRAME) << 16) /
                                              ((uint64_t)g_vga_frame_us << shift));
            const uint32_t elapsed_us = (uint32_t)(esp_timer_get_time() - t_ref_us);
            const int32_t target_cycles = (int32_t)(((uint64_t)elapsed_us * k_q16) >> 16);
            if (total_cycles_since_ref < target_cycles)
            {
                uint32_t cpu_cyc = 0;
                const uint32_t cc0 = Perf_CCount();
                const uint32_t burst = Cpu_RunBurst(target_cycles - total_cycles_since_ref, &cpu_cyc);
                { const uint32_t dcc = Perf_CCount() - cc0; g_perf.busy_cc += dcc; g_oc_busy_cc += dcc; }
                g_perf.bursts++;
                if (cpu_cyc >= 12000) g_perf.capped++;
                total_cycles_since_ref += (int32_t)burst;
                Es_IrqPoll();
                diag_cumulative_cycles += cpu_cyc;
            }
            else
            {
#if CPU_SLEEP_WHEN_AHEAD
                const uint32_t since_vs_us = (uint32_t)(esp_timer_get_time() - g_vsync_us);
                if (since_vs_us + CPU_SLEEP_GUARD_US < g_vga_frame_us)
                {
                    vTaskDelay(1); g_cpu_sleeps++; last_sleep_ms = millis();
                }
                else taskYIELD();
#else
                taskYIELD();
#endif
            }
        }
         else

        {
            uint32_t cpu_cyc = 0;
            const uint32_t cc0 = Perf_CCount();
            Cpu_RunBurst(2000, &cpu_cyc);
            Es_IrqPoll();
            g_perf.busy_cc += Perf_CCount() - cc0;
            g_perf.bursts++;
            diag_cumulative_cycles += cpu_cyc;
        }
    }
}

#define MALLOC_EXT_LIMIT 256
void setup()
{
#if MALLOC_EXT_LIMIT
  heap_caps_malloc_extmem_enable(MALLOC_EXT_LIMIT);
#endif
  Serial.begin(921600);
  LogOut.begin();
  s_loop_task = xTaskGetCurrentTaskHandle();
  delay(200);
  LogOut.println("[VERSION] ESP32-CoCo3-Pro firmware v" FW_VERSION_SHORT " (" FW_VERSION_DATE ")");
  {
    const esp_reset_reason_t rr = esp_reset_reason();
    const char *why = rr == ESP_RST_POWERON ? "mise sous tension" : rr == ESP_RST_SW ? "redemarrage logiciel" :
                      rr == ESP_RST_PANIC ? "PLANTAGE (exception)" : rr == ESP_RST_INT_WDT ? "PLANTAGE (chien de garde interruptions)" :
                      rr == ESP_RST_TASK_WDT ? "PLANTAGE (chien de garde taches)" : rr == ESP_RST_WDT ? "PLANTAGE (chien de garde)" :
                      rr == ESP_RST_BROWNOUT ? "CHUTE DE TENSION (alimentation)" : rr == ESP_RST_EXT ? "bouton reset" :
                      rr == ESP_RST_DEEPSLEEP ? "reveil" : "inconnue";
    LogOut.printf("[BOOT] cause du demarrage : %s (%d)\n", why, (int)rr);
    if (rr != ESP_RST_POWERON && rr != ESP_RST_SW && rr != ESP_RST_EXT && g_prev_tail)
    {
      if (g_rtc_step == STEP_REBOOT)
      {
        g_boot_after_requested_reboot = true;
        LogOut.println("[BOOT] redemarrage demande, termine par le chien de garde (pas un plantage du CoCo)");
      }
      else LogOut.printf("[BOOT] etape en cours au plantage : %s (%lu)\n", Step_Name(g_rtc_step), (unsigned long)g_rtc_step);
    }
    g_rtc_step = STEP_IDLE;
  }
  {
    uint32_t arm0 = 0, arm1 = 0;
    for (int g = 0; g < 54; g++)
      if (GPIO.pin[g].int_ena)
      {
        if (g < 32) arm0 |= 1u << g; else arm1 |= 1u << (g - 32);
        GPIO.pin[g].int_ena = 0;
      }
    const uint32_t st0 = GPIO.status, st1 = GPIO.status1.val;
    GPIO.status_w1tc = 0xFFFFFFFFu;
    GPIO.status1_w1tc.val = 0x3FFFFFu;
    if (arm0 | arm1 | st0 | st1)
      LogOut.printf("[BOOT] GPIO : interruptions armees %08lx %06lx, en attente %08lx %06lx (coupees)\n",
                    (unsigned long)arm0, (unsigned long)arm1, (unsigned long)st0, (unsigned long)st1);
    gpio_install_isr_service((int)ARDUINO_ISR_FLAG);
  }

  AllocatePSRAMBuffers();
BOOTLOG("[DIAG] Heap interne libre = %u octets\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  {
    void *mem = heap_caps_malloc(sizeof(cpu_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    cpu = mem ? new (mem) cpu_t() : new cpu_t();
    BOOTLOG("[DIAG] objet CPU (%u o) en %s\n", (unsigned)sizeof(cpu_t), mem ? "RAM interne" : "PSRAM");
  }

  mode1 = MODE_COCO_320x240;
  pinMode(LED_PIN_A, OUTPUT);
  pinMode(LED_PIN_K, OUTPUT);
  Machine_Init();
  Led_Disk(false);

#define SERIAL1_TX 41
#define SERIAL1_RX 42
#define SERIAL1_BAUD 115200

  Serial1.setRxBufferSize(2048);
  Serial1.begin(SERIAL1_BAUD, SERIAL_8N1, SERIAL1_RX, SERIAL1_TX);

  g_cpu6309_run = g_cpu6309_sel;
  cpu->set_cpu_6309(g_cpu6309_run);
  LogOut.printf("[CPU] %s\n", g_cpu6309_run ? "HD6309 (mode emulation au reset ; LDMD #1 = natif)" : "MC6809");
  cpu->reset();
  { extern void Cfg_MigrateLegacy(void); Cfg_MigrateLegacy(); }
  { extern void State_InitName(void); State_InitName(); }

  Setup_USB();
  LogOut.printf("[BOOT] Setup_USB() returned\n");
  BootScreen_Init();
  if (BootScreen_Wanted()) { CPU_in_WAIT_STATE = true; sf.cpu_halted = true; }
  Autorun_Init();
  Web_Init();
  Net_Init();
  Fw_BootReport();

  attachInterrupt(digitalPinToInterrupt(Field_Synch_Interrupt_PIN), Field_Synch_Interrupt_Flag, FALLING);
  LogOut.printf("[BOOT] attachInterrupt() done, creating VideoCore task ...\n");
  Serial.flush();

  xTaskCreatePinnedToCore
  (
    VideoCore,
    "SystemCore",
    7168,
    NULL,
    1,
    &s_video_task,
    0
  );
  xTaskCreatePinnedToCore
  (
    CPUCore_Task,
    "CPUCore",
    4096,
    NULL,
    1,
    &s_cpu_task,
    1
  );
  LogOut.printf("[BOOT] setup() end (VideoCore task created)\n");
}

volatile uint32_t g_vid_idle_cc = 0;
#define WAIT_VSYNCH_LOW()  do { const uint32_t w0_ = Perf_CCount(); uint32_t wk_ = 0; \
    while (gpio_get_level(VSYNC_PORT) != 0) { if (gime_video_capture_has_work()) { const uint32_t c0_ = Perf_CCount(); gime_video_capture_drain(); wk_ += Perf_CCount() - c0_; } } \
    g_vid_idle_cc += (Perf_CCount() - w0_) - wk_; } while (0)

static inline bool VGAIs640(void) { return vga->mode.hRes >= 640; }

static void EnsureVGA320(void)
{
  if (VGAIs640()) SetVideoMode(VIDEO_320);
}

volatile uint32_t g_vid_frames = 0, g_vid_render_cc = 0, g_vid_render_max = 0, g_vid_drain_cc = 0;
static inline void VidDrain(void)
{
  const uint32_t c0 = Perf_CCount();
  gime_video_capture_drain();
  g_vid_drain_cc += Perf_CCount() - c0;
}

static void RenderGIMEFrame(void)
{
  const uint32_t rc0 = Perf_CCount();
  static uint8_t s_switch = 0;
  const bool want640 = (gime_video_wanted_width() == 640);
  if (want640 != VGAIs640())
  {
    if (++s_switch >= (want640 ? 8 : 60))
    {
      s_switch = 0;
      SetVideoMode(want640 ? VIDEO_640 : VIDEO_320);
    }
  }
  else s_switch = 0;
  const int w = vga->mode.hRes;
  const int h = vga->mode.vRes;
  VidDrain();
  gime_video_set_vdg_options(g_lowercase_t1, sf.artifacts, g_artifact_swap == 0);
  gime_video_begin_frame(memory, w, h);
  for (int y = 0; y < h; y++)
  {
    gime_video_render_line(y, vga->dmaBuffer->getLineAddr8(y, vga->backBuffer));
    VidDrain();
  }
  const uint32_t rc = Perf_CCount() - rc0;
  g_vid_render_cc += rc;
  if (rc > g_vid_render_max) g_vid_render_max = rc;
  g_vid_frames++;
}

static void Emu_Halt(void)
{
  CPU_in_WAIT_STATE = true;
  sf.cpu_halted = true;
  vTaskDelay(1);
}
static void Emu_Resume(bool wait_state, bool resync)
{
  CPU_in_WAIT_STATE = wait_state;
  if (resync) g_resync_cpu_clock = true;
  sf.cpu_halted = false;
}

void IRAM_ATTR VideoCore(void *pvParameters)
{
  extern void EMULATOR_Help(void);
  extern void State_HotkeyPublic(bool save);
  extern void Menu_ToastClear(void);
  extern bool g_wait_before_menu;
  if (BootScreen_Wanted())
  {
    vTaskDelay(pdMS_TO_TICKS(50));
    EnsureVGA320();
    BootScreen_Run();
    Emu_Resume(false, true);
  }
  for (;;)
  {
    gime_video_capture_drain();
    { const uint32_t d0 = Perf_CCount(); vTaskDelay(1); g_vid_idle_cc += Perf_CCount() - d0; }

    if (g_caps_save_ms && (uint32_t)((uint32_t)(esp_timer_get_time() / 1000) - g_caps_save_ms) > 2000u)
    {
      g_caps_save_ms = 0;
      SaveConfigToSD();
    }
    if (g_req_note)
    {
      g_req_note = false;
      Emu_Halt();
      Note_Input();
      Emu_Resume(false, true);
    }
    if (g_nokbd) NoKbd_Screen();
    if (g_overlay_req)
    {
      g_overlay_req = false;
      Emu_Halt();
      Overlay_Draw();
      Audio_SetPaused(true);
      // 1.1.88 : attente interrompue si le clavier disparaît (message 1 prend la relève)
      for (uint32_t t0 = millis(); !g_nokbd && millis() - t0 < g_overlay_ms; ) vTaskDelay(pdMS_TO_TICKS(20));
      Audio_SetPaused(false);
      Emu_Resume(false, true);
      if (g_nokbd) NoKbd_Screen();
    }
    if (Saver_Due(!sf.cpu_halted))
    {
      const bool was_wait = CPU_in_WAIT_STATE;
      Emu_Halt();
      EnsureVGA320();
      Audio_SetPaused(true);
      Saver_Run();
      Audio_SetPaused(false);
      Emu_Resume(was_wait, true);
      Saver_Touch();
    }
    if (sf.menu_key == 0x43)
    {
      Emu_Halt();
      EnsureVGA320();
      Audio_SetPaused(true);
      EMULATOR_Help();
      Audio_SetPaused(false);
      Emu_Resume(false, false);
      vTaskDelay(200);
    }
    if (sf.menu_key == 0x3E || sf.menu_key == 0x41)
    {
      State_HotkeyPublic(sf.menu_key == 0x3E);
    }
    if (sf.menu_key == MENU_F12)
    {
      g_wait_before_menu = CPU_in_WAIT_STATE;
      Emu_Halt();
      EnsureVGA320();
      Audio_SetPaused(true);
      g_rtc_step = STEP_MENU;
      g_menu_open = true;
      EMULATOR_Menu();
      g_menu_open = false;
      Menu_ToastClear();
      g_rtc_step = STEP_MENU_EXIT;
      Audio_SetPaused(false);
      Emu_Resume(g_wait_before_menu, true);
      vTaskDelay(200);
      g_rtc_step = STEP_IDLE;
    }

    RenderGIMEFrame();
    WAIT_VSYNCH_LOW();
    vga->show();

    if (sf.disk_flush)
    {
      sf.disk_flush = false;
      Led_Disk(true);
      Disk_FlushAll();
      Led_Disk(false);
    }
    if (g_vd_led_off_at && esp_timer_get_time() > g_vd_led_off_at)
    {
      g_vd_led_off_at = 0;
      Led_Disk(false);
    }
    Kbd_Latch();
  }
}

static uint8_t s_art_tab[128];
#define COCO2_GRAPHMODE_G6R_ANY 0xF7
static uint32_t Cart_Load(const char *path, uint8_t *dst)
{
  if (!path || path[0] != '/') return 0;
  File f = SD_MMC.open(path, FILE_READ);
  if (!f) { LogOut.printf("[SLOT] cartouche introuvable : %s\n", path); return 0; }
  const uint32_t fsize = (uint32_t)f.size();
  memset(dst, 0xFF, GIME_CART_ROM_SIZE);
  const uint32_t n = (fsize < GIME_CART_ROM_SIZE) ? fsize : GIME_CART_ROM_SIZE;
  const uint32_t got = (n > 0) ? (uint32_t)f.read(dst, n) : 0;
  f.close();
  if (got == 0 || got != n) { LogOut.printf("[SLOT] lecture impossible : %s\n", path); return 0; }
  uint32_t p2 = 1;
  while (p2 < got) p2 <<= 1;
  for (uint32_t o = p2; o < GIME_CART_ROM_SIZE; o += p2) memcpy(dst + o, dst, p2);
  if (fsize > GIME_CART_ROM_SIZE)
    LogOut.printf("[SLOT] %s : %lu octets, seuls les 32 premiers Ko sont utilises (cartouches a banques : plus tard)\n",
                  path, (unsigned long)fsize);
  return got;
}

static uint32_t Cart_LoadBanked(const char *path, int i)
{
  if (!path || path[0] != '/') return 0;
  File f = SD_MMC.open(path, FILE_READ);
  if (!f) { LogOut.printf("[SLOT] cartouche introuvable : %s\n", path); return 0; }
  uint32_t fsize = (uint32_t)f.size();
  if (fsize > CART_BANKED_MAX) { LogOut.printf("[SLOT] %s : %lu octets, limite a 512 Ko\n", path, (unsigned long)fsize); fsize = CART_BANKED_MAX; }
  uint32_t p2 = 16384;
  while (p2 < fsize) p2 <<= 1;
  if (g_slot_big[i]) { heap_caps_free(g_slot_big[i]); g_slot_big[i] = nullptr; }
  g_slot_big[i] = (uint8_t *)heap_caps_malloc(p2, MALLOC_CAP_SPIRAM);
  if (!g_slot_big[i]) { f.close(); LogOut.printf("[SLOT] PSRAM insuffisante pour %s\n", path); return 0; }
  memset(g_slot_big[i], 0xFF, p2);
  const uint32_t got = fsize ? (uint32_t)f.read(g_slot_big[i], fsize) : 0;
  f.close();
  if (got == 0 || got != fsize) { LogOut.printf("[SLOT] lecture impossible : %s\n", path); return 0; }
  g_slot_bsize[i] = p2;
  g_slot_bank[i] = 0;
  LogOut.printf("[SLOT] slot %d : cartouche a banques, %lu octets (%lu banques de 16 Ko)\n", i + 1, (unsigned long)got, (unsigned long)(p2 / 16384));
  return got;
}

static bool Slot_IsDiskRom(uint8_t i)
{
  const uint8_t *r = (i < MPI_SLOTS && g_slot_rom[i]) ? g_slot_rom[i] : (i == 0 ? cart_rom : nullptr);
  return r && r[0] == 'D' && r[1] == 'K';
}
static void Slot_Text(char *b, size_t n, const SlotConfig &c, int i)
{
  if (c.mode[i] == SLOT_FDC)      snprintf(b, n, "controleur de disquette (Disk BASIC 2.1)");
  else if (SLOT_HAS_ROM(c.mode[i])) snprintf(b, n, "%s %s%s", c.mode[i] == SLOT_O90 ? "Orchestra-90" : (c.mode[i] == SLOT_GMC ? "Game Master Cartridge" : (c.mode[i] == SLOT_CPSG ? "CoCo PSG" : "cartouche")), c.name[i],
                                       (c.mode[i] == SLOT_ROM && !g_slot_big[i] && Slot_IsDiskRom((uint8_t)i)) ? " (ROM de disque DK : lancee par le BASIC, ligne CART inactive)" : (c.autostart[i] ? " (demarrage automatique)" : ""));
  else if (c.mode[i] == SLOT_RS232) snprintf(b, n, "RS-232 Pak (ACIA 6551 $FF68)");
  else if (c.mode[i] == SLOT_SSC) snprintf(b, n, "Speech/Sound Pak (TMS7040 + SP0256-AL2 + AY-3-8913 $FF7D/$FF7E)");
  else                            snprintf(b, n, "vide");
}
void Slots_Report(const char *tag)
{
  char b[320];
  const SlotConfig &c = g_slotcfg_run;
  if (!c.mpi) { Slot_Text(b, sizeof b, c, 0); LogOut.printf("%s port d'extension : %s\n", tag, b);
                if (g_rs_present) { Rs_Report(b, sizeof b); LogOut.printf("%s %s\n", tag, b); } return; }
  LogOut.printf("%s Multi-Pak : commutateur slot %u, $FF7F = $%02X (CTS slot %u, SCS slot %u)\n", tag,
                c.sw + 1, g_mpi_reg, ((g_mpi_reg >> 4) & 3) + 1, (g_mpi_reg & 3) + 1);
  for (int i = 0; i < MPI_SLOTS; i++) { Slot_Text(b, sizeof b, c, i); LogOut.printf("%s   slot %d : %s\n", tag, i + 1, b); }
  if (g_rs_present) { Rs_Report(b, sizeof b); LogOut.printf("%s %s\n", tag, b); }
}

#ifndef RS_CART_TIED
#define RS_CART_TIED 1
#endif
static bool s_rs_irq = false, s_cart_line = false, s_cb1_flag = false;
static bool s_es_irq = false;
static void Cart_Firq(void)
{
  const bool flag = g_cart_clock || s_cb1_flag;
  rom[ROM_FF23] = (uint8_t)((rom[ROM_FF23] & 0x3F) | (flag ? 0x80 : 0x00));
  sf.firq_pin = !(flag && (rom[ROM_FF23] & 0x01));
}
static void Cart_LineUpdate(void)
{
  const bool cts_ok = RS_CART_TIED || !g_slotcfg_run.mpi || (((g_mpi_reg >> 4) & 3) == g_rs_slot);
  const bool act = (g_rs_present && s_rs_irq && cts_ok) || s_es_irq;
  if (act == s_cart_line) return;
  s_cart_line = act;
  gime_set_ext_line(GIME_INT_EI0, act);
  const bool rising_sel = (rom[ROM_FF23] & 0x02) != 0;
  if (act == rising_sel) s_cb1_flag = true;
  Cart_Firq();
#ifndef ESP_PLATFORM
  if (getenv("RSDBG")) fprintf(stderr, "[RSDBG] CART %u, drapeau CB1 %u, $FF23 $%02X, firq_pin %u, PC $%04X\n", act, s_cb1_flag, rom[ROM_FF23], sf.firq_pin, cpu->get_pc());
#endif
}
void Cart_FirqPublic(void) { Cart_Firq(); }
void Es_IrqPoll(void)
{
  const bool w = Es_IrqWanted();
  if (w != s_es_irq) { s_es_irq = w; Cart_LineUpdate(); }
}
void Rs_IrqChanged(bool active)
{
  s_rs_irq = active;
  Cart_LineUpdate();
}
void Cart_Cb1Ack(void)
{
#ifndef ESP_PLATFORM
  if (getenv("RSDBG") && s_cb1_flag) fprintf(stderr, "[RSDBG] lecture $FF22 : drapeau CB1 efface, PC $%04X\n", cpu->get_pc());
#endif
  if (s_cb1_flag) { s_cb1_flag = false; Cart_Firq(); }
}

static void Slots_Apply(void)
{
  const SlotConfig &c = g_slotcfg_run;
  const uint8_t cts = c.mpi ? ((g_mpi_reg >> 4) & 3) : 0;
  const uint8_t scs = c.mpi ? (g_mpi_reg & 3) : 0;
  if (c.mode[cts] == SLOT_CPSG && g_slot_big[cts])
    gime_set_cart_banks8(g_slot_big[cts] + (((uint32_t)(g_cpsg_bank[0] & 0x3F) * 8192u) & (g_slot_bsize[cts] - 1)),
                         g_slot_big[cts] + (((uint32_t)(g_cpsg_bank[1] & 0x3F) * 8192u) & (g_slot_bsize[cts] - 1)));
  else if (g_slot_bsize[cts] && g_slot_big[cts])
    gime_set_cart(g_slot_big[cts] + (((uint32_t)g_slot_bank[cts] * 16384u) & (g_slot_bsize[cts] - 1)), 0x3FFF);
  else
    gime_set_cart(g_slot_rom[cts] ? g_slot_rom[cts] : cart_rom);
  g_ff40_fdc   = (c.mode[scs] == SLOT_FDC);
  g_scs_slot   = scs;
  g_scs_banked = g_slot_bsize[scs] != 0 && c.mode[scs] != SLOT_CPSG;
  g_scs_gmc    = (c.mode[scs] == SLOT_GMC);
  g_scs_cpsg   = (c.mode[scs] == SLOT_CPSG);
  g_cart_clock = SLOT_HAS_ROM(c.mode[cts]) && c.autostart[cts] && !(c.mode[cts] == SLOT_CPSG && (g_cpsg_ctrl & 0x10)) &&
                 !(c.mode[cts] == SLOT_ROM && !g_slot_big[cts] && Slot_IsDiskRom(cts));
  gime_set_cart_clock(g_cart_clock);
  Cart_LineUpdate();
  Cart_Firq();
}
void Cart_BankWrite(uint8_t v)
{
  g_slot_bank[g_scs_slot] = v;
  Slots_Apply();
}
void Gmc_PsgWrite(uint8_t v)
{
#ifndef ESP_PLATFORM
  if (g_psg_hook) g_psg_hook(v);
#endif
  Audio_PsgWrite(g_audio_realtime ? (uint32_t)((uint64_t)esp_timer_get_time() * 14318180ull / 1000000ull) : (uint32_t)g_emu_ticks, v);
}

static inline uint32_t Snd_Stamp(void)
{
  return g_audio_realtime ? (uint32_t)((uint64_t)esp_timer_get_time() * 14318180ull / 1000000ull) : (uint32_t)g_emu_ticks;
}
void Cpsg_Write(uint16_t a, uint8_t v)
{
  switch (a & 0x0F)
  {
    case 0x0A: case 0x0B: g_cpsg_bank[a & 1] = v; Slots_Apply(); break;
    case 0x0D:
      g_cpsg_ctrl = v;
#ifndef ESP_PLATFORM
      if (g_ay_hook) g_ay_hook(0x10, v);
#endif
      Audio_AyWrite(Snd_Stamp(), 0x10, v);
      Slots_Apply();
      break;
    case 0x0E: g_cpsg_latch = v & 0x0F; break;
    case 0x0F:
      g_cpsg_reg[g_cpsg_latch] = v;
#ifndef ESP_PLATFORM
      if (g_ay_hook) g_ay_hook(g_cpsg_latch, v);
#endif
      Audio_AyWrite(Snd_Stamp(), g_cpsg_latch, v);
      break;
    default: break;
  }
}
uint8_t Cpsg_Read(uint16_t a)
{
  switch (a & 0x0F)
  {
    case 0x0A: case 0x0B: return g_cpsg_bank[a & 1];
    case 0x0F: return (g_cpsg_latch >= 14) ? 0xFF : g_cpsg_reg[g_cpsg_latch];
    default: return 0x00;
  }
}

void Mpi_Write(uint8_t v)
{
  g_mpi_reg = v;
  Slots_Apply();
}

// ROM fournies par l'utilisateur, dans /ROMS sur la carte SD. Taille exacte demandee si min == max.
static uint32_t Rom_Read(const char *path, uint8_t *dst, uint32_t min, uint32_t max)
{
  if (!SD_MMC_MountOK || !SD_MMC.exists(path)) return 0;
  File f = SD_MMC.open(path, FILE_READ);
  if (!f) return 0;
  const uint32_t n = (uint32_t)f.size();
  const bool ok = n >= min && n <= max && (uint32_t)f.read(dst, n) == n;
  f.close();
  LogOut.printf("[ROM] %s : %lu octets%s\n", path, (unsigned long)n, ok ? "" : ", REFUSEE (taille ou lecture)");
  return ok ? n : 0;
}

static void Roms_Load(void)
{
  if (SD_MMC_MountOK && !SD_MMC.exists("/ROMS")) SD_MMC.mkdir("/ROMS");
  s_rom_ok = Rom_Read("/ROMS/coco3.rom", rom, 32768, 32768) != 0;
  if (!s_rom_ok) memset(rom, 0, 32768);
  g_slotcfg_run = g_slotcfg;
  SlotConfig &c = g_slotcfg_run;
  const int n = c.mpi ? MPI_SLOTS : 1;
  bool fdc_seen = false;
  for (int i = 0; i < MPI_SLOTS; i++)
  {
    if (!g_slot_rom[i]) { c.mode[i] = SLOT_EMPTY; continue; }
    memset(g_slot_rom[i], 0xFF, GIME_CART_ROM_SIZE);
    if (i >= n) continue;
    g_slot_bsize[i] = 0;
    bool loaded = true;
    if (SLOT_HAS_ROM(c.mode[i]))
    {
      File fz = SD_MMC.open(c.name[i], FILE_READ);
      const uint32_t fsz = fz ? (uint32_t)fz.size() : 0;
      if (fz) fz.close();
      if (c.mode[i] == SLOT_GMC || c.mode[i] == SLOT_CPSG || fsz > GIME_CART_ROM_SIZE) loaded = Cart_LoadBanked(c.name[i], i) != 0;
      else loaded = Cart_Load(c.name[i], g_slot_rom[i]) != 0;
    }
    if (!loaded)
    {
      LogOut.printf("[SLOT] slot %d : cartouche absente%s\n", i + 1, c.mpi ? " : slot vide" : " : retour au controleur de disquette (Disk BASIC)");
      c.mode[i] = c.mpi ? SLOT_EMPTY : SLOT_FDC;
      Overlay_Request("CARTRIDGE NOT FOUND", c.mpi ? "SLOT LEFT EMPTY" : "DISK BASIC LOADED", 4000);
    }
    if (c.mode[i] == SLOT_FDC)
    {
      if (fdc_seen) { c.mode[i] = SLOT_EMPTY; continue; }
      fdc_seen = true;
      if (!Rom_Read("/ROMS/disk21.rom", g_slot_rom[i], 8192, 16384) && !Rom_Read("/ROMS/disk11.rom", g_slot_rom[i], 8192, 16384))
      {
        memset(g_slot_rom[i], 0xFF, GIME_CART_ROM_SIZE);
        Overlay_Request("DISK ROM NOT FOUND", "Copy /ROMS/disk11.rom to the SD card", 8000);
      }
      memcpy(g_slot_rom[i] + 16384, g_slot_rom[i], 16384);
    }
  }
  if (!c.mpi) for (int i = 1; i < MPI_SLOTS; i++) c.mode[i] = SLOT_EMPTY;
  g_o90_present = false;
  for (int i = 0; i < MPI_SLOTS; i++)
  {
    if (c.mode[i] != SLOT_O90) continue;
    if (g_o90_present) c.mode[i] = SLOT_EMPTY; else g_o90_present = true;
  }
  g_gmc_present = false;
  for (int i = 0; i < MPI_SLOTS; i++)
  {
    if (c.mode[i] != SLOT_GMC) continue;
    if (g_gmc_present) c.mode[i] = SLOT_EMPTY; else g_gmc_present = true;
  }
  Audio_PsgEnable(g_gmc_present);
  g_cpsg_present = false;
  for (int i = 0; i < MPI_SLOTS; i++)
  {
    if (c.mode[i] != SLOT_CPSG) continue;
    if (g_cpsg_present) c.mode[i] = SLOT_EMPTY; else g_cpsg_present = true;
  }
  g_cpsg_bank[0] = 0; g_cpsg_bank[1] = 1; g_cpsg_ctrl = 0; g_cpsg_latch = 0;
  memset(g_cpsg_reg, 0, sizeof g_cpsg_reg);
  Audio_AyEnable(g_cpsg_present);
  g_rs_present = false;
  for (int i = 0; i < MPI_SLOTS; i++)
  {
    if (c.mode[i] != SLOT_RS232) continue;
    if (g_rs_present) c.mode[i] = SLOT_EMPTY; else { g_rs_present = true; g_rs_slot = (uint8_t)i; }
  }
  s_rs_irq = false; s_cart_line = false; s_cb1_flag = false;
  Rs_Reset();
  Rs_ApplyLink();
  {
    bool ssc = false;
    for (int i = 0; i < MPI_SLOTS; i++)
    {
      if (c.mode[i] != SLOT_SSC) continue;
      if (ssc) c.mode[i] = SLOT_EMPTY; else ssc = true;
    }
    const uint8_t r = Ssc_Enable(ssc);
    if (ssc) { Ssc_Reset(Es_Now()); if (r) LogOut.printf("[SSC] ROM de la Speech/Sound Pak : erreur %u (/ESP-SOUND/pic-7040-510.bin + sp0256-al2.bin)\n", (unsigned)Ssc_RomState()); }
  }
  Bb_Reset();
  if ((g_rs_present && g_rs_link == RS_LINK_MODEM) || g_bb_mode == BB_MODEM) Modem_Use();
  NetDw_Flush();
  g_mpi_reg = c.mpi ? (uint8_t)((c.sw << 4) | c.sw) : 0;
  Slots_Apply();
  Slots_Report("[SLOT]");
}

#define M_DRQ_BIT_READY 0b00000010

uint8_t Disk_Sides(uint8_t drv); uint8_t Disk_Tracks(uint8_t drv);
uint8_t Disk_Spt(uint8_t drv);   uint8_t Disk_First(uint8_t drv);
bool Disk_ReadSector(uint8_t drv, uint8_t track, uint8_t side, uint8_t sector, uint8_t *buf);
bool Disk_WriteSector(uint8_t drv, uint8_t track, uint8_t side, uint8_t sector, const uint8_t *buf);
#define FDC_END_DELAY     64
#define FDC_TYPE1_DELAY   200
#define FDC_WTRACK_BYTES  6250
#define FDC_LOST_SECTOR   4000
#define FDC_LOST_RADDR    300

enum FdcMode : uint8_t { FDC_IDLE, FDC_READ, FDC_WRITE, FDC_RADDR, FDC_WTRACK };

struct FdcState
{
  uint8_t  dskreg;
  uint8_t  track;
  uint8_t  sector;
  uint8_t  data;
  uint8_t  cmd;
  uint8_t  head;
  uint8_t  err;
  bool     typeI;
  bool     busy, drq, intrq;
  bool     dir_in;
  uint8_t  mode;
  uint16_t remain;
  uint32_t ptr;
  int32_t  end_cd;
  uint8_t  addr[6];
  uint8_t  next_id;
  uint32_t index_cyc;
  int32_t  lost_cd;
  uint8_t  side;
  uint16_t pos;
  uint8_t  buf[256];
  bool     buf_loaded;
};
static FdcState fdc;
static inline void Fdc_AddIndex(uint32_t c) { fdc.index_cyc += c; }
static inline bool Fdc_IsBusy(void) { return fdc.busy; }

static constexpr bool g_nop_batch = true;
static uint32_t Nop_Budget(void)
{
  if (!g_nop_batch || g_gime_div_q8 != 256 || fdc.busy) return 0;
  if ((gime.reg[GIME_INIT1] & 0x20) && gime_raster.timer_count) return 0;
  const uint32_t sh = (sf.cpu_fast) ? 3 : 4;
  const uint32_t used = gime_raster.line_ticks + (g_batch_acc << sh);
  if (used >= GIME_TICKS_PER_LINE) return 0;
  uint32_t b;
  if ((gime_raster.timer_count == 1u || (rom[ROM_FF01] & 0x01)) && !gime_hs_done && used < gime_hs_tick()) b = (gime_hs_tick() - used) >> sh;
  else if ((rom[ROM_FF01] & 0x03) == 0x03 && !gime_hr_done && used < gime_hs_tick() + GIME_HS_RISE_TICKS) b = (gime_hs_tick() + GIME_HS_RISE_TICKS - used) >> sh;
  else if (!gime_ph_done && used < gime_ph_tick()) b = (gime_ph_tick() - used) >> sh;
  else b = (GIME_TICKS_PER_LINE - used) >> sh;
  const uint32_t ll = Lag_Left(g_batch_acc << sh, sh == 3);
  if (ll && ll < b) b = ll;
  return b;
}
static struct NopBudgetInit { NopBudgetInit() { mc6809_nop_budget = Nop_Budget; } } s_nop_budget_init;

static void Fdc_UpdateLines(void)
{
  if (fdc.intrq && (fdc.dskreg & 0x20)) fdc.dskreg &= 0x7F;
  sf.nmi_pin = !(fdc.intrq && (fdc.dskreg & 0x20));
}

static inline bool Fdc_HaltLine(void)
{
  return fdc.busy && (fdc.dskreg & 0x80) && !fdc.drq;
}

static void Fdc_Reset(void)
{
  memset(&fdc, 0, sizeof fdc);
  fdc.typeI = true; fdc.end_cd = -1; fdc.dir_in = true; fdc.sector = 1; fdc.next_id = 1;
  Fdc_UpdateLines();
}

static void Fdc_SelectDrive(void)
{
  g_drvsel.drive = Fdc_DriveOf(fdc.dskreg);
  fdc.side = ((fdc.dskreg & 0x40) && Disk_Sides(g_drvsel.drive) > 1) ? 1 : 0;
}

static void Fdc_ScheduleEnd(int32_t cycles)
{
  fdc.drq = false;
  fdc.busy = true;
  fdc.end_cd = cycles;
}

static void Fdc_Finish(void)
{
  fdc.mode = FDC_IDLE;
  fdc.busy = false;
  fdc.drq = false;
  fdc.intrq = true;
  fdc.end_cd = -1;
  Led_Disk(false);
  Fdc_UpdateLines();
}

static inline __attribute__((always_inline)) void Fdc_Tick(uint16_t c)
{
  fdc.index_cyc += c;
  if (!fdc.busy) return;
  if (fdc.drq)
  {
    fdc.lost_cd -= c;
    if (fdc.lost_cd <= 0) { fdc.err |= 0x04; Fdc_Finish(); return; }
  }
  if (fdc.end_cd >= 0)
  {
    fdc.end_cd -= c;
    if (fdc.end_cd <= 0) Fdc_Finish();
  }
}

uint32_t g_fdc_rnf[4] = {0, 0, 0, 0};
static inline void Fdc_CountRnf(void)
{
  if (g_drvsel.drive < 4) g_fdc_rnf[g_drvsel.drive]++;
}
static bool Fdc_SectorValid(uint8_t s)
{
  const uint8_t d = g_drvsel.drive;
  const uint8_t first = Disk_First(d);
  if (fdc.head >= Disk_Tracks(d) || fdc.side >= Disk_Sides(d) || s < first) return false;
  if (fdc.track != fdc.head) return false;
  return s < first + Disk_Spt(d);
}

static bool Fdc_StartSector(void)
{
  if (fdc.mode == FDC_READ && !Fdc_SectorValid(fdc.sector)) return false;
  fdc.buf_loaded = false;
  fdc.pos = 0;
  fdc.remain = 256;
  fdc.drq = true;
  fdc.busy = true;
  fdc.lost_cd = FDC_LOST_SECTOR;
  return true;
}

static void Fdc_Command(uint8_t v)
{
  Fdc_SelectDrive();
  if ((v & 0xF0) == 0xD0)
  {
    fdc.mode = FDC_IDLE; fdc.busy = false; fdc.drq = false; fdc.end_cd = -1;
    fdc.typeI = true;
    fdc.intrq = (v & 0x0F) != 0;
    Led_Disk(false);
    Fdc_UpdateLines();
    return;
  }
  fdc.cmd = v;
  fdc.intrq = false;
  fdc.err = 0;
  if ((v & 0x80) == 0)
  {
    fdc.typeI = true;
    switch (v & 0xF0)
    {
      case 0x00: fdc.head = 0; fdc.track = 0; break;
      case 0x10: fdc.head = fdc.data; fdc.track = fdc.data; break;
      case 0x20: case 0x30:
        if (fdc.dir_in) fdc.head++; else if (fdc.head) fdc.head--;
        if (v & 0x10) fdc.track = fdc.head;
        break;
      case 0x40: case 0x50:
        fdc.dir_in = true; fdc.head++;
        if (v & 0x10) fdc.track++;
        break;
      default:
        fdc.dir_in = false; if (fdc.head) fdc.head--;
        if ((v & 0x10) && fdc.track) fdc.track--;
        break;
    }
    if ((v & 0x04) && fdc.head >= Disk_Tracks(g_drvsel.drive)) fdc.err = 0x10;
    fdc.mode = FDC_IDLE;
    Fdc_ScheduleEnd(FDC_TYPE1_DELAY);
    Fdc_UpdateLines();
    return;
  }
  fdc.typeI = false;
  Led_Disk(true);
  switch (v & 0xE0)
  {
    case 0x80:
    case 0xA0:
      if (!Fdc_SectorValid(fdc.sector))
      {
        fdc.err = 0x10;
        Fdc_CountRnf();
        fdc.mode = FDC_IDLE;
        Fdc_ScheduleEnd(FDC_END_DELAY);
        break;
      }
      fdc.mode = ((v & 0xE0) == 0x80) ? FDC_READ : FDC_WRITE;
      if (!Fdc_StartSector())
      {
        fdc.err = 0x10;
        Fdc_CountRnf();
        fdc.mode = FDC_IDLE;
        Fdc_ScheduleEnd(FDC_END_DELAY);
      }
      break;
    case 0xC0:
    {
      const uint8_t spt = Disk_Spt(g_drvsel.drive), first = Disk_First(g_drvsel.drive);
      if (fdc.next_id < first || fdc.next_id >= first + spt) fdc.next_id = first;
      uint8_t id = fdc.next_id;
      fdc.next_id = (uint8_t)(first + ((id - first + 1) % spt));
      fdc.addr[0] = fdc.head; fdc.addr[1] = fdc.side; fdc.addr[2] = id; fdc.addr[3] = 1;
      fdc.addr[4] = 0; fdc.addr[5] = 0;
      fdc.mode = FDC_RADDR; fdc.remain = 6; fdc.drq = true; fdc.busy = true;
      fdc.lost_cd = FDC_LOST_RADDR;
      break;
    }
    default:
      if ((v & 0xF0) == 0xF0 && fdc.head < Disk_Tracks(g_drvsel.drive) &&
          fdc.side < Disk_Sides(g_drvsel.drive))
      {
        const uint8_t spt = Disk_Spt(g_drvsel.drive), first = Disk_First(g_drvsel.drive);
        memset(fdc.buf, 0xFF, 256);
        for (uint8_t k = 0; k < spt; k++) Disk_WriteSector(g_drvsel.drive, fdc.head, fdc.side, first + k, fdc.buf);
        fdc.mode = FDC_WTRACK; fdc.remain = FDC_WTRACK_BYTES; fdc.drq = true; fdc.busy = true;
        fdc.lost_cd = FDC_LOST_SECTOR;
      }
      else
      {
        fdc.mode = FDC_IDLE;
        Fdc_ScheduleEnd(FDC_END_DELAY);
      }
      break;
  }
  Fdc_UpdateLines();
}

static uint8_t Fdc_Status(void)
{
  uint8_t s = fdc.err;
  if (fdc.busy) s |= 0x01;
  if (fdc.typeI)
  {
    if (fdc.head == 0) s |= 0x04;
    if ((fdc.index_cyc % 178977u) < 2000u) s |= 0x02;
    s |= 0x20;
  }
  else if (fdc.drq) s |= 0x02;
  return s;
}

static void Fdc_Read(uint16_t a)
{
  switch (a)
  {
    case 0xFF48:
      rom[ROM_FF48] = Fdc_Status();
      if (fdc.intrq) { fdc.intrq = false; Fdc_UpdateLines(); }
      break;
    case 0xFF49: rom[ROM_FF49] = fdc.track;  break;
    case 0xFF4A: rom[ROM_FF4A] = fdc.sector; break;
    case 0xFF4B:
      if (fdc.mode == FDC_READ && fdc.drq)
      {
        if (!fdc.buf_loaded)
        {
          Fdc_SelectDrive();
          if (!Disk_ReadSector(g_drvsel.drive, fdc.head, fdc.side, fdc.sector, fdc.buf))
          {
            fdc.err = 0x10;
            Fdc_CountRnf();
            Fdc_ScheduleEnd(FDC_END_DELAY);
            rom[ROM_FF4B] = fdc.data;
            break;
          }
          fdc.buf_loaded = true;
        }
        fdc.data = fdc.buf[fdc.pos++];
        fdc.lost_cd = FDC_LOST_SECTOR;
        if (--fdc.remain == 0)
        {
          if ((fdc.cmd & 0x10) && Fdc_SectorValid(fdc.sector + 1))
          {
            fdc.sector++;
            if (!Fdc_StartSector()) { fdc.err = 0x10; Fdc_ScheduleEnd(FDC_END_DELAY); }
          }
          else
          {
            if (fdc.cmd & 0x10) { fdc.sector++; fdc.err = 0x10; }
            Fdc_ScheduleEnd(FDC_END_DELAY);
          }
        }
      }
      else if (fdc.mode == FDC_RADDR && fdc.drq)
      {
        fdc.data = fdc.addr[6 - fdc.remain];
        if (--fdc.remain == 0)
        {
          fdc.sector = fdc.addr[0];
          Fdc_ScheduleEnd(FDC_END_DELAY);
        }
      }
      rom[ROM_FF4B] = fdc.data;
      break;
    default:
      rom[ROM_FF40] = fdc.dskreg;
      break;
  }
}

static void Fdc_Write(uint16_t a, uint8_t v)
{
  switch (a)
  {
    case 0xFF40:
      fdc.dskreg = v;
      rom[ROM_FF40] = v;
      Fdc_SelectDrive();
      Fdc_UpdateLines();
      break;
    case 0xFF48: Fdc_Command(v); break;
    case 0xFF49: fdc.track = v;  break;
    case 0xFF4A: fdc.sector = v; break;
    case 0xFF4B:
      fdc.data = v;
      if (fdc.mode == FDC_WRITE && fdc.drq)
      {
        fdc.buf[fdc.pos++] = v;
        fdc.lost_cd = FDC_LOST_SECTOR;
        if (--fdc.remain == 0)
        {
          Fdc_SelectDrive();
          if (!Disk_WriteSector(g_drvsel.drive, fdc.head, fdc.side, fdc.sector, fdc.buf))
          {
            fdc.err = 0x10;
            Fdc_ScheduleEnd(FDC_END_DELAY);
          }
          else if ((fdc.cmd & 0x10) && Fdc_SectorValid(fdc.sector + 1))
          {
            fdc.sector++;
            Fdc_StartSector();
          }
          else
          {
            Fdc_ScheduleEnd(FDC_END_DELAY);
          }
        }
      }
      else if (fdc.mode == FDC_WTRACK && fdc.drq)
      {
        fdc.lost_cd = FDC_LOST_SECTOR;
        if (--fdc.remain == 0) Fdc_ScheduleEnd(FDC_END_DELAY);
      }
      break;
  }
}

// Port A du PIA 0 ($FF00) : bits 0-6 = lignes du clavier dans les colonnes que $FF02 met à 0.
static void Kbd_Scan(uint8_t columns)
{
  uint8_t pa = rom[ROM_FF00] | 0x7F;
  if (Joy_Buttons() != 3 || sf.kbd_hold)
  {
    sf.kbd_hold = false;
    pa = 0x7F;
  }
  else
  {
    const uint8_t low = (uint8_t)~columns & g_pia_ddr[1];
    uint8_t down = 0;
    for (uint8_t c = 0; c < 8; c++) if (low >> c & 1) down |= s_kbd_col[c];
    if (down) pa = 0x7F & (uint8_t)~down;
  }
  rom[ROM_FF00] = pa;
}

// Lecture de $FF00 : clavier, boutons des manettes (bits 0-3) et comparateur (bit 7).
static CC3_HOT void Pia0_ReadA(void)
{
  rom[ROM_FF01] &= 0x7F;
  PIA0_UpdateIRQ();
  Kbd_Scan(rom[ROM_FF02]);
  uint8_t pa = rom[ROM_FF00] & 0x7F;
  const uint8_t up = Joy_Buttons();
  if (!(up & 1)) { pa &= (uint8_t)~0x01; sf.kbd_hold = true; }
  if (!(up & 2)) pa &= (uint8_t)~0x02;
  if (USB_DEV_CONTROL.JOY1_BUTT2 == 0) pa &= (uint8_t)~0x04;
  if (USB_DEV_CONTROL.JOY2_BUTT2 == 0) pa &= (uint8_t)~0x08;
  const uint8_t sel = (uint8_t)((rom[ROM_FF03] >> 2 & 2) | (rom[ROM_FF01] >> 3 & 1));
  bool above;
  if (!Mouse_Comparator(sel, &above)) above = Joy_Axis(sel) > (Pia1A_Out() & 0xFC);
  rom[ROM_FF00] = above ? pa | 0x80 : pa;
#if CC3_DEV_TRACES
  if (g_kbd_trace && ((uint8_t)~rom[ROM_FF02] & g_pia_ddr[1] & 0x80))
  {
    s_k_col7_rd++;
    if (!(rom[ROM_FF00] & 0x40)) s_k_row6_lo++;
    if (Joy_Buttons() != 3) s_k_btn_block++;
  }
#endif
}

// Prépare l'octet que le CPU va lire dans la page $FFxx.
static CC3_HOT void Io_Read(uint16_t address)
{
  if (address == 0xFF00) Pia0_ReadA();
  else if (address == 0xFF02)
  {
    // Lecture dans le cycle même du front de synchro verticale : le drapeau reste levé.
    const bool same_cycle = sf.cpu_fast && g_gime_div_q8 == 256 && (rom[ROM_FF03] & 0x80) && (uint32_t)(gime_abs - s_fs_flag_t) < 8u;
    if (!same_cycle) rom[ROM_FF03] &= 0x7F;
    PIA0_UpdateIRQ();
  }
  else if (address == 0xFF22) { extern void Cart_Cb1Ack(void); Cart_Cb1Ack(); }
  else if (address == 0xFF40 || (address >= 0xFF48 && address <= 0xFF4B)) Fdc_Read(address);
}

// Lecteur choisi par $FF40 : bits 0, 1, 2 et 6 ; le plus bas l'emporte.
static uint8_t Fdc_DriveOf(uint8_t dskreg)
{
  static const uint8_t k_bit[4] = { 0x01, 0x02, 0x04, 0x40 };
  for (uint8_t d = 0; d < 4; d++) if (dskreg & k_bit[d]) return d;
  return 0;
}

bool SaveConfigToSD(void);
bool SaveJoystickConfigToSD(void);
void Cfg_MigrateLegacy(void)
{
  if (!s_cfg_legacy_used) return;
  s_cfg_legacy_used = false;
  const bool okc = SaveConfigToSD();
  const bool okj = SD_MMC.exists(CFG_DIR "/joyconfig.cfg") || SaveJoystickConfigToSD();
  static const char *k_old[6] = { CFG_DIR "/config.ccc", CFG_DIR "/config.ccc.bak", "/config.ccc",
                                  CFG_DIR "/joyconfig.ccc", CFG_DIR "/joyconfig.ccc.bak", "/joyconfig.ccc" };
  for (int i = 0; i < 6; i++)
  {
    if (!(i < 3 ? okc : okj)) continue;
    if (SD_MMC.exists(k_old[i]) && SD_MMC.remove(k_old[i])) LogOut.printf("[CONFIG] ancien fichier %s efface\n", k_old[i]);
  }
}

static void Config_Load(void)
{
  Sd_Report();
  if (LoadConfigFromSD()) Cfg_Backup("config.cfg");
  if (LoadJoystickConfigFromSD()) Cfg_Backup("joyconfig.cfg");
  { extern void UsbDev_LoadPublic(void); UsbDev_LoadPublic(); }

  for (auto &name : Disk_Drive.Name_Disk) name[255] = 0;
}

// $FF20, donnée ou direction : sortie série, convertisseur 6 bits (son, manettes, cassette).
static CC3_HOT void Pia1_PortAChanged(void)
{
  const uint8_t out = Pia1A_Out();
  Bb_Write(rom[ROM_FF20], g_pia_ddr[3]);
  Mouse_DacWrite(out);
  if (Cas_MotorOn()) Cas_DacWrite(out & 0xFC, (uint32_t)g_emu_ticks);
  UpdateSoundOutput();
}

static CC3_HOT void Io_Write(uint16_t address, uint8_t value)
{
  // SAM : une paire d'adresses par bit, la paire remet le bit à 0 ou le met à 1. V0-V2 puis F0-F6.
  if (address >= 0xFFC0 && address <= 0xFFD3)
  {
    const uint8_t n = (uint8_t)((address - 0xFFC0) >> 1);
    uint8_t &reg = n < 3 ? sf.vdg_mode : sf.vdg_page;
    const uint8_t bit = (uint8_t)(1u << (n < 3 ? n : n - 3));
    reg = (address & 1) ? reg | bit : reg & (uint8_t)~bit;
    return;
  }

  // Ports des PIA quand le bit 2 du registre de contrôle est à 0 : registre de direction.
  if ((address & 0xFFDD) == 0xFF00 && !(rom[address + 1 - ROM_OFFSET] & 0x04))
  {
    switch (address)
    {
      case 0xFF00: g_pia_ddr[0] = value; break;
      case 0xFF02: g_pia_ddr[1] = value; break;
      case 0xFF22: g_pia_ddr[2] = value; break;
      case 0xFF20: g_pia_ddr[3] = value; Pia1_PortAChanged(); break;
    }
    return;
  }

  switch (address)
  {
    case 0xFF01:
      rom[ROM_FF01] = (rom[ROM_FF01] & 0xC0) | (value & 0x3F);
      PIA0_UpdateIRQ();
      Mouse_MuxChanged();
      break;
    case 0xFF02:
      Kbd_Scan(value);
      rom[ROM_FF02] = value;
      GIME_PollKeyboardLine();
      break;
    case 0xFF03:
      rom[ROM_FF03] = (rom[ROM_FF03] & 0xC0) | (value & 0x3F);
      Mouse_MuxChanged();
      if (g_pia_sync_emulated) PIA0_UpdateIRQ();
      break;
    case 0xFF20:
      rom[ROM_FF20] = value;
      Pia1_PortAChanged();
      break;
    case 0xFF21:
      rom[ROM_FF21] = (rom[ROM_FF21] & 0xC0) | (value & 0x3F);
      Cas_Motor((value & 0x38) == 0x38, (uint32_t)g_emu_ticks);
      break;
    case 0xFF22:
      rom[ROM_FF22] = value;
      sf.vdg_mode = (sf.vdg_mode & 0x07) | (value & 0xF8);
      gime_vdg_mode_write();
      UpdateSoundOutput();
      break;
    case 0xFF23:
      rom[ROM_FF23] = value & 0x3F;
      { extern void Cart_FirqPublic(void); Cart_FirqPublic(); }
      UpdateSoundOutput();
      break;
    case 0xFF40: case 0xFF48: case 0xFF49: case 0xFF4A: case 0xFF4B:
      Fdc_Write(address, value);
      break;
    case 0xFFD8:
      if (sf.cpu_fast && g_gime_div_q8 == 256 && ((gime_abs + (gime_is_1987() ? 0u : 8u)) & 8u))
      {
        gime_tick(1, true);
        g_emu_ticks += 8;
        g_bb_ticks += 8;
      }
      sf.cpu_fast = false;
      Oc_UpdateDivider();
      break;
    case 0xFFD9:
      sf.cpu_fast = true;
      Oc_UpdateDivider();
      break;
    case 0xFFDE: gime_set_ty(false); break;
    case 0xFFDF: gime_set_ty(true);  break;
  }
}

static void Kbd_Latch(void)
{
  for (uint8_t c = 0; c < 8; c++)
  {
    const uint8_t rows = USB_DEV_CONTROL.USB_CoCo_Key_Array[c] & 0x7F;
    if (s_kbd_col[c] != rows) s_kbd_col[c] = rows;
  }
}

// Trait de (x0, y0) à (x1, y1), extrémités comprises.
void Draw_Line(int x0, int y0, int x1, int y1, int color)
{
  const int dx = x1 - x0, dy = y1 - y0;
  const int n = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
  vga->dot(x0, y0, color);
  for (int i = 1; i <= n; i++) vga->dot(x0 + dx * i / n, y0 + dy * i / n, color);
}

uint8_t HID_ModifierByte = 0;
static uint8_t HID_KeysHeld[5] = {0, 0, 0, 0, 0};

// Cinq touches tenues au plus, comme dans un rapport USB ; la place d'une touche relâchée est réutilisée.
static void Key_Held(uint8_t code, bool down)
{
  uint8_t *place = nullptr;
  for (uint8_t &k : HID_KeysHeld)
  {
    if (k == code) { if (down) return; k = 0; }
    else if (!k && !place) place = &k;
  }
  if (down && place) *place = code;
}
static void Keys_Update(void)
{
  uint8_t report[8] = { HID_ModifierByte };
  memcpy(report + 2, HID_KeysHeld, sizeof HID_KeysHeld);
  UpdateKeyMap(report);
}

static uint8_t s_kbd_addr = 0;
static void my_USB_KeyboardCB(const EspUsbHostKeyboardEvent &event)
{
  s_kbd_addr = event.address;
  g_input_events++;
  if (event.pressed && event.keycode != 0) Autorun_UserKey();

  if (event.keycode != 0) Key_Held(event.keycode, event.pressed);
  Keys_Update();
}

static void my_USB_KeyboardStateCB(const EspUsbHostKeyboardState &state)
{
  if (state.modifiers == HID_ModifierByte) return;
  s_kbd_addr = state.address;
  HID_ModifierByte = state.modifiers;
  g_input_events++;
  Keys_Update();
}

static inline bool Joy_PortAuto(uint8_t s)
{
  return !(g_kbjoy_port & (1u << s)) && !((Mouse_Mask() >> s) & 1) && !JoystickCfg[s].configured;
}
static uint8_t AssignJoystickAddress(uint8_t address)
{
  if (Joy_PortAuto(0) && (USB_JOY1_ADDRESS == 0 || USB_JOY1_ADDRESS == address)) { USB_JOY1_ADDRESS = address; return 1; }
  if (Joy_PortAuto(1) && (USB_JOY2_ADDRESS == 0 || USB_JOY2_ADDRESS == address)) { USB_JOY2_ADDRESS = address; return 2; }
  return 0;
}

static void ApplyJoystickReport(const JoystickDeviceConfig &cfg, const EspUsbHostHIDInput &input, uint8_t usbNum)
{
  if (usbNum == 0) return;
  if (cfg.xByte >= input.length || cfg.yByte >= input.length ||
      cfg.fire1Byte >= input.length || cfg.fire2Byte >= input.length)
  {
    return;
  }

  uint8_t xVal = input.data[cfg.xByte];
  uint8_t yVal = input.data[cfg.yByte];
  if (cfg.mode & JOY_MODE_HAT)
  {
    // 1.1.89 : D-pad « hat » : 0 haut, 1 haut-droite, 2 droite ... 7 haut-gauche, 8-15 repos
    static const uint8_t k_hx[8] = { 128, 255, 255, 255, 128, 0, 0, 0 };
    static const uint8_t k_hy[8] = { 0, 0, 128, 255, 255, 255, 128, 0 };
    const uint8_t d = input.data[cfg.xByte] & 0x0F;
    xVal = d < 8 ? k_hx[d] : 128;
    yVal = d < 8 ? k_hy[d] : 128;
  }
  else
  {
    if (cfg.xInvert) xVal = 0xFF - xVal;
    if (cfg.yInvert) yVal = 0xFF - yVal;
  }

  uint8_t Data[5] = {0};
  Data[0] = xVal;
  Data[1] = yVal;
  if (input.data[cfg.fire1Byte] & cfg.fire1Mask) Data[4] |= 0x10;
  if (input.data[cfg.fire2Byte] & cfg.fire2Mask) Data[4] |= 0x20;

  UpdateJoyMap(Data, usbNum);
}

#define HID_TRACK_MAX 8
#define HID_TRACK_MAX_BYTES 16
static inline uint8_t Joy_Key(uint8_t addr, uint8_t iface)
{
  return iface == 0 ? addr : (uint8_t)(0x80 | ((addr & 0x1F) << 2) | (iface & 3));
}
static inline bool Joy_IfaceOk(const JoystickDeviceConfig &c, uint8_t iface)
{
  const uint8_t n = (uint8_t)(c.mode >> 4);
  return n == 0 || (uint8_t)(n - 1) == iface;
}
struct HidTrackedDevice
{
  bool present;
  uint8_t address;
  uint8_t real;
  uint16_t vid, pid;
  uint8_t subclass;
  uint8_t length;
  uint8_t data[HID_TRACK_MAX_BYTES];
  uint8_t lastChangedByte;
};
static HidTrackedDevice HidTracked[HID_TRACK_MAX] = {};

uint8_t JoyWizard_GetDeviceCount(void)
{
  uint8_t n = 0;
  for (uint8_t i = 0; i != HID_TRACK_MAX; i++)
    if (HidTracked[i].present && HidTracked[i].subclass != 0x01) n++;
  return n;
}

bool JoyWizard_GetDeviceInfo(uint8_t index, uint16_t &vid, uint16_t &pid, uint8_t &address)
{
  uint8_t n = 0;
  for (uint8_t i = 0; i != HID_TRACK_MAX; i++)
  {
    if (HidTracked[i].present && HidTracked[i].subclass != 0x01)
    {
      if (n == index)
      {
        vid = HidTracked[i].vid;
        pid = HidTracked[i].pid;
        address = HidTracked[i].address;
        return true;
      }
      n++;
    }
  }
  return false;
}

bool JoyWizard_GetSnapshot(uint8_t address, uint8_t *outData, uint8_t *outLen, uint8_t *outChangedByte)
{
  for (uint8_t i = 0; i != HID_TRACK_MAX; i++)
  {
    if (HidTracked[i].present && HidTracked[i].address == address)
    {
      memcpy(outData, HidTracked[i].data, HidTracked[i].length);
      *outLen = HidTracked[i].length;
      *outChangedByte = HidTracked[i].lastChangedByte;
      return true;
    }
  }
  return false;
}

void JoyWizard_ResetChangeDetector(uint8_t address)
{
  for (uint8_t i = 0; i != HID_TRACK_MAX; i++)
    if (HidTracked[i].present && HidTracked[i].address == address)
      HidTracked[i].lastChangedByte = 0xFF;
}

static void my_USB_DeviceDisconnectedCB(const EspUsbHostDeviceInfo &device)
{
  LogOut.printf("[USB] *** DEVICE DISCONNECTED *** addr=%u vid=0x%04x pid=0x%04x\n", device.address, device.vid, device.pid);
  if (device.address && device.address == s_kbd_addr)
  {
    memset(HID_KeysHeld, 0, sizeof HID_KeysHeld);
    HID_ModifierByte = 0;
    uint8_t none[8] = { 0 };
    UpdateKeyMap(none);
    s_kbd_addr = 0;
  }
  if (device.address == USB_JOY1_ADDRESS && !(g_kbjoy_port & 1) && !(Mouse_Mask() & 1))
  { USB_DEV_CONTROL.JOY1_X_AXIS = 128; USB_DEV_CONTROL.JOY1_Y_AXIS = 128; USB_DEV_CONTROL.JOY1_BUTT1 = 1; USB_DEV_CONTROL.JOY1_BUTT2 = 1; }
  if (device.address == USB_JOY2_ADDRESS && !(g_kbjoy_port & 2) && !(Mouse_Mask() & 2))
  { USB_DEV_CONTROL.JOY2_X_AXIS = 128; USB_DEV_CONTROL.JOY2_Y_AXIS = 128; USB_DEV_CONTROL.JOY2_BUTT1 = 1; USB_DEV_CONTROL.JOY2_BUTT2 = 1; }
  if (device.address == USB_JOY1_ADDRESS) USB_JOY1_ADDRESS = 0;
  if (device.address == USB_JOY2_ADDRESS) USB_JOY2_ADDRESS = 0;

  for (uint8_t i = 0; i != HID_TRACK_MAX; i++)
    if (HidTracked[i].present && HidTracked[i].real == device.address)
      HidTracked[i].present = false;
}

static volatile uint32_t s_usb_last_conn_ms = 0;
bool Usb_BootSettled(void)
{
  const uint32_t now = millis();
  if (now > 15000u) return true;
  if (now < 2000u) return false;
  const uint32_t last = s_usb_last_conn_ms;
  if (!last) return now > 6000u;
  return now - last > 3000u;
}
static void my_USB_DeviceConnectedCB(const EspUsbHostDeviceInfo &device)
{
  s_usb_last_conn_ms = millis() | 1u;
  uint32_t f, l, m; Mem_DmaStats(f, l, m);
  LogOut.printf("[USB] *** DEVICE CONNECTED *** addr=%u vid=0x%04x pid=0x%04x ; RAM interne DMA libre %lu o (bloc %lu o, minimum %lu o)\n",
         device.address, device.vid, device.pid, (unsigned long)f, (unsigned long)l, (unsigned long)m);
  extern bool g_lowercase_t1;
  if (g_lowercase_t1 && UsbHost)
  {
    EspUsbHostInterfaceInfo itf[8];
    const size_t ni = UsbHost->getInterfaces(device.address, itf, 8);
    for (size_t k = 0; k < ni && k < 8; k++)
    {
      if (itf[k].claimed && itf[k].interfaceClass == 3 && itf[k].interfaceSubClass == 1 && itf[k].interfaceProtocol == 1)
      {
        UsbHost->setKeyboardLeds(false, g_pc_caps, false, device.address);
        break;
      }
    }
  }
}

static bool Mouse_FromRaw(uint8_t address, uint8_t iface, const uint8_t *d, size_t len);
static void my_USB_HIDInputCB(const EspUsbHostHIDInput &input)
{
  if (input.protocol == 2 && g_mouse_mode != 0)
  {
    Mouse_FromRaw(input.address, input.interfaceNumber, input.data, input.length);
    return;
  }
  {
    bool anyMatched = false;
    for (uint8_t s = 0; s != 2; s++)
    {
      if (JoystickCfg[s].configured && JoystickCfg[s].vid == input.vid && JoystickCfg[s].pid == input.pid &&
          Joy_IfaceOk(JoystickCfg[s], input.interfaceNumber) &&
          !(g_kbjoy_port & (1u << s)) && !((Mouse_Mask() >> s) & 1))
      {
        anyMatched = true;
        uint8_t usbNum = (s == JOY_SLOT_RIGHT) ? 1 : 2;
        ApplyJoystickReport(JoystickCfg[s], input, usbNum);
      }
    }

    if (!anyMatched && input.protocol == 0xFF && (input.subclass == 0x47 || input.subclass == 0x5D) && input.length >= 8)
    {
      anyMatched = true;
      static uint8_t s_xbox_logged = 0;
      if (s_xbox_logged != input.address)
      {
        s_xbox_logged = input.address;
        LogOut.printf("[JOY] manette Xbox %s (%04x:%04x, adresse %u) : stick gauche ou croix = manette, A = tir 1, B = tir 2\n",
                      input.subclass == 0x47 ? "One / Series" : "360", input.vid, input.pid, input.address);
      }
      const uint8_t usbNum = AssignJoystickAddress(input.address);
      if (usbNum != 0)
      {
        JoystickDeviceConfig tmp = {};
        tmp.xByte = 0; tmp.yByte = 1;
        tmp.fire1Byte = 2; tmp.fire1Mask = 0x01;
        tmp.fire2Byte = 2; tmp.fire2Mask = 0x02;
        ApplyJoystickReport(tmp, input, usbNum);
      }
    }

    if (!anyMatched)
    {
      for (uint8_t b = 0; b != JOYSTICK_BUILTIN_COUNT; b++)
      {
        if (input.vid == JoystickBuiltins[b].vid && input.pid == JoystickBuiltins[b].pid && input.length >= 6)
        {
          uint8_t usbNum = AssignJoystickAddress(input.address);
          if (usbNum != 0)
          {
            JoystickDeviceConfig tmp = {};
            tmp.xByte = JoystickBuiltins[b].xByte;
            tmp.yByte = JoystickBuiltins[b].yByte;
            tmp.fire1Byte = JoystickBuiltins[b].btnByte;
            tmp.fire1Mask = JoystickBuiltins[b].fire1Mask;
            tmp.fire2Byte = JoystickBuiltins[b].btnByte;
            tmp.fire2Mask = JoystickBuiltins[b].fire2Mask;
            ApplyJoystickReport(tmp, input, usbNum);
          }
          break;
        }
      }
    }
  }

  {
    HidTrackedDevice *t = nullptr;
    for (uint8_t i = 0; i != HID_TRACK_MAX; i++)
    {
      if (HidTracked[i].present && HidTracked[i].address == Joy_Key(input.address, input.interfaceNumber)) { t = &HidTracked[i]; break; }
    }
    if (t == nullptr)
    {
      for (uint8_t i = 0; i != HID_TRACK_MAX; i++)
      {
        if (!HidTracked[i].present)
        {
          t = &HidTracked[i];
          t->present = true;
          t->address = Joy_Key(input.address, input.interfaceNumber);
          t->real = input.address;
          t->vid = input.vid;
          t->pid = input.pid;
          t->subclass = input.subclass;
          t->length = 0;
          t->lastChangedByte = 0xFF;
          memset(t->data, 0, sizeof(t->data));
          break;
        }
      }
    }
    if (t != nullptr)
    {
      uint8_t tlen = (input.length < sizeof(t->data)) ? input.length : sizeof(t->data);

      #define HID_CHANGE_DETECT_MAX_BYTE 14
      uint8_t detectLen = (tlen < HID_CHANGE_DETECT_MAX_BYTE) ? tlen : HID_CHANGE_DETECT_MAX_BYTE;
      for (uint8_t i = 0; i != detectLen; i++)
      {
        if (t->data[i] != input.data[i])
        {
          t->lastChangedByte = i;
        }
      }
      t->length = tlen;
      memcpy(t->data, input.data, tlen);
    }
  }
}

static char s_cart_last[4][256];
static bool s_cart_last_dirty = false, s_cart_last_loaded = false;
static int CartLast_Index(uint8_t mode) { return mode == SLOT_ROM ? 0 : mode == SLOT_O90 ? 1 : mode == SLOT_GMC ? 2 : mode == SLOT_CPSG ? 3 : -1; }
static void CartLast_Load(void)
{
  if (s_cart_last_loaded) return;
  s_cart_last_loaded = true;
  memset(s_cart_last, 0, sizeof s_cart_last);
  File f = Cfg_OpenRead("cartlast.cfg", "cartlast.ccc");
  if (f) { if (f.read((uint8_t *)s_cart_last, sizeof s_cart_last) != sizeof s_cart_last) memset(s_cart_last, 0, sizeof s_cart_last); f.close(); }
  for (int i = 0; i < MPI_SLOTS; i++)
  {
    const int k = CartLast_Index(g_slotcfg.mode[i]);
    if (k >= 0 && !s_cart_last[k][0] && g_slotcfg.name[i][0]) snprintf(s_cart_last[k], 256, "%s", g_slotcfg.name[i]);
  }
}
const char *CartLast_Get(uint8_t mode)
{
  CartLast_Load();
  const int k = CartLast_Index(mode);
  return k >= 0 ? s_cart_last[k] : "";
}
void CartLast_Remember(uint8_t mode, const char *path)
{
  CartLast_Load();
  const int k = CartLast_Index(mode);
  if (k < 0 || !path || strcmp(s_cart_last[k], path) == 0) return;
  snprintf(s_cart_last[k], 256, "%s", path);
  s_cart_last_dirty = true;
}

struct UsbSeenRec
{
  uint8_t  used, type, pad, set;
  uint8_t  autok, rsv[3];
  uint16_t vid, pid;
  uint32_t seq;
  char     name[26];
  uint8_t  rsv2[2];
  JoystickDeviceConfig map;
};
#define USEEN_MAX     16
#define USEEN_OFFLINE 8
struct UsbSeenFile
{
  char       magic[4];
  uint32_t   seq;
  uint16_t   kvid, kpid;
  uint8_t    kset, rsv[3];
  char       kname[26];
  uint8_t    rsv2[2];
  UsbSeenRec rec[USEEN_MAX];
};
static UsbSeenFile s_us = {};
static bool s_us_dirty = false;
static bool s_joy_dirty = false;
static uint32_t s_us_online[USEEN_MAX / 32 + 1] = {};

struct UsbOnlineDev { uint8_t type, pad, npads, key, autok, nochan; uint16_t vid, pid; char name[26]; };

static bool Usb_IsBuiltinPad(uint16_t vid, uint16_t pid)
{
  for (uint8_t b = 0; b != JOYSTICK_BUILTIN_COUNT; b++)
    if (JoystickBuiltins[b].vid == vid && JoystickBuiltins[b].pid == pid) return true;
  return false;
}

static int Usb_ScanOnline(UsbOnlineDev *o, int max)
{
  int k = 0;
  if (!UsbHost) return 0;
  EspUsbHostDeviceInfo dev[8];
  const size_t nd = UsbHost->getDevices(dev, 8);
  for (size_t i = 0; i < nd && i < 8; i++)
  {
    if (dev[i].isHub) continue;
    char nm[26];
    const char *pr = dev[i].product, *mf = dev[i].manufacturer;
    if (pr && pr[0]) snprintf(nm, sizeof nm, "%s", pr);
    else if (mf && mf[0]) snprintf(nm, sizeof nm, "%s", mf);
    else snprintf(nm, sizeof nm, "%04X:%04X", dev[i].vid, dev[i].pid);
    for (char *c = nm; *c; c++) { if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32); else if ((uint8_t)*c < 32 || (uint8_t)*c > 126) *c = ' '; }
    {
      char *b = nm; while (*b == ' ') b++;
      memmove(nm, b, strlen(b) + 1);
      for (size_t L = strlen(nm); L && nm[L - 1] == ' '; L--) nm[L - 1] = 0;
      if (!nm[0]) snprintf(nm, sizeof nm, "%04X:%04X", dev[i].vid, dev[i].pid);
    }
    EspUsbHostInterfaceInfo itf[8];
    const size_t ni = UsbHost->getInterfaces(dev[i].address, itf, 8);
    const uint8_t drain = UsbHost->cocoDrainMask(dev[i].address);
    bool kb = false, ms = false;
    bool msNc = false; uint8_t padNc[4]; uint8_t nNc = 0;
    bool noMem = false;
    uint8_t pads[4]; uint8_t np = 0; bool xbox = false;
    uint8_t hidPad[4]; uint8_t nh = 0;
    uint8_t hidUnk[4]; uint8_t nu = 0;
    for (size_t j = 0; j < ni && j < 8; j++)
    {
      const EspUsbHostInterfaceInfo &f = itf[j];
      if (!f.claimed)
      {
        if (f.interfaceClass == 3 && f.claimAttempted && (f.claimResult == ESP_ERR_NOT_SUPPORTED || f.claimResult == ESP_ERR_NO_MEM))
        {
          const uint8_t mm = UsbHost->cocoIfaceMask(dev[i].address, f.number);
          if (f.claimResult == ESP_ERR_NO_MEM) noMem = true;
          if (f.interfaceProtocol == 2 || ((mm & 0x02) && !(mm & 0x04))) msNc = true;
          else if (((mm & 0x04) || f.interfaceProtocol == 0) && f.interfaceProtocol != 1 && nNc < 4) padNc[nNc++] = f.number;
        }
        continue;
      }
      const uint8_t m = UsbHost->cocoIfaceMask(dev[i].address, f.number);
      if (f.interfaceClass == 3)
      {
        if (f.number < 8 && ((drain >> f.number) & 1)) continue;
        if (f.interfaceProtocol == 1 || ((m & 0x01) && !(m & 0x04))) kb = true;
        else if (f.interfaceProtocol == 2 || ((m & 0x02) && !(m & 0x04))) ms = true;
        else if (m & 0x04) { if (nh < 4) hidPad[nh++] = f.number; }
        else if (m == 0 && nu < 4) hidUnk[nu++] = f.number;
      }
      else if (f.interfaceClass == 0xFF && (f.interfaceSubClass == 0x5D || f.interfaceSubClass == 0x47) && np < 4)
      {
        pads[np++] = f.number;
        xbox = true;
      }
    }
    if (!xbox)
    {
      for (uint8_t j = 0; j < nh && np < 4; j++) pads[np++] = hidPad[j];
      if (!np && !kb && !ms) for (uint8_t j = 0; j < nu && np < 1; j++) pads[np++] = hidUnk[j];
    }
    if (kb && k < max)
    {
      UsbOnlineDev &e = o[k++];
      e = {}; e.type = UDEV_KBD; e.vid = dev[i].vid; e.pid = dev[i].pid; memcpy(e.name, nm, sizeof nm);
    }
    if ((ms || msNc) && k < max)
    {
      UsbOnlineDev &e = o[k++];
      e = {}; e.type = UDEV_MOUSE; e.vid = dev[i].vid; e.pid = dev[i].pid; e.autok = 1; e.nochan = ms ? 0 : (noMem ? 2 : 1); memcpy(e.name, nm, sizeof nm);
    }
    if (!np && !xbox) for (uint8_t j = 0; j < nNc && k < max; j++)
    {
      UsbOnlineDev &e = o[k++];
      e = {}; e.type = UDEV_PAD; e.vid = dev[i].vid; e.pid = dev[i].pid; e.pad = (uint8_t)(padNc[j] + 1); e.npads = nNc;
      e.autok = Usb_IsBuiltinPad(dev[i].vid, dev[i].pid) ? 1 : 0; e.nochan = noMem ? 2 : 1;
      memcpy(e.name, nm, sizeof nm);
    }
    for (uint8_t p = 0; p < np && k < max; p++)
    {
      UsbOnlineDev &e = o[k++];
      e = {}; e.type = UDEV_PAD; e.vid = dev[i].vid; e.pid = dev[i].pid; e.pad = (uint8_t)(pads[p] + 1); e.npads = np;
      e.key = Joy_Key(dev[i].address, pads[p]);
      e.autok = (xbox || Usb_IsBuiltinPad(dev[i].vid, dev[i].pid)) ? 1 : 0;
      memcpy(e.name, nm, sizeof nm);
    }
  }
  return k;
}

static int Usb_FindRec(uint8_t type, uint16_t vid, uint16_t pid, uint8_t pad)
{
  for (int i = 0; i < USEEN_MAX; i++)
  {
    const UsbSeenRec &r = s_us.rec[i];
    if (r.used && r.type == type && r.vid == vid && r.pid == pid && (type != UDEV_PAD || r.pad == pad)) return i;
  }
  return -1;
}
static bool Usb_RecOnline(int i) { return (s_us_online[i >> 5] >> (i & 31)) & 1u; }

static int Usb_Refresh(UsbOnlineDev *on, int max)
{
  const int n = Usb_ScanOnline(on, max);
  uint32_t now[USEEN_MAX / 32 + 1] = {};
  for (int k = 0; k < n; k++)
  {
    int i = Usb_FindRec(on[k].type, on[k].vid, on[k].pid, on[k].pad);
    if (i < 0)
    {
      for (int j = 0; j < USEEN_MAX && i < 0; j++) if (!s_us.rec[j].used) i = j;
      if (i < 0)
      {
        uint32_t best = 0xFFFFFFFFu;
        for (int j = 0; j < USEEN_MAX; j++)
          if (!Usb_RecOnline(j) && !((now[j >> 5] >> (j & 31)) & 1u) && s_us.rec[j].seq < best) { best = s_us.rec[j].seq; i = j; }
      }
      if (i < 0) continue;
      UsbSeenRec &r = s_us.rec[i];
      r = {};
      r.used = 1; r.type = on[k].type; r.vid = on[k].vid; r.pid = on[k].pid; r.pad = on[k].pad;
      s_us_dirty = true;
    }
    UsbSeenRec &r = s_us.rec[i];
    if (!Usb_RecOnline(i) || strcmp(r.name, on[k].name) != 0 || r.autok != on[k].autok)
    {
      r.seq = ++s_us.seq;
      memcpy(r.name, on[k].name, sizeof r.name);
      r.autok = on[k].autok;
      s_us_dirty = true;
    }
    now[i >> 5] |= 1u << (i & 31);
  }
  memcpy(s_us_online, now, sizeof now);
  if (!s_us.kset)
    for (int k = 0; k < n; k++)
      if (on[k].type == UDEV_KBD)
      {
        s_us.kset = 1; s_us.kvid = on[k].vid; s_us.kpid = on[k].pid;
        memcpy(s_us.kname, on[k].name, sizeof s_us.kname);
        s_us_dirty = true;
        break;
      }
  return n;
}

static void Usb_ViewFromRec(int i, UsbDevView &d, const UsbOnlineDev *on, int non)
{
  const UsbSeenRec &r = s_us.rec[i];
  d = {};
  d.type = r.type; d.vid = r.vid; d.pid = r.pid; d.pad = r.pad;
  memcpy(d.name, r.name, sizeof d.name);
  d.online = Usb_RecOnline(i);
  d.tag = r.type == UDEV_KBD ? UTAG_KBD : (r.set ? UTAG_SET : ((r.autok || r.type == UDEV_MOUSE) ? UTAG_AUTO : UTAG_NEW));
  for (int k = 0; k < non; k++)
    if (on[k].type == r.type && on[k].vid == r.vid && on[k].pid == r.pid && on[k].pad == r.pad)
    { d.key = on[k].key; d.npads = on[k].npads; d.nochan = on[k].nochan; break; }
  if (!d.npads && r.type == UDEV_PAD && r.pad > 1) d.npads = 2;
}

bool UsbDev_SameDev(const UsbDevView &a, const UsbDevView &b)
{
  return a.type == b.type && a.vid == b.vid && a.pid == b.pid && (a.type != UDEV_PAD || a.pad == b.pad);
}

UsbDevView *UsbDev_Scratch(int n)
{
  void *p = heap_caps_calloc(n, sizeof(UsbDevView), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return (UsbDevView *)(p ? p : calloc(n, sizeof(UsbDevView)));
}

int UsbDev_List(UsbDevView *out, int max, int *nOnline)
{
  UsbOnlineDev on[12];
  const int non = Usb_Refresh(on, 12);
  int k = 0;
  static const uint8_t k_order[3] = { UDEV_KBD, UDEV_PAD, UDEV_MOUSE };
  for (int t = 0; t < 3; t++)
    for (int i = 0; i < USEEN_MAX && k < max; i++)
      if (s_us.rec[i].used && s_us.rec[i].type == k_order[t] && Usb_RecOnline(i)) Usb_ViewFromRec(i, out[k++], on, non);
  if (nOnline) *nOnline = k;
  int idx[USEEN_MAX], m = 0;
  for (int i = 0; i < USEEN_MAX; i++) if (s_us.rec[i].used && !Usb_RecOnline(i)) idx[m++] = i;
  for (int a = 0; a < m; a++) for (int b = a + 1; b < m; b++)
    if (s_us.rec[idx[b]].seq > s_us.rec[idx[a]].seq) { const int t = idx[a]; idx[a] = idx[b]; idx[b] = t; }
  if (m > USEEN_OFFLINE) m = USEEN_OFFLINE;
  for (int t = 0; t < 3; t++)
    for (int a = 0; a < m && k < max; a++)
      if (s_us.rec[idx[a]].type == k_order[t]) Usb_ViewFromRec(idx[a], out[k++], on, non);
  return k;
}

void UsbDev_Forget(const UsbDevView &d)
{
  const int i = Usb_FindRec(d.type, d.vid, d.pid, d.pad);
  if (i < 0 || Usb_RecOnline(i)) return;
  s_us.rec[i] = {};
  s_us_dirty = true;
}

uint8_t UsbPort_Kind(uint8_t p)
{
  if (g_kbjoy_port & (1u << p)) return UPORT_KBD;
  if ((Mouse_Mask() >> p) & 1) return UPORT_MOUSE;
  if (JoystickCfg[p].configured) return UPORT_PAD;
  return UPORT_AUTO;
}
static bool Usb_FirstOnline(uint8_t type, UsbDevView &d)
{
  UsbOnlineDev on[12];
  const int non = Usb_Refresh(on, 12);
  for (int i = 0; i < USEEN_MAX; i++)
    if (s_us.rec[i].used && s_us.rec[i].type == type && Usb_RecOnline(i)) { Usb_ViewFromRec(i, d, on, non); return true; }
  return false;
}
bool UsbKbd_Get(UsbDevView &d)
{
  UsbOnlineDev on[12];
  const int non = Usb_Refresh(on, 12);
  if (!s_us.kset) return false;
  const int i = Usb_FindRec(UDEV_KBD, s_us.kvid, s_us.kpid, 0);
  if (i >= 0) { Usb_ViewFromRec(i, d, on, non); return true; }
  d = {}; d.type = UDEV_KBD; d.tag = UTAG_KBD; d.vid = s_us.kvid; d.pid = s_us.kpid;
  memcpy(d.name, s_us.kname, sizeof d.name);
  return true;
}
bool UsbPort_Device(uint8_t p, UsbDevView &d)
{
  d = {};
  switch (UsbPort_Kind(p))
  {
  case UPORT_KBD:   return UsbKbd_Get(d);
  case UPORT_MOUSE:
    if (Usb_FirstOnline(UDEV_MOUSE, d)) return true;
    d.type = UDEV_MOUSE; snprintf(d.name, sizeof d.name, "USB MOUSE"); return true;
  case UPORT_PAD:
  {
    UsbOnlineDev on[12];
    const int non = Usb_Refresh(on, 12);
    const JoystickDeviceConfig &c = JoystickCfg[p];
    uint8_t pad = (uint8_t)(c.mode >> 4);
    int i = Usb_FindRec(UDEV_PAD, c.vid, c.pid, pad ? pad : 1);
    if (i < 0 && !pad)
      for (int j = 0; j < USEEN_MAX && i < 0; j++)
        if (s_us.rec[j].used && s_us.rec[j].type == UDEV_PAD && s_us.rec[j].vid == c.vid && s_us.rec[j].pid == c.pid) i = j;
    if (i >= 0) { Usb_ViewFromRec(i, d, on, non); return true; }
    d.type = UDEV_PAD; d.vid = c.vid; d.pid = c.pid; d.pad = pad; d.tag = UTAG_SET;
    snprintf(d.name, sizeof d.name, "%04X:%04X", c.vid, c.pid);
    return true;
  }
  default: return false;
  }
}

int UsbPort_Choices(uint8_t p, UsbDevView *out, int max)
{
  int k = 0;
  out[k] = {}; snprintf(out[k].name, sizeof out[k].name, "ANY GAMEPAD (AUTO)"); out[k].online = true; k++;
  UsbDevView cur;
  const bool hasCur = UsbPort_Device(p, cur);
  if (hasCur && !cur.online && k < max) out[k++] = cur;
  static UsbDevView *all = UsbDev_Scratch(24);
  if (!all) return k;
  int non = 0;
  const int n = UsbDev_List(all, 24, &non);
  (void)n;
  bool kbDone = false, msDone = false;
  for (int i = 0; i < non && k < max; i++)
  {
    if (all[i].type == UDEV_KBD)
    {
      if (kbDone) continue;
      kbDone = true;
      UsbDevView kd;
      if (UsbKbd_Get(kd) && kd.online) out[k++] = kd; else out[k++] = all[i];
    }
    else if (all[i].type == UDEV_MOUSE)
    {
      if (msDone) continue;
      msDone = true;
      out[k++] = all[i];
    }
    else out[k++] = all[i];
  }
  return k;
}

static void Usb_DefaultMap(const UsbDevView &d, JoystickDeviceConfig &c)
{
  c = {};
  c.xByte = c.yByte = c.fire1Byte = c.fire2Byte = 0xFF;
  for (uint8_t b = 0; b != JOYSTICK_BUILTIN_COUNT; b++)
    if (JoystickBuiltins[b].vid == d.vid && JoystickBuiltins[b].pid == d.pid)
    {
      c.xByte = JoystickBuiltins[b].xByte; c.yByte = JoystickBuiltins[b].yByte;
      c.fire1Byte = c.fire2Byte = JoystickBuiltins[b].btnByte;
      c.fire1Mask = JoystickBuiltins[b].fire1Mask; c.fire2Mask = JoystickBuiltins[b].fire2Mask;
      return;
    }
  if (d.tag == UTAG_AUTO)
  {
    c.xByte = 0; c.yByte = 1; c.fire1Byte = 2; c.fire1Mask = 0x01; c.fire2Byte = 2; c.fire2Mask = 0x02;
  }
}

void UsbPort_Set(uint8_t p, const UsbDevView &d)
{
  g_kbjoy_port &= (uint8_t)~(1u << p);
  if ((Mouse_Mask() >> p) & 1) g_mouse_mode = Mouse_ModeFrom((uint8_t)(Mouse_Mask() & ~(1u << p)), Mouse_HiMask());
  if (JoystickCfg[p].configured) { JoystickCfg[p].configured = false; s_joy_dirty = true; }
  if (p == 0) USB_JOY1_ADDRESS = 0; else USB_JOY2_ADDRESS = 0;
  switch (d.type)
  {
  case UDEV_KBD:
    g_kbjoy_port |= (uint8_t)(1u << p);
    break;
  case UDEV_MOUSE:
    if (Mouse_Mask() == 0) g_mouse_hires_pref = false;
    g_mouse_mode = Mouse_ModeFrom((uint8_t)(Mouse_Mask() | (1u << p)), (uint8_t)(Mouse_HiMask() | (g_mouse_hires_pref ? 1u << p : 0)));
    break;
  case UDEV_PAD:
  {
    JoystickDeviceConfig c;
    const int i = Usb_FindRec(UDEV_PAD, d.vid, d.pid, d.pad);
    if (i >= 0 && s_us.rec[i].set) c = s_us.rec[i].map; else Usb_DefaultMap(d, c);
    c.configured = true;
    c.vid = d.vid; c.pid = d.pid;
    c.mode = (uint8_t)((c.mode & 0x0F) | ((d.pad & 0x0F) << 4));
    JoystickCfg[p] = c;
    s_joy_dirty = true;
    break;
  }
  default: break;
  }
  LogOut.printf("[USB] port %s : %s %s\n", p == 0 ? "JOY (R)" : "JOY (L)",
                d.type == UDEV_KBD ? "clavier" : d.type == UDEV_MOUSE ? "souris" : d.type == UDEV_PAD ? "manette" : "AUTO", d.name);
}

void UsbPort_StoreMap(uint8_t p)
{
  const JoystickDeviceConfig &c = JoystickCfg[p];
  if (!c.configured) return;
  const uint8_t pad = (uint8_t)(c.mode >> 4);
  int i = Usb_FindRec(UDEV_PAD, c.vid, c.pid, pad ? pad : 1);
  if (i >= 0)
  {
    s_us.rec[i].set = 1;
    s_us.rec[i].map = c;
    s_us_dirty = true;
  }
  const uint8_t o = (uint8_t)(1 - p);
  if (JoystickCfg[o].configured && JoystickCfg[o].vid == c.vid && JoystickCfg[o].pid == c.pid && (JoystickCfg[o].mode >> 4) == pad)
    JoystickCfg[o] = c;
  s_joy_dirty = true;
}

int UsbKbd_Choices(UsbDevView *out, int max)
{
  static UsbDevView *all = UsbDev_Scratch(24);
  if (!all) return 0;
  int non = 0;
  UsbDev_List(all, 24, &non);
  int k = 0;
  for (int i = 0; i < non && k < max; i++) if (all[i].type == UDEV_KBD) out[k++] = all[i];
  return k;
}
void UsbKbd_Set(const UsbDevView &d)
{
  if (d.type != UDEV_KBD) return;
  s_us.kset = 1; s_us.kvid = d.vid; s_us.kpid = d.pid;
  memcpy(s_us.kname, d.name, sizeof s_us.kname);
  s_us_dirty = true;
}
bool UsbKbd_Changed(void)
{
  UsbDevView d;
  if (!UsbKbd_Get(d) || d.online) return false;
  UsbDevView c[4];
  return UsbKbd_Choices(c, 4) > 0;
}

static void UsbDev_Load(void)
{
  memset(&s_us, 0, sizeof s_us);
  File f = Cfg_OpenRead("usbseen.cfg", "usbseen.ccc");
  if (f)
  {
    UsbSeenFile t;
    if (f.read((uint8_t *)&t, sizeof t) == sizeof t && memcmp(t.magic, "USB1", 4) == 0) s_us = t;
    f.close();
  }
  memcpy(s_us.magic, "USB1", 4);
  for (uint8_t p = 0; p < 2; p++)
  {
    const JoystickDeviceConfig &c = JoystickCfg[p];
    if (!c.configured || c.xByte == 0xFF) continue;
    const uint8_t pad = (uint8_t)(c.mode >> 4) ? (uint8_t)(c.mode >> 4) : 1;
    if (Usb_FindRec(UDEV_PAD, c.vid, c.pid, pad) >= 0) continue;
    for (int j = 0; j < USEEN_MAX; j++)
      if (!s_us.rec[j].used)
      {
        UsbSeenRec &r = s_us.rec[j];
        r = {};
        r.used = 1; r.type = UDEV_PAD; r.vid = c.vid; r.pid = c.pid; r.pad = pad; r.set = 1; r.map = c;
        r.seq = ++s_us.seq;
        snprintf(r.name, sizeof r.name, "%04X:%04X", c.vid, c.pid);
        s_us_dirty = true;
        break;
      }
  }
  int n = 0;
  for (int j = 0; j < USEEN_MAX; j++) if (s_us.rec[j].used) n++;
  LogOut.printf("[USB] usbseen.cfg : %d appareil(s) memorise(s), clavier du CoCo %s\n", n, s_us.kset ? s_us.kname : "(aucun)");
}
void UsbDev_LoadPublic(void) { UsbDev_Load(); }
void UsbDev_SaveIfDirty(void)
{
  if (s_us_dirty)
  {
    s_us_dirty = false;
    int idx[USEEN_MAX], m = 0;
    for (int i = 0; i < USEEN_MAX; i++) if (s_us.rec[i].used && !Usb_RecOnline(i)) idx[m++] = i;
    for (int a = 0; a < m; a++) for (int b = a + 1; b < m; b++)
      if (s_us.rec[idx[b]].seq > s_us.rec[idx[a]].seq) { const int t = idx[a]; idx[a] = idx[b]; idx[b] = t; }
    for (int a = USEEN_OFFLINE; a < m; a++) s_us.rec[idx[a]] = {};
    const bool ok = Cfg_SafeWrite("usbseen.cfg", (const uint8_t *)&s_us, sizeof s_us);
    if (!ok) LogOut.println("[USB] usbseen.cfg : ECHEC de la sauvegarde");
  }
  if (s_joy_dirty)
  {
    s_joy_dirty = false;
    SaveJoystickConfigToSD();
  }
  if (s_cart_last_dirty)
  {
    s_cart_last_dirty = false;
    Cfg_SafeWrite("cartlast.cfg", (const uint8_t *)s_cart_last, sizeof s_cart_last);
  }
}

void Mouse_UsbEvent(int16_t dx, int16_t dy, uint8_t buttons);
struct MouseField { uint16_t off; uint8_t size; bool sgn; bool ok; };
struct MouseLayout
{
  bool     valid;
  uint8_t  address, iface;
  uint8_t  reportId;
  MouseField x, y, btn[3];
};
static MouseLayout s_mlayout[4];

static int32_t Hid_GetField(const uint8_t *d, size_t len, const MouseField &f)
{
  if (!f.ok || f.size == 0 || f.size > 16) return 0;
  uint32_t v = 0;
  for (uint8_t i = 0; i < f.size; i++)
  {
    const uint32_t bit = f.off + i;
    if ((bit >> 3) >= len) break;
    if (d[bit >> 3] & (1u << (bit & 7))) v |= (1u << i);
  }
  if (f.sgn && (v & (1u << (f.size - 1)))) return (int32_t)v - (int32_t)(1u << f.size);
  return (int32_t)v;
}

bool Mouse_ParseDescriptor(uint8_t address, uint8_t iface, const uint8_t *d, uint16_t len)
{
  MouseLayout L = {};
  L.address = address; L.iface = iface;
  uint16_t upage = 0, rsize = 0, rcount = 0; int32_t lmin = 0; uint8_t rid = 0;
  static uint16_t bitpos[256];
  memset(bitpos, 0, sizeof bitpos);
  uint32_t usages[16]; uint8_t nus = 0; uint32_t umin = 0, umax = 0; bool hasRange = false;
  struct { uint16_t upage, rsize, rcount; int32_t lmin; uint8_t rid; } stack[4]; uint8_t sp = 0;
  bool anyId = false, found = false;
  for (uint16_t i = 0; i < len; )
  {
    const uint8_t b = d[i];
    if (b == 0xFE) { i += 3 + (i + 1 < len ? d[i + 1] : 0); continue; }
    uint8_t sz = b & 3; if (sz == 3) sz = 4;
    uint32_t val = 0;
    for (uint8_t k = 0; k < sz && i + 1 + k < len; k++) val |= (uint32_t)d[i + 1 + k] << (8 * k);
    int32_t sval = (sz == 1) ? (int8_t)val : (sz == 2) ? (int16_t)val : (int32_t)val;
    const uint8_t type = (b >> 2) & 3, tag = b >> 4;
    i += 1 + sz;
    if (type == 1)
    {
      switch (tag)
      {
        case 0: upage = (uint16_t)val; break;
        case 1: lmin = sval; break;
        case 7: rsize = (uint16_t)val; break;
        case 8: rid = (uint8_t)val; anyId = true; break;
        case 9: rcount = (uint16_t)val; break;
        case 10: if (sp < 4) { stack[sp].upage = upage; stack[sp].rsize = rsize; stack[sp].rcount = rcount; stack[sp].lmin = lmin; stack[sp].rid = rid; sp++; } break;
        case 11: if (sp) { sp--; upage = stack[sp].upage; rsize = stack[sp].rsize; rcount = stack[sp].rcount; lmin = stack[sp].lmin; rid = stack[sp].rid; } break;
        default: break;
      }
    }
    else if (type == 2)
    {
      if (tag == 0 && nus < 16) usages[nus++] = (sz == 4) ? val : ((uint32_t)upage << 16) | val;
      else if (tag == 1) { umin = (sz == 4) ? val : ((uint32_t)upage << 16) | val; hasRange = true; }
      else if (tag == 2) { umax = (sz == 4) ? val : ((uint32_t)upage << 16) | val; hasRange = true; }
    }
    else if (type == 0)
    {
      if (tag == 8)
      {
        const bool constant = (val & 1) != 0, relative = (val & 4) != 0;
        for (uint16_t f = 0; f < rcount; f++)
        {
          uint32_t u = 0;
          if (hasRange) u = umin + f;
          else if (nus) u = usages[f < nus ? f : nus - 1];
          const uint16_t off = bitpos[rid];
          if (!constant && !found)
          {
            MouseField fld = { off, (uint8_t)rsize, lmin < 0, true };
            const uint16_t pg = (uint16_t)(u >> 16), us = (uint16_t)u;
            if (pg == 0x01 && us == 0x30 && relative) { L.x = fld; L.reportId = rid; }
            else if (pg == 0x01 && us == 0x31 && relative && L.x.ok && L.reportId == rid) L.y = fld;
            else if (pg == 0x09 && us >= 1 && us <= 3) { L.btn[us - 1] = fld; L.btn[us - 1].sgn = false; }
          }
          bitpos[rid] = (uint16_t)(bitpos[rid] + rsize);
        }
        if (L.x.ok && L.y.ok) found = true;
      }
      else if (tag == 9 || tag == 11) {  }
      nus = 0; hasRange = false; umin = umax = 0;
    }
  }
  if (!found) return false;
  (void)anyId;
  const uint16_t idbits = L.reportId ? 8 : 0;
  L.x.off += idbits; L.y.off += idbits;
  for (int k = 0; k < 3; k++) if (L.btn[k].ok) L.btn[k].off += idbits;
  L.valid = true;
  for (int k = 0; k < 4; k++)
    if (!s_mlayout[k].valid || (s_mlayout[k].address == address && s_mlayout[k].iface == iface))
    { s_mlayout[k] = L; break; }
  LogOut.printf("[MOUSE] descripteur addr=%u iface=%u : rapport %u, X bit %u/%u, Y bit %u/%u, boutons bits %u,%u,%u\n",
                address, iface, L.reportId, L.x.off, L.x.size, L.y.off, L.y.size, L.btn[0].off, L.btn[1].off, L.btn[2].off);
  return true;
}

static const MouseLayout *Mouse_FindLayout(uint8_t address, uint8_t iface)
{
  for (int k = 0; k < 4; k++)
    if (s_mlayout[k].valid && s_mlayout[k].address == address && s_mlayout[k].iface == iface) return &s_mlayout[k];
  return nullptr;
}

static uint8_t s_mouse_self_addr = 0;

static bool Mouse_FromRaw(uint8_t address, uint8_t iface, const uint8_t *d, size_t len)
{
  const MouseLayout *L = Mouse_FindLayout(address, iface);
  if (L)
  {
    if (L->reportId && (len == 0 || d[0] != L->reportId)) return true;
    uint8_t b = 0;
    for (int k = 0; k < 3; k++) if (Hid_GetField(d, len, L->btn[k])) b |= (uint8_t)(1u << k);
    s_mouse_self_addr = address;
    Mouse_UsbEvent((int16_t)Hid_GetField(d, len, L->x), (int16_t)Hid_GetField(d, len, L->y), b);
    return true;
  }
  if (len == 7 && d[0] >= 1 && d[0] <= 15 && (d[1] & 0xF8) == 0)
  {
    int16_t x = (int16_t)(d[2] | ((d[3] & 0x0F) << 8)); if (x & 0x800) x -= 0x1000;
    int16_t y = (int16_t)((d[3] >> 4) | (d[4] << 4));   if (y & 0x800) y -= 0x1000;
    s_mouse_self_addr = address;
    Mouse_UsbEvent(x, y, d[1] & 7);
    return true;
  }
  return false;
}

void CoCo_UsbLog(const char *fmt, ...)
{
  char b[160];
  va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
  LogOut.println(b);
}

static void my_USB_HIDReportDescCB(const EspUsbHostHIDReportDescriptor &desc)
{
  Mouse_ParseDescriptor(desc.address, desc.interfaceNumber, desc.data, desc.length);
}

static void my_USB_MouseCB(const EspUsbHostMouseEvent &event)
{
  if (event.address == s_mouse_self_addr) return;
  Mouse_UsbEvent(event.x, event.y, event.buttons);
}

static void Mem_DmaStats(uint32_t &freeB, uint32_t &largestB, uint32_t &minB)
{
#ifdef ESP_PLATFORM
  freeB    = heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  largestB = heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  minB     = heap_caps_get_minimum_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
#else
  freeB = largestB = minB = 0;
#endif
}

struct MemFail { uint32_t size, caps; const char *func; uint32_t largest; };
static MemFail s_memFail[8];
static volatile uint32_t s_memFailCount = 0;
static uint32_t s_memFailShown = 0;
static volatile bool s_mem_probe = false;
static void IRAM_ATTR Mem_FailedAllocCB(size_t size, uint32_t caps, const char *func)
{
  if (s_mem_probe) return;
  const uint32_t n = s_memFailCount;
  s_memFail[n & 7].size = (uint32_t)size;
  s_memFail[n & 7].caps = caps;
  s_memFail[n & 7].func = func;
  s_memFail[n & 7].largest = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  s_memFailCount = n + 1;
}
#define USB_DMA_RESERVE 4096
static void *s_dma_reserve = nullptr;
static uint32_t s_dma_reserve_size = 0;
static volatile uint32_t s_dma_retake_at = 0;
static bool s_dma_reserve_used = false;
static volatile bool s_dma_reserve_armed = false;
static uint32_t s_dma_arm_at = 0;
static uint32_t s_dma_take_ms = 0;
void Usb_DmaReserveArm(void)
{
  if (s_dma_reserve_armed) return;
  s_dma_arm_at = s_memFailCount;
  s_dma_reserve_armed = true;
}
void Usb_DmaReserveTake(void)
{
  if (s_dma_reserve || s_dma_reserve_used) return;
  s_dma_reserve = heap_caps_malloc(USB_DMA_RESERVE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  s_dma_reserve_size = s_dma_reserve ? USB_DMA_RESERVE : 0;
  s_dma_take_ms = millis();
  LogOut.printf("[USB] reserve de RAM DMA pour un branchement ulterieur : %s (%u o)\n", s_dma_reserve ? "prise" : "impossible", (unsigned)USB_DMA_RESERVE);
}
// 1.1.74 : réserve rendue à chaque nouvel appareil USB (ses réclamations), reprise 3 s après sur ce
// qui reste et dès qu'un appareil part, avant que le Wi-Fi ne prenne la RAM DMA libérée. Avant : une
// seule fois par démarrage (manette branchée à chaud sans RAM DMA)
static void Usb_DmaReserveGive(const char *why, uint32_t retake_ms)
{
  void *r = __atomic_exchange_n(&s_dma_reserve, (void *)nullptr, __ATOMIC_ACQ_REL);
  if (r)
  {
    s_dma_reserve_used = true;
    heap_caps_free(r);
    LogOut.printf("[USB] reserve de RAM DMA rendue (%s, %lu o)\n", why, (unsigned long)s_dma_reserve_size);
  }
  const uint32_t at = (millis() + retake_ms) | 1u, cur = s_dma_retake_at;
  if (!cur || (int32_t)(at - cur) > 0) s_dma_retake_at = at;
}
// 1.1.75 : rendue aussi au débranchement (un rebranchement suit souvent : manette sans fil allumée,
// changement de mode), l'énumération par le hub demande de la RAM DMA avant le rappel NewDevice
void CoCo_UsbNewDevice(void) { Usb_DmaReserveGive("nouvel appareil", 4000u); }
void CoCo_UsbDeviceGone(void) { Usb_DmaReserveGive("appareil debranche", 6000u); }
static void Usb_DmaReserveRetake(void)
{
  const uint32_t at = s_dma_retake_at;
  if (!at || (int32_t)(millis() - at) < 0) return;
  s_dma_retake_at = 0;
  if (s_dma_reserve || !s_dma_reserve_used) return;
  uint32_t f, l, m; Mem_DmaStats(f, l, m);
  const uint32_t want = l >= USB_DMA_RESERVE + 512 ? USB_DMA_RESERVE : (l >= 1536 ? l - 512 : 0);
  void *r = want ? heap_caps_malloc(want, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) : nullptr;
  if (!r) { LogOut.printf("[USB] reserve de RAM DMA non reprise (plus grand bloc %lu o)\n", (unsigned long)l); return; }
  s_dma_reserve_size = want;
  s_dma_arm_at = s_memFailCount;
  s_dma_reserve_armed = true;
  s_dma_reserve = r;
  s_dma_reserve_used = false;
  LogOut.printf("[USB] reserve de RAM DMA reprise : %lu o\n", (unsigned long)want);
}

// 1.1.75 : appareil branché mais non démarré (port du hub resté inactif) ou interface sans RAM DMA :
// réserve rendue puis alimentation du port coupée et remise (3 essais) ; ensuite, message 2 (15 s)
// 1.1.88 : message 1 (aucun clavier) géré à part dans Usb_RecoverPoll, permanent jusqu'au retour d'un clavier
static void Usb_NoMemMessage(void)
{
  extern bool Net_Enabled(void); extern bool Es_Present(void);
  bool rs = false;
  for (int i = 0; i < (g_slotcfg_run.mpi ? 4 : 1); i++) if (g_slotcfg_run.mode[i] == SLOT_RS232) rs = true;
  char l3[40] = "OFF:";
  if (Net_Enabled()) strcat(l3, " WI-FI,");
  if (Es_Present()) strcat(l3, " ESP SOUND,");
  if (rs) strcat(l3, " RS-232,");
  const size_t n = strlen(l3);
  if (n > 4) l3[n - 1] = 0;
  LogOut.printf("[USB] RAM interne DMA insuffisante pour l'appareil : debrancher un appareil USB, ou couper%s (menu F12) puis redemarrer\n", n > 4 ? l3 + 4 : " des fonctions");
  if (g_menu_open)
  {
    extern void Menu_AlertLater(const char *, const char *, uint32_t);
    Menu_AlertLater("*** NOT ENOUGH USB MEMORY ***  Unplug all USB devices", "except the keyboard and reboot. See manual if needed.", 15000);
  }
  else Overlay_Request("*** NOT ENOUGH USB MEMORY ***", "Unplug all USB devices except", 15000, "the keyboard, then reboot.", "If it recurs, see the manual.");
}
static inline bool Usb_IsKbdItf(const EspUsbHostInterfaceInfo &i)
{ return i.interfaceClass == 0x03 && i.interfaceSubClass == 0x01 && i.interfaceProtocol == 0x01; }

static bool Usb_KbdClaimed(void)
{
  EspUsbHostDeviceInfo dev[8];
  const size_t nd = UsbHost->getDevices(dev, 8);
  for (size_t i = 0; i < nd && i < 8; i++)
  {
    if (dev[i].isHub) continue;
    EspUsbHostInterfaceInfo itf[8];
    const size_t ni = UsbHost->getInterfaces(dev[i].address, itf, 8);
    for (size_t k = 0; k < ni && k < 8; k++) if (itf[k].claimed && Usb_IsKbdItf(itf[k])) return true;
  }
  return false;
}
// 1.1.88 : clavier vérifié toutes les 0,5 s ; absent 8 s après le démarrage ou 1 s après sa disparition = message 1
static void Usb_KbdWatch(uint32_t now)
{
  static uint32_t s_k = 0, s_lost = 0;
  if (now - s_k < 500u) return;
  s_k = now;
  if (Usb_KbdClaimed())
  {
    s_lost = 0;
    if (g_nokbd)
    {
      g_nokbd = false;
      extern void Menu_AlertStop(void); Menu_AlertStop();
      LogOut.println("[USB] clavier actif : fin du message NO KEYBOARD DETECTED");
    }
    return;
  }
  if (!s_lost) s_lost = now | 1u;
  if (!g_nokbd && now >= 8000u && now - s_lost >= 1000u)
  {
    g_nokbd = true;
    LogOut.println("[USB] *** No keyboard detected *** : debrancher tous les appareils USB sauf le clavier, puis redemarrer");
  }
  if (g_nokbd && g_menu_open)
  {
    extern void Menu_AlertLater(const char *, const char *, uint32_t);
    Menu_AlertLater("*** NO KEYBOARD DETECTED ***  Unplug all USB devices", "except the keyboard and reboot.", 0);
  }
}
void Usb_RecoverPoll(void)
{
  static uint32_t s_t = 0;
  static uint8_t s_tries = 0, s_hub = 0, s_port = 0;
  if (!UsbHost) return;
  const uint32_t now = millis();
  Usb_KbdWatch(now);
  if (now - s_t < 4000u) return;
  s_t = now;
  bool kbd_claimed = false;
  uint8_t hub = 0, port = 0, kh = 0, kp = 0, oh = 0, op = 0;
  EspUsbHostDeviceInfo dev[8];
  const size_t nd = UsbHost->getDevices(dev, 8);
  for (size_t i = 0; i < nd && i < 8; i++)
  {
    if (dev[i].isHub) continue;
    EspUsbHostInterfaceInfo itf[8];
    const size_t ni = UsbHost->getInterfaces(dev[i].address, itf, 8);
    for (size_t k = 0; k < ni && k < 8; k++)
    {
      if (itf[k].claimed && Usb_IsKbdItf(itf[k])) kbd_claimed = true;
      if (dev[i].parentAddress && !itf[k].claimed && itf[k].claimAttempted && itf[k].claimResult == ESP_ERR_NO_MEM)
      {
        if (Usb_IsKbdItf(itf[k])) { if (!kh) { kh = dev[i].parentAddress; kp = dev[i].portId & 0x0F; } }
        else if (!oh) { oh = dev[i].parentAddress; op = dev[i].portId & 0x0F; }
      }
    }
  }
  const int stalled = Usb_StalledPorts(nullptr, 0);
  // 1.1.81 : priorité au port inactif (appareil inconnu, peut-être un clavier), puis au clavier sans RAM,
  // puis aux autres appareils
  if (stalled > 0) { hub = s_stall_hub; port = s_stall_port; }
  else if (kh) { hub = kh; port = kp; }
  else if (oh) { hub = oh; port = op; }
  if (!hub || !port) { s_tries = 0; s_hub = s_port = 0; return; }
  if (hub != s_hub || port != s_port) { s_hub = hub; s_port = port; s_tries = 0; }
  if (s_tries < 3)
  {
    s_tries++;
    Usb_DmaReserveGive("relance d'un port", 10000u);
    uint32_t f, l, m; Mem_DmaStats(f, l, m);
    LogOut.printf("[USB] hub %u port %u : appareil non demarre, alimentation du port coupee puis remise (essai %u/3) ; RAM DMA libre %lu o, bloc %lu o\n",
                  hub, port, s_tries, (unsigned long)f, (unsigned long)l);
    UsbHost->setHubPortPower(hub, port, false);
    vTaskDelay(pdMS_TO_TICKS(500));
    UsbHost->setHubPortPower(hub, port, true);
    s_t = millis();
    return;
  }
  if (s_tries == 3) { s_tries++; if (kbd_claimed) Usb_NoMemMessage(); }
}

void Mem_FailInfo(uint32_t &count, uint32_t &last_size, uint32_t &last_largest)
{
  const uint32_t n = s_memFailCount;
  count = n;
  last_size = n ? s_memFail[(n - 1) & 7].size : 0;
  last_largest = n ? s_memFail[(n - 1) & 7].largest : 0;
}

void Mem_PrintFailures(void)
{
  Usb_DmaReserveRetake();
  const uint32_t n = s_memFailCount;
  if (n == s_memFailShown) return;
  if (!s_dma_reserve_armed && s_dma_reserve && (uint32_t)(millis() - s_dma_take_ms) > 20000u) Usb_DmaReserveArm();
  if (s_dma_reserve && s_dma_reserve_armed && n > s_dma_arm_at && (s_memFail[(n - 1) & 7].caps & MALLOC_CAP_DMA))
  {
    void *r = __atomic_exchange_n(&s_dma_reserve, (void *)nullptr, __ATOMIC_ACQ_REL); s_dma_reserve_used = true;
    if (r) heap_caps_free(r);
    LogOut.printf("[USB] reserve de RAM DMA rendue a l'USB (%lu o) : nouvel essai de l'appareil dans ~1 s\n", (unsigned long)s_dma_reserve_size);
  }
  if (n - s_memFailShown > 8) s_memFailShown = n - 8;
  uint32_t f, l, m; Mem_DmaStats(f, l, m);
  while (s_memFailShown != n)
  {
    const MemFail &e = s_memFail[s_memFailShown & 7];
    LogOut.printf("[MEM] echec d'allocation no %lu : %lu o, caps $%08lX (%s) ; RAM interne DMA libre %lu o, plus grand bloc %lu o, minimum %lu o\n",
                  (unsigned long)(s_memFailShown + 1), (unsigned long)e.size, (unsigned long)e.caps, e.func ? e.func : "?",
                  (unsigned long)f, (unsigned long)l, (unsigned long)m);
    s_memFailShown++;
  }
}

void Usb_Report(bool detail)
{
  if (!UsbHost) { LogOut.println("[USB] hote non demarre"); return; }
  {
    uint32_t f, l, m; Mem_DmaStats(f, l, m);
    LogOut.printf("[USB] RAM interne DMA libre %lu o (plus grand bloc %lu o, minimum atteint %lu o) ; piles : hote %lu/%lu o libres, client %lu/%lu o libres ; echecs d'allocation : %lu\n",
                  (unsigned long)f, (unsigned long)l, (unsigned long)m,
                  (unsigned long)UsbHost->hostTaskStackFree(), (unsigned long)UsbHost->hostTaskStackSize(),
                  (unsigned long)UsbHost->clientTaskStackFree(), (unsigned long)UsbHost->clientTaskStackSize(),
                  (unsigned long)s_memFailCount);
    const uint32_t nf = s_memFailCount;
    for (uint32_t i = nf > 8 ? nf - 8 : 0; i < nf; i++)
    {
      const MemFail &e = s_memFail[i & 7];
      LogOut.printf("[USB]   echec %lu : %lu o, caps $%08lX (%s), plus grand bloc a l'echec %lu o\n", (unsigned long)(i + 1), (unsigned long)e.size, (unsigned long)e.caps, e.func ? e.func : "?", (unsigned long)e.largest);
    }
    LogOut.printf("[USB]   reserve DMA : %s (%lu o)\n", s_dma_reserve ? "tenue" : (s_dma_reserve_used ? "rendue" : "non prise"), (unsigned long)s_dma_reserve_size);
    {
      s_mem_probe = true;
      static const uint16_t al[3] = {512, 512, 1024}, sz[3] = {24, 256, 24};
      char t[96]; size_t p = 0;
      for (int i = 0; i < 3; i++)
      {
        void *q = heap_caps_aligned_alloc(al[i], sz[i], MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_CACHE_ALIGNED);
        p += snprintf(t + p, sizeof t - p, "%s%u o / %u : %s", i ? ", " : "", sz[i], al[i], q ? "OK" : "ECHEC");
        if (q) heap_caps_free(q);
      }
      s_mem_probe = false;
      LogOut.printf("[USB]   essai d'allocation alignee (comme l'USB) : %s\n", t);
    }
  }
  if (detail)
  {
    static char sb[1500];
    if (UsbHost->cocoEndpointStats(sb, sizeof sb)) LogOut.print(sb);
    LogOut.printf("[USB] filtre des interfaces HID : %s (commande H pour basculer, puis rebrancher l'appareil)\n", UsbHost->hidInterfaceFilter() ? "actif" : "COUPE");
  }
  EspUsbHostDeviceInfo dev[8];
  const size_t n = UsbHost->getDevices(dev, 8);
  LogOut.printf("[USB] filtre HID %s ; canaux estimes %u/%u (EP0 %u, interfaces %u, hub %u) ; %u peripherique(s) ; derniere erreur : %s\n",
                UsbHost->hidInterfaceFilter() ? "actif" : "inactif",
                (unsigned)UsbHost->estimatedHcdChannelCount(), (unsigned)UsbHost->maxEndpointChannelCount(),
                (unsigned)UsbHost->ep0ChannelCount(), (unsigned)UsbHost->endpointChannelCount(),
                (unsigned)UsbHost->hubEndpointChannelCount(), (unsigned)n, UsbHost->lastErrorName());
  for (size_t i = 0; i < n && i < 8; i++)
  {
    EspUsbHostInterfaceInfo itf[8];
    const size_t ni = UsbHost->getInterfaces(dev[i].address, itf, 8);
    LogOut.printf("[USB]   adr %u %04x:%04x %s%s, canaux %u :", dev[i].address, dev[i].vid, dev[i].pid,
                  dev[i].isHub ? "HUB " : "", dev[i].product ? dev[i].product : "",
                  (unsigned)UsbHost->estimatedHcdChannelCount(dev[i].address));
    for (size_t k = 0; k < ni && k < 8; k++)
      LogOut.printf(" [if%u cl%02X/%02X/%02X ep%u %s]", itf[k].number, itf[k].interfaceClass, itf[k].interfaceSubClass,
                    itf[k].interfaceProtocol, itf[k].endpointCount,
                    (itf[k].claimed && itf[k].number < 8 && ((UsbHost->cocoDrainMask(dev[i].address) >> itf[k].number) & 1u)) ? "OK, lue pour debloquer l'adaptateur" :
                    itf[k].claimed ? "OK" :
                    !itf[k].claimAttempted ? "non reclamee" :
                    itf[k].claimResult == ESP_ERR_NOT_ALLOWED ? "ignoree (filtre)" :
                    itf[k].claimResult == ESP_ERR_NOT_FINISHED ? "en attente/reserve" :
                    itf[k].claimResult == ESP_ERR_NO_MEM ? "manque de RAM DMA" :
                    itf[k].claimResult == ESP_ERR_NOT_SUPPORTED ? "plus de canal" :
                    esp_err_to_name(itf[k].claimResult));
    LogOut.printf("\n");
  }
  {
    char sd[96];
    const int ns = Usb_StalledPorts(sd, sizeof sd);
    if (ns) LogOut.printf("[USB] %d appareil(s) branche(s) mais non demarre(s) (canaux USB pleins ?) : %s\n", ns, sd);
    {
      bool nm = false;
      for (size_t i = 0; i < n && i < 8; i++)
      {
        EspUsbHostInterfaceInfo it[8];
        const size_t ni = UsbHost->getInterfaces(dev[i].address, it, 8);
        for (size_t k = 0; k < ni && k < 8; k++) if (!it[k].claimed && it[k].claimAttempted && it[k].claimResult == ESP_ERR_NO_MEM) nm = true;
      }
      if (nm) LogOut.println("[USB] appareil sans RAM interne DMA : couper DriveWire par le Wi-Fi, le modem ou le Wi-Fi (puis redemarrer) libere de la memoire ; rebrancher l'appareil");
    }
    if (UsbHost->cocoPreemptCount())
      LogOut.printf("[USB] manette / souris ayant cede son canal au clavier : %lu fois\n", (unsigned long)UsbHost->cocoPreemptCount());
  }
  for (uint8_t i = 0; i != HID_TRACK_MAX; i++)
  {
    const HidTrackedDevice &t = HidTracked[i];
    if (!t.present || t.subclass == 0x01) continue;
    if (t.address & 0x80)
      LogOut.printf("[JOY] vue : adr %u manette %u (%04x:%04x)\n", (t.address >> 2) & 0x1F, (t.address & 3) + 1, t.vid, t.pid);
    else
      LogOut.printf("[JOY] vue : adr %u (%04x:%04x)\n", t.address, t.vid, t.pid);
  }
  Joy_LogConfig("regle");
  if (detail) UsbHost->printAllDeviceInfo(LogOut);
  Mem_PrintFailures();
}

void Setup_USB(void)
{
  USB_DEV_CONTROL.JOY1_X_AXIS = USB_DEV_CONTROL.JOY1_Y_AXIS = 128;
  USB_DEV_CONTROL.JOY2_X_AXIS = USB_DEV_CONTROL.JOY2_Y_AXIS = 128;
  USB_DEV_CONTROL.JOY1_BUTT1 = USB_DEV_CONTROL.JOY1_BUTT2 = 1;
  USB_DEV_CONTROL.JOY2_BUTT1 = USB_DEV_CONTROL.JOY2_BUTT2 = 1;

  UsbHost = new EspUsbHost();

  UsbHost->onKeyboard(my_USB_KeyboardCB);
  UsbHost->onKeyboardState(my_USB_KeyboardStateCB);
  UsbHost->onHIDInput(my_USB_HIDInputCB);
  UsbHost->onMouse(my_USB_MouseCB);
  UsbHost->onHIDReportDescriptor(my_USB_HIDReportDescCB);
  UsbHost->onDeviceDisconnected(my_USB_DeviceDisconnectedCB);
  UsbHost->onDeviceConnected(my_USB_DeviceConnectedCB);

  UsbHost->setHidInterfaceFilter(true);

    EspUsbHostConfig usbCfg;
  usbCfg.taskCore = 0;
  usbCfg.taskStackSize = 5120;
  usbCfg.hostTaskStackSize = 4608;
#ifdef ESP_PLATFORM
  heap_caps_register_failed_alloc_callback(Mem_FailedAllocCB);
#endif
  bool ok = UsbHost->begin(usbCfg);

  if (!ok)
  {
    LogOut.printf("[USB] begin() failed: %s\n", UsbHost->lastErrorName());
  }

}

#define KM_SHIFT   0x40
#define KM_NOSHIFT 0x80
#define KM_LETTER  0xC0
#define KM_DEAD    0xFF
static constexpr uint8_t KM(uint8_t col, uint8_t row, uint8_t f = 0) { return (uint8_t)(col | (row << 3) | f); }
struct UsbCocoMap
{
  uint8_t v[256];
  constexpr UsbCocoMap() : v()
  {
    const struct { uint8_t usb, km; } e[] = {
      { 0x04, KM(1, 0, KM_LETTER) },
      { 0x05, KM(2, 0, KM_LETTER) },
      { 0x06, KM(3, 0, KM_LETTER) },
      { 0x07, KM(4, 0, KM_LETTER) },
      { 0x08, KM(5, 0, KM_LETTER) },
      { 0x09, KM(6, 0, KM_LETTER) },
      { 0x0A, KM(7, 0, KM_LETTER) },
      { 0x0B, KM(0, 1, KM_LETTER) },
      { 0x0C, KM(1, 1, KM_LETTER) },
      { 0x0D, KM(2, 1, KM_LETTER) },
      { 0x0E, KM(3, 1, KM_LETTER) },
      { 0x0F, KM(4, 1, KM_LETTER) },
      { 0x10, KM(5, 1, KM_LETTER) },
      { 0x11, KM(6, 1, KM_LETTER) },
      { 0x12, KM(7, 1, KM_LETTER) },
      { 0x13, KM(0, 2, KM_LETTER) },
      { 0x14, KM(1, 2, KM_LETTER) },
      { 0x15, KM(2, 2, KM_LETTER) },
      { 0x16, KM(3, 2, KM_LETTER) },
      { 0x17, KM(4, 2, KM_LETTER) },
      { 0x18, KM(5, 2, KM_LETTER) },
      { 0x19, KM(6, 2, KM_LETTER) },
      { 0x1A, KM(7, 2, KM_LETTER) },
      { 0x1B, KM(0, 3, KM_LETTER) },
      { 0x1C, KM(1, 3, KM_LETTER) },
      { 0x1D, KM(2, 3, KM_LETTER) },
      { 0x1E, KM(1, 4) },
      { 0x1F, KM(2, 4) },
      { 0x20, KM(3, 4) },
      { 0x21, KM(4, 4) },
      { 0x22, KM(5, 4) },
      { 0x23, KM(6, 4) },
      { 0x24, KM(7, 4) },
      { 0x25, KM(0, 5) },
      { 0x26, KM(1, 5) },
      { 0x27, KM(0, 4) },
      { 0x28, KM(0, 6) },
      { 0x29, KM(2, 6) },
      { 0x2A, KM(5, 3) },
      { 0x2C, KM(7, 3) },
      { 0x2D, KM(5, 5) },
      { 0x2E, KM(5, 5, KM_SHIFT) },
      { 0x33, KM(3, 5) },
      { 0x34, KM(7, 4, KM_SHIFT) },
      { 0x35, KM(0, 0, KM_SHIFT) },
      { 0x36, KM(4, 5) },
      { 0x37, KM(6, 5) },
      { 0x38, KM(7, 5) },
      { 0x39, KM(0, 4, KM_SHIFT) },
      { 0x3A, KM(5, 6) },
      { 0x3B, KM(6, 6) },
      { 0x48, KM(0, 0, KM_SHIFT) },
      { 0x4C, KM(1, 6) },
      { 0x4F, KM(6, 3) },
      { 0x50, KM(5, 3) },
      { 0x51, KM(4, 3) },
      { 0x52, KM(3, 3) },
      { 0x9E, KM(1, 4) },
      { 0x9F, KM(0, 0, KM_NOSHIFT) },
      { 0xA0, KM(3, 4) },
      { 0xA1, KM(4, 4) },
      { 0xA2, KM(5, 4) },
      { 0xA3, KM_DEAD },
      { 0xA4, KM(6, 4) },
      { 0xA5, KM(2, 5) },
      { 0xA6, KM(0, 5) },
      { 0xA7, KM(1, 5) },
      { 0xAD, KM_DEAD },
      { 0xAE, KM(3, 5, KM_SHIFT) },
      { 0xB3, KM(2, 5, KM_NOSHIFT) },
      { 0xB4, KM(2, 4, KM_SHIFT) },
      { 0xB6, KM(4, 5) },
      { 0xB7, KM(6, 5) },
      { 0xB8, KM(7, 5) },
    };
    for (const auto &x : e) v[x.usb] = x.km;
  }
};
static constexpr UsbCocoMap k_usb_coco;

static void KbJoy_Detect(const uint8_t *d, uint8_t set, uint8_t &ax, uint8_t &ay, bool &f1, bool &f2, uint8_t &usedMask)
{
    bool up = false, down = false, left = false, right = false;
    f1 = f2 = false;
    for (uint8_t k = 2; k != 8; k++)
    {
        const uint8_t c = d[k];
        bool used = true;
        switch (set)
        {
        case 1:
            switch (c)
            {
            case 0x60: up = true; break;
            case 0x5A: down = true; break;
            case 0x5C: left = true; break;
            case 0x5E: right = true; break;
            case 0x5F: up = left = true; break;
            case 0x61: up = right = true; break;
            case 0x59: down = left = true; break;
            case 0x5B: down = right = true; break;
            case 0x62: f1 = true; break;
            case 0x58: f2 = true; break;
            default: used = false; break;
            }
            break;
        case 2:
            switch (c)
            {
            case 0x1A: up = true; break;
            case 0x16: down = true; break;
            case 0x04: left = true; break;
            case 0x07: right = true; break;
            case 0x2C: f1 = true; break;
            case 0x09: f2 = true; break;
            default: used = false; break;
            }
            break;
        default:
            switch (c)
            {
            case 0x52: up = true; break;
            case 0x51: down = true; break;
            case 0x50: left = true; break;
            case 0x4F: right = true; break;
            case 0x3A: f1 = true; break;
            case 0x3B: f2 = true; break;
            default: used = false; break;
            }
            break;
        }
        if (used) usedMask |= (uint8_t)(1u << k);
    }
    ax = left ? 0 : (right ? 255 : 128);
    ay = up ? 0 : (down ? 255 : 128);
}
static void KbJoy_Apply(uint8_t *d)
{
    uint8_t used = 0;
    for (uint8_t p = 0; p < 2; p++)
    {
        if (!(g_kbjoy_port & (1u << p))) continue;
        uint8_t ax, ay; bool f1, f2;
        KbJoy_Detect(d, p == 0 ? g_kbjoy_set : g_kbjoy_set2, ax, ay, f1, f2, used);
        if (p == 0)
        {
            USB_DEV_CONTROL.JOY1_X_AXIS = ax; USB_DEV_CONTROL.JOY1_Y_AXIS = ay;
            USB_DEV_CONTROL.JOY1_BUTT1 = f1 ? 0 : 1; USB_DEV_CONTROL.JOY1_BUTT2 = f2 ? 0 : 1;
        }
        else
        {
            USB_DEV_CONTROL.JOY2_X_AXIS = ax; USB_DEV_CONTROL.JOY2_Y_AXIS = ay;
            USB_DEV_CONTROL.JOY2_BUTT1 = f1 ? 0 : 1; USB_DEV_CONTROL.JOY2_BUTT2 = f2 ? 0 : 1;
        }
    }
    for (uint8_t k = 2; k != 8; k++) if ((used >> k) & 1) d[k] = 0;
}

void UpdateKeyMap(uint8_t * Data)
{
    bool noShift = false, forceShift = false;
    uint8_t kd[8];
    uint8_t *const key = USB_DEV_CONTROL.USB_CoCo_Key_Array;
    Tester_Keys(Data);
    const uint8_t rawDirectKey = Data[2];
    if (g_kbjoy_port != 0)
    {
        memcpy(kd, Data, 8);
        Data = kd;
        KbJoy_Apply(kd);
    }
    const bool shiftDown = (Data[0] & 0x22) != 0;
    bool letterSeen = false;
    static bool s_caps_prev = false;
    bool caps_now = false;
    for (uint8_t k = 2; k != 7; k++) if (Data[k] == 0x39) caps_now = true;
    if (g_lowercase_t1 && caps_now && !s_caps_prev)
    {
      g_pc_caps = !g_pc_caps;
      g_caps_save_ms = (uint32_t)(esp_timer_get_time() / 1000) | 1u;
    }
    s_caps_prev = caps_now;
    const bool ctrlDown  = (Data[0] & 0x11) != 0;
    const bool altDown   = (Data[0] & 0x44) != 0;
    memset(key, 0, 8);
    if (shiftDown) key[7] |= 0x40;
    if (ctrlDown)  key[4] |= 0x40;
    if (altDown)   key[3] |= 0x40;

    sf.menu_key = rawDirectKey;

    for (uint8_t i = 2; i != 7; i++)
    {
        const uint8_t raw = Data[i];
        uint8_t km = (shiftDown && raw != 0 && raw < 0x80) ? k_usb_coco.v[raw | 0x80] : 0;
        if (km == 0) km = k_usb_coco.v[raw];
        if (g_lowercase_t1 && raw == 0x39) km = 0;
        if (km == 0 || km == KM_DEAD) continue;
        key[km & 7] |= (uint8_t)(1u << ((km >> 3) & 7));
        switch (km & 0xC0)
        {
        case KM_SHIFT:   forceShift = true; break;
        case KM_NOSHIFT: noShift = true; break;
        case KM_LETTER:  letterSeen = true; break;
        }
    }
    if (noShift)    key[7] &= (uint8_t)~0x40;
    if (forceShift) key[7] |= 0x40;

    if (g_lowercase_t1 && letterSeen)
    {
        if (g_pc_caps || shiftDown) key[7] |= 0x40;
        else                        key[7] &= (uint8_t)~0x40;
        if (gime_peek(0x010C) == 0x7E && gime_peek(0x010F) == 0x7E && gime_peek(0x011A) == 0xFF)
            gime_poke(0x011A, 0x00);
    }
#if CC3_DEV_TRACES
    if (g_kbd_trace)
    {
        const uint8_t h = s_ktr_h;
        s_ktr[h].mods = Data[0];
        for (uint8_t i = 0; i != 5; i++) s_ktr[h].keys[i] = Data[2 + i];
        s_ktr[h].col7 = key[7];
        s_ktr_h = (uint8_t)((h + 1u) % KTR);
    }
#endif
}

void UpdateJoyMap(uint8_t *Data, uint8_t usbNum)
{
    const uint8_t b1 = (Data[4] & 0x10) ? 0 : 1, b2 = (Data[4] & 0x20) ? 0 : 1;
    if (usbNum == 1)
    {
        USB_DEV_CONTROL.JOY1_X_AXIS = Data[0]; USB_DEV_CONTROL.JOY1_Y_AXIS = Data[1];
        USB_DEV_CONTROL.JOY1_BUTT1 = b1; USB_DEV_CONTROL.JOY1_BUTT2 = b2;
    }
    else if (usbNum == 2)
    {
        USB_DEV_CONTROL.JOY2_X_AXIS = Data[0]; USB_DEV_CONTROL.JOY2_Y_AXIS = Data[1];
        USB_DEV_CONTROL.JOY2_BUTT1 = b1; USB_DEV_CONTROL.JOY2_BUTT2 = b2;
    }
}

#define STATE_DIR      "/ESP-STATES"
#define STATE_MAGIC    "CC3STAT1"
#define STATE_VERSION  1
struct StateHdr
{
  char     magic[8];
  uint16_t version, hdr_size;
  char     fw[8];
  uint32_t ram_size;
  uint8_t  cpu6309, pad[3];
  uint32_t seq;
  uint32_t frames;
  char     soft[48];
};
struct StateMisc
{
  uint8_t  wait_state, irq_line, firq_line, cb1_flag, rs_irq, cart_line, mpi_reg, scs_slot;
  uint8_t  slot_bank[MPI_SLOTS], cpsg_bank[2], cpsg_ctrl, cpsg_latch, cpsg_reg[16], o90_l, o90_r;
  uint8_t  pia_ddr[4];
  uint32_t vhd_lsn;
  uint16_t vhd_buf;
  uint8_t  vhd_status, vhd_sel;
};
struct StateConf
{
  SlotConfig slots;
  char disk[4][256];
  char vd[VD_UNITS][256];
};
uint8_t g_state_slot = 0;
bool    g_wait_before_menu = false;

char g_state_name_loaded[48] = "";

static void State_SoftName(char *out, size_t n)
{
  const char *src = nullptr;
  const int8_t ld = g_state_last_disk;
  if (ld >= 0 && ld < 4 && Disk_Drive.Name_Disk[ld][0]) src = (const char *)Disk_Drive.Name_Disk[ld];
  else if (ld >= 4 && ld - 4 < VD_UNITS && g_dw_name[ld - 4][0]) src = g_dw_name[ld - 4];
  else if (g_state_name_loaded[0]) src = g_state_name_loaded;
  else if (Disk_Drive.Name_Disk[0][0])  src = (const char *)Disk_Drive.Name_Disk[0];
  else if (g_dw_name[VHD_UNIT0][0]) src = g_dw_name[VHD_UNIT0];
  else if (g_dw_name[0][0])         src = g_dw_name[0];
  else
    for (int i = 0; i < MPI_SLOTS && !src; i++)
      if (SLOT_HAS_ROM(g_slotcfg_run.mode[i]) && g_slotcfg_run.name[i][0]) src = g_slotcfg_run.name[i];
  if (!src) { snprintf(out, n, "BASIC"); return; }
  const char *b = strrchr(src, '/');
  b = b ? b + 1 : src;
  size_t k = 0;
  for (; *b && *b != '.' && k + 1 < n && k < 40; b++)
  {
    const char c = *b;
    out[k++] = ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') ? c : '_';
  }
  out[k] = 0;
  if (!k) snprintf(out, n, "SOFT");
}
void State_CurrentName(char *out, size_t n) { State_SoftName(out, n); }
static void State_Path(char *out, size_t n, uint8_t slot)
{
  char nm[48];
  State_SoftName(nm, sizeof nm);
  snprintf(out, n, STATE_DIR "/%s-%u.STA", nm, (unsigned)slot + 1);
}

#define STATE_LAST_FILE STATE_DIR "/LAST.TXT"
static void State_RememberName(const char *nm)
{
  if (!SD_MMC_MountOK || !nm || !nm[0]) return;
  SD_LOCK();
  if (!SD_MMC.exists(STATE_DIR)) SD_MMC.mkdir(STATE_DIR);
  File f = SD_MMC.open(STATE_LAST_FILE, FILE_WRITE);
  if (f) { f.write((const uint8_t *)nm, strlen(nm)); f.close(); }
  SD_UNLOCK();
}
void State_InitName(void)
{
  if (!SD_MMC_MountOK) return;
  SD_LOCK();
  File f = SD_MMC.open(STATE_LAST_FILE, FILE_READ);
  if (f)
  {
    char b[48] = "";
    const size_t n = f.read((uint8_t *)b, sizeof b - 1);
    b[n] = 0;
    for (size_t i = 0; i < n; i++) if (b[i] == '\r' || b[i] == '\n') { b[i] = 0; break; }
    snprintf(g_state_name_loaded, sizeof g_state_name_loaded, "%s", b);
    f.close();
  }
  SD_UNLOCK();
  if (g_state_name_loaded[0]) LogOut.printf("[STATE] dernier logiciel : %s\n", g_state_name_loaded);
}

int State_NextSoftware(void)
{
  if (!SD_MMC_MountOK) return 0;
  const int MAXN = 64;
  char (*names)[41] = (char (*)[41])heap_caps_malloc(MAXN * 41, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!names) return 0;
  int cnt = 0;
  SD_LOCK();
  File d = SD_MMC.open(STATE_DIR);
  if (d && d.isDirectory())
  {
    for (File e = d.openNextFile(); e; e = d.openNextFile())
    {
      const char *fn = e.name();
      const char *b = strrchr(fn, '/'); b = b ? b + 1 : fn;
      const size_t L = strlen(b);
      if (!e.isDirectory() && L > 6 && L - 6 <= 40 && strcasecmp(b + L - 4, ".STA") == 0 && b[L - 6] == '-' && b[L - 5] >= '1' && b[L - 5] <= '4')
      {
        char nm[41];
        memcpy(nm, b, L - 6); nm[L - 6] = 0;
        bool dup = false;
        for (int i = 0; i < cnt && !dup; i++) dup = strcmp(names[i], nm) == 0;
        if (!dup && cnt < MAXN) strcpy(names[cnt++], nm);
      }
      e.close();
    }
  }
  if (d) d.close();
  SD_UNLOCK();
  if (cnt)
  {
    char cur[48];
    State_SoftName(cur, sizeof cur);
    int best = -1, first = 0;
    for (int i = 0; i < cnt; i++)
    {
      if (strcasecmp(names[i], names[first]) < 0) first = i;
      if (strcasecmp(names[i], cur) > 0 && (best < 0 || strcasecmp(names[i], names[best]) < 0)) best = i;
    }
    if (best < 0) best = first;
    snprintf(g_state_name_loaded, sizeof g_state_name_loaded, "%s", names[best]);
    g_state_last_disk = -1;
  }
  free(names);
  return cnt;
}

static bool State_WaitParked(void);
bool State_WaitParkedPublic(void) { return State_WaitParked(); }
static bool State_WaitParked(void)
{
#ifndef ESP_PLATFORM
  return true;
#endif
  g_cpu_parked = false;
  for (int i = 0; i < 100 && !g_cpu_parked; i++) vTaskDelay(pdMS_TO_TICKS(5));
  return g_cpu_parked;
}

static bool St_W(File &f, const void *p, size_t n) { return f.write((const uint8_t *)p, n) == n; }
static bool St_EsPut(void *c, const void *p, size_t n) { return ((File *)c)->write((const uint8_t *)p, n) == n; }
static bool St_EsGet(void *c, void *p, size_t n) { return (size_t)((File *)c)->read((uint8_t *)p, n) == n; }
static bool St_Sec(File &f, const char *tag, const void *p, uint32_t n)
{
  return St_W(f, tag, 4) && St_W(f, &n, 4) && St_W(f, p, n);
}
static bool St_RSec(File &f, const char *tag, void *p, uint32_t n)
{
  char t[4]; uint32_t l = 0;
  if (f.read((uint8_t *)t, 4) != 4 || memcmp(t, tag, 4) != 0) return false;
  if (f.read((uint8_t *)&l, 4) != 4 || l != n) return false;
  return f.read((uint8_t *)p, n) == n;
}

void State_Describe(uint8_t slot, char *out, size_t n)
{
  char path[96];
  State_Path(path, sizeof path, slot);
  snprintf(out, n, "(empty)");
  if (!SD_MMC_MountOK) return;
  SD_LOCK();
  File f = SD_MMC.open(path, FILE_READ);
  StateHdr h;
  if (f && f.read((uint8_t *)&h, sizeof h) == sizeof h && memcmp(h.magic, STATE_MAGIC, 8) == 0)
  {
    h.soft[sizeof h.soft - 1] = 0;
    const uint32_t sec = h.frames / 60u;
    snprintf(out, n, "#%lu %.20s (uptime %lu:%02lu)", (unsigned long)h.seq, h.soft,
             (unsigned long)(sec / 60u), (unsigned long)(sec % 60u));
  }
  if (f) f.close();
  SD_UNLOCK();
}

void Kbd_Inject(uint8_t mod, uint8_t key)
{
  uint8_t d[8] = { mod, 0, key, 0, 0, 0, 0, 0 };
  UpdateKeyMap(d);
}
uint16_t Cpu_PC(void) { return cpu ? cpu->get_pc() : 0; }

uint8_t Open_Bus(void)
{
  static bool s_in;
  if (cpu && !cpu->is_native() && !s_in)
  {
    s_in = true;
    const uint16_t pc = cpu->get_pc();
    const uint8_t op = gime_peek((uint16_t)(pc - 2)), pb = gime_peek((uint16_t)(pc - 1));
    const uint8_t nx = gime_peek(pc);
    s_in = false;
    if ((pb & 0x9F) == 0x84 && op >= 0x60 && (op & 0x30) == 0x20) return nx;
  }
  return gime_peek(0xFFFF);
}
uint16_t Cpu_SP(void) { return cpu ? cpu->get_sp() : 0; }
bool Emu_Running(void) { return !sf.cpu_halted; }

uint32_t Input_Activity(void)
{
  uint32_t h = g_input_events * 2654435761u;
  const uint8_t ax[4] = { USB_DEV_CONTROL.JOY1_X_AXIS, USB_DEV_CONTROL.JOY1_Y_AXIS, USB_DEV_CONTROL.JOY2_X_AXIS, USB_DEV_CONTROL.JOY2_Y_AXIS };
  for (int i = 0; i < 4; i++) { const int d = (int)ax[i] - 128; h = h * 31u + (d > 48 ? 1u : d < -48 ? 2u : 0u); }
  h = h * 31u + (USB_DEV_CONTROL.JOY1_BUTT1 ? 0u : 1u) + (USB_DEV_CONTROL.JOY1_BUTT2 ? 0u : 2u) + (USB_DEV_CONTROL.JOY2_BUTT1 ? 0u : 4u) + (USB_DEV_CONTROL.JOY2_BUTT2 ? 0u : 8u);
  return h;
}
uint8_t Input_AnyPressed(void)
{
  if (sf.menu_key) return sf.menu_key;
  if (!USB_DEV_CONTROL.JOY1_BUTT1 || !USB_DEV_CONTROL.JOY1_BUTT2 || !USB_DEV_CONTROL.JOY2_BUTT1 || !USB_DEV_CONTROL.JOY2_BUTT2) return 0xFF;
  extern volatile uint8_t g_mouse_buttons;
  if (g_mouse_buttons) return 0xFF;
  return 0;
}

void Sd_Lock(void)   { SD_LOCK(); }
void Sd_Unlock(void) { SD_UNLOCK(); }
int Sd_MountedPaths(const char **out, int max)
{
  int n = 0;
  for (int i = 0; i < 4 && n < max; i++) if (Disk_Drive.Name_Disk[i][0]) out[n++] = (const char *)Disk_Drive.Name_Disk[i];
  for (int i = 0; i < VD_UNITS && n < max; i++) if (g_dw_name[i][0]) out[n++] = g_dw_name[i];
  if (Cas_Name()[0] && n < max) out[n++] = Cas_Name();
  return n;
}

bool Sd_WriteFile(const char *path, const uint8_t *data, uint32_t size)
{
  if (!SD_MMC_MountOK || !path || path[0] != '/') return false;
  char dir[128];
  snprintf(dir, sizeof dir, "%s", path);
  char *sl = strrchr(dir, '/');
  if (sl && sl != dir) *sl = 0; else dir[0] = 0;
  SD_LOCK();
  if (dir[0] && !SD_MMC.exists(dir)) SD_MMC.mkdir(dir);
  if (SD_MMC.exists(path)) SD_MMC.remove(path);
  File f = SD_MMC.open(path, FILE_WRITE);
  bool ok = false;
  if (f) { ok = f.write(data, size) == size; f.close(); }
  SD_UNLOCK();
  LogOut.printf("[SLOT] %s : %lu octets %s\n", path, (unsigned long)size, ok ? "copies du PC sur la SD" : "NON ecrits (SD)");
  return ok;
}

bool State_Delete(uint8_t slot)
{
  if (!SD_MMC_MountOK || slot > 3) return false;
  char path[96];
  State_Path(path, sizeof path, slot);
  SD_LOCK();
  const bool ok = SD_MMC.exists(path) && SD_MMC.remove(path);
  SD_UNLOCK();
  LogOut.printf("[STATE] %s : %s\n", path, ok ? "efface" : "rien a effacer");
  return ok;
}
int State_DeleteAll(void)
{
  int n = 0;
  for (uint8_t s = 0; s < 4; s++) if (State_Delete(s)) n++;
  return n;
}

static uint32_t State_SlotSeq(uint8_t slot)
{
  char path[96];
  State_Path(path, sizeof path, slot);
  uint32_t seq = 0;
  File f = SD_MMC.open(path, FILE_READ);
  StateHdr h;
  if (f && f.read((uint8_t *)&h, sizeof h) == sizeof h && memcmp(h.magic, STATE_MAGIC, 8) == 0) seq = h.seq ? h.seq : 1;
  if (f) f.close();
  return seq;
}

static int State_PickSlot(bool for_save)
{
  if (!SD_MMC_MountOK) return for_save ? 0 : -1;
  int best = -1; uint32_t bseq = 0;
  SD_LOCK();
  for (uint8_t s = 0; s < 4; s++)
  {
    const uint32_t q = State_SlotSeq(s);
    if (for_save)
    {
      if (q == 0) { best = s; break; }
      if (best < 0 || q < bseq) { best = s; bseq = q; }
    }
    else if (q > bseq) { best = s; bseq = q; }
  }
  SD_UNLOCK();
  return best;
}

static uint32_t State_NextSeq(void)
{
  uint32_t best = 0;
  for (uint8_t s = 0; s < 4; s++)
  {
    char path[96];
    State_Path(path, sizeof path, s);
    File f = SD_MMC.open(path, FILE_READ);
    StateHdr h;
    if (f && f.read((uint8_t *)&h, sizeof h) == sizeof h && memcmp(h.magic, STATE_MAGIC, 8) == 0 && h.seq > best) best = h.seq;
    if (f) f.close();
  }
  return best + 1;
}

struct StateScratch { StateConf conf; FdcState fdcn; DriveSelect dan; decltype(s_sdc) sdcn; };
static StateScratch *State_Scratch(void)
{
  static StateScratch *p = nullptr;
  if (!p) p = (StateScratch *)heap_caps_malloc(sizeof(StateScratch), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = (StateScratch *)malloc(sizeof(StateScratch));
  return p;
}

bool State_Save(uint8_t slot, bool wait_state)
{
  if (!SD_MMC_MountOK || slot > 3) return false;
  if (!State_WaitParked()) { LogOut.println("[STATE] processeur non arrete : sauvegarde annulee"); return false; }
  Disk_FlushAll();
  char path[96], tmp[100];
  State_Path(path, sizeof path, slot);
  snprintf(tmp, sizeof tmp, "%s.TMP", path);
  const uint32_t t0 = millis();
  SD_LOCK();
  if (!SD_MMC.exists(STATE_DIR)) SD_MMC.mkdir(STATE_DIR);
  StateHdr h;
  memset(&h, 0, sizeof h);
  memcpy(h.magic, STATE_MAGIC, 8);
  h.version = STATE_VERSION; h.hdr_size = sizeof h;
  strncpy(h.fw, FW_VERSION_SHORT, sizeof h.fw);
  h.ram_size = gime_ram_size();
  h.cpu6309 = g_cpu6309_run ? 1 : 0;
  h.seq = State_NextSeq();
  h.frames = gime_raster.frame;
  State_SoftName(h.soft, sizeof h.soft);
  File f = SD_MMC.open(tmp, FILE_WRITE);
  bool ok = (bool)f;
  StateScratch *sc = State_Scratch();
  if (!sc) { f.close(); SD_UNLOCK(); return false; }
  StateConf &conf = sc->conf;
  memset(&conf, 0, sizeof conf);
  conf.slots = g_slotcfg_run;
  for (int i = 0; i < 4; i++) memcpy(conf.disk[i], Disk_Drive.Name_Disk[i], 256);
  for (int i = 0; i < VD_UNITS; i++) memcpy(conf.vd[i], g_dw_name[i], 256);
  StateMisc m;
  memset(&m, 0, sizeof m);
  m.wait_state = wait_state; m.irq_line = cpu_irq_line; m.firq_line = cpu_firq_line;
  m.cb1_flag = s_cb1_flag; m.rs_irq = s_rs_irq; m.cart_line = s_cart_line; m.mpi_reg = g_mpi_reg; m.scs_slot = g_scs_slot;
  memcpy(m.slot_bank, g_slot_bank, sizeof m.slot_bank); memcpy(m.cpsg_bank, g_cpsg_bank, 2);
  m.cpsg_ctrl = g_cpsg_ctrl; m.cpsg_latch = g_cpsg_latch; memcpy(m.cpsg_reg, g_cpsg_reg, 16);
  m.o90_l = g_o90_l; m.o90_r = g_o90_r;
  memcpy(m.pia_ddr, g_pia_ddr, 4);
  m.vhd_lsn = s_vhd_lsn; m.vhd_buf = s_vhd_buf; m.vhd_status = s_vhd_status; m.vhd_sel = s_vhd_sel;
  cpu_t::snapshot_t cs;
  cpu->save_state(cs);
  uint8_t gbuf[256];
  const uint32_t gsz = (uint32_t)gime_state_size();
  if (gsz > sizeof gbuf) ok = false; else gime_state_save(gbuf);
  ok = ok && St_W(f, &h, sizeof h)
          && St_Sec(f, "CONF", &conf, sizeof conf)
          && St_Sec(f, "CPU ", &cs, sizeof cs)
          && St_Sec(f, "GIME", gbuf, gsz)
          && St_Sec(f, "SF  ", &sf, sizeof sf)
          && St_Sec(f, "MISC", &m, sizeof m)
          && St_Sec(f, "FDC ", &fdc, sizeof fdc)
          && St_Sec(f, "DSKA", &g_drvsel, sizeof g_drvsel)
          && St_Sec(f, "SDC ", &s_sdc, sizeof s_sdc)
          && St_Sec(f, "ROMI", rom, 32768);
  const uint32_t rsz = gime_ram_size();
  const uint8_t *ram = gime_ram_ptr();
  ok = ok && St_W(f, "RAM ", 4) && St_W(f, &rsz, 4);
  for (uint32_t o = 0; ok && o < rsz; o += 1024)
  {
    const uint8_t *b = ram + o;
    bool same = true;
    for (int i = 1; i < 1024 && same; i++) same = (b[i] == b[0]);
    const uint8_t hd[2] = { (uint8_t)(same ? 1 : 0), b[0] };
    ok = same ? St_W(f, hd, 2) : (St_W(f, hd, 1) && St_W(f, b, 1024));
  }
  if (ok && Es_Present()) ok = St_W(f, "ESND", 4) && Es_StateSave(St_EsPut, &f);
  ok = ok && St_W(f, "END ", 4);
  if (f) f.close();
  if (ok)
  {
    SD_MMC.remove(path);
    ok = SD_MMC.rename(tmp, path);
  }
  else SD_MMC.remove(tmp);
  SD_UNLOCK();
  LogOut.printf("[STATE] sauvegarde %s %s (#%lu, %lu ms)\n", path, ok ? "OK" : "ECHEC", (unsigned long)h.seq, (unsigned long)(millis() - t0));
  if (ok) State_RememberName(h.soft);
  return ok;
}

bool State_Load(uint8_t slot, bool *wait_state, char *err, size_t en)
{
  snprintf(err, en, "LOAD FAILED");
  if (!SD_MMC_MountOK || slot > 3) { snprintf(err, en, "SD CARD MISSING"); return false; }
  if (!State_WaitParked()) { snprintf(err, en, "CPU BUSY, TRY AGAIN"); return false; }
  char path[96];
  State_Path(path, sizeof path, slot);
  StateScratch *sc = State_Scratch();
  if (!sc) { snprintf(err, en, "OUT OF MEMORY"); return false; }
  StateConf &conf = sc->conf;
  StateHdr h;
  SD_LOCK();
  File f = SD_MMC.open(path, FILE_READ);
  bool ok = f && f.read((uint8_t *)&h, sizeof h) == sizeof h && memcmp(h.magic, STATE_MAGIC, 8) == 0 && h.version == STATE_VERSION;
  if (!f) snprintf(err, en, "SLOT %u IS EMPTY", (unsigned)slot + 1);
  else if (!ok) snprintf(err, en, "NOT A VALID STATE FILE");
  if (ok && h.ram_size != gime_ram_size())
  { snprintf(err, en, "NEEDS %lu KB RAM (MENU E)", (unsigned long)(h.ram_size / 1024)); ok = false; }
  if (ok && (h.cpu6309 != 0) != g_cpu6309_run)
  { snprintf(err, en, "NEEDS %s (MENU C)", h.cpu6309 ? "HD6309" : "MC6809"); ok = false; }
  if (ok) ok = St_RSec(f, "CONF", &conf, sizeof conf);
  if (ok)
  {
    const SlotConfig &a = conf.slots, &r = g_slotcfg_run;
    bool same = (a.mpi == r.mpi);
    for (int i = 0; i < MPI_SLOTS && same; i++)
      same = (a.mode[i] == r.mode[i]) && (!SLOT_HAS_ROM(a.mode[i]) || strcmp(a.name[i], r.name[i]) == 0);
    if (!same) { snprintf(err, en, "CARTRIDGE SLOT DIFFERS"); ok = false; }
  }
  if (!ok) { if (f) f.close(); SD_UNLOCK(); return false; }
  cpu_t::snapshot_t cs;
  uint8_t gbuf[256];
  const uint32_t gsz = (uint32_t)gime_state_size();
  MachineState sfn;
  StateMisc m;
  FdcState &fdcn = sc->fdcn;
  DriveSelect &dan = sc->dan;
  decltype(s_sdc) &sdcn = sc->sdcn;
  ok = gsz <= sizeof gbuf
       && St_RSec(f, "CPU ", &cs, sizeof cs)
       && St_RSec(f, "GIME", gbuf, gsz)
       && St_RSec(f, "SF  ", &sfn, sizeof sfn)
       && St_RSec(f, "MISC", &m, sizeof m)
       && St_RSec(f, "FDC ", &fdcn, sizeof fdcn)
       && St_RSec(f, "DSKA", &dan, sizeof dan)
       && St_RSec(f, "SDC ", &sdcn, sizeof sdcn);
  if (!ok) { f.close(); SD_UNLOCK(); snprintf(err, en, "DAMAGED STATE FILE"); return false; }
  const uint32_t pos_rom = (uint32_t)f.position();
  f.close();
  SD_UNLOCK();
  for (int i = 0; i < 4; i++)
  {
    conf.disk[i][255] = 0;
    if (strcmp(conf.disk[i], (const char *)Disk_Drive.Name_Disk[i]) != 0 && conf.disk[i][0])
    {
      memcpy(Disk_Drive.Name_Disk[i], conf.disk[i], 256);
      if (!ReadCoCoFile(conf.disk[i], (uint8_t)i)) LogOut.printf("[STATE] disquette %d introuvable : %s\n", i, conf.disk[i]);
    }
  }
  for (int i = 0; i < VD_UNITS; i++)
  {
    conf.vd[i][255] = 0;
    if (strcmp(conf.vd[i], g_dw_name[i]) != 0 && conf.vd[i][0]) DW_Mount((uint8_t)i, conf.vd[i]);
  }
  if (Es_Present()) Es_StatePrepare();
  SD_LOCK();
  f = SD_MMC.open(path, FILE_READ);
  ok = f && f.seek(pos_rom) && St_RSec(f, "ROMI", rom, 32768);
  uint32_t rsz = 0;
  char t[4];
  ok = ok && f.read((uint8_t *)t, 4) == 4 && memcmp(t, "RAM ", 4) == 0 && f.read((uint8_t *)&rsz, 4) == 4 && rsz == gime_ram_size();
  uint8_t *ram = gime_ram_ptr();
  for (uint32_t o = 0; ok && o < rsz; o += 1024)
  {
    uint8_t hd[2];
    if (f.read(hd, 1) != 1) { ok = false; break; }
    if (hd[0] == 1) { ok = f.read(hd + 1, 1) == 1; if (ok) memset(ram + o, hd[1], 1024); }
    else ok = f.read(ram + o, 1024) == 1024;
  }
  if (ok && Es_Present())
  {
    char te[4];
    if (f.read((uint8_t *)te, 4) == 4 && memcmp(te, "ESND", 4) == 0)
    { if (!Es_StateLoad(St_EsGet, &f)) LogOut.println("[STATE] carte ESP SOUND : section illisible, carte remise a zero"); }
    else Es_StateNone();
  }
  if (f) f.close();
  SD_UNLOCK();
  if (!ok) { snprintf(err, en, "DAMAGED STATE: PLEASE REBOOT"); return false; }
  cpu->load_state(cs);
  gime_state_load(gbuf);
  {
    const MachineState keep = sf;
    sf = sfn;
    sf.menu_key = keep.menu_key;
    sf.cpu_halted = keep.cpu_halted;
    sf.disk_flush = false;
    sf.artifacts = keep.artifacts;
    sf.cycle_exact = keep.cycle_exact;
    sf.screen_w = keep.screen_w;
  }
  Oc_UpdateDivider();
  cpu_irq_line = m.irq_line; cpu_firq_line = m.firq_line;
  s_cb1_flag = m.cb1_flag; s_rs_irq = m.rs_irq; s_cart_line = m.cart_line;
  g_mpi_reg = m.mpi_reg;
  memcpy(g_slot_bank, m.slot_bank, sizeof g_slot_bank); memcpy(g_cpsg_bank, m.cpsg_bank, 2);
  g_cpsg_ctrl = m.cpsg_ctrl; g_cpsg_latch = m.cpsg_latch; memcpy(g_cpsg_reg, m.cpsg_reg, 16);
  g_o90_l = m.o90_l; g_o90_r = m.o90_r;
  memcpy(g_pia_ddr, m.pia_ddr, 4);
  if (g_pia_ddr[3] == 0)
  {
    g_pia_ddr[3] = 0xFE;
    rom[0xFF21 - ROM_OFFSET] |= 0x04;
  }
  s_vhd_lsn = m.vhd_lsn; s_vhd_buf = m.vhd_buf; s_vhd_status = m.vhd_status; s_vhd_sel = m.vhd_sel;
  fdc = fdcn;
  g_drvsel = dan;
  s_sdc = sdcn;
  Slots_Apply();
  Audio_PsgEnable(g_gmc_present);
  if (g_cpsg_present)
  {
    Audio_AyEnable(true);
    Audio_AyWrite(Snd_Stamp(), 0x10, g_cpsg_ctrl);
    for (uint8_t r = 0; r < 14; r++) Audio_AyWrite(Snd_Stamp(), r, g_cpsg_reg[r]);
  }
  if (g_rs_present) { Rs_Reset(); Rs_ApplyLink(); }
  if (g_ssc_present) Ssc_Reset(Es_Now());
  Bb_Reset();
  NetDw_Flush();
  UpdateSoundOutput();
  Audio_Resync();
  g_resync_cpu_clock = true;
  *wait_state = m.wait_state != 0;
  snprintf(g_state_name_loaded, sizeof g_state_name_loaded, "%.*s", (int)sizeof h.soft, h.soft);
  g_state_last_disk = -1;
  State_RememberName(g_state_name_loaded);
  LogOut.printf("[STATE] chargement %s OK (#%lu, %s)\n", path, (unsigned long)h.seq, h.soft);
  return true;
}

static void State_Hotkey(bool save)
{
  g_rtc_step = STEP_HOTKEY;
  const uint8_t key = sf.menu_key;
  bool w = CPU_in_WAIT_STATE;
  CPU_in_WAIT_STATE = true;
  sf.cpu_halted = true;
  Audio_SetPaused(true);
  char l1[OVL_COLS + 1], l2[OVL_COLS + 1];
  char nm[48];
  State_SoftName(nm, sizeof nm);
  const int pick = State_PickSlot(save);
  if (pick < 0)
  {
    snprintf(l1, sizeof l1, "NO SAVED STATE");
    snprintf(l2, sizeof l2, "for %.*s", OVL_COLS - 4, nm);
    Overlay_Request(l1, l2, 3000);
    Audio_SetPaused(false);
    CPU_in_WAIT_STATE = w;
    sf.cpu_halted = false;
    g_resync_cpu_clock = true;
    while (sf.menu_key == key) vTaskDelay(10);
    g_rtc_step = STEP_IDLE;
    return;
  }
  g_state_slot = (uint8_t)pick;
  snprintf(l1, sizeof l1, "%s STATE %u...", save ? "SAVING" : "LOADING", (unsigned)g_state_slot + 1);
  Overlay_Set(0, l1); Overlay_Set(1, "Please wait"); Overlay_Set(2, nullptr); Overlay_Set(3, nullptr);
  Overlay_Draw();
  bool ok;
  char err[40];
  if (save) ok = State_Save(g_state_slot, w);
  else      ok = State_Load(g_state_slot, &w, err, sizeof err);
  snprintf(l1, sizeof l1, "STATE %u %s", (unsigned)g_state_slot + 1, ok ? (save ? "SAVED" : "LOADED") : (save ? "NOT SAVED" : "NOT LOADED"));
  if (ok) snprintf(l2, sizeof l2, "%.*s", OVL_COLS, nm);
  else     snprintf(l2, sizeof l2, "%s", save ? "SD card missing or full" : err);
  Overlay_Request(l1, l2, ok ? 1200 : 3000);
  Audio_SetPaused(false);
  CPU_in_WAIT_STATE = w;
  sf.cpu_halted = false;
  g_resync_cpu_clock = true;
  while (sf.menu_key == key) vTaskDelay(10);
  g_rtc_step = STEP_IDLE;
}
void State_HotkeyPublic(bool save) { State_Hotkey(save); }
