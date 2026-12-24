// (C) 2026 Luc Dion. Tous droits réservés.

#ifndef CC3_MAIN_H
#define CC3_MAIN_H

#define CC3_HOT IRAM_ATTR __attribute__((optimize("O2", "no-jump-tables")))

#include <stddef.h>
#include "SD_MMC.h"
#include "soc/gpio_reg.h"
#include "EmuMenu.h"

#define FW_VERSION_SHORT "1.1.147"
#define FW_VERSION_DATE  "2026-12-23"

// ---- Broches ----
#define VSYNC_PORT  GPIO_NUM_1
#define SD_PIN_CLK  39
#define SD_PIN_CMD  38
#define SD_PIN_DATA 40

// ---- État général ----
// Écrit tel quel dans les Save States (section « SF ») : ne jamais déplacer un champ.
// Les octets « libre » ne servent plus.
struct MachineState
{
  uint8_t  menu_key;                    // touche USB en cours (code HID), 0 = aucune
  bool     cpu_halted;                  // CPU arrêté par le menu
  bool     disk_flush;                  // écritures à reporter sur la carte SD
  bool     nmi_pin, firq_pin, irq_pin;  // lignes d'interruption, actives à false
  uint8_t  libre0[7];
  bool     cpu_fast;                    // $FFD9 / $FFD8
  uint8_t  libre1;
  uint8_t  vdg_mode;                    // $FF22 bits 3-7, SAM V0-V2 dans les bits 0-2
  uint8_t  libre2[2];
  uint8_t  vdg_page;                    // SAM F0-F6
  uint8_t  libre3;
  uint16_t screen_w;
  bool     kbd_hold;                    // clavier ignoré une lecture après le bouton 1
  uint8_t  libre4[4];
  bool     artifacts;
  bool     cycle_exact;
};
static_assert(sizeof(MachineState) == 30 && offsetof(MachineState, vdg_mode) == 15 && offsetof(MachineState, screen_w) == 20 &&
              offsetof(MachineState, cycle_exact) == 28, "Save States : disposition de MachineState");

struct DiskNames { uint8_t Name_Disk[4][256]; };

// ---- Touches : codes de la norme USB HID (clavier, page 7) ----
enum
{
  MENU_A = 0x04, MENU_B, MENU_C, MENU_D, MENU_E, MENU_F, MENU_G, MENU_H, MENU_I, MENU_J, MENU_K, MENU_L, MENU_M,
  MENU_N, MENU_O, MENU_P, MENU_Q, MENU_R, MENU_S, MENU_T, MENU_U, MENU_V, MENU_W, MENU_X, MENU_Y, MENU_Z,
  MENU_1 = 0x1E, MENU_2, MENU_3, MENU_4, MENU_5, MENU_6, MENU_7, MENU_8, MENU_9, MENU_0,
  MENU_ENTER = 0x28, MENU_ESC, MENU_BACKSPACE,
  MENU_MINUS = 0x2D, MENU_EQUAL,
  MENU_F12 = 0x45,
  MENU_HOME = 0x4A, MENU_PGUP, MENU_DEL, MENU_PGDWN = 0x4E, MENU_RIGHT, MENU_LEFT, MENU_DOWN, MENU_UP,
  MENU_KP_MIN = 0x56, MENU_KP_PLUS
};

// ---- Registres : position dans l'image de la ROM, qui commence à $8000 ----
#define ROM_OFFSET 0x8000
enum
{
  ROM_FF00 = 0xFF00 - ROM_OFFSET, ROM_FF01, ROM_FF02, ROM_FF03,
  ROM_FF20 = 0xFF20 - ROM_OFFSET, ROM_FF21, ROM_FF22, ROM_FF23,
  ROM_FF40 = 0xFF40 - ROM_OFFSET,
  ROM_FF48 = 0xFF48 - ROM_OFFSET, ROM_FF49, ROM_FF4A, ROM_FF4B
};

// ---- Écran ----
#define VIDEO_320 1
#define VIDEO_640 4
void SetVideoMode(uint8_t mode);
void Draw_Line(int x0, int y0, int x1, int y1, int color);

// ---- Carte SD et configuration ----
bool ReadCoCoFile(const char* filename, uint8_t drive);
bool SaveConfigToSD(void);
bool LoadConfigFromSD(void);

#define OC_OFF     0
#define OC_CPU     1
#define OC_MACHINE 2
extern uint8_t g_oc_mode;
void SetOverclockMode(uint8_t mode);

#define SLOT_FDC   0
#define SLOT_ROM   1
#define SLOT_EMPTY 2
#define SLOT_O90   3
#define SLOT_GMC   4
#define SLOT_CPSG  5
#define SLOT_RS232 6
#define SLOT_SSC   7
#define SLOT_LAST  SLOT_SSC
#define SLOT_HAS_ROM(m) ((m) == SLOT_ROM || (m) == SLOT_O90 || (m) == SLOT_GMC || (m) == SLOT_CPSG)
#define MPI_SLOTS  4
#include <stdint.h>
struct SlotConfig
{
  uint8_t mpi;
  uint8_t sw;
  uint8_t mode[MPI_SLOTS];
  uint8_t autostart[MPI_SLOTS];
  char    name[MPI_SLOTS][256];
};
extern SlotConfig g_slotcfg;
extern SlotConfig g_slotcfg_run;
extern bool     g_cart_clock;
extern bool     g_ff40_fdc;
extern uint8_t  g_mpi_reg;
extern bool     g_o90_present;
extern bool     g_gmc_present;
extern bool     g_cpsg_present;

#include "boot_log.h"
#define BOOTLOG(...)  do { if (BOOT_LOG_VERBOSE) LogOut.printf(__VA_ARGS__); } while (0)
#define BOOTLOGLN(s)  do { if (BOOT_LOG_VERBOSE) LogOut.println(s); } while (0)

#endif
