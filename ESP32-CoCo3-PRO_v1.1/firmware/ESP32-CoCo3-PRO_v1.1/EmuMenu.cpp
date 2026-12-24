// (C) 2026 Luc Dion. Tous droits réservés.

#include "EmuMenu.h"
#include "main.h"
#include "gime_font.h"
#include <cstring>
#include "gime_video.h"
#include "gime.h"
#include "rs232.h"
#include "audio.h"
#include "essound.h"
#include "essc.h"
#include "bitbang.h"
#include "modem.h"
#include "cc3net.h"
#include "webui.h"
#include "autorun.h"
#include "bootscreen.h"
#include "health.h"
#include "netshare.h"
#include "cassette.h"
extern uint8_t g_state_slot;
extern bool    g_wait_before_menu;
void State_Describe(uint8_t slot, char *out, size_t n);
void State_CurrentName(char *out, size_t n);
int  State_NextSoftware(void);
bool State_Save(uint8_t slot, bool wait_state);
bool State_Load(uint8_t slot, bool *wait_state, char *err, size_t en);
static void StateMenuChoose(void);
static void BitBangMenuChoose(void);
static void NetMenuChoose(void);

extern uint32_t g_ram_capacity_max;
extern uint32_t g_ram_selected;
extern uint8_t g_artifact_swap;

extern uint8_t *MENU_Backup;
extern uint8_t *MENU_BackupPage2;
extern MachineState sf;
extern volatile bool g_resync_cpu_clock;
extern DiskNames Disk_Drive;
extern char g_dw_name[6][256];
bool DW_Mount(uint8_t d, const char *path);
void DW_Unmount(uint8_t d);
extern volatile bool g_dw_boot_request;
bool State_Delete(uint8_t slot);
int  State_DeleteAll(void);
const char *CartLast_Get(uint8_t mode);
void CartLast_Remember(uint8_t mode, const char *path);
static bool s_menu_exit_all = false;
extern bool g_lowercase_t1;
extern bool g_cpu6309_sel;
extern bool g_cpu6309_run;
extern uint8_t g_mouse_mode;
extern uint8_t g_kbjoy_port;
extern uint8_t g_kbjoy_set;
extern uint8_t g_mouse_sens;
extern bool    g_mouse_hires_pref;
extern uint8_t g_mouse_hr_range;
void HelpMenuChoose(void);
static void Menu_RebootNow(void);
static bool Slot_PendingReboot(void);
static bool Menu_RebootPending(void);
static void Menu_CancelPending(void);
static bool Menu_AskYN(const char *q);

extern bool copyFile(const char *src, const char *dst);
extern bool ValidFirmwareFile(const char *path);
static void File_Browse(uint8_t target);

// Sélecteur de fichiers : une page de noms (dossiers précédés de « / ») et, pour le nom sous le curseur,
// la liste des programmes du disque ou de la cassette (8 + 3 caractères).
#define PICK_ROWS 11
#define LIST_MAX  68
struct PickData
{
  char name[PICK_ROWS][255];
  char list[LIST_MAX][11];
  int  listed;
};
static PickData &Pick(void)
{
  static PickData *p = nullptr;
  if (!p) p = (PickData *)heap_caps_calloc(1, sizeof(PickData), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = (PickData *)calloc(1, sizeof(PickData));
  return *p;
}
struct Picker
{
  const char *exts;        // extensions admises, séparées par « | »
  const char *dir;
  bool files_only;
  int  first, count, cur;  // première entrée de la page, noms dans la page, curseur dans la page
};
static void List_Clear(void);

static uint8_t  s_key_prev = 0;
static uint32_t s_key_next_rep = 0;
static bool Menu_IsRepeatKey(uint8_t k)
{
    return k == MENU_PGUP || k == MENU_PGDWN;
}
static portMUX_TYPE s_toast_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_toast_q[2][54];
static volatile bool s_toast_req = false;
void Menu_ToastLater(const char *l1, const char *l2)
{
    portENTER_CRITICAL(&s_toast_mux);
    strncpy(s_toast_q[0], l1 ? l1 : "", 53); s_toast_q[0][53] = 0;
    strncpy(s_toast_q[1], l2 ? l2 : "", 53); s_toast_q[1][53] = 0;
    s_toast_req = true;
    portEXIT_CRITICAL(&s_toast_mux);
}
void Menu_Toast(const char *l1, const char *l2);
static void Menu_ToastColor(const char *l1, const char *l2, uint8_t fg);
void Menu_ToastClear(void);
// 1.1.83 : alerte en bas de l'écran du menu, rouge clignotante, ms millisecondes (0 = jusqu'à Menu_AlertStop)
static char s_alert_q[2][54];
static volatile bool s_alert_req = false;
static bool s_alert_on = false;
static uint32_t s_alert_next = 0, s_alert_ms = 0, s_alert_end = 0;
static uint8_t s_alert_phase = 0;
void Menu_AlertLater(const char *l1, const char *l2, uint32_t ms)
{
    portENTER_CRITICAL(&s_toast_mux);
    s_alert_ms = ms;
    strncpy(s_alert_q[0], l1 ? l1 : "", 53); s_alert_q[0][53] = 0;
    strncpy(s_alert_q[1], l2 ? l2 : "", 53); s_alert_q[1][53] = 0;
    s_alert_req = true;
    portEXIT_CRITICAL(&s_toast_mux);
}
static volatile bool s_alert_stop = false;
void Menu_AlertStop(void) { s_alert_stop = true; }
static void Menu_AlertPoll(void)
{
    const uint32_t now = millis();
    if (s_alert_stop) { s_alert_stop = false; s_alert_req = false; if (s_alert_on) { s_alert_on = false; Menu_ToastClear(); } return; }
    if (s_alert_req)
    {
        s_alert_req = false;
        if (!s_alert_on) { s_alert_next = now; s_alert_phase = 0; }
        s_alert_on = true;
        s_alert_end = s_alert_ms ? (now + s_alert_ms) | 1u : 0;
    }
    if (s_alert_on && s_alert_end && (int32_t)(now - s_alert_end) >= 0) { s_alert_on = false; Menu_ToastClear(); return; }
    if (!s_alert_on || (int32_t)(now - s_alert_next) < 0) return;
    s_alert_next = now + 500u;
    s_alert_phase ^= 1;
    char a[54], b[54];
    portENTER_CRITICAL(&s_toast_mux);
    memcpy(a, s_alert_q[0], sizeof a); memcpy(b, s_alert_q[1], sizeof b);
    portEXIT_CRITICAL(&s_toast_mux);
    Menu_ToastColor(a, b, s_alert_phase ? 224 : 3);
}
static uint8_t Menu_GetKey(void)
{
    Menu_AlertPoll();
    if (s_toast_req)
    {
        char a[54], b[54];
        portENTER_CRITICAL(&s_toast_mux);
        memcpy(a, s_toast_q[0], sizeof a); memcpy(b, s_toast_q[1], sizeof b);
        s_toast_req = false;
        portEXIT_CRITICAL(&s_toast_mux);
        Menu_Toast(a, b);
    }
    const uint8_t k = sf.menu_key;
    const uint32_t now = millis();
    if (k != s_key_prev)
    {
        s_key_prev = k;
        s_key_next_rep = now + 400;
        return k;
    }
    if (k && Menu_IsRepeatKey(k) && (int32_t)(now - s_key_next_rep) >= 0)
    {
        s_key_next_rep = now + 70;
        return k;
    }
    return 0;
}
static void Menu_KeySync(void)
{
    s_key_prev = sf.menu_key;
    s_key_next_rep = millis() + 400;
}

static char CurrentDiskPath[128] = "/";
static bool s_browse_pc = false;
static uint8_t s_browse_drive = 0;
static char s_pc_listed[128] = "";
static bool s_browse_tape = false;
static bool s_browse_cart = false;

static void DiskPath_GoToRoot(char *path, size_t pathSize)
{
    snprintf(path, pathSize, "/");
}

static void DiskPath_Descend(char *path, size_t pathSize, const char *dirName)
{
    char tmp[128];
    if (strcmp(path, "/") == 0)
        snprintf(tmp, sizeof(tmp), "/%s", dirName);
    else
        snprintf(tmp, sizeof(tmp), "%s/%s", path, dirName);
    strncpy(path, tmp, pathSize - 1);
    path[pathSize - 1] = '\0';
}

static void DiskPath_GoUp(char *path, size_t pathSize)
{
    if (strcmp(path, "/") == 0) return;
    char *lastSlash = strrchr(path, '/');
    if (lastSlash == nullptr || lastSlash == path)
    {
        path[0] = '/';
        path[1] = '\0';
    }
    else
    {
        *lastSlash = '\0';
    }
}

static bool Pc_ExtOk(const char *name, const char *exts)
{
    if (!exts || !exts[0]) return true;
    const size_t ln = strlen(name);
    const char *p = exts;
    while (*p)
    {
        const char *e = strchr(p, '|');
        const size_t le = e ? (size_t)(e - p) : strlen(p);
        if (le && ln >= le && strncasecmp(name + ln - le, p, le) == 0) return true;
        if (!e) break;
        p = e + 1;
    }
    return false;
}
static int Pick_LoadPc(int first, const char *exts, const char *dir)
{
    if (strcmp(dir, s_pc_listed) != 0)
    {
        if (NetShare_List(dir) < 0) { s_pc_listed[0] = 0; return 0; }
        snprintf(s_pc_listed, sizeof s_pc_listed, "%s", dir);
    }
    int n = 0, seen = 0;
    for (int i = 0; i < NetShare_Count() && n < PICK_ROWS; i++)
    {
        bool sub; uint32_t size; const char *name;
        if (!NetShare_Entry(i, &sub, &size, &name)) break;
        if ((!sub && !Pc_ExtOk(name, exts)) || seen++ < first) continue;
        snprintf(Pick().name[n++], sizeof Pick().name[0], sub ? "/%s" : "%s", name);
    }
    return n;
}

static bool Dir_Hidden(const char *name)
{
    static const char *const k_hidden[] = { "ESP-CONFIG", "ESP-DEBUG", "ESP-STATES", "System Volume Information" };
    for (const char *h : k_hidden) if (strcasecmp(name, h) == 0) return true;
    return false;
}

// Lit la page qui commence à l'entrée « first ». Retourne le nombre de noms lus ; à 0, l'ancienne page est intacte.
static int Pick_Load(const Picker &p, int first)
{
    if (s_browse_pc) return Pick_LoadPc(first, p.exts, p.dir);
    File d = SD_MMC.open(p.dir);
    if (!d) return 0;
    int n = 0, seen = 0;
    while (d.isDirectory() && n < PICK_ROWS)
    {
        bool sub = false;
        const String path = d.getNextFileName(&sub);
        if (path.isEmpty()) break;
        const char *base = path.c_str() + path.lastIndexOf('/') + 1;
        const bool keep = sub ? !p.files_only && !Dir_Hidden(base) : Pc_ExtOk(base, p.exts);
        if (!keep || seen++ < first) continue;
        snprintf(Pick().name[n++], sizeof Pick().name[0], sub ? "/%s" : "%s", base);
    }
    d.close();
    return n;
}

static bool Pick_Page(Picker &p, int first)
{
    const int n = Pick_Load(p, first);
    if (n) { p.first = first; p.count = n; }
    return n != 0;
}

static void Pick_Top(Picker &p)
{
    p.first = p.count = p.cur = 0;
    Pick_Page(p, 0);
}

// Déplace le curseur de « step » entrées, en changeant de page au besoin ; s'arrête aux deux bouts.
static void Pick_Move(Picker &p, int step)
{
    if (!p.count) return;
    int want = p.first + p.cur + step;
    if (want < 0) want = 0;
    if (want < p.first && !Pick_Page(p, want - want % PICK_ROWS)) return;
    while (want >= p.first + p.count)
        if (p.count < PICK_ROWS || !Pick_Page(p, p.first + PICK_ROWS)) want = p.first + p.count - 1;
    p.cur = want - p.first;
}

// Curseur sur un nom donné, ou en haut de la liste s'il n'y est pas.
static void Pick_Seek(Picker &p, const char *name)
{
    Pick_Top(p);
    if (!name[0] || !name[1]) return;
    for (int page = 0; p.count && page < 200; page++)
    {
        for (int i = 0; i < p.count; i++)
            if (strcasecmp(Pick().name[i], name) == 0) { p.cur = i; return; }
        if (!Pick_Page(p, p.first + PICK_ROWS)) break;
    }
    Pick_Top(p);
}

static char s_preview_path[192] = "";
static void PopulateDiskContent(const char *FileToLoad)
{
    char tmpBuf[192];
    if (strcmp(CurrentDiskPath, "/") == 0)
        snprintf(tmpBuf, sizeof(tmpBuf), "/%s", FileToLoad);
    else
        snprintf(tmpBuf, sizeof(tmpBuf), "%s/%s", CurrentDiskPath, FileToLoad);
    if (strcmp(tmpBuf, s_preview_path) == 0) return;
    List_Clear();
    snprintf(s_preview_path, sizeof(s_preview_path), "%s", tmpBuf);

    static uint8_t *dir = nullptr;
    if (!dir) dir = (uint8_t *)heap_caps_malloc(9 * 256, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!dir) dir = (uint8_t *)malloc(9 * 256);
    if (!dir) return;
    if (s_browse_pc)
    {
        uint32_t size = 0;
        for (int i = 0; i < NetShare_Count(); i++)
        {
            bool isdir; uint32_t sz; const char *nm;
            if (NetShare_Entry(i, &isdir, &sz, &nm) && !isdir && strcmp(nm, FileToLoad) == 0) { size = sz; break; }
        }
        const uint32_t hdr = size % 256u;
        const uint32_t dirPos = hdr + 256u * 18u * 17u + 512u;
        uint32_t got = 0;
        if (size < dirPos + 9 * 256 || NetShare_Read(tmpBuf, dirPos, 9 * 256, dir, &got) != NS_OK || got != 9 * 256) return;
    }
    else
    {
    File f = SD_MMC.open(tmpBuf, FILE_READ);
    if (!f) return;
    const uint32_t size = f.size();
    const uint32_t hdr = size % 256u;
    const uint32_t dirPos = hdr + 256u * 18u * 17u + 512u;
    if (size < dirPos + 9 * 256 || !f.seek(dirPos) || f.read(dir, 9 * 256) != 9 * 256)
    {
        f.close();
        return;
    }
    f.close();
    }

    int &n = Pick().listed;
    for (uint8_t e = 0; e < 72 && n < LIST_MAX; e++)
    {
        const uint8_t *ent = &dir[e * 32];
        if (ent[0] == 0xFF) break;
        if (ent[0] == 0x00) continue;
        bool ok = ent[11] <= 3;
        for (uint8_t i = 0; i < 11 && ok; i++) ok = ent[i] >= 0x20 && ent[i] < 0x7F;
        if (!ok)
        {
            n = 0;
            return;
        }
        memcpy(Pick().list[n++], ent, 11);
    }
}

static void Tape_Entry(const char *name8, uint8_t type, uint8_t ascii, void *u)
{
    (void)ascii; (void)u;
    int &n = Pick().listed;
    if (n >= LIST_MAX) return;
    for (int i = 0; i < 8; i++) { const char c = name8[i]; Pick().list[n][i] = (c >= 0x20 && c < 0x7F) ? c : '?'; }
    const char *ext = type == 0 ? "BAS" : type == 1 ? "DAT" : type == 2 ? "BIN" : "???";
    memcpy(&Pick().list[n][8], ext, 3);
    n++;
}
static void PopulateTapeContent(const char *FileToLoad)
{
    char tmpBuf[192];
    if (strcmp(CurrentDiskPath, "/") == 0) snprintf(tmpBuf, sizeof(tmpBuf), "/%s", FileToLoad);
    else snprintf(tmpBuf, sizeof(tmpBuf), "%s/%s", CurrentDiskPath, FileToLoad);
    if (strcmp(tmpBuf, s_preview_path) == 0) return;
    List_Clear();
    snprintf(s_preview_path, sizeof(s_preview_path), "%s", tmpBuf);
    Cas_ListTape(tmpBuf, Tape_Entry, nullptr);
}

static void List_Clear(void)
{
    Pick().listed = 0;
    s_preview_path[0] = 0;
}

// Un caractère de 8 x 8 pixels ; rien si la case sort de l'écran.
static void Glyph_Draw(uint8_t c, int x, int y, uint8_t fg, uint8_t bg)
{
    if (!vga || x + 8 > (int)vga->mode.hRes || y + 8 > (int)vga->mode.vRes) return;
    for (int row = 0; row < 8; row++)
    {
        const uint8_t bits = Font_Row(c < 128 ? c : '?', (uint8_t)row);
        uint8_t px[8];
        for (int i = 0; i < 8; i++) px[i] = (bits & (0x80 >> i)) ? fg : bg;
        vga->drawLineFromMemory8(x, y + row, px);
    }
}

static bool s_toast_shown = false;
void Menu_Toast(const char *l1, const char *l2) { s_alert_on = false; Menu_ToastColor(l1, l2, 255); }
static void Menu_ToastColor(const char *l1, const char *l2, uint8_t fg)
{
    if (!vga || !vga->dmaBuffer) return;
    char a[54], b[54];
    snprintf(a, sizeof a, "%-53.53s", l1 ? l1 : "");
    snprintf(b, sizeof b, "%-53.53s", l2 ? l2 : "");
    const int keep = vga->backBuffer;
    s_toast_shown = true;
    for (int i = 0; i < (vga->bufferCount > 0 ? vga->bufferCount : 1); i++)
    {
        vga->backBuffer = i;
        DrawText(a, 0, 28, 0, 0, fg, 3);
        DrawText(b, 0, 29, 0, 0, fg, 3);
        vga->dmaBuffer->flush(i);
    }
    vga->backBuffer = keep;
}

void Menu_ToastClear(void)
{
    s_toast_req = false;
    if (!s_toast_shown || !vga || !vga->dmaBuffer) return;
    s_toast_shown = false;
    const int w = vga->mode.hRes, h = vga->mode.vRes;
    if (h < 240) return;
    for (int i = 0; i < (vga->bufferCount > 0 ? vga->bufferCount : 1); i++)
    {
        const uint8_t c = vga->dmaBuffer->getLineAddr8(222, i)[0];
        for (int y = 224; y < 240; y++) memset(vga->dmaBuffer->getLineAddr8(y, i), c, w);
        vga->dmaBuffer->flush(i);
    }
}

uint8_t Font_Row(uint8_t ch, uint8_t row) { return (ch < 128 && row < 8) ? font_gimeChip[ch * 12 + 1 + row] : 0; }

void DrawText(const char *text, uint8_t col, uint8_t row, uint8_t dx, uint8_t dy, uint8_t fg, uint8_t bg)
{
    int x = col * 6 + dx;
    for (const char *c = text; *c; c++, x += 6) Glyph_Draw((uint8_t)*c, x, row * 8 + dy, fg, bg);
}

// L'image du CoCo (320 x 240, deux pages) est gardée pendant que le menu occupe l'écran.
static void Page_Copy(uint8_t *store, bool restore)
{
    for (int y = 0; y < 240; y++, store += 320)
        for (int x = 0; x < 320; x++)
        {
            if (restore) vga->dot(x, y, store[x]);
            else store[x] = (uint8_t)vga->getPixel(x, y);
        }
}
static void Menu_Blank(void)
{
    for (int pass = 0; pass < 2; pass++) { vga->clear(0); vga->show(); }
}
static void Screen_Save(void)
{
    vga->show();
    Page_Copy(MENU_Backup, false);
    vga->show();
    Page_Copy(MENU_BackupPage2, false);
    Menu_Blank();
}
static void Screen_Restore(void)
{
    Page_Copy(MENU_Backup, true);
    vga->show();
    Page_Copy(MENU_BackupPage2, true);
}

static void EMU_Draw_Menu(void);
void EMULATOR_Menu(void)
{
    Screen_Save();
    EMU_Draw_Menu();
    SaveConfigToSD();
    UsbDev_SaveIfDirty();
    Screen_Restore();
}

extern void Fw_ValidateIfDue(bool now);
extern bool Fw_OtherVersion(char *out, size_t n);
extern bool Fw_BootOther(void);
// =====================================================================
// MAIN MENU : (H)ARDWARE, (M)ONITOR, (D)ATA STORAGE, (C)ART SLOT & COM (U)SB DEVICES, (N)ETWORK,
// (S)YSTEM ; résumé vert à droite
// =====================================================================
#define MN_TOP    16
#define MN_PITCH  12
#define MN_Y_RB   187
#define MN_Y_KEYS 198
#define MN_WHITE  255
#define MN_YELLOW 252
#define MN_GREEN  28
#define MN_RED    224
#define MN_BLUE   3

static inline uint8_t Mn_Y(int i) { return (uint8_t)(MN_TOP + i * MN_PITCH); }

static void Mn_Text(const char *t, int col, int y, uint8_t fg, uint8_t bg, int room = 53)
{
    char b[60];
    const int n = (int)strlen(t);
    if (room > 57) room = 57;
    if (room < 1) return;
    if (n > room) { memcpy(b, t, room - 1); b[room - 1] = '~'; b[room] = 0; }
    else          { memcpy(b, t, n + 1); }
    DrawText(b, (uint8_t)col, 0, 0, (uint8_t)y, fg, bg);
}

static void Mn_Frame(const char *title, const char *keys)
{
    DrawText(title, 0, 0, 0, 0, MN_WHITE, 0);
    if (!strcmp(title, "MAIN MENU"))
        DrawText("Firmware v" FW_VERSION_SHORT " (" FW_VERSION_DATE ")", 24, 0, 0, 0, MN_GREEN, 0);
    else
    {
        const char *v = "v" FW_VERSION_SHORT;
        DrawText(v, (uint8_t)(53 - strlen(v)), 0, 0, 0, MN_GREEN, 0);
    }
    Draw_Line(0, 10, 319, 10, MN_BLUE);
    DrawText(keys, 0, 0, 0, MN_Y_KEYS, MN_GREEN, 0);
    Draw_Line(0, 211, 319, 211, MN_BLUE);
    DrawText("-- ESP32-COCO3-PRO ----- COLOR COMPUTER 3 EMULATOR --", 0, 27, 0, 0, MN_RED, 0);
    DrawText("  (C) 2026 DESIGNED AND DEVELOPED BY LUC DION", 0, 28, 0, 0, MN_BLUE, 0);
}

static void Mn_Row(int i, const char *label, const char *value, uint8_t vcolor, int vcol,
                   bool sel, bool arrows, bool rflag, bool hot, int yadd = 0, bool compact = false)
{
    const int y = Mn_Y(i) + yadd;
    const uint8_t bg = sel ? MN_BLUE : 0;
    if (sel) for (int yy = y - (compact ? 1 : 2); yy < y + (compact ? 9 : 10); yy++) Draw_Line(0, yy, 319, yy, MN_BLUE);
    char vbuf[64];
    const char *tag = nullptr;
    if (value && strchr(value, '\t'))
    {
        snprintf(vbuf, sizeof vbuf, "%s", value);
        char *t = strchr(vbuf, '\t');
        *t = 0;
        tag = t + 1;
        value = vbuf;
    }
    Mn_Text(sel ? ">" : " ", 0, y, MN_WHITE, bg);
    for (int k = 0; label[k] && k < 40; k++)
    {
        const char c[2] = { label[k], 0 };
        DrawText(c, (uint8_t)(1 + k), 0, 0, (uint8_t)y, (hot && k == 0) ? MN_WHITE : MN_YELLOW, bg);
    }
    if (value && value[0])
    {
        const int room = (tag ? 46 : 53) - vcol - (rflag ? 4 : 0);
        if (sel && arrows)
        {
            char b[64];
            snprintf(b, sizeof b, "< %.*s >", room > 4 ? room - 4 : 1, value);
            Mn_Text(b, vcol, y, MN_WHITE, bg, room);
        }
        else Mn_Text(value, vcol, y, sel ? MN_WHITE : vcolor, bg, room);
    }
    if (rflag) Mn_Text("(R)", 50, y, sel ? MN_WHITE : MN_RED, bg);
    if (tag && tag[0] && tag[1])
    {
        const uint8_t tc = tag[0] == 'Y' ? MN_YELLOW : tag[0] == 'G' ? MN_GREEN : tag[0] == 'R' ? MN_RED : MN_WHITE;
        Mn_Text(tag + 1, 47, y, sel ? MN_WHITE : tc, bg, 6);
    }
}

static void Mn_Base(const char *path, char *b, size_t n)
{
    if (!path || !path[0]) { snprintf(b, n, "(empty)"); return; }
    const char *p = strrchr(path, '/');
    snprintf(b, n, "%s", p ? p + 1 : path);
}

struct MnItem
{
    const char *label;
    int vcol;
    void (*value)(char *b, size_t n, uint8_t &color);
    void (*change)(int dir);
    bool (*enter)(void);
    bool (*reboot)(void);
    bool off;
    void (*clear)(void);
};

static void Mn_Redraw2(void (*draw)(void))
{
    for (int pass = 0; pass < 2; pass++) { vga->clear(0); draw(); vga->show(); }
}

struct MnPage
{
    const char *title;
    const MnItem *items; int count;
    int (*build)(MnItem *out, int max);
    const char *hint;
    int (*extra)(int y);
    bool (*poll)(void);
    uint8_t compactFrom;
};
static const char k_mn_sep[] = "-";
static uint8_t s_mn_dyn_compact = 0;
#define MN_DYN_MAX 18
static const MnPage *s_mn_page = nullptr;
static MnItem s_mn_dyn[MN_DYN_MAX];
static const MnItem *s_mn_items = nullptr;
static int s_mn_count = 0, s_mn_sel = 0;
static const char *s_mn_msg = nullptr;
static uint8_t s_mn_msg_color = MN_GREEN;
static const char *const k_mn_sub_keys = "UP/DN select  LEFT/RIGHT change  ENTER  ESC back";

static void Mn_Load(const MnPage *p)
{
    s_mn_page = p;
    if (p->build) { s_mn_count = p->build(s_mn_dyn, MN_DYN_MAX); s_mn_items = s_mn_dyn; }
    else          { s_mn_items = p->items; s_mn_count = p->count; }
    if (s_mn_sel >= s_mn_count) s_mn_sel = s_mn_count - 1;
    if (s_mn_sel < 0) s_mn_sel = 0;
    int s = s_mn_sel;
    while (s < s_mn_count && s_mn_items[s].off) s++;
    if (s >= s_mn_count) { s = s_mn_sel; while (s > 0 && s_mn_items[s].off) s--; }
    s_mn_sel = s;
}

static void Mn_DrawSub(void)
{
    const MnPage *p = s_mn_page;
    Mn_Frame(p->title, k_mn_sub_keys);
    bool any_r = false;
    int y = MN_TOP;
    for (int i = 0; i < s_mn_count; i++)
    {
        const MnItem &it = s_mn_items[i];
        if (it.label == k_mn_sep) { Draw_Line(0, y + 1, 319, y + 1, MN_BLUE); y += 5; continue; }
        const int cf = p->compactFrom == 0xFF ? s_mn_dyn_compact : p->compactFrom;
        const bool cmp = cf && i >= cf;
        char v[64] = "";
        uint8_t c = MN_GREEN;
        if (it.value) it.value(v, sizeof v, c);
        const bool r = it.reboot && it.reboot();
        any_r |= r;
        Mn_Row(i, it.label, v, c, it.vcol, i == s_mn_sel && !it.off, it.change != nullptr && !it.off, r, false, y - Mn_Y(i), cmp);
        y += cmp ? 9 : MN_PITCH;
    }
    y += 4;
    if (p->hint) { y += 4; Mn_Text(p->hint, 1, y, MN_GREEN, 0); y += 12; }
    if (p->extra) p->extra(y);
    if (s_mn_msg) Mn_Text(s_mn_msg, 1, any_r ? MN_Y_RB - 11 : MN_Y_RB, s_mn_msg_color, 0);
    if (any_r) DrawText("Reboot to apply changes", 1, 0, 0, MN_Y_RB, MN_RED, 0);
}

static void Mn_KeysLine(const char *t, uint8_t color, uint8_t bg = 0, bool center = false)
{
    const int x = center ? (320 - 6 * (int)strlen(t)) / 2 : 0;
    for (int pass = 0; pass < 2; pass++)
    {
        for (int yy = MN_Y_KEYS - 2; yy < MN_Y_KEYS + 10; yy++) Draw_Line(0, yy, 319, yy, bg);
        DrawText(t, 0, 0, (uint8_t)x, MN_Y_KEYS, color, bg);
        vga->show();
    }
}

static void Menu_Beep(void)
{
    const uint8_t old = Audio_GetTestTone();
    Audio_SetTestTone(1);
    vTaskDelay(pdMS_TO_TICKS(120));
    Audio_SetTestTone(old);
}
static int Mn_Ask(const char *q, const char *keys)
{
    Menu_KeySync();
    if (strncmp(q, "REBOOT", 6) == 0) Menu_Beep();
    int answer = 0;
    bool phase = true;
    uint32_t t0 = millis() - 1000;
    while (!answer)
    {
        if (millis() - t0 >= 700)
        {
            t0 = millis();
            if (phase) Mn_KeysLine(q, MN_RED, MN_BLUE, true);
            else       Mn_KeysLine(keys, MN_GREEN);
            phase = !phase;
        }
        const uint8_t k = Menu_GetKey();
        if (k == MENU_Y) answer = 1;
        else if (k == MENU_N) answer = 2;
        else if (k == MENU_ESC) answer = 3;
        vTaskDelay(20);
    }
    Menu_KeySync();
    Mn_KeysLine(keys, MN_GREEN);
    return answer;
}
static bool Mn_AskYN(const char *q)
{
    char b[64];
    snprintf(b, sizeof b, "%s  Y / N", q);
    return Mn_Ask(b, k_mn_sub_keys) == 1;
}

static bool Mn_Page(const MnPage *p)
{
    s_mn_sel = 0;
    s_mn_msg = nullptr;
    Mn_Load(p);
    Mn_Redraw2(Mn_DrawSub);
    Menu_KeySync();
    uint32_t tpoll = millis();
    while (1)
    {
        const uint8_t k = Menu_GetKey();
        bool redraw = false;
        const MnItem it = s_mn_items[s_mn_sel];
        if (k == MENU_UP || k == MENU_DOWN)
        {
            int s = s_mn_sel;
            do { s += (k == MENU_UP) ? -1 : 1; } while (s >= 0 && s < s_mn_count && s_mn_items[s].off);
            if (s >= 0 && s < s_mn_count) { s_mn_sel = s; s_mn_msg = nullptr; redraw = true; }
        }
        else if ((k == MENU_LEFT || k == MENU_RIGHT) && it.change && !it.off)
        {
            it.change(k == MENU_LEFT ? -1 : 1);
            redraw = true;
        }
        else if (k == MENU_ENTER && !it.off)
        {
            if (it.enter)
            {
                const int sel = s_mn_sel;
                s_mn_msg = nullptr;
                if (it.enter()) return true;
                s_mn_sel = sel;
                Mn_Load(p);
                Menu_KeySync();
            }
            else if (it.change) it.change(1);
            redraw = true;
        }
        else if (k == MENU_DEL && it.clear && !it.off)
        {
            it.clear();
            redraw = true;
        }
        else if (k == MENU_ESC)
        {
            Menu_KeySync();
            s_mn_msg = nullptr;
            return false;
        }
        if (p->poll && millis() - tpoll >= 1000)
        {
            tpoll = millis();
            if (p->poll()) redraw = true;
        }
        if (redraw) { Mn_Load(p); Mn_Redraw2(Mn_DrawSub); }
        vTaskDelay(2);
    }
}

static void V_Cpu(char *b, size_t n, uint8_t &c)  { snprintf(b, n, "%s", g_cpu6309_sel ? "HD6309" : "MC6809"); c = MN_GREEN; }
static void C_Cpu(int)                            { g_cpu6309_sel = !g_cpu6309_sel; }
static bool R_Cpu(void)                           { return g_cpu6309_sel != g_cpu6309_run; }
static void V_Ram(char *b, size_t n, uint8_t &c)
{
    const unsigned kb = (unsigned)(g_ram_selected / 1024);
    if (kb >= 1024) snprintf(b, n, "%u MB", kb / 1024); else snprintf(b, n, "%u KB", kb);
    c = MN_GREEN;
}
static void C_Ram(int dir)
{
    static const uint32_t k[3] = { 512u * 1024u, 2u * 1024u * 1024u, 4u * 1024u * 1024u };
    int i = 0;
    for (int j = 0; j < 3; j++) if (g_ram_selected == k[j]) i = j;
    for (int t = 0; t < 3; t++)
    {
        i = (i + (dir < 0 ? 2 : 1)) % 3;
        if (k[i] <= g_ram_capacity_max) break;
    }
    g_ram_selected = k[i];
}
static bool R_Ram(void)                           { return g_ram_selected != gime_ram_size(); }
static void V_Gime(char *b, size_t n, uint8_t &c) { snprintf(b, n, "%s", gime_is_1987() ? "1987 (timer +1)" : "1986 (timer +2)"); c = MN_GREEN; }
static void C_Gime(int)                           { gime_set_1987(!gime_is_1987()); }
static void V_Oc(char *b, size_t n, uint8_t &c)
{
    snprintf(b, n, "%s", g_oc_mode == OC_OFF ? "OFF (cycle accurate)" : (g_oc_mode == OC_CPU ? "CPU" : "CPU + GIME (machine)"));
    c = g_oc_mode == OC_OFF ? MN_GREEN : MN_RED;
}
static void C_Oc(int dir)
{
    if (dir >= 0) SetOverclockMode(g_oc_mode == OC_OFF ? OC_CPU : (g_oc_mode == OC_CPU ? OC_MACHINE : OC_OFF));
    else          SetOverclockMode(g_oc_mode == OC_OFF ? OC_MACHINE : (g_oc_mode == OC_MACHINE ? OC_CPU : OC_OFF));
}
static const MnItem k_mn_hw[] = {
    { "CPU",               22, V_Cpu,  C_Cpu,  nullptr, R_Cpu,  false },
    { "EXPANSION RAM",     22, V_Ram,  C_Ram,  nullptr, R_Ram,  false },
    { "GIME CHIP VERSION", 22, V_Gime, C_Gime, nullptr, nullptr, false },
    { "OVERCLOCK",         22, V_Oc,   C_Oc,   nullptr, nullptr, false },
};

static void V_Mon(char *b, size_t n, uint8_t &c)  { snprintf(b, n, "%s", gime_video_monitor_rgb() ? "RGB" : "COMPOSITE"); c = MN_GREEN; }
static void C_Mon(int)
{
    gime_video_set_monitor_rgb(!gime_video_monitor_rgb());
    sf.artifacts = !gime_video_monitor_rgb();
}
static void V_Art(char *b, size_t n, uint8_t &c)
{
    snprintf(b, n, "%s", !sf.artifacts ? "DISABLED" : (g_artifact_swap ? "BLUE-RED" : "RED-BLUE"));
    c = sf.artifacts ? MN_GREEN : MN_RED;
}
static void C_Art(int dir)
{
    int st = !sf.artifacts ? 0 : (g_artifact_swap ? 2 : 1);
    st = (st + (dir < 0 ? 2 : 1)) % 3;
    sf.artifacts = st != 0;
    g_artifact_swap = st == 2;
}
static void V_Aud(char *b, size_t n, uint8_t &c)  { snprintf(b, n, "%s", Audio_GetStereo() ? "STEREO" : "MONO"); c = MN_GREEN; }
static void C_Aud(int)                            { Audio_SetStereo(!Audio_GetStereo()); }
static void V_EsVol(char *b, size_t n, uint8_t &c)
{
    const unsigned v = Es_GetOutVolume(), k = v / 10u;
    char bar[11];
    for (unsigned i = 0; i < 10; i++) bar[i] = i < k ? '#' : '.';
    bar[10] = 0;
    snprintf(b, n, "[%s] %3u %%%s", bar, v, Es_Present() ? "" : " OFF");
    c = !Es_Present() ? MN_RED : (v ? MN_GREEN : MN_RED);
}
static void C_EsVol(int dir)
{
    int v = (int)Es_GetOutVolume() + (dir < 0 ? -10 : 10);
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    Es_SetOutVolume((uint8_t)v);
}
static uint8_t s_sil = 0;
static void V_Sil(char *b, size_t n, uint8_t &c)
{
    static const char *k[5] = { "AUTO (DEFAULT)", "FLOOR", "FLOOR +3 %", "MIDDLE", "PIN OFF (NO SOUND)" };
    snprintf(b, n, "%s", k[s_sil]);
    c = s_sil == 4 ? MN_RED : MN_GREEN;
}
static void C_Sil(int dir) { s_sil = (uint8_t)((s_sil + (dir < 0 ? 4 : 1)) % 5); Audio_SetSilence(s_sil); }
static const MnItem k_mn_mon[] = {
    { "COCO 3 MONITOR",           27, V_Mon, C_Mon, nullptr, nullptr, false },
    { "ARTIFACT COLORS (COCO 2)", 27, V_Art, C_Art, nullptr, nullptr, false },
    { "AUDIO OUTPUT",             27, V_Aud, C_Aud, nullptr, nullptr, false },
    { "ESP SOUND VOLUME",         27, V_EsVol, C_EsVol, nullptr, nullptr, false },
    { "AUDIO SILENCE TEST",       27, V_Sil, C_Sil, nullptr, nullptr, false },
};

static void V_DrvN(int d, char *b, size_t n, uint8_t &c)
{
    Mn_Base((const char *)Disk_Drive.Name_Disk[d], b, n);
    c = Disk_Drive.Name_Disk[d][0] ? MN_GREEN : MN_RED;
}
static void V_Drv0(char *b, size_t n, uint8_t &c) { V_DrvN(0, b, n, c); }
static void V_Drv1(char *b, size_t n, uint8_t &c) { V_DrvN(1, b, n, c); }
static void V_Drv2(char *b, size_t n, uint8_t &c) { V_DrvN(2, b, n, c); }
static void V_Drv3(char *b, size_t n, uint8_t &c) { V_DrvN(3, b, n, c); }
static bool E_Drv0(void) { File_Browse(0); return false; }
static bool E_Drv1(void) { File_Browse(1); return false; }
static bool E_Drv2(void) { File_Browse(2); return false; }
static bool E_Drv3(void) { File_Browse(3); return false; }
static __attribute__((unused)) void V_Vd(char *b, size_t n, uint8_t &c)
{
    int k = 0;
    for (int i = 0; i < 6; i++) if (g_dw_name[i][0]) k++;
    if (!k) { snprintf(b, n, "none"); c = MN_RED; return; }
    char nm[40];
    const int first = g_dw_name[4][0] ? 4 : 0;
    int i0 = first;
    if (!g_dw_name[i0][0]) for (int i = 0; i < 6; i++) if (g_dw_name[i][0]) { i0 = i; break; }
    Mn_Base(g_dw_name[i0], nm, sizeof nm);
    if (k > 1) snprintf(b, n, "%s +%d", nm, k - 1); else snprintf(b, n, "%s", nm);
    c = MN_GREEN;
}
static bool Mn_Browse(uint8_t unit)
{
    File_Browse(unit);
    if (s_menu_exit_all) { s_menu_exit_all = false; return true; }
    return false;
}
static bool E_X0(void) { return Mn_Browse(4); }
static bool E_X1(void) { return Mn_Browse(5); }
static bool E_H0(void) { return Mn_Browse(6); }
static bool E_H1(void) { return Mn_Browse(7); }
static void Drv_Eject(uint8_t d) { Disk_Drive.Name_Disk[d][0] = 0; ReadCoCoFile("", d); }
static void K_Drv0(void) { Drv_Eject(0); }
static void K_Drv1(void) { Drv_Eject(1); }
static void K_Drv2(void) { Drv_Eject(2); }
static void K_Drv3(void) { Drv_Eject(3); }
static void K_X0(void) { DW_Unmount(0); }
static void K_X1(void) { DW_Unmount(1); }
static void K_H0(void) { DW_Unmount(4); }
static void K_H1(void) { DW_Unmount(5); }
static void V_Boot(char *b, size_t n, uint8_t &c)
{
    if (g_dw_name[0][0]) { snprintf(b, n, "ENTER: boot from /X0"); c = MN_GREEN; }
    else { snprintf(b, n, "no disk in /X0"); c = MN_RED; }
}
static bool E_Boot(void)
{
    if (!g_dw_name[0][0]) { s_mn_msg = "No disk in /X0."; s_mn_msg_color = MN_RED; return false; }
    g_dw_boot_request = true;
    vTaskDelay(200);
    return true;
}
static bool Pg_State(void);
static bool Pg_Cas(void);
static void V_Cas(char *b, size_t n, uint8_t &c)
{
    const uint8_t m = Cas_Mode();
    if (m == CAS_EMPTY) { snprintf(b, n, "no tape"); c = MN_RED; return; }
    char nm[40]; Mn_Base(Cas_Name(), nm, sizeof nm);
    snprintf(b, n, "%s%s", m == CAS_RECORD ? "REC " : "", nm); c = m == CAS_RECORD ? MN_YELLOW : MN_GREEN;
}
static bool E_Cas(void) { return Pg_Cas(); }
static void K_Cas(void) { Cas_Eject(); }
static bool Pg_Cart(void);
static bool Pg_Net(void);
static bool Pg_Mouse(void);
static void V_State(char *b, size_t n, uint8_t &c) { snprintf(b, n, "4 slots (F5 / F8)"); c = MN_GREEN; }
static bool E_State(void) { return Pg_State(); }
static void V_Soon(char *b, size_t n, uint8_t &c) { snprintf(b, n, "coming soon"); c = MN_BLUE; }
static void V_DwN(int u, char *b, size_t n, uint8_t &c) { Mn_Base(g_dw_name[u], b, n); c = g_dw_name[u][0] ? MN_GREEN : MN_RED; }
static void V_X0(char *b, size_t n, uint8_t &c) { V_DwN(0, b, n, c); }
static void V_X1(char *b, size_t n, uint8_t &c) { V_DwN(1, b, n, c); }
static void V_H0(char *b, size_t n, uint8_t &c) { V_DwN(4, b, n, c); }
static void V_H1(char *b, size_t n, uint8_t &c) { V_DwN(5, b, n, c); }
static const MnItem k_mn_sto[] = {
    { "DRIVE 0",            22, V_Drv0,  nullptr, E_Drv0,  nullptr, false, K_Drv0 },
    { "DRIVE 1",            22, V_Drv1,  nullptr, E_Drv1,  nullptr, false, K_Drv1 },
    { "DRIVE 2",            22, V_Drv2,  nullptr, E_Drv2,  nullptr, false, K_Drv2 },
    { "DRIVE 3",            22, V_Drv3,  nullptr, E_Drv3,  nullptr, false, K_Drv3 },
    { k_mn_sep,             22, nullptr, nullptr, nullptr, nullptr, true,  nullptr },
    { "DRIVEWIRE /X0",      22, V_X0,    nullptr, E_X0,    nullptr, false, K_X0 },
    { "DRIVEWIRE /X1",      22, V_X1,    nullptr, E_X1,    nullptr, false, K_X1 },
    { "HARD DISK VHD 0",    22, V_H0,    nullptr, E_H0,    nullptr, false, K_H0 },
    { "HARD DISK VHD 1",    22, V_H1,    nullptr, E_H1,    nullptr, false, K_H1 },
    { "BOOT NITROS-9",      22, V_Boot,  nullptr, E_Boot,  nullptr, false, nullptr },
    { k_mn_sep,             22, nullptr, nullptr, nullptr, nullptr, true,  nullptr },
    { "SAVE / LOAD STATE",  22, V_State, nullptr, E_State, nullptr, false, nullptr },
    { "CASSETTE",           22, V_Cas,   nullptr, E_Cas,   nullptr, false, K_Cas },
};

static void V_Slot(char *b, size_t n, uint8_t &c)
{
    if (g_slotcfg.mpi)                         snprintf(b, n, "MULTI-PAK (4 slots)");
    else if (g_slotcfg.mode[0] == SLOT_FDC)    snprintf(b, n, "DISK BASIC (FD-502)");
    else if (g_slotcfg.mode[0] == SLOT_EMPTY)  snprintf(b, n, "EMPTY");
    else if (g_slotcfg.mode[0] == SLOT_RS232)  snprintf(b, n, "RS-232 PAK");
    else if (g_slotcfg.mode[0] == SLOT_SSC)    snprintf(b, n, "SPEECH/SOUND PAK");
    else { char nm[40]; Mn_Base(g_slotcfg.name[0], nm, sizeof nm); snprintf(b, n, "%s", nm); }
    c = (!g_slotcfg.mpi && g_slotcfg.mode[0] == SLOT_EMPTY) ? MN_RED : MN_GREEN;
}
static void V_Bb(char *b, size_t n, uint8_t &c)
{
    static const char *const k_bb[BB_MODE_COUNT] = { "OFF", "PRINTER -> SD", "DRIVEWIRE (/x0-/x3)", "UART 41/42", "DRIVEWIRE Wi-Fi", "MODEM Wi-Fi" };
    snprintf(b, n, "%s", k_bb[g_bb_mode < BB_MODE_COUNT ? g_bb_mode : 0]);
    c = g_bb_mode ? MN_GREEN : MN_RED;
}
static void V_Rs(char *b, size_t n, uint8_t &c)
{
    int slot = -1;
    for (int i = 0; i < (g_slotcfg.mpi ? MPI_SLOTS : 1); i++) if (g_slotcfg.mode[i] == SLOT_RS232) slot = i;
    if (slot < 0) { snprintf(b, n, "OFF"); c = MN_RED; return; }
    if (g_slotcfg.mpi) snprintf(b, n, "MULTI-PAK SLOT %d", slot + 1); else snprintf(b, n, "IN CARTRIDGE SLOT");
    c = MN_GREEN;
}
static __attribute__((unused)) void V_Mpi(char *b, size_t n, uint8_t &c)
{
    if (!g_slotcfg.mpi) { snprintf(b, n, "OFF"); c = MN_RED; return; }
    snprintf(b, n, "ON, SWITCH ON SLOT %d", g_slotcfg.sw + 1);
    c = MN_GREEN;
}

static void V_Lc(char *b, size_t n, uint8_t &c)   { snprintf(b, n, "%s", g_lowercase_t1 ? "ENABLED" : "DISABLED"); c = g_lowercase_t1 ? MN_GREEN : MN_RED; }
static void C_Lc(int)                             { g_lowercase_t1 = !g_lowercase_t1; }
static void V_UsbSt(char *b, size_t n, uint8_t &c) { extern bool Usb_Summary(char *, size_t); c = Usb_Summary(b, n) ? MN_YELLOW : MN_GREEN; }
static bool Pg_Usb(void);

static void Menu_FirmwareFlow(void);
static void V_Fw(char *b, size_t n, uint8_t &c)   { snprintf(b, n, ".FLH on SD card (.BIN: FLASHNOW)"); c = MN_GREEN; }
static bool E_Fw(void)                            { Menu_FirmwareFlow(); return false; }
static __attribute__((unused)) void V_Ver(char *b, size_t n, uint8_t &c)  { snprintf(b, n, "v" FW_VERSION_SHORT " (" FW_VERSION_DATE ")"); c = MN_GREEN; }
static bool E_Reboot(void)
{
    if (Mn_AskYN(Menu_RebootPending() ? "REBOOT TO APPLY CHANGES?" : "REBOOT THE ESP32-COCO3?")) Menu_RebootNow();
    return false;
}
static void V_Help(char *b, size_t n, uint8_t &c) { snprintf(b, n, "keys and options"); c = MN_GREEN; }
static bool E_Help(void)                          { HelpMenuChoose(); return false; }
static void Menu_PrevVersion(void);
static void V_Prev(char *b, size_t n, uint8_t &c)
{
    char v[40];
    if (Fw_OtherVersion(v, sizeof v)) { snprintf(b, n, "%s", v); c = MN_GREEN; }
    else { snprintf(b, n, "none"); c = MN_RED; }
}
static bool E_Prev(void) { char v[40]; if (Fw_OtherVersion(v, sizeof v)) Menu_PrevVersion(); return false; }
static void V_Log(char *b, size_t n, uint8_t &c)  { snprintf(b, n, "log + screenshot -> SD"); c = MN_GREEN; }
static bool E_Log(void)
{
    extern volatile bool g_req_log;
    g_req_log = true;
    return true;
}
static bool Menu_TextInput(const char *prompt, char *out, size_t outsz, uint8_t y);
static const char *const k_ar_mode[AR_MODES] = { "OFF", "COMMAND", "FILE /ESP-BOOT/AUTORUN.TXT" };
static void V_ArMode(char *b, size_t n, uint8_t &c)
{
    const uint8_t m = Autorun_Mode();
    if (m == AR_FILE && !Autorun_FileExists()) { snprintf(b, n, "FILE (AUTORUN.TXT missing)"); c = MN_YELLOW; return; }
    snprintf(b, n, "%s", k_ar_mode[m < AR_MODES ? m : 0]); c = m ? MN_GREEN : MN_RED;
}
static void C_ArMode(int dir)  { Autorun_SetMode((uint8_t)((Autorun_Mode() + (dir < 0 ? AR_MODES - 1 : 1)) % AR_MODES)); }
static void V_ArCmd(char *b, size_t n, uint8_t &c)  { snprintf(b, n, "%s", Autorun_Command()[0] ? Autorun_Command() : "(none) ENTER to type"); c = Autorun_Command()[0] ? MN_GREEN : MN_RED; }
static bool E_ArCmd(void)
{
    char cmd[100];
    strncpy(cmd, Autorun_Command(), sizeof cmd - 1); cmd[sizeof cmd - 1] = 0;
    if (Menu_TextInput("Command typed at start (ex: RUN\"GAME\"):", cmd, sizeof cmd, 21))
    {
        Autorun_SetCommand(cmd);
        if (cmd[0] && Autorun_Mode() == AR_OFF) Autorun_SetMode(AR_COMMAND);
        s_mn_msg = "Saved. It will be typed at the next start."; s_mn_msg_color = MN_GREEN;
    }
    Menu_KeySync();
    return false;
}
static void V_ArSt(char *b, size_t n, uint8_t &c)   { Autorun_StatusLine(b, n); c = MN_GREEN; }
static const char *const k_bs_mode[BS_MODES] = { "OFF", "LOGO + MUSIC", "SD CARD (/ESP-BOOT)" };
static const char *const k_bs_end[BS_ENDS]   = { "KEY OR BUTTON", "5 s", "10 s", "30 s" };
static void V_BsMode(char *b, size_t n, uint8_t &c) { const uint8_t m = BootScreen_Mode(); snprintf(b, n, "%s", k_bs_mode[m < BS_MODES ? m : 0]); c = m ? MN_GREEN : MN_RED; }
static void C_BsMode(int dir)  { BootScreen_SetMode((uint8_t)((BootScreen_Mode() + (dir < 0 ? BS_MODES - 1 : 1)) % BS_MODES)); }
static void V_BsEnd(char *b, size_t n, uint8_t &c)  { const uint8_t e = BootScreen_End(); snprintf(b, n, "%s", k_bs_end[e < BS_ENDS ? e : 0]); c = MN_GREEN; }
static void C_BsEnd(int dir)   { BootScreen_SetEnd((uint8_t)((BootScreen_End() + (dir < 0 ? BS_ENDS - 1 : 1)) % BS_ENDS)); }
static void V_BsSd(char *b, size_t n, uint8_t &c)   { BootScreen_Describe(b, n); c = BootScreen_Mode() == BS_SD ? MN_GREEN : MN_BLUE; }
template <int I> static void V_Hl(char *b, size_t n, uint8_t &c)
{
    const char *l; uint8_t lv;
    Health_Row(I, &l, b, n, &lv);
    c = lv == HL_BAD ? MN_RED : lv == HL_WARN ? MN_YELLOW : lv == HL_INFO ? MN_WHITE : MN_GREEN;
}
static void (*const k_hl_v[HEALTH_ROWS])(char *, size_t, uint8_t &) = {
    V_Hl<0>, V_Hl<1>, V_Hl<2>, V_Hl<3>, V_Hl<4>, V_Hl<5>, V_Hl<6>, V_Hl<7>,
    V_Hl<8>, V_Hl<9>, V_Hl<10>, V_Hl<11>, V_Hl<12>, V_Hl<13>, V_Hl<14>, V_Hl<15>, V_Hl<16> };
static int B_Health(MnItem *o, int max)
{
    int k = 0;
    for (int i = 0; i < HEALTH_ROWS && k < max; i++)
    {
        const char *l; char v[8]; uint8_t lv;
        Health_Row(i, &l, v, 1, &lv);
        o[k++] = MnItem{ l, 15, k_hl_v[i], nullptr, nullptr, nullptr, true, nullptr };
    }
    return k;
}
static int X_Health(int y)
{
    y += 2;
    Mn_Text("Emulation is paused here; the web page shows live", 1, y, MN_GREEN, 0); y += 9;
    Mn_Text("values. Bars: each # = 10 %. No voltage sensor.", 1, y, MN_GREEN, 0); y += 9;
    return y;
}
static bool P_Health(void) { static uint32_t t = 0; if (millis() - t < 1000) return false; t = millis(); return true; }
static const MnPage k_pg_health = { "MENU > SYSTEM > HARDWARE HEALTH", nullptr, 0, B_Health, nullptr, X_Health, P_Health, 1 };
static bool Mn_Page(const MnPage *p);
static bool E_Health(void) { Health_RefreshSd(); Mn_Page(&k_pg_health); return false; }

static const char *const k_sv_delay[SV_COUNT] = { "OFF", "5 min", "10 min", "20 min", "30 min" };
static const char *const k_sv_kind[SVK_COUNT] = { "BLACK SCREEN", "LOGO", "SD CARD (/ESP-BOOT)" };
static void V_SvDel(char *b, size_t n, uint8_t &c)  { const uint8_t d = Saver_Delay(); snprintf(b, n, "%s", k_sv_delay[d < SV_COUNT ? d : 0]); c = d ? MN_GREEN : MN_RED; }
static void C_SvDel(int dir)   { Saver_SetDelay((uint8_t)((Saver_Delay() + (dir < 0 ? SV_COUNT - 1 : 1)) % SV_COUNT)); }
static void V_SvKind(char *b, size_t n, uint8_t &c) { const uint8_t k = Saver_Kind(); snprintf(b, n, "%s", k_sv_kind[k < SVK_COUNT ? k : 0]); c = MN_GREEN; }
static void C_SvKind(int dir)  { Saver_SetKind((uint8_t)((Saver_Kind() + (dir < 0 ? SVK_COUNT - 1 : 1)) % SVK_COUNT)); }
static void V_SvSnd(char *b, size_t n, uint8_t &c)  { snprintf(b, n, "%s", Saver_Sound() ? "ON" : "OFF"); c = Saver_Sound() ? MN_GREEN : MN_RED; }
static void C_SvSnd(int)       { Saver_SetSound(!Saver_Sound()); }
static const MnItem k_mn_sys[] = {
    { "BOOT SCREEN",      22, V_BsMode, C_BsMode, nullptr, nullptr, false },
    { "  ENDS WITH",      22, V_BsEnd,  C_BsEnd,  nullptr, nullptr, false },
    { "  SD CARD HAS",    22, V_BsSd,   nullptr,  nullptr, nullptr, true  },
    { k_mn_sep,           22, nullptr,  nullptr,  nullptr, nullptr, true  },
    { "SCREEN SAVER",     22, V_SvDel,  C_SvDel,  nullptr, nullptr, false },
    { "  SHOWS",          22, V_SvKind, C_SvKind, nullptr, nullptr, false },
    { "  SOUND",          22, V_SvSnd,  C_SvSnd,  nullptr, nullptr, false },
    { k_mn_sep,           22, nullptr,  nullptr,  nullptr, nullptr, true  },
    { "AUTORUN",          22, V_ArMode, C_ArMode, nullptr, nullptr, false },
    { "  COMMAND",        22, V_ArCmd,  nullptr,  E_ArCmd, nullptr, false },
    { "  THIS START",     22, V_ArSt,   nullptr,  nullptr, nullptr, true  },
    { k_mn_sep,           22, nullptr,  nullptr,  nullptr, nullptr, true  },
    { "HARDWARE HEALTH",  22, nullptr, nullptr, E_Health, nullptr, false },
    { "FIRMWARE UPDATE",  22, V_Fw,   nullptr, E_Fw,     nullptr, false },
    { "PREVIOUS VERSION", 22, V_Prev, nullptr, E_Prev,   nullptr, false },
    { "REBOOT",           22, nullptr, nullptr, E_Reboot, Menu_RebootPending, false },
    { "HELP (F10)",       22, V_Help, nullptr, E_Help,   nullptr, false },
    { "TESTER LOG (F9)",  22, V_Log,  nullptr, E_Log,    nullptr, false },
};

static int s_mn_main_sel = 2;
static void Mn_MainValue(int i, char *b, size_t n, uint8_t &c)
{
    c = MN_GREEN;
    switch (i)
    {
    case 0:
    {
        char ram[12];
        const unsigned kb = (unsigned)(g_ram_selected / 1024);
        if (kb >= 1024) snprintf(ram, sizeof ram, "%u MB", kb / 1024); else snprintf(ram, sizeof ram, "%u KB", kb);
        snprintf(b, n, "%s  %s  GIME %s", g_cpu6309_sel ? "HD6309" : "MC6809", ram, gime_is_1987() ? "1987" : "1986");
        break;
    }
    case 1:
        snprintf(b, n, "%s  %s  %s", gime_video_monitor_rgb() ? "RGB" : "COMPOSITE",
                 !sf.artifacts ? "NO ARTIFACT" : (g_artifact_swap ? "BLUE-RED" : "RED-BLUE"), Audio_GetStereo() ? "STEREO" : "MONO");
        break;
    case 2: { char nm[40]; Mn_Base((const char *)Disk_Drive.Name_Disk[0], nm, sizeof nm); snprintf(b, n, "D0    %s", nm); if (!Disk_Drive.Name_Disk[0][0]) c = MN_RED; break; }
    case 3: V_Slot(b, n, c); break;
    case 4:
    {
        static const char *const k_kind[4] = { "AUTO", "KEYBOARD", "MOUSE", "GAMEPAD" };
        const char *r = k_kind[UsbPort_Kind(0) & 3];
        const char *l = k_kind[UsbPort_Kind(1) & 3];
        snprintf(b, n, "R: %s  L: %s", r, l);
        break;
    }
    case 5: Net_StatusLine(b, n); if (!Net_Enabled()) c = MN_RED; break;
    case 6: snprintf(b, n, "UPDATE  REBOOT  HELP"); break;
    }
}
static const char *const k_mn_main[7] = { "HARDWARE", "MONITOR", "DATA STORAGE", "CART SLOT & COM", "USB DEVICES", "NETWORK", "SYSTEM" };
static const uint8_t k_mn_order[7] = { 2, 0, 1, 3, 4, 5, 6 };
static const uint8_t k_mn_main_row[7] = { 8, 9, 0, 10, 11, 12, 13 };
#define MN_SEP_Y  110
#define MN_SEP_ADD 4
extern bool Usb_KeyboardOnline(void);

static const char *const k_mn_main_keys = "UP/DN select  ENTER open  ESC exit  D H M C U N S";
static void Mn_DrawMain(void)
{
    Mn_Frame("MAIN MENU", k_mn_main_keys);
    for (int i = 0; i < 7; i++)
    {
        char v[64]; uint8_t c;
        Mn_MainValue(i, v, sizeof v, c);
        const bool r = (i == 0 && (R_Cpu() || R_Ram())) || (i == 3 && Slot_PendingReboot());
        const int row = k_mn_main_row[i];
        const int yadd = row > 7 ? MN_SEP_ADD : 0;
        const bool sel = i == s_mn_main_sel;
        Mn_Row(row, k_mn_main[i], v, c, 20, sel, false, r, true, yadd);
        if (i == 4)
        {
            const bool kb = Usb_KeyboardOnline();
            const bool chg = kb && UsbKbd_Changed();
            Mn_Text("KBD", 47, Mn_Y(row) + yadd, sel ? MN_WHITE : (chg ? MN_YELLOW : (kb ? MN_GREEN : MN_RED)), sel ? MN_BLUE : 0);
        }
    }
    static const char *const k_lbl[7] = { "D1", "D2", "D3", "/X0", "/X1", "VHD 0", "VHD 1" };
    for (int k = 0; k < 7; k++)
    {
        const char *path = k < 3 ? (const char *)Disk_Drive.Name_Disk[k + 1]
                                 : g_dw_name[k == 3 ? 0 : (k == 4 ? 1 : (k == 5 ? 4 : 5))];
        char nm[40], v[48];
        Mn_Base(path, nm, sizeof nm);
        snprintf(v, sizeof v, "%-6s%s", k_lbl[k], nm);
        Mn_Text(v, 20, Mn_Y(1 + k), path[0] ? MN_GREEN : MN_RED, 0, 33);
    }
    Draw_Line(0, MN_SEP_Y, 319, MN_SEP_Y, MN_BLUE);
}

static int Mn_Pos(int id) { for (int p = 0; p < 7; p++) if (k_mn_order[p] == id) return p; return 0; }

#define MN_N(a) ((int)(sizeof a / sizeof a[0]))
static const MnPage k_pg_hw  = { "MENU > HARDWARE",     k_mn_hw,  MN_N(k_mn_hw),  nullptr, nullptr, nullptr, nullptr };
static const MnPage k_pg_mon = { "MENU > MONITOR",      k_mn_mon, MN_N(k_mn_mon), nullptr, nullptr, nullptr, nullptr };
static const MnPage k_pg_sto = { "MENU > DATA STORAGE", k_mn_sto, MN_N(k_mn_sto), nullptr, "ENTER: SD card or PC share (P)  DEL: eject", nullptr, nullptr };
static int X_Sys(int y)
{
    y += 4;
    Mn_Text("AUTORUN: typed at the BASIC prompt at start.", 1, y, MN_GREEN, 0); y += 9;
    Mn_Text("FILE: one command per line. Any key cancels.", 1, y, MN_GREEN, 0); y += 9;
    return y;
}
static const MnPage k_pg_sys = { "MENU > SYSTEM",       k_mn_sys, MN_N(k_mn_sys), nullptr, nullptr, X_Sys, nullptr, 1 };
static bool Mn_Open(int i)
{
    switch (i)
    {
    case 0: return Mn_Page(&k_pg_hw);
    case 1: return Mn_Page(&k_pg_mon);
    case 2: return Mn_Page(&k_pg_sto);
    case 3: return Pg_Cart();
    case 4: return Pg_Usb();
    case 5: return Pg_Net();
    case 6: return Mn_Page(&k_pg_sys);
    }
    return false;
}

static void Mn_LeaveToEmulation(void)
{
    for (int pass = 0; pass < 2; pass++) { vga->clear(0); vga->show(); }
}

static void EMU_Draw_Menu(void)
{
    Fw_ValidateIfDue(true);
    Mn_Redraw2(Mn_DrawMain);
    Menu_KeySync();
    while (1)
    {
        const uint8_t k = Menu_GetKey();
        int open = -1;
        switch (k)
        {
        case MENU_UP:    if (Mn_Pos(s_mn_main_sel) > 0) { s_mn_main_sel = k_mn_order[Mn_Pos(s_mn_main_sel) - 1]; Mn_Redraw2(Mn_DrawMain); } break;
        case MENU_DOWN:  if (Mn_Pos(s_mn_main_sel) < 6) { s_mn_main_sel = k_mn_order[Mn_Pos(s_mn_main_sel) + 1]; Mn_Redraw2(Mn_DrawMain); } break;
        case MENU_ENTER: open = s_mn_main_sel; break;
        case MENU_H: open = 0; break;
        case MENU_M: open = 1; break;
        case MENU_D: open = 2; break;
        case MENU_C: open = 3; break;
        case MENU_U: open = 4; break;
        case MENU_N: open = 5; break;
        case MENU_S: open = 6; break;
        case MENU_ESC:
            if (Menu_RebootPending())
            {
                const int answer = Mn_Ask("REBOOT TO APPLY CHANGES?  Y / N / ESC", k_mn_main_keys);
                if (answer == 1) { Menu_RebootNow(); return; }
                if (answer == 2) { Mn_Redraw2(Mn_DrawMain); break; }
                Menu_CancelPending();
            }
            Mn_LeaveToEmulation();
            return;
        default: break;
        }
        if (open >= 0)
        {
            s_mn_main_sel = open;
            if (Mn_Open(open)) { Mn_LeaveToEmulation(); return; }
            Mn_Redraw2(Mn_DrawMain);
            Menu_KeySync();
        }
        vTaskDelay(2);
    }
}

static void Menu_PrevVersion(void)
{
    char v[40], q[64];
    Fw_OtherVersion(v, sizeof v);
    snprintf(q, sizeof q, "Restart the previous firmware %s?", v);
    for (int pass = 0; pass < 2; pass++)
    {
        vga->clear(0);
        DrawText(q,0,27,0,0,255,0);
        DrawText(" Y/N",(uint8_t)strlen(q),27,0,0,0b11100000,0);
        vga->show();
    }
    while (sf.menu_key == MENU_P) vTaskDelay(10);
    while (1)
    {
        const uint8_t k = sf.menu_key;
        if (k == MENU_Y) { Fw_BootOther(); break; }
        if (k == MENU_N || k == MENU_ESC) break;
        vTaskDelay(20);
    }
    while (sf.menu_key != 0) vTaskDelay(10);
}

static void Fw_Screen(const char *l1, uint8_t c1, const char *l2, uint8_t c2)
{
    Menu_Blank();
    if (l1) DrawText(l1, 0, 26, 0, 0, c1, 0);
    if (l2) DrawText(l2, 0, 27, 0, 0, c2, 0);
    vga->show();
}

enum FwPick { FW_CANCEL, FW_FILE, FW_PREVIOUS };
static FwPick Fw_Pick(char *path, size_t n);

static void Menu_FirmwareFlow(void)
{
    char file[260];
    const FwPick pick = Fw_Pick(file, sizeof file);
    if (pick == FW_PREVIOUS) Menu_PrevVersion();
    if (pick != FW_FILE) return;
    Menu_Blank();
    if (!Menu_AskYN("Install this firmware?")) return;
    Fw_Screen(nullptr, 0, "Checking firmware validity...", 255);
    if (!ValidFirmwareFile(file))
    {
        Fw_Screen(nullptr, 0, "Invalid firmware!", 224);
        vTaskDelay(1500);
        return;
    }
    Fw_Screen("The firmware is valid.", 28, "Copying file...", 255);
    if (!copyFile(file, "/qprcx.rty"))
    {
        SD_MMC.remove("/qprcx.rty");
        Fw_Screen(nullptr, 0, "Could not copy the file on the SD card.", 224);
        vTaskDelay(1500);
        return;
    }
    Fw_Screen(nullptr, 0, "Rebooting and installing firmware...", 255);
    vTaskDelay(2000);
    extern void Sys_Restart(void);
    Sys_Restart();
}

static int s_cart_slot = 0;
static uint8_t s_cart_newmode = SLOT_ROM;
static void Slot_InstallRom(int slot, uint8_t mode, const char *path)
{
    snprintf(g_slotcfg.name[slot], sizeof(g_slotcfg.name[0]), "%s", path);
    if (mode == SLOT_O90 || mode == SLOT_GMC || mode == SLOT_CPSG)
        for (int i = 0; i < MPI_SLOTS; i++) if (g_slotcfg.mode[i] == mode) g_slotcfg.mode[i] = SLOT_EMPTY;
    g_slotcfg.mode[slot] = mode;
    CartLast_Remember(mode, path);
}

static void Menu_RebootNow(void)
{
    extern void Sys_Restart(void);
    SaveConfigToSD();
    UsbDev_SaveIfDirty();
    Sys_Restart();
    vTaskDelay(200);
}

// choix appliqués seulement au redémarrage : CPU (C), RAM (E) cartouches / slots (S). Une seule
// question pour les trois, en quittant F12 (ESC) ou avec R : « Reboot to apply changes? Y/N »
static bool Menu_RebootPending(void)
{
    return g_cpu6309_sel != g_cpu6309_run || g_ram_selected != gime_ram_size() || Slot_PendingReboot();
}
static void Menu_CancelPending(void)
{
    g_cpu6309_sel = g_cpu6309_run;
    g_ram_selected = gime_ram_size();
    g_slotcfg = g_slotcfg_run;
}
static bool Menu_AskYN(const char *q)
{
    for (int pass = 0; pass < 2; pass++)
    {
        DrawText(q, 0, 27, 0, 0, 255, 0);
        DrawText(" Y/N", (uint8_t)strlen(q), 27, 0, 0, 0b11100000, 0);
        vga->show();
    }
    Menu_KeySync();
    while (1)
    {
        const uint8_t k = Menu_GetKey();
        if (k == MENU_Y) { Menu_KeySync(); return true; }
        if (k == MENU_N || k == MENU_ESC) { Menu_KeySync(); return false; }
        vTaskDelay(20);
    }
}

static bool Slot_PendingReboot(void)
{
    const SlotConfig &a = g_slotcfg, &r = g_slotcfg_run;
    if (a.mpi != r.mpi) return true;
    if (a.mpi && a.sw != r.sw) return true;
    const int n = a.mpi ? MPI_SLOTS : 1;
    for (int i = 0; i < n; i++)
    {
        if (a.mode[i] != r.mode[i]) return true;
        if (SLOT_HAS_ROM(a.mode[i]) && (a.autostart[i] != r.autostart[i] || strcmp(a.name[i], r.name[i]) != 0)) return true;
    }
    return false;
}

static void DrawStateMenu(const char *msg, uint8_t msg_color)
{
    char name[48], buf[64];
    State_CurrentName(name, sizeof name);
    for (int pass = 0; pass < 2; pass++)
    {
        vga->clear(0);
        DrawText ("Save / load state:",0,0,0,0,255,0);
        Draw_Line(0,10,319,10,3);
        DrawText ("Software:",0,2,0,0,255,0);
        DrawText (name,10,2,0,0,28,0);
        for (uint8_t i = 0; i < 4; i++)
        {
            char d[48];
            State_Describe(i, d, sizeof d);
            snprintf(buf, sizeof buf, "%c%u %s", (i == g_state_slot) ? '>' : ' ', (unsigned)i + 1, d);
            DrawText (buf,0,4 + i,0,0,(i == g_state_slot) ? 255 : 28,(i == g_state_slot) ? 3 : 0);
        }
        DrawText ("1-4",0,9,0,0,255,0);
        DrawText ("select a slot",4,9,0,0,252,0);
        DrawText ("S",0,10,0,0,255,0);
        DrawText ("ave the CoCo to this slot",1,10,0,0,252,0);
        DrawText ("L",0,11,0,0,255,0);
        DrawText ("oad this slot (back to the CoCo)",1,11,0,0,252,0);
        DrawText ("N",0,12,0,0,255,0);
        DrawText ("ext software with saved states",1,12,0,0,252,0);
        DrawText ("While running: F5 saves over the oldest",0,13,0,0,28,0);
        DrawText ("slot, F8 loads the newest (highest #).",0,14,0,0,28,0);
        DrawText ("Older states: select 1-4 here, then L.",0,15,0,0,28,0);
        DrawText ("A state needs the same CPU, RAM size and",0,16,0,0,255,0);
        DrawText ("cartridges; disks are mounted from the state.",0,17,0,0,255,0);
        if (msg) DrawText (msg,0,20,0,0,msg_color,0);
        DrawText ("ESC to go back.",0,27,0,0,255,0);
        vga->show();
    }
}

static bool State_AskYN(const char *q)
{
    for (int pass = 0; pass < 2; pass++)
    {
        DrawText (q,0,22,0,0,255,0);
        DrawText (" Y/N",(uint8_t)strlen(q),22,0,0,0b11100000,0);
        vga->show();
    }
    while (sf.menu_key != 0) vTaskDelay(10);
    while (1)
    {
        const uint8_t r = sf.menu_key;
        if (r == MENU_Y) { while (sf.menu_key == MENU_Y) vTaskDelay(10); return true; }
        if (r == MENU_N || r == MENU_ESC) { while (sf.menu_key == r) vTaskDelay(10); return false; }
        vTaskDelay(20);
    }
}

static void StateMenuChoose(void)
{
    DrawStateMenu(nullptr, 0);
    Menu_KeySync();
    while (sf.menu_key == MENU_V) vTaskDelay(10);
    while (1)
    {
        const uint8_t k = Menu_GetKey();
        switch (k)
        {
        case MENU_1: case MENU_2: case MENU_3: case MENU_4:
            g_state_slot = (k == MENU_1) ? 0 : (k == MENU_2) ? 1 : (k == MENU_3) ? 2 : 3;
            DrawStateMenu(nullptr, 0);
            break;
        case MENU_S:
        {
            char d[48];
            State_Describe(g_state_slot, d, sizeof d);
            while (sf.menu_key == MENU_S) vTaskDelay(10);
            if (strcmp(d, "(empty)") != 0)
            {
                char q[40];
                snprintf(q, sizeof q, "Replace slot %u?", (unsigned)g_state_slot + 1);
                if (!State_AskYN(q)) { DrawStateMenu(nullptr, 0); break; }
            }
            DrawStateMenu("Saving, please wait...", 252);
            const bool ok = State_Save(g_state_slot, g_wait_before_menu);
            DrawStateMenu(ok ? "State saved." : "NOT SAVED: SD card missing or full.", ok ? 28 : 224);
            break;
        }
        case MENU_L:
        {
            while (sf.menu_key == MENU_L) vTaskDelay(10);
            DrawStateMenu("Loading, please wait...", 252);
            char err[40];
            bool w = g_wait_before_menu;
            if (State_Load(g_state_slot, &w, err, sizeof err))
            {
                g_wait_before_menu = w;
                s_menu_exit_all = true;
                return;
            }
            char msg[56];
            snprintf(msg, sizeof msg, "NOT LOADED: %s", err);
            DrawStateMenu(msg, 224);
            break;
        }
        case MENU_N:
        {
            while (sf.menu_key == MENU_N) vTaskDelay(10);
            const int n = State_NextSoftware();
            char msg[48];
            if (n) snprintf(msg, sizeof msg, "%d software(s) with saved states.", n);
            else   snprintf(msg, sizeof msg, "No saved state on the SD card.");
            DrawStateMenu(msg, 28);
            break;
        }
        case MENU_ESC:
            return;
        default:
            break;
        }
        vTaskDelay(2);
    }
}

static void DrawBitBangMenu(void)
{
    static const char *const k_items[BB_MODE_COUNT] = {
        "OFF (input reads 0)",
        "PRINTER -> text file on the SD card",
        "DRIVEWIRE built-in server (/x0-/x3)",
        "UART pins 41 / 42 (PC DriveWire, terminal)",
        "DRIVEWIRE server on a PC, by Wi-Fi (menu N)",
        "MODEM by Wi-Fi (BBS, telnet)" };
    char buf[64];
    for (int pass = 0; pass < 2; pass++)
    {
        vga->clear(0);
        DrawText ("Bit banger serial port ($FF20 / $FF22):",0,0,0,0,255,0);
        Draw_Line(0,10,319,10,3);
        for (uint8_t i = 0; i < BB_MODE_COUNT; i++)
        {
            snprintf(buf, sizeof buf, "%c%u %s", (i == g_bb_mode) ? '>' : ' ', (unsigned)i + 1, k_items[i]);
            DrawText (buf,0,2 + i,0,0,(i == g_bb_mode) ? 255 : 28,(i == g_bb_mode) ? 3 : 0);
        }
        DrawText ("B",0,7,0,0,255,0);
        DrawText ("aud rate:",1,7,0,0,252,0);
        if (g_bb_speed) snprintf(buf, sizeof buf, "%lu (fixed)", (unsigned long)k_bb_speed[g_bb_speed]);
        else
        {
            const uint32_t b = Bb_CurrentBaud();
            if (b) snprintf(buf, sizeof buf, "AUTO (now %lu)    ", (unsigned long)b);
            else   snprintf(buf, sizeof buf, "AUTO              ");
        }
        DrawText (buf,11,7,0,0,28,0);
        DrawText ("PRINTER: LLIST, PRINT #-2 -> /PRINTS/PRTnnnn.TXT",0,9,0,0,28,0);
        DrawText ("  (file closed 5 s after the last character).",0,10,0,0,28,0);
        DrawText ("DRIVEWIRE: NitrOS-9 'dw' (bit banger) disks and",0,11,0,0,28,0);
        DrawText ("  DriveWire ROMs, without a PC (mount /x0 in D).",0,12,0,0,28,0);
        DrawText ("UART: 3.3 V TTL serial, e.g. a PC DriveWire",0,13,0,0,28,0);
        DrawText ("  server at 115200 (CoCo 3 at 1.79 MHz).",0,14,0,0,28,0);
        DrawText ("WI-FI: same as UART, through the network (the",0,15,0,0,28,0);
        DrawText ("  Becker port then stays on the SD disks).",0,16,0,0,28,0);
        if (g_bb_mode == BB_UART && Bb_UartBlocked())
            DrawText ("UART busy: used by the RS-232 Pak (menu S).",0,17,0,0,224,0);
        if (g_bb_mode == BB_NETDW && !NetDw_Enabled())
            DrawText ("Turn DriveWire ON in menu N (Wi-Fi) first.",0,17,0,0,224,0);
        DrawText ("AUTO measures the speed sent by the CoCo.",0,18,0,0,255,0);
        DrawText ("ESC to go back.",0,27,0,0,255,0);
        vga->show();
    }
}

static void BitBangMenuChoose(void)
{
    DrawBitBangMenu();
    Menu_KeySync();
    while (sf.menu_key == MENU_B) vTaskDelay(10);
    while (1)
    {
        const uint8_t k = Menu_GetKey();
        switch (k)
        {
        case MENU_1: case MENU_2: case MENU_3: case MENU_4: case MENU_5:
            g_bb_mode = (k == MENU_1) ? BB_OFF : (k == MENU_2) ? BB_PRINTER : (k == MENU_3) ? BB_DRIVEWIRE : (k == MENU_4) ? BB_UART : BB_NETDW;
            Bb_Reset();
            DrawBitBangMenu();
            break;
        case MENU_B:
            g_bb_speed = (uint8_t)((g_bb_speed + 1) % BB_SPEED_COUNT);
            Bb_Reset();
            DrawBitBangMenu();
            break;
        case MENU_ESC:
            return;
        default:
            break;
        }
        vTaskDelay(2);
    }
}

extern char Note_HidToChar(uint8_t k, bool shift);
extern uint8_t HID_ModifierByte;

static bool Menu_TextInput(const char *prompt, char *out, size_t outsz, uint8_t y)
{
    size_t len = strlen(out);
    bool caps = false, dirty = true;
    uint8_t prev = sf.menu_key;
    while (1)
    {
        if (dirty)
        {
            dirty = false;
            char line[80];
            snprintf(line, sizeof line, "%s%s_", out, "");
            for (int pass = 0; pass < 2; pass++)
            {
                DrawText ("                                                     ",0,y,0,0,0,0);
                DrawText ("                                                     ",0,y + 1,0,0,0,0);
                DrawText (prompt,0,y,0,0,255,0);
                DrawText (line,0,y + 1,0,0,252,0);
                DrawText (caps ? "CAPS LOCK ON " : "             ",40,y,0,0,224,0);
                vga->show();
            }
        }
        const uint8_t k = sf.menu_key;
        if (k != prev && k != 0)
        {
            if (k == MENU_ENTER) { while (sf.menu_key == MENU_ENTER) vTaskDelay(10); return true; }
            if (k == MENU_ESC)   { while (sf.menu_key == MENU_ESC) vTaskDelay(10); return false; }
            if (k == 0x39) { caps = !caps; dirty = true; }
            else if (k == MENU_BACKSPACE) { if (len) out[--len] = 0; dirty = true; }
            else
            {
                const bool shift = (HID_ModifierByte & 0x22) != 0;
                char c = Note_HidToChar(k, shift);
                if (c && caps && c >= 'a' && c <= 'z') c = (char)(c - 32);
                else if (c && caps && c >= 'A' && c <= 'Z') c = (char)(c + 32);
                if (c && len < outsz - 1) { out[len++] = c; out[len] = 0; dirty = true; }
            }
        }
        prev = k;
        vTaskDelay(15);
    }
}

static void DrawNetMenu(const char *msg, uint8_t msg_color)
{
    char buf[64];
    for (int pass = 0; pass < 2; pass++)
    {
        vga->clear(0);
        DrawText ("Network (Wi-Fi):",0,0,0,0,255,0);
        Draw_Line(0,10,319,10,3);
        Net_StatusLine(buf, sizeof buf);
        DrawText ("Status:",0,2,0,0,255,0);
        DrawText (buf,8,2,0,0,Net_Connected() ? 28 : 252,0);
        DrawText ("Network:",0,3,0,0,255,0);
        DrawText (Net_Ssid()[0] ? Net_Ssid() : "(none)",9,3,0,0,28,0);
        struct tm t;
        if (Net_LocalTime(&t)) snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);
        else snprintf(buf, sizeof buf, "unknown (needs Wi-Fi)");
        DrawText ("Time:",0,4,0,0,255,0);
        DrawText (buf,6,4,0,0,28,0);
        DrawText ("Zone:",0,5,0,0,255,0);
        DrawText (k_net_tz_label[Net_Tz() < NET_TZ_COUNT ? Net_Tz() : 0],6,5,0,0,28,0);

        DrawText ("1",0,7,0,0,255,0);
        DrawText (Net_Enabled() ? " Wi-Fi is ON: press to turn it OFF" : " Wi-Fi is OFF: press to turn it ON",1,7,0,0,252,0);
        DrawText ("S",0,8,0,0,255,0);
        DrawText ("earch the networks and connect",1,8,0,0,252,0);
        DrawText ("Z",0,9,0,0,255,0);
        DrawText ("one (time zone)",1,9,0,0,252,0);

        DrawText ("DriveWire server on a PC (DriveWire 4, pyDriveWire):",0,11,0,0,255,0);
        NetDw_StatusLine(buf, sizeof buf);
        DrawText ("Status:",0,12,0,0,255,0);
        DrawText (buf,8,12,0,0,NetDw_Linked() ? 28 : (NetDw_Enabled() ? 252 : 224),0);
        DrawText ("Server:",0,13,0,0,255,0);
        DrawText (NetDw_Server()[0] ? NetDw_Server() : "(none)",8,13,0,0,28,0);
        DrawText ("2",0,14,0,0,255,0);
        DrawText (NetDw_Enabled() ? " DriveWire by Wi-Fi is ON: press to turn it OFF" : " DriveWire by Wi-Fi is OFF: press to turn it ON",1,14,0,0,252,0);
        DrawText ("D",0,15,0,0,255,0);
        DrawText (" server address (IP or name, :port if not 65504)",1,15,0,0,252,0);
        DrawText (g_bb_mode == BB_NETDW ? "Used by the bit banger (menu B, mode 5)." : "When ON, the Becker port ($FF41) goes to the PC.",0,16,0,0,g_bb_mode == BB_NETDW ? 224 : 28,0);

        DrawText ("Wi-Fi is OFF by default. When ON, it connects by",0,18,0,0,28,0);
        DrawText ("itself at power-up and sets the clock. Name and",0,19,0,0,28,0);
        DrawText ("password are kept in the ESP32 flash, not on the",0,20,0,0,28,0);
        DrawText ("SD card. Keys: US keyboard layout.",0,21,0,0,28,0);
        if (msg) DrawText (msg,0,23,0,0,msg_color,0);
        DrawText ("ESC to go back.",0,27,0,0,255,0);
        vga->show();
    }
}

static void NetScanAndConnect(void)
{
    static NetAp aps[16];
    for (int pass = 0; pass < 2; pass++)
    {
        vga->clear(0);
        DrawText ("Searching Wi-Fi networks...",0,0,0,0,255,0);
        vga->show();
    }
    const int n = Net_Scan(aps, 16);
    int sel = 0;
    while (1)
    {
        for (int pass = 0; pass < 2; pass++)
        {
            vga->clear(0);
            DrawText ("Choose the network (arrows + ENTER):",0,0,0,0,255,0);
            Draw_Line(0,10,319,10,3);
            if (n <= 0) DrawText ("No network found.",0,2,0,0,224,0);
            for (int i = 0; i < n; i++)
            {
                char b[64];
                snprintf(b, sizeof b, "%c %-32s %4d dBm%s", i == sel ? '>' : ' ', aps[i].ssid, (int)aps[i].rssi, aps[i].open ? " open" : "");
                DrawText (b,0,(uint8_t)(2 + i),0,0,i == sel ? 255 : 28,i == sel ? 3 : 0);
            }
            DrawText ("M  type a hidden network name",0,20,0,0,252,0);
            DrawText ("ESC to go back.",0,27,0,0,255,0);
            vga->show();
        }
        while (sf.menu_key != 0) vTaskDelay(10);
        uint8_t k = 0;
        while ((k = sf.menu_key) == 0) vTaskDelay(10);
        if (k == MENU_ESC) { while (sf.menu_key == MENU_ESC) vTaskDelay(10); return; }
        if (k == MENU_UP && sel > 0) sel--;
        else if (k == MENU_DOWN && sel < n - 1) sel++;
        else if (k == MENU_ENTER || k == MENU_M)
        {
            char ssid[33] = "", pass[65] = "";
            bool open = false;
            if (k == MENU_ENTER)
            {
                if (n <= 0) continue;
                strncpy(ssid, aps[sel].ssid, sizeof ssid - 1);
                open = aps[sel].open;
            }
            else
            {
                while (sf.menu_key == MENU_M) vTaskDelay(10);
                if (!Menu_TextInput("Network name, then ENTER:", ssid, sizeof ssid, 22) || !ssid[0]) continue;
            }
            while (sf.menu_key == MENU_ENTER) vTaskDelay(10);
            if (!open)
            {
                char q[64];
                snprintf(q, sizeof q, "Password for %.24s, then ENTER:", ssid);
                if (!Menu_TextInput(q, pass, sizeof pass, 24)) continue;
            }
            Net_SetCredentials(ssid, pass);
            return;
        }
    }
}

static void NetMenuChoose(void)
{
    DrawNetMenu(nullptr, 0);
    Menu_KeySync();
    uint32_t last = millis();
    char shown[128] = "";
    while (1)
    {
        const uint8_t k = Menu_GetKey();
        switch (k)
        {
        case MENU_1:
            Net_SetEnabled(!Net_Enabled());
            DrawNetMenu(Net_Enabled() ? "Wi-Fi turned ON." : "Wi-Fi turned OFF.", 28);
            while (sf.menu_key == MENU_1) vTaskDelay(10);
            break;
        case MENU_S:
            while (sf.menu_key == MENU_S) vTaskDelay(10);
            NetScanAndConnect();
            Menu_KeySync();
            DrawNetMenu(Net_Enabled() && Net_Ssid()[0] ? "Connecting... (status updates every second)" : nullptr, 252);
            break;
        case MENU_2:
            NetDw_SetEnabled(!NetDw_Enabled());
            DrawNetMenu(NetDw_Enabled() ? (Net_Enabled() ? "DriveWire by Wi-Fi turned ON." : "DriveWire ON: turn Wi-Fi ON too (1).") : "DriveWire by Wi-Fi turned OFF.", 28);
            break;
        case MENU_D:
        {
            char hp[64];
            strncpy(hp, NetDw_Server(), sizeof hp - 1); hp[sizeof hp - 1] = 0;
            DrawNetMenu(nullptr, 0);
            if (Menu_TextInput("Server IP or name (:port if not 65504):", hp, sizeof hp, 24))
            {
                NetDw_SetServer(hp);
                DrawNetMenu("Server saved.", 28);
            }
            else DrawNetMenu(nullptr, 0);
            Menu_KeySync();
            break;
        }
        case MENU_Z:
            Net_SetTz((uint8_t)((Net_Tz() + 1) % NET_TZ_COUNT));
            DrawNetMenu(nullptr, 0);
            while (sf.menu_key == MENU_Z) vTaskDelay(10);
            break;
        case MENU_ESC:
            return;
        default:
            break;
        }
        if (millis() - last > 1000)
        {
            last = millis();
            char now[128], st[48];
            struct tm t;
            char dws[48];
            Net_StatusLine(st, sizeof st);
            NetDw_StatusLine(dws, sizeof dws);
            char ws[48]; Web_StatusLine(ws, sizeof ws);
            snprintf(now, sizeof now, "%s|%s|%s|%d", st, dws, ws, Net_LocalTime(&t) ? t.tm_hour * 60 + t.tm_min : -1);
            if (strcmp(now, shown) != 0) { if (shown[0]) DrawNetMenu(nullptr, 0); strcpy(shown, now); }
        }
        vTaskDelay(5);
    }
}

static void DrawHelpPage(int page)
{
    static const char *const k_p1[] = {
        "Keys while the CoCo is running:",
        "",
        "F12          Settings menu      F10  This help",
        "Esc          CoCo BREAK",
        "Delete       CoCo CLEAR",
        "Backspace    CoCo left arrow (erase)",
        "Pause or `   CoCo SHIFT+@ (pause a listing)",
        "F1 / F2      CoCo 3 F1 / F2 keys",
        "Alt / Ctrl   CoCo 3 ALT / CTRL keys",
        "Caps Lock    Upper / lower case (option L)",
        "Insert       Hold for turbo (maximum speed)",
        "F5 / F8      Save / load state (DATA STORAGE)",
        "",
        "For testers (files go to /ESP-DEBUG on the SD):",
        "F9           Save a log + a screenshot",
        "Shift+F9     Same, with a short note you type",
        "Print Screen Screenshot only (BMP)",
        "Ctrl+Alt+Del Reboot the ESP32",
        "",
        "Please send the LOGnnnn.TXT and .BMP files",
        "with every problem you report. Thank you!",
        nullptr };
    static const char *const k_p2[] = {
        "Settings menu (F12): shortcut keys",
        "",
        "D  DATA STORAGE:",
        "   Drives 0-3, DriveWire /X0 /X1, VHD 0 / 1,",
        "   Boot NitrOS-9, Save / load state, Cassette",
        "H  HARDWARE:",
        "   CPU, Expansion RAM, GIME version, Overclock",
        "M  MONITOR:",
        "   CoCo 3 monitor, Artifact colors, Audio output",
        "C  CART SLOT & COM:",
        "   Multi-Pak, cartridges (ROM, Orchestra-90, Game",
        "   Master, CoCo PSG, RS-232 Pak), Bit banger port",
        "U  USB DEVICES:",
        "   Keyboard, Joy (R) / (L), Mouse, gamepad wizard",
        "N  NETWORK:",
        "   Wi-Fi, Time zone, DriveWire server, Web page",
        "S  SYSTEM:",
        "   Boot screen, Screen saver, AUTORUN, Hardware",
        "   health, Firmware update, Previous version,",
        "   Reboot, Help, Tester log",
        "",
        "Tips:",
        "- SD card: FAT32, 4-32 GB. Keep /ESP-CONFIG.",
        "- 8BitDo gamepad: power it on with Power + B.",
        "- Cartridge ROMs: .ROM / .CCC files.",
        nullptr };
    const char *const *t = (page == 0) ? k_p1 : k_p2;
    for (int pass = 0; pass < 2; pass++)
    {
        vga->clear(0);
        char hdr[40];
        snprintf(hdr, sizeof hdr, "Help - page %d/2", page + 1);
        DrawText (hdr,0,0,0,0,255,0);
        DrawText ("Firmware v" FW_VERSION_SHORT,30,0,0,0,28,0);
        Draw_Line(0,10,319,10,3);
        for (int i = 0; t[i]; i++)
        {
            const bool title = (i == 0) || (t[i][0] && t[i][strlen(t[i]) - 1] == ':');
            DrawText (t[i],0,2 + i,0,0,title ? 255 : 252,0);
        }
        DrawText ("Page Up / Page Down: other page  ESC: back",0,27,0,0,28,0);
        vga->show();
    }
}

void EMULATOR_Help(void)
{
    Screen_Save();
    HelpMenuChoose();
    Screen_Restore();
}

void HelpMenuChoose(void)
{
    int page = 0;
    DrawHelpPage(page);
    Menu_KeySync();
    while (sf.menu_key == 0x43 || sf.menu_key == MENU_H) vTaskDelay(10);
    while (1)
    {
        const uint8_t k = Menu_GetKey();
        if (k == MENU_ESC || k == 0x43)
        {
            while (sf.menu_key == k) vTaskDelay(10);
            return;
        }
        if (k == MENU_PGDWN || k == MENU_PGUP || k == MENU_ENTER || k == MENU_DOWN || k == MENU_UP)
        {
            page ^= 1;
            DrawHelpPage(page);
        }
        vTaskDelay(2);
    }
}

static void DiskNav_Descend(char *path, size_t pathSize, const char *dirName)
{
    if (strcmp(path, "/") == 0)
    {
        snprintf(path, pathSize, "/%s", dirName);
    }
    else
    {
        char tmp[128];
        snprintf(tmp, sizeof(tmp), "%s/%s", path, dirName);
        strncpy(path, tmp, pathSize - 1);
        path[pathSize - 1] = '\0';
    }
}

static const char *Browse_Title(void)
{
    if (s_browse_tape) return "Select the tape (.CAS / .WAV):";
    if (!s_browse_cart) return "Select the file to assign to disk drive:";
    switch (s_cart_newmode)
    {
    case SLOT_O90:  return "Select the Orchestra-90 ROM (.ROM / .CCC):";
    case SLOT_GMC:  return "Select the Game Master ROM (.ROM / .CCC):";
    case SLOT_CPSG: return "Select the CoCo PSG game (.ROM / .CCC):";
    default:        return "Select the cartridge ROM (.ROM / .CCC):";
    }
}

static void Pick_DrawNames(const Picker &p)
{
    for (int i = 0; i < p.count; i++) DrawText(Pick().name[i], 0, (uint8_t)(i + 1), 0, 0, 224, i == p.cur ? 255 : 3);
}

// Contenu du disque ou de la cassette : quatre colonnes de 17 noms dans un cadre.
static void List_Draw(void)
{
    for (int i = 0; i < Pick().listed; i++)
    {
        char b[13];
        snprintf(b, sizeof b, "%.8s.%.3s", Pick().list[i], Pick().list[i] + 8);
        DrawText(b, (uint8_t)(i / 17 * 13), (uint8_t)(12 + i % 17), 3, 3, 224, 0);
    }
    for (int y : { 97, 235 }) Draw_Line(1, y, 319, y, 28);
    for (int x : { 1, 78, 156, 234, 319 }) Draw_Line(x, 97, x, 235, 28);
}

static void Browse_Draw(const Picker &p)
{
    static const char *const k_help[] = { "Keys:", "Enter     open", "Up/Down   select", "PgUp/PgDn page",
                                          "Backspace parent", "Home      root", "Esc       back" };
    vga->clear(0);
    DrawText(Browse_Title(), 0, 0, 0, 0, 255, 0);
    if (s_browse_pc && NetShare_ServerName()[0])
    {
        char b[40];
        snprintf(b, sizeof b, "(%.18s)", NetShare_ServerName());
        DrawText(b, 13, 1, 0, 0, 252, 0);
    }
    DrawText(s_browse_pc ? "PC:" : "Path:", 13, 2, 0, 0, s_browse_pc ? 252 : 255, 0);
    DrawText(p.dir, 19, 2, 0, 0, 28, 0);
    uint8_t row = 3;
    for (const char *h : k_help) DrawText(h, 32, row++, 0, 0, 255, 0);
    if (s_browse_cart || s_browse_drive < 4) DrawText(s_browse_pc ? "P SD CARD" : "P PC SHARE", 32, 11, 0, 0, 252, 0);
    Pick_DrawNames(p);
    const char *sel = p.count ? Pick().name[p.cur] : "/";
    if (sel[0] != '/' && !s_browse_cart)
    {
        if (!s_browse_tape) PopulateDiskContent(sel);
        else if (!s_browse_pc) PopulateTapeContent(sel);
    }
    List_Draw();
    vga->show();
}

bool Disk_MountNet(uint8_t drv, const char *path, const uint8_t *data, uint32_t size);
static int Pc_Open(void)
{
    Menu_Toast("Looking for the PC share (coco_share.py)...", "");
    int r = NetShare_Connect();
    while (r == NS_PIN)
    {
        char pin[8] = "";
        Menu_KeySync();
        if (!Menu_TextInput("PIN shown by coco_share.py on the PC:", pin, sizeof pin, 24) || !pin[0]) return NS_PIN;
        NetShare_SetPin(pin);
        Menu_Toast("Checking the PIN...", "");
        r = NetShare_Connect();
    }
    Menu_KeySync();
    return r;
}

// Utilise le fichier choisi. Retourne false s'il faut rester dans la liste (le message est déjà affiché).
static bool Browse_Use(uint8_t target, const char *path)
{
    if (s_browse_tape)
    {
        if (!Cas_Insert(path)) Menu_Toast("Cannot read this tape (.CAS or PCM .WAV).", "");
        else Serial.printf("[CAS] bande en lecture : %s\n", path);
        return true;
    }
    if (s_browse_pc)
    {
        Menu_Toast(s_browse_cart ? "Copying the cartridge from the PC..." : "Loading the disk from the PC...", "");
        const uint32_t t0 = millis();
        uint8_t *img = nullptr; uint32_t size = 0;
        const int r = NetShare_Get(path, &img, &size);
        char sd[160];
        snprintf(sd, sizeof sd, "/PC-ROMS/%s", strrchr(path, '/') + 1);
        extern bool Sd_WriteFile(const char *path, const uint8_t *data, uint32_t size);
        const bool ok = r == NS_OK && img && (s_browse_cart ? size && Sd_WriteFile(sd, img, size) : Disk_MountNet(target, path, img, size));
        free(img);
        if (!ok)
        {
            Menu_Toast(r != NS_OK ? NetShare_ErrorText(r) : s_browse_cart ? "Could not copy it to the SD card." : "Disk image too large or invalid.", "");
            return false;
        }
        if (s_browse_cart) { Slot_InstallRom(s_cart_slot, s_cart_newmode, sd); return true; }
        snprintf((char *)Disk_Drive.Name_Disk[target], sizeof Disk_Drive.Name_Disk[target], "/PC:%s", path);
        Serial.printf("[MENU] lecteur %u monte du PC en %lu ms : %s\n", target, (unsigned long)(millis() - t0), path);
        return true;
    }
    if (s_browse_cart) { Slot_InstallRom(s_cart_slot, s_cart_newmode, path); return true; }
    if (target >= 4) { DW_Mount(target < 6 ? target - 4 : target - 2, path); return true; }
    const uint32_t t0 = millis();
    snprintf((char *)Disk_Drive.Name_Disk[target], sizeof Disk_Drive.Name_Disk[target], "%s", path);
    ReadCoCoFile((const char *)Disk_Drive.Name_Disk[target], target);
    Serial.printf("[MENU] lecteur %u monte en %lu ms : %s\n", target, (unsigned long)(millis() - t0), path);
    return true;
}

static void Browse_Loop(uint8_t target, Picker &p)
{
    Browse_Draw(p);
    Menu_KeySync();
    for (;; vTaskDelay(10))
    {
        const char *toast = nullptr;
        switch (Menu_GetKey())
        {
        case MENU_DOWN:  Pick_Move(p, 1);          break;
        case MENU_UP:    Pick_Move(p, -1);         break;
        case MENU_PGDWN: Pick_Move(p, PICK_ROWS);  break;
        case MENU_PGUP:  Pick_Move(p, -PICK_ROWS); break;
        case MENU_HOME:
            DiskPath_GoToRoot(CurrentDiskPath, sizeof(CurrentDiskPath));
            List_Clear();
            Pick_Top(p);
            break;
        case MENU_BACKSPACE:
        {
            char from[130];
            snprintf(from, sizeof from, "%s", strrchr(CurrentDiskPath, '/'));
            DiskPath_GoUp(CurrentDiskPath, sizeof(CurrentDiskPath));
            List_Clear();
            Pick_Seek(p, from);
            break;
        }
        case MENU_P:
        {
            if (!s_browse_cart && target >= 4) continue;
            const int r = s_browse_pc ? NS_OK : Pc_Open();
            if (r == NS_OK) s_browse_pc = !s_browse_pc;
            s_pc_listed[0] = 0;
            DiskPath_GoToRoot(CurrentDiskPath, sizeof(CurrentDiskPath));
            List_Clear();
            Pick_Top(p);
            if (r != NS_OK) toast = NetShare_ErrorText(r);
            else if (s_browse_pc && !p.count) toast = s_browse_cart ? "The PC folder is empty (no .ROM / .CCC file)." : "The PC folder is empty (no .DSK file).";
            break;
        }
        case MENU_ENTER:
        {
            if (!p.count) continue;
            const char *name = Pick().name[p.cur];
            if (name[0] != '/')
            {
                char path[256 + 128];
                snprintf(path, sizeof path, "%s/%s", CurrentDiskPath[1] ? CurrentDiskPath : "", name);
                if (Browse_Use(target, path)) return;
                continue;
            }
            DiskPath_Descend(CurrentDiskPath, sizeof(CurrentDiskPath), name + 1);
            List_Clear();
            Pick_Top(p);
            break;
        }
        case MENU_ESC: return;
        default:       continue;
        }
        Browse_Draw(p);
        if (toast) Menu_Toast(toast, "");
    }
}

// target : 0-3 lecteurs de disquette, 4-5 DriveWire, 6-7 disques VHD, 8 cartouche, 9 cassette.
static void File_Browse(uint8_t target)
{
    s_browse_drive = target;
    s_browse_cart = target == 8;
    s_browse_tape = target == 9;
    s_browse_pc = false;
    s_pc_listed[0] = 0;
    if (s_browse_tape) List_Clear();

    const char *mounted;
    Picker p = {};
    p.dir = CurrentDiskPath;
    if (s_browse_tape)      { p.exts = ".CAS|.WAV"; mounted = Cas_Name(); }
    else if (s_browse_cart) { p.exts = ".ROM|.CCC"; mounted = g_slotcfg.name[s_cart_slot]; }
    else if (target < 4)    { p.exts = ".DSK"; mounted = (const char *)Disk_Drive.Name_Disk[target]; }
    else                    { p.exts = target < 6 ? ".DSK" : ".VHD"; mounted = g_dw_name[target < 6 ? target - 4 : target - 2]; }

    if (target < 4 && strncmp(mounted, "/PC:", 4) == 0)
    {
        vga->clear(0);
        s_browse_pc = Pc_Open() == NS_OK;
        mounted = s_browse_pc ? mounted + 4 : nullptr;
    }

    // Départ dans le dossier du fichier déjà en place, curseur dessus.
    DiskPath_GoToRoot(CurrentDiskPath, sizeof(CurrentDiskPath));
    const char *base = "";
    if (mounted && mounted[0] == '/')
    {
        base = strrchr(mounted, '/') + 1;
        const size_t len = (size_t)(base - mounted) - 1;
        if (len && len < sizeof(CurrentDiskPath)) snprintf(CurrentDiskPath, sizeof(CurrentDiskPath), "%.*s", (int)len, mounted);
    }
    Menu_Blank();
    Pick_Seek(p, base);
    if (!p.count && CurrentDiskPath[1])
    {
        DiskPath_GoToRoot(CurrentDiskPath, sizeof(CurrentDiskPath));
        Pick_Top(p);
    }
    Browse_Loop(target, p);
    s_browse_pc = s_browse_cart = s_browse_tape = false;
}

// Choix d'un .FLH à la racine de la carte SD.
static FwPick Fw_Pick(char *path, size_t n)
{
    Picker p = {};
    p.exts = ".FLH";
    p.dir = "/";
    p.files_only = true;
    char other[40], line[64] = "";
    const bool can_go_back = Fw_OtherVersion(other, sizeof other);
    if (can_go_back) snprintf(line, sizeof line, "P = restart the previous firmware %s", other);
    s_browse_pc = false;
    Pick_Top(p);
    Menu_Blank();
    Menu_KeySync();
    for (bool draw = true;; vTaskDelay(10))
    {
        if (draw)
        {
            vga->clear(0);
            DrawText("Select the firmware to install:", 0, 0, 0, 0, 255, 0);
            DrawText("Up/Down select", 38, 5, 0, 0, 255, 0);
            DrawText("Enter   install", 38, 6, 0, 0, 255, 0);
            DrawText("Esc     back", 38, 7, 0, 0, 255, 0);
            DrawText(line, 0, 22, 0, 0, 252, 0);
            DrawText("Emergency:  put working .FLH or .BIN file in SD card", 0, 24, 0, 0, 28, 0);
            DrawText("FLASHNOW folder; it will be flashed at next power-up.", 0, 25, 0, 0, 28, 0);
            if (!p.count) DrawText("No .FLH file in the root of the SD card.", 0, 2, 0, 0, 224, 0);
            Pick_DrawNames(p);
            vga->show();
        }
        draw = true;
        switch (Menu_GetKey())
        {
        case MENU_DOWN:  Pick_Move(p, 1);          break;
        case MENU_UP:    Pick_Move(p, -1);         break;
        case MENU_PGDWN: Pick_Move(p, PICK_ROWS);  break;
        case MENU_PGUP:  Pick_Move(p, -PICK_ROWS); break;
        case MENU_ESC:   return FW_CANCEL;
        case MENU_P:
            if (can_go_back) return FW_PREVIOUS;
            draw = false;
            break;
        case MENU_ENTER:
            if (p.count) { snprintf(path, n, "/%s", Pick().name[p.cur]); return FW_FILE; }
            draw = false;
            break;
        default: draw = false; break;
        }
    }
}

#define JOYMENU_HOLD_MS 1000

static int8_t JoyMenu_PickOption(const char *title, const char *options[], uint8_t count)
{
    int8_t sel = 0;
    Menu_KeySync();
    while (1)
    {
        vga->clear(0);
        DrawText(title, 0, 0, 0, 0, 255, 0);
        Draw_Line(0, 10, 319, 10, 3);

        for (uint8_t i = 0; i != count; i++)
        {
            DrawText(options[i], 2, 3 + i, 0, 0,
                     (i == sel) ? 0b00011100 : 0b11100000,
                     0);
        }
        DrawText("Up/Down: select   ENTER: confirm   ESC: back", 0, 25, 0, 0, 255, 0);
        vga->show();

        switch (Menu_GetKey())
        {
        case MENU_UP:
            if (sel > 0) sel--;
            break;
        case MENU_DOWN:
            if (sel < (int8_t)count - 1) sel++;
            break;
        case MENU_ENTER:
            Menu_KeySync();
            return sel;
        case MENU_ESC:
            Menu_KeySync();
            return -1;
        default:
            break;
        }
        vTaskDelay(20);
    }
}

// 1.1.89 : touche tenue (ESC) attendue relâchée avant l'écran suivant, sinon sa répétition recule d'une étape de plus
static void JoyMenu_WaitKeyUp(void)
{
    const uint32_t t0 = millis();
    while (sf.menu_key != 0 && millis() - t0 < 1500) vTaskDelay(20);
    Menu_KeySync();
}
static uint8_t  s_cap_stable[16];
static uint8_t  s_cap_stable_len = 0xFF;
static uint32_t s_cap_stable_ms = 0;
static bool JoyMenu_CaptureWithHold(uint8_t address, const char *instruction, uint8_t &outByte, uint8_t &outMask,
                                    bool axis = false, uint8_t exclude = 0xFF, bool *outHat = nullptr)
{
    // 1.1.89 : en mode numérique (outHat fourni), un D-pad « hat » est reconnu : quartet bas 8-15 au repos,
    // 0-7 pressé, quartet haut inchangé
    bool holdHat = false;
    if (outHat) *outHat = false;
    s_cap_stable_len = 0xFF;
    Menu_KeySync();
    JoyWizard_ResetChangeDetector(address);
    uint8_t idleData[16] = {0};
    bool haveIdle = false;
    bool holding = false;
    uint8_t holdByte = 0;
    uint32_t holdStartMs = 0;
    const uint8_t kMaxB = 14;

    while (1)
    {
        vga->clear(0);
        DrawText("Gamepad Configuration", 0, 0, 0, 0, 255, 0);
        Draw_Line(0, 10, 319, 10, 3);
        DrawText(instruction, 0, 3, 0, 0, 0b11100000, 0);
        DrawText(axis ? "Push the stick or D-pad ALL THE WAY and hold." : "Release first if already pressed/held.", 0, 4, 0, 0, 255, 0);
        DrawText("ESC: back", 0, 25, 0, 0, 255, 0);

        uint8_t data[16], len, changed;
        if (JoyWizard_GetSnapshot(address, data, &len, &changed))
        {
            if (!haveIdle)
            {
                const uint8_t n = (len > kMaxB) ? kMaxB : len;
                bool same = s_cap_stable_len == n;
                for (uint8_t i = 0; same && i < n; i++) same = abs((int)data[i] - (int)s_cap_stable[i]) <= 4;
                if (!same) { memcpy(s_cap_stable, data, n); s_cap_stable_len = n; s_cap_stable_ms = millis(); }
                if (millis() - s_cap_stable_ms < 1500)
                {
                    DrawText("Get ready: release all buttons and sticks...", 0, 9, 0, 0, 0b11111100, 0);
                    vga->show();
                    if (sf.menu_key == MENU_ESC) { JoyMenu_WaitKeyUp(); return false; }
                    vTaskDelay(20);
                    continue;
                }
                memcpy(idleData, data, len);
                haveIdle = true;
                JoyWizard_ResetChangeDetector(address);
            }
            const uint8_t showLen = (len > kMaxB) ? kMaxB : len;

            int best = -1, bestDev = 0;
            bool bestHat = false;
            for (uint8_t i = 0; i < showLen; i++)
            {
                if (i == exclude) continue;
                const int dev = abs((int)data[i] - (int)idleData[i]);
                if (axis)
                {
                    const bool hat = outHat && (idleData[i] & 0x0F) >= 8 && (data[i] & 0x0F) < 8 && (data[i] >> 4) == (idleData[i] >> 4);
                    if (hat) { if (!bestHat) { bestHat = true; bestDev = 0; best = i; } }
                    else if (!bestHat && dev >= 64 && dev > bestDev) { bestDev = dev; best = i; }
                }
                else if (data[i] != idleData[i])
                {
                    const bool analogIdle = idleData[i] >= 0x20 && idleData[i] <= 0xE0;
                    if (analogIdle && dev <= 8) continue;
                    // 1.1.89 : bouton tenu au début de l'étape : son relâchement (bits seulement retirés) devient le repos
                    if (!analogIdle && !(data[i] & ~idleData[i])) { if (!(holding && holdByte == i)) idleData[i] = data[i]; continue; }
                    const int score = analogIdle ? dev : 256 + __builtin_popcount(data[i] & ~idleData[i]);
                    if (score > bestDev) { bestDev = score; best = i; }
                }
            }

            DrawText("data:", 0, 6, 0, 0, 255, 0);
            for (uint8_t i = 0; i != showLen; i++)
            {
                char hx[4];
                snprintf(hx, sizeof(hx), "%02X", data[i]);
                const bool highlight = holding ? (i == holdByte) : (i == best);
                DrawText(hx, 6 + i * 3, 6, 0, 0, highlight ? 0b00011100 : (i == exclude ? 0b00000011 : 0b11100000), 0);
            }

            bool stillChanged = false;
            if (holding)
            {
                const int dev = abs((int)data[holdByte] - (int)idleData[holdByte]);
                if (holdHat) stillChanged = (data[holdByte] & 0x0F) < 8;
                else stillChanged = axis ? (dev >= 48) : ((data[holdByte] & ~idleData[holdByte]) != 0 ||
                                                         (idleData[holdByte] >= 0x20 && idleData[holdByte] <= 0xE0 && data[holdByte] != idleData[holdByte]));
                if (stillChanged && !holdHat && best >= 0 && best != holdByte && axis && (bestHat || bestDev > dev + 32))
                {
                    holdByte = (uint8_t)best;
                    holdHat = bestHat;
                    holdStartMs = millis();
                }
            }
            else if (best >= 0)
            {
                holding = true;
                holdByte = (uint8_t)best;
                holdHat = bestHat;
                holdStartMs = millis();
                stillChanged = true;
            }

            if (stillChanged)
            {
                uint32_t elapsed = millis() - holdStartMs;
                uint16_t pct = (elapsed >= JOYMENU_HOLD_MS) ? 100 : (uint16_t)((elapsed * 100) / JOYMENU_HOLD_MS);
                char pbuf[32];
                snprintf(pbuf, sizeof(pbuf), "Hold... %u%%  (byte %u%s)", pct, holdByte, holdHat ? ", D-pad" : "");
                DrawText(pbuf, 0, 9, 0, 0, 0b00011100, 0);

                if (elapsed >= JOYMENU_HOLD_MS)
                {
                    outByte = holdByte;
                    outMask = axis ? (uint8_t)(data[holdByte] ^ idleData[holdByte]) : (uint8_t)(data[holdByte] & ~idleData[holdByte]);
                    if (!axis && idleData[holdByte] >= 0x20 && idleData[holdByte] <= 0xE0) outMask = data[holdByte] ^ idleData[holdByte];
                    if (holdHat) outMask = 0x0F;
                    if (outMask == 0) outMask = 0xFF;
                    if (outHat) *outHat = holdHat;
                    vga->show();
                    vTaskDelay(200);
                    return true;
                }
            }
            else
            {
                if (holding) JoyWizard_ResetChangeDetector(address);
                holding = false;
                DrawText(axis ? "Not far enough - push all the way and hold" : "Released - press and hold again", 0, 9, 0, 0, 0b11100000, 0);
            }
        }

        vga->show();

        if (sf.menu_key == MENU_ESC)
        {
            JoyMenu_WaitKeyUp();
            return false;
        }
        vTaskDelay(20);
    }
}

static bool JoyMenu_ConfirmScreen(const char *title, const char *detailLine)
{
    Menu_KeySync();
    for (int pass = 0; pass < 2; pass++)
    {
        vga->clear(0);
        DrawText(title, 0, 0, 0, 0, 255, 0);
        Draw_Line(0, 10, 319, 10, 3);
        DrawText(detailLine, 0, 4, 0, 0, 0b00011100, 0);
        DrawText("Release the gamepad, then:", 0, 7, 0, 0, 255, 0);
        DrawText("ENTER: confirm and go on   ESC: do it again", 0, 25, 0, 0, 255, 0);
        vga->show();
    }
    while (1)
    {
        const uint8_t k = Menu_GetKey();
        if (k == MENU_ENTER) { JoyMenu_WaitKeyUp(); return true; }
        if (k == MENU_ESC)   { JoyMenu_WaitKeyUp(); return false; }
        vTaskDelay(20);
    }
}

static void JoyMenu_ShowMessage(const char *line1, const char *line2, uint8_t color1, uint16_t delayMs)
{
    vga->clear(0);
    DrawText(line1, 0, 10, 0, 0, color1, 0);
    if (line2 != nullptr) DrawText(line2, 0, 12, 0, 0, 255, 0);
    vga->show();
    vTaskDelay(delayMs);
}

#define WSTEP_EXIT      -1
#define WSTEP_SLOT       0
#define WSTEP_MODE       1
#define WSTEP_DEVICE     2
#define WSTEP_FIRE1      3
#define WSTEP_FIRE1_OK   4
#define WSTEP_FIRE2      5
#define WSTEP_FIRE2_OK   6
#define WSTEP_AXISX      7
#define WSTEP_AXISX_OK   8
#define WSTEP_AXISY      9
#define WSTEP_AXISY_OK  10
#define WSTEP_SAVE      11

static bool JoyWizard_Run(const UsbDevView *dev, int8_t devSlot);
bool JoyWizard_ForDevice(uint8_t slot, const UsbDevView &d) { return JoyWizard_Run(&d, (int8_t)slot); }
static bool JoyWizard_Run(const UsbDevView *dev, int8_t devSlot)
{
    int8_t step = dev ? WSTEP_MODE : WSTEP_SLOT;

    int8_t slotSel = dev ? devSlot : 0;
    int8_t modeSel = 0;
    uint16_t vid = dev ? dev->vid : 0, pid = dev ? dev->pid : 0;
    uint8_t address = dev ? dev->key : 0;
    JoystickDeviceConfig cfg = {};
    char confirmDetail[48];
    bool savedOk = false;

    while (step != WSTEP_EXIT)
    {
        switch (step)
        {
        case WSTEP_SLOT:
        {
            char slotLabel[2][44];
            const char *opts[2];
            for (uint8_t s = 0; s != 2; s++)
            {
                const char *name = (s == JOY_SLOT_RIGHT) ? "RIGHT" : "LEFT";
                if (!JoystickCfg[s].configured)
                {
                    snprintf(slotLabel[s], sizeof(slotLabel[s]), "%s (not configured)", name);
                }
                else
                {
                    bool connected = false;
                    uint8_t liveAddr = 0;
                    uint8_t devCount = JoyWizard_GetDeviceCount();
                    for (uint8_t i = 0; i != devCount; i++)
                    {
                        uint16_t v, p; uint8_t a;
                        const uint8_t want = (uint8_t)(JoystickCfg[s].mode >> 4);
                        if (JoyWizard_GetDeviceInfo(i, v, p, a) &&
                            v == JoystickCfg[s].vid && p == JoystickCfg[s].pid &&
                            (want == 0 || (uint8_t)(want - 1) == ((a & 0x80) ? (a & 3) : 0)))
                        {
                            connected = true;
                            liveAddr = a;
                            break;
                        }
                    }
                    if (connected)
                    {
                        if (liveAddr & 0x80)
                            snprintf(slotLabel[s], sizeof(slotLabel[s]), "%s=hid:addr=%u pad %u vid=%04X pid=%04X",
                                     name, (liveAddr >> 2) & 0x1F, (liveAddr & 3) + 1, JoystickCfg[s].vid, JoystickCfg[s].pid);
                        else
                            snprintf(slotLabel[s], sizeof(slotLabel[s]), "%s=hid:addr=%u vid=%04X pid=%04X",
                                     name, liveAddr, JoystickCfg[s].vid, JoystickCfg[s].pid);
                    }
                    else if (JoystickCfg[s].mode >> 4)
                        snprintf(slotLabel[s], sizeof(slotLabel[s]), "%s=%04X:%04X pad %u (not connected)",
                                 name, JoystickCfg[s].vid, JoystickCfg[s].pid, (unsigned)(JoystickCfg[s].mode >> 4));
                    else
                        snprintf(slotLabel[s], sizeof(slotLabel[s]), "%s=vid=%04X pid=%04X (not connected)",
                                 name, JoystickCfg[s].vid, JoystickCfg[s].pid);
                }
                opts[s] = slotLabel[s];
            }
            int8_t r = JoyMenu_PickOption("Joystick Config - Select Slot", opts, 2);
            if (r < 0) { step = WSTEP_EXIT; }
            else { slotSel = r; step = WSTEP_MODE; }
            break;
        }

        case WSTEP_MODE:
        {
            const char *opts[2] = { "Digital (D-Pad)", "Analog (stick / potentiometer)" };
            int8_t r = JoyMenu_PickOption("Joystick Config - Select Mode", opts, 2);
            if (r < 0) { step = dev ? WSTEP_EXIT : WSTEP_SLOT; }
            else if (dev)
            {
                modeSel = r;
                cfg.vid = vid;
                cfg.pid = pid;
                cfg.mode = (modeSel == 0) ? JOY_MODE_DIGITAL : JOY_MODE_ANALOG;
                cfg.mode |= (uint8_t)((((address & 0x80) ? (address & 3) : 0) + 1) << 4);
                step = WSTEP_FIRE1;
            }
            else { modeSel = r; step = WSTEP_DEVICE; }
            break;
        }

        case WSTEP_DEVICE:
        {
            uint8_t devCount = JoyWizard_GetDeviceCount();
            if (devCount == 0)
            {
                JoyMenu_ShowMessage("No USB gamepad detected.",
                                     "Plug in a gamepad and try again (key J).",
                                     0b11100000, 2000);
                step = WSTEP_EXIT;
                break;
            }

            #define JOYMENU_MAX_DEVICES 8
            char devLabels[JOYMENU_MAX_DEVICES][32];
            const char *devLabelPtrs[JOYMENU_MAX_DEVICES];
            uint16_t devVid[JOYMENU_MAX_DEVICES];
            uint16_t devPid[JOYMENU_MAX_DEVICES];
            uint8_t devAddr[JOYMENU_MAX_DEVICES];
            uint8_t n = (devCount > JOYMENU_MAX_DEVICES) ? JOYMENU_MAX_DEVICES : devCount;
            for (uint8_t i = 0; i != n; i++)
            {
                JoyWizard_GetDeviceInfo(i, devVid[i], devPid[i], devAddr[i]);
                if (devAddr[i] & 0x80)
                    snprintf(devLabels[i], sizeof(devLabels[i]), "VID:%04X PID:%04X (addr %u pad %u)",
                             devVid[i], devPid[i], (devAddr[i] >> 2) & 0x1F, (devAddr[i] & 3) + 1);
                else
                    snprintf(devLabels[i], sizeof(devLabels[i]), "VID:%04X PID:%04X (addr %u)",
                             devVid[i], devPid[i], devAddr[i]);
                devLabelPtrs[i] = devLabels[i];
            }
            int8_t r = JoyMenu_PickOption("Joystick Config - Select USB Device", devLabelPtrs, n);
            if (r < 0) { step = WSTEP_MODE; }
            else
            {
                vid = devVid[r];
                pid = devPid[r];
                address = devAddr[r];
                cfg.vid = vid;
                cfg.pid = pid;
                cfg.mode = (modeSel == 0) ? JOY_MODE_DIGITAL : JOY_MODE_ANALOG;
                cfg.mode |= (uint8_t)((((address & 0x80) ? (address & 3) : 0) + 1) << 4);
                step = WSTEP_FIRE1;
            }
            break;
        }

        case WSTEP_FIRE1:
        {
            uint8_t b, m;
            if (JoyMenu_CaptureWithHold(address, "Press and HOLD FIRE 1", b, m))
            {
                cfg.fire1Byte = b;
                cfg.fire1Mask = m;
                step = WSTEP_FIRE1_OK;
            }
            else { step = dev ? WSTEP_MODE : WSTEP_DEVICE; }
            break;
        }
        case WSTEP_FIRE1_OK:
        {
            snprintf(confirmDetail, sizeof(confirmDetail), "FIRE1 -> byte %u, mask 0x%02X", cfg.fire1Byte, cfg.fire1Mask);
            if (JoyMenu_ConfirmScreen("Confirm FIRE1", confirmDetail)) step = WSTEP_FIRE2;
            else step = WSTEP_FIRE1;
            break;
        }

        case WSTEP_FIRE2:
        {
            uint8_t b, m;
            if (JoyMenu_CaptureWithHold(address, "Press and HOLD FIRE 2", b, m))
            {
                cfg.fire2Byte = b;
                cfg.fire2Mask = m;
                step = WSTEP_FIRE2_OK;
            }
            else { step = WSTEP_FIRE1_OK; }
            break;
        }
        case WSTEP_FIRE2_OK:
        {
            snprintf(confirmDetail, sizeof(confirmDetail), "FIRE2 -> byte %u, mask 0x%02X", cfg.fire2Byte, cfg.fire2Mask);
            if (JoyMenu_ConfirmScreen("Confirm FIRE2", confirmDetail)) step = WSTEP_AXISX;
            else step = WSTEP_FIRE2;
            break;
        }

        case WSTEP_AXISX:
        {
            uint8_t b, m;
            bool hat = false;
            if (JoyMenu_CaptureWithHold(address, "Move and HOLD AXIS X (Left or Right)", b, m, true, 0xFF, modeSel == 0 ? &hat : nullptr))
            {
                cfg.xByte = b;
                cfg.xInvert = false;
                cfg.mode = (uint8_t)((cfg.mode & ~JOY_MODE_HAT) | (hat ? JOY_MODE_HAT : 0));
                if (hat) { cfg.yByte = b; cfg.yInvert = false; }
                step = WSTEP_AXISX_OK;
            }
            else { step = WSTEP_FIRE2_OK; }
            break;
        }
        case WSTEP_AXISX_OK:
        {
            const bool hat = (cfg.mode & JOY_MODE_HAT) != 0;
            if (hat) snprintf(confirmDetail, sizeof(confirmDetail), "D-PAD (X and Y) -> byte %u", cfg.xByte);
            else snprintf(confirmDetail, sizeof(confirmDetail), "AXIS X -> byte %u", cfg.xByte);
            if (JoyMenu_ConfirmScreen(hat ? "Confirm D-PAD" : "Confirm AXIS X", confirmDetail)) step = hat ? WSTEP_SAVE : WSTEP_AXISY;
            else step = WSTEP_AXISX;
            break;
        }

        case WSTEP_AXISY:
        {
            uint8_t b, m;
            if (JoyMenu_CaptureWithHold(address, "Move and HOLD AXIS Y (Up or Down)", b, m, true, cfg.xByte))
            {
                cfg.yByte = b;
                cfg.yInvert = false;
                step = WSTEP_AXISY_OK;
            }
            else { step = WSTEP_AXISX_OK; }
            break;
        }
        case WSTEP_AXISY_OK:
        {
            snprintf(confirmDetail, sizeof(confirmDetail), "AXIS Y -> byte %u", cfg.yByte);
            if (JoyMenu_ConfirmScreen("Confirm AXIS Y", confirmDetail)) step = WSTEP_SAVE;
            else step = WSTEP_AXISY;
            break;
        }

        case WSTEP_SAVE:
        {
            snprintf(confirmDetail, sizeof(confirmDetail), "%s joystick, VID:%04X PID:%04X",
                     (slotSel == JOY_SLOT_RIGHT) ? "RIGHT" : "LEFT", vid, pid);
            if (JoyMenu_ConfirmScreen("Save this configuration?", confirmDetail))
            {
                cfg.configured = true;
                JoystickCfg[slotSel] = cfg;
                UsbPort_StoreMap((uint8_t)slotSel);
                bool saved = SaveJoystickConfigToSD();
                savedOk = true;
                JoyMenu_ShowMessage(saved ? "Configuration saved!" : "Configured, but SD SAVE FAILED.",
                                     "If an axis feels reversed in-game, redo this config.",
                                     saved ? 0b00011100 : 0b11100000, 3000);
                step = WSTEP_EXIT;
            }
            else { step = (cfg.mode & JOY_MODE_HAT) ? WSTEP_AXISX_OK : WSTEP_AXISY_OK; }
            break;
        }

        default:
            step = WSTEP_EXIT;
            break;
        }
    }
    return savedOk;
}

static int Mn_Note(int y, const char *t, uint8_t c = MN_GREEN) { if (y > MN_Y_RB - 12) return y; Mn_Text(t, 1, y, c, 0); return y + 9; }

static void V_CasTape(char *b, size_t n, uint8_t &c) { V_Cas(b, n, c); }
static bool E_CasTape(void) { File_Browse(9); if (s_menu_exit_all) { s_menu_exit_all = false; return true; } return false; }
static void V_CasPos(char *b, size_t n, uint8_t &c) { Cas_Position(b, n); c = MN_GREEN; }
static void V_CasMot(char *b, size_t n, uint8_t &c) { snprintf(b, n, "%s", Cas_MotorOn() ? "ON" : "OFF"); c = Cas_MotorOn() ? MN_GREEN : MN_BLUE; }
static bool E_CasRew(void)
{
    if (Cas_Mode() != CAS_PLAY) { s_mn_msg = "No tape to rewind."; s_mn_msg_color = MN_RED; return false; }
    Cas_Rewind(); s_mn_msg = "Tape rewound."; s_mn_msg_color = MN_GREEN; return false;
}
static bool E_CasRec(void)
{
    if (!Cas_RecordNew()) { s_mn_msg = "Cannot create a tape on the SD card."; s_mn_msg_color = MN_RED; return false; }
    s_mn_msg = "Blank tape ready: CSAVE / CSAVEM now."; s_mn_msg_color = MN_GREEN; return false;
}
static bool E_CasEj(void) { Cas_Eject(); s_mn_msg = "Tape ejected."; s_mn_msg_color = MN_GREEN; return false; }
static void V_CasFast(char *b, size_t n, uint8_t &c) { snprintf(b, n, "%s", Cas_GetFast() ? "ON" : "OFF"); c = Cas_GetFast() ? MN_GREEN : MN_RED; }
static void C_CasFast(int) { Cas_SetFast(!Cas_GetFast()); }
static const MnItem k_mn_cas[] = {
    { "TAPE",            22, V_CasTape, nullptr,   E_CasTape, nullptr, false, K_Cas },
    { "POSITION",        22, V_CasPos,  nullptr,   nullptr,   nullptr, true,  nullptr },
    { "MOTOR",           22, V_CasMot,  nullptr,   nullptr,   nullptr, true,  nullptr },
    { "REWIND",          22, nullptr,   nullptr,   E_CasRew,  nullptr, false, nullptr },
    { "RECORD NEW TAPE", 22, nullptr,   nullptr,   E_CasRec,  nullptr, false, nullptr },
    { "EJECT",           22, nullptr,   nullptr,   E_CasEj,   nullptr, false, nullptr },
    { "FAST LOAD",       22, V_CasFast, C_CasFast, nullptr,   nullptr, false, nullptr },
};
static int X_Cas(int y)
{
    y = Mn_Note(y, "CLOAD/CLOADM: pick a .CAS or .WAV tape first.");
    y = Mn_Note(y, "CSAVE: a new .CAS tape is made in /CASSETTE.");
    y = Mn_Note(y, "FAST LOAD: machine runs fast while motor is on.");
    y = Mn_Note(y, "AUDIO ON: hear the tape. No cassette pins used.");
    return y;
}
static const MnPage k_pg_cas = { "MENU > DATA STORAGE > CASSETTE", k_mn_cas, MN_N(k_mn_cas), nullptr, "ENTER: select  DEL on TAPE: eject", X_Cas, nullptr };
static bool Pg_Cas(void) { return Mn_Page(&k_pg_cas); }

static char s_st_msg[64];
static void V_StSw(char *b, size_t n, uint8_t &c)  { State_CurrentName(b, n); if (!b[0]) snprintf(b, n, "(none)"); c = MN_GREEN; }
static bool E_StSw(void)
{
    const int k = State_NextSoftware();
    if (k) snprintf(s_st_msg, sizeof s_st_msg, "%d software(s) with saved states.", k);
    else   snprintf(s_st_msg, sizeof s_st_msg, "No saved state on the SD card.");
    s_mn_msg = s_st_msg; s_mn_msg_color = MN_GREEN;
    return false;
}
static void C_StSw(int)                            { E_StSw(); }
static void V_StSlot(char *b, size_t n, uint8_t &c)
{
    char d[48];
    State_Describe(g_state_slot, d, sizeof d);
    snprintf(b, n, "%u  %s", (unsigned)g_state_slot + 1, d);
    c = strcmp(d, "(empty)") ? MN_GREEN : MN_RED;
}
static void C_StSlot(int dir)                      { g_state_slot = (uint8_t)((g_state_slot + (dir < 0 ? 3 : 1)) & 3); }
static __attribute__((unused)) void V_StNum(char *b, size_t n, uint8_t &c) { snprintf(b, n, "slot %u", (unsigned)g_state_slot + 1); c = MN_GREEN; }
static bool E_StSave(void)
{
    char d[48];
    State_Describe(g_state_slot, d, sizeof d);
    if (strcmp(d, "(empty)") != 0)
    {
        char q[40];
        snprintf(q, sizeof q, "REPLACE SLOT %u?", (unsigned)g_state_slot + 1);
        if (!Mn_AskYN(q)) return false;
    }
    s_mn_msg = "Saving, please wait..."; s_mn_msg_color = MN_YELLOW;
    Mn_Redraw2(Mn_DrawSub);
    const bool ok = State_Save(g_state_slot, g_wait_before_menu);
    s_mn_msg = ok ? "State saved." : "NOT SAVED: SD card missing or full.";
    s_mn_msg_color = ok ? MN_GREEN : MN_RED;
    return false;
}
static bool E_StLoad(void)
{
    s_mn_msg = "Loading, please wait..."; s_mn_msg_color = MN_YELLOW;
    Mn_Redraw2(Mn_DrawSub);
    char err[40];
    bool w = g_wait_before_menu;
    if (State_Load(g_state_slot, &w, err, sizeof err))
    {
        g_wait_before_menu = w;
        s_mn_msg = nullptr;
        return true;
    }
    snprintf(s_st_msg, sizeof s_st_msg, "NOT LOADED: %s", err);
    s_mn_msg = s_st_msg; s_mn_msg_color = MN_RED;
    return false;
}
static void K_StSlot(void)
{
    char d[48];
    State_Describe(g_state_slot, d, sizeof d);
    if (strcmp(d, "(empty)") == 0) { s_mn_msg = "This slot is already empty."; s_mn_msg_color = MN_YELLOW; return; }
    char q[40];
    snprintf(q, sizeof q, "DELETE SLOT %u?", (unsigned)g_state_slot + 1);
    if (!Mn_AskYN(q)) return;
    const bool ok = State_Delete(g_state_slot);
    s_mn_msg = ok ? "Slot deleted." : "NOT DELETED: SD card error.";
    s_mn_msg_color = ok ? MN_GREEN : MN_RED;
}
static bool E_StDelAll(void)
{
    char nm[48], q[64];
    State_CurrentName(nm, sizeof nm);
    snprintf(q, sizeof q, "DELETE ALL STATES OF %.16s?", nm);
    if (!Mn_AskYN(q)) return false;
    const int n = State_DeleteAll();
    snprintf(s_st_msg, sizeof s_st_msg, "%d state(s) deleted.", n);
    s_mn_msg = s_st_msg; s_mn_msg_color = MN_GREEN;
    return false;
}
static int X_State(int y)
{
    y += 4;
    for (uint8_t i = 0; i < 4; i++)
    {
        char d[48], b[60];
        State_Describe(i, d, sizeof d);
        snprintf(b, sizeof b, "%c%u %s", i == g_state_slot ? '>' : ' ', (unsigned)i + 1, d);
        Mn_Text(b, 1, y, i == g_state_slot ? MN_WHITE : MN_GREEN, 0);
        y += 9;
    }
    y += 6;
    y = Mn_Note(y, "While running: F5 saves over the oldest slot,");
    y = Mn_Note(y, "F8 loads the newest. A state needs the same CPU,");
    y = Mn_Note(y, "RAM and cartridges; its disks are mounted again.");
    return y;
}
static const MnItem k_mn_state[] = {
    { "SOFTWARE",                   20, V_StSw,   C_StSw,   E_StSw,   nullptr, false, nullptr },
    { "SLOT",                       20, V_StSlot, C_StSlot, nullptr,  nullptr, false, K_StSlot },
    { "SAVE THE COCO TO THIS SLOT", 30, nullptr,  nullptr,  E_StSave, nullptr, false, nullptr },
    { "LOAD THIS SLOT",             30, nullptr,  nullptr,  E_StLoad, nullptr, false, nullptr },
    { "DELETE ALL STATES OF THIS SOFTWARE", 40, nullptr, nullptr, E_StDelAll, nullptr, false, nullptr },
};
static const MnPage k_pg_state = { "MENU > DATA STORAGE > STATE", k_mn_state, 5, nullptr, "DEL on SLOT: delete that slot", X_State, nullptr };
static bool Pg_State(void) { return Mn_Page(&k_pg_state); }

static int s_mn_slot = 0;
static bool Slot_Pending1(int i)
{
    const SlotConfig &a = g_slotcfg, &r = g_slotcfg_run;
    if (a.mode[i] != r.mode[i]) return true;
    return SLOT_HAS_ROM(a.mode[i]) && (a.autostart[i] != r.autostart[i] || strcmp(a.name[i], r.name[i]) != 0);
}
static void Slot_Short(int i, char *b, size_t n, uint8_t &c)
{
    const SlotConfig &s = g_slotcfg;
    const uint8_t m = s.mode[i];
    c = MN_GREEN;
    if (m == SLOT_FDC)        snprintf(b, n, "DISK BASIC (FD-502)");
    else if (m == SLOT_EMPTY) { snprintf(b, n, "EMPTY"); c = MN_RED; }
    else if (m == SLOT_RS232) snprintf(b, n, "RS-232 PAK");
    else if (m == SLOT_SSC)   snprintf(b, n, "SPEECH/SOUND PAK");
    else
    {
        char nm[40];
        Mn_Base(s.name[i], nm, sizeof nm);
        snprintf(b, n, "%s%s%s", m == SLOT_O90 ? "O90 " : (m == SLOT_GMC ? "GMC " : (m == SLOT_CPSG ? "PSG " : "")), nm, s.autostart[i] ? " (auto)" : "");
    }
}
static bool Pg_SlotContent(void);
#define MN_SLOT_FNS(i) \
    static void V_S##i(char *b, size_t n, uint8_t &c) { Slot_Short(i, b, n, c); } \
    static bool R_S##i(void) { return Slot_Pending1(i); } \
    static bool E_S##i(void) { s_mn_slot = i; return Pg_SlotContent(); }
MN_SLOT_FNS(0)
MN_SLOT_FNS(1)
MN_SLOT_FNS(2)
MN_SLOT_FNS(3)
static void V_MpiOn(char *b, size_t n, uint8_t &c) { snprintf(b, n, "%s", g_slotcfg.mpi ? "ON (4 SLOTS)" : "OFF"); c = g_slotcfg.mpi ? MN_GREEN : MN_RED; }
static void C_MpiOn(int)                           { g_slotcfg.mpi ^= 1; }
static bool R_MpiOn(void)                          { return g_slotcfg.mpi != g_slotcfg_run.mpi; }
static void V_Sw(char *b, size_t n, uint8_t &c)    { snprintf(b, n, "SLOT %d", g_slotcfg.sw + 1); c = MN_GREEN; }
static void C_Sw(int dir)                          { g_slotcfg.sw = (uint8_t)((g_slotcfg.sw + (dir < 0 ? 3 : 1)) & 3); }
static bool R_Sw(void)                             { return g_slotcfg.mpi && g_slotcfg.sw != g_slotcfg_run.sw; }
static bool E_Rs232(void)
{
    int s = -1;
    for (int i = 0; i < (g_slotcfg.mpi ? MPI_SLOTS : 1); i++) if (g_slotcfg.mode[i] == SLOT_RS232) s = i;
    if (s < 0) s = g_slotcfg.mpi ? g_slotcfg.sw : 0;
    s_mn_slot = s;
    return Pg_SlotContent();
}
static bool Pg_BitBang(void);
static void V_Mdm(char *b, size_t n, uint8_t &c)
{
    const bool rs = g_rs_present && g_rs_link == RS_LINK_MODEM, bb = g_bb_mode == BB_MODEM && !Bb_ModemBlocked();
    if (!rs && !bb) { snprintf(b, n, "unused (choose MODEM above)"); c = MN_BLUE; return; }
    char st[48]; Modem_StatusLine(st, sizeof st);
    snprintf(b, n, "%s: %s", rs ? "RS-232" : "BIT BANGER", st);
    c = strncmp(st, "CONNECTED", 9) == 0 ? MN_GREEN : MN_YELLOW;
}
static void V_Es(char *b, size_t n, uint8_t &c) { snprintf(b, n, "%s", Es_Present() ? "ON ($FF74-$FF77)" : "OFF"); c = Es_Present() ? MN_GREEN : MN_RED; }
static void C_Es(int)                           { Es_SetPresent(!Es_Present()); }
static int B_Cart(MnItem *o, int max)
{
    (void)max;
    static bool (*const k_e[4])(void) = { E_S0, E_S1, E_S2, E_S3 };
    static void (*const k_v[4])(char *, size_t, uint8_t &) = { V_S0, V_S1, V_S2, V_S3 };
    static bool (*const k_r[4])(void) = { R_S0, R_S1, R_S2, R_S3 };
    static const char *const k_l[4] = { "  SLOT 1", "  SLOT 2", "  SLOT 3", "  SLOT 4" };
    int k = 0;
    o[k++] = MnItem{ "MULTI-PAK", 22, V_MpiOn, C_MpiOn, nullptr, R_MpiOn, false, nullptr };
    if (!g_slotcfg.mpi)
        o[k++] = MnItem{ "CARTRIDGE SLOT", 22, V_S0, nullptr, E_S0, R_S0, false, nullptr };
    else
    {
        o[k++] = MnItem{ "  POWER-ON SWITCH", 22, V_Sw, C_Sw, nullptr, R_Sw, false, nullptr };
        for (int i = 0; i < MPI_SLOTS; i++) o[k++] = MnItem{ k_l[i], 22, k_v[i], nullptr, k_e[i], k_r[i], false, nullptr };
    }
    o[k++] = MnItem{ "BIT BANGER PORT",     22, V_Bb,   nullptr, Pg_BitBang, nullptr, false, nullptr };
    o[k++] = MnItem{ "RS-232 PAK",          22, V_Rs,   nullptr, E_Rs232,    nullptr, false, nullptr };
    o[k++] = MnItem{ "ESP SOUND CARD",      22, V_Es,   C_Es,    nullptr,    nullptr, false, nullptr };
    o[k++] = MnItem{ "HAYES MODEM (Wi-Fi)", 22, V_Mdm,  nullptr, nullptr,    nullptr, true,  nullptr };
    return k;
}
static const MnPage k_pg_cart = { "MENU > CART SLOT & COM", nullptr, 0, B_Cart, "ENTER: what is in the slot", nullptr, nullptr };
static bool Pg_Cart(void) { return Mn_Page(&k_pg_cart); }

struct MnCtType { const char *label; uint8_t mode; };
static const MnCtType k_ct[8] = {
    { "DISK CONTROLLER FD-502", SLOT_FDC  }, { "ROM CARTRIDGE",     SLOT_ROM  },
    { "ORCHESTRA-90",           SLOT_O90  }, { "GAME MASTER CART.", SLOT_GMC  },
    { "COCO PSG (YM2149)",      SLOT_CPSG }, { "RS-232 PAK (6551)", SLOT_RS232 },
    { "SPEECH/SOUND PAK",       SLOT_SSC  }, { "EMPTY SLOT",        SLOT_EMPTY } };
static void V_Ct(int t, char *b, size_t n, uint8_t &c)
{
    const SlotConfig &s = g_slotcfg;
    const uint8_t m = k_ct[t].mode;
    c = MN_GREEN;
    b[0] = 0;
    if (s.mode[s_mn_slot] == m)
    {
        if (SLOT_HAS_ROM(m)) Mn_Base(s.name[s_mn_slot], b, n);
        else snprintf(b, n, "INSTALLED");
        return;
    }
    if (SLOT_HAS_ROM(m) && CartLast_Get(m)[0])
    {
        char nm[40];
        Mn_Base(CartLast_Get(m), nm, sizeof nm);
        snprintf(b, n, "(%s)", nm);
        c = MN_WHITE;
    }
}
static void Ct_Browse(uint8_t m)
{
    List_Clear();
    s_cart_slot = s_mn_slot;
    s_cart_newmode = m;
    File_Browse(8);
    s_browse_cart = false;
    List_Clear();
}
static bool R_Ct(int t) { return g_slotcfg.mode[s_mn_slot] == k_ct[t].mode && Slot_Pending1(s_mn_slot); }
static bool E_Ct(int t)
{
    SlotConfig &c = g_slotcfg;
    const uint8_t m = k_ct[t].mode;
    if (SLOT_HAS_ROM(m))
    {
        if (c.mode[s_mn_slot] != m && CartLast_Get(m)[0]) Slot_InstallRom(s_mn_slot, m, CartLast_Get(m));
        else Ct_Browse(m);
        return false;
    }
    if (m == SLOT_FDC || m == SLOT_RS232 || m == SLOT_SSC)
        for (int i = 0; i < MPI_SLOTS; i++) if (c.mode[i] == m) c.mode[i] = SLOT_EMPTY;
    c.mode[s_mn_slot] = m;
    return false;
}
#define MN_CT_FNS(t) \
    static void V_Ct##t(char *b, size_t n, uint8_t &c) { V_Ct(t, b, n, c); } \
    static bool R_Ct##t(void) { return R_Ct(t); } \
    static bool E_Ct##t(void) { return E_Ct(t); } \
    static void C_Ct##t(int) { if (SLOT_HAS_ROM(k_ct[t].mode)) Ct_Browse(k_ct[t].mode); }
MN_CT_FNS(0)
MN_CT_FNS(1)
MN_CT_FNS(2)
MN_CT_FNS(3)
MN_CT_FNS(4)
MN_CT_FNS(5)
MN_CT_FNS(6)
MN_CT_FNS(7)
static void V_Auto(char *b, size_t n, uint8_t &c) { const bool a = g_slotcfg.autostart[s_mn_slot]; snprintf(b, n, "%s", a ? "ON (game paks)" : "OFF"); c = a ? MN_GREEN : MN_RED; }
static void C_Auto(int)                           { g_slotcfg.autostart[s_mn_slot] ^= 1; }
static void V_RsLink(char *b, size_t n, uint8_t &c)
{
    static const char *const k_lk[RS_LINK_COUNT] = { "NONE", "UART PINS 41 / 42", "LOOPBACK", "MODEM (Wi-Fi)" };
    snprintf(b, n, "%s", k_lk[g_rs_link < RS_LINK_COUNT ? g_rs_link : 0]);
    c = g_rs_link ? MN_GREEN : MN_RED;
}
static void C_RsLink(int dir) { g_rs_link = (uint8_t)((g_rs_link + (dir < 0 ? RS_LINK_COUNT - 1 : 1)) % RS_LINK_COUNT); Rs_ApplyLink(); }
static void V_RsBaud(char *b, size_t n, uint8_t &c)
{
    if (g_rs_speed) snprintf(b, n, "%lu", (unsigned long)k_rs_speed[g_rs_speed]); else snprintf(b, n, "AUTO (programmed)");
    c = MN_GREEN;
}
static void C_RsBaud(int dir) { g_rs_speed = (uint8_t)((g_rs_speed + (dir < 0 ? RS_SPEED_COUNT - 1 : 1)) % RS_SPEED_COUNT); Rs_ApplyLink(); }
static void V_SscRom(char *b, size_t n, uint8_t &c)
{
    static const char *const k_s[8] = { "AFTER RESET", "OK", "?", "?", "FILE MISSING", "NO SD CARD", "BAD FILE", "NO MEMORY" };
    const uint8_t s = Ssc_RomState();
    snprintf(b, n, "%s", k_s[s & 7]);
    c = s == 1 ? MN_GREEN : (s ? MN_RED : MN_WHITE);
}
static int B_SlotC(MnItem *o, int max)
{
    (void)max;
    static void (*const k_v[8])(char *, size_t, uint8_t &) = { V_Ct0, V_Ct1, V_Ct2, V_Ct3, V_Ct4, V_Ct5, V_Ct6, V_Ct7 };
    static bool (*const k_e[8])(void) = { E_Ct0, E_Ct1, E_Ct2, E_Ct3, E_Ct4, E_Ct5, E_Ct6, E_Ct7 };
    static bool (*const k_r[8])(void) = { R_Ct0, R_Ct1, R_Ct2, R_Ct3, R_Ct4, R_Ct5, R_Ct6, R_Ct7 };
    static void (*const k_c[8])(int) = { C_Ct0, C_Ct1, C_Ct2, C_Ct3, C_Ct4, C_Ct5, C_Ct6, C_Ct7 };
    int k = 0;
    for (int t = 0; t < 8; t++) o[k++] = MnItem{ k_ct[t].label, 25, k_v[t], SLOT_HAS_ROM(k_ct[t].mode) ? k_c[t] : nullptr, k_e[t], k_r[t], false, nullptr };
    const uint8_t m = g_slotcfg.mode[s_mn_slot];
    o[k++] = MnItem{ "", 25, nullptr, nullptr, nullptr, nullptr, true, nullptr };
    o[k++] = MnItem{ "AUTOSTART", 25, V_Auto, C_Auto, nullptr, nullptr, !SLOT_HAS_ROM(m), nullptr };
    if (m == SLOT_SSC) o[k++] = MnItem{ "ROMS (SD /ESP-SOUND/)", 25, V_SscRom, nullptr, nullptr, nullptr, true, nullptr };
    if (m == SLOT_RS232)
    {
        o[k++] = MnItem{ "RS-232 LINK", 25, V_RsLink, C_RsLink, nullptr, nullptr, false, nullptr };
        o[k++] = MnItem{ "RS-232 BAUD RATE", 25, V_RsBaud, C_RsBaud, nullptr, nullptr, false, nullptr };
    }
    return k;
}
static int Mdm_Notes(int y, bool blocked)
{
    if (blocked) return Mn_Note(y, "MODEM busy: used by the RS-232 Pak.", MN_RED);
    if (!Net_Connected()) y = Mn_Note(y, "Wi-Fi not connected: turn it ON in NETWORK.", MN_RED);
    char st[48], b[64];
    Modem_StatusLine(st, sizeof st);
    snprintf(b, sizeof b, "MODEM: %.44s", st);
    y = Mn_Note(y, b, MN_YELLOW);
    return Mn_Note(y, "Terminal: ATDT host:port to call (MODEM.TXT).");
}
static int X_SlotC(int y)
{
    y = Mn_Note(y, "One disk controller only. A ROM cartridge alone");
    y = Mn_Note(y, "replaces it (DriveWire and VHD still work).");
    y = Mn_Note(y, "ROM files: 32 KB, or up to 512 KB bank-switched.");
    if (g_slotcfg.mode[s_mn_slot] == SLOT_RS232 && g_rs_link == RS_LINK_MODEM) y = Mdm_Notes(y + 4, false);
    if (g_slotcfg.mode[s_mn_slot] == SLOT_SSC)
    {
        y = Mn_Note(y + 4, "Speech/Sound Pak: copy pic-7040-510.bin and", MN_YELLOW);
        y = Mn_Note(y, "sp0256-al2.bin to /ESP-SOUND/ on the SD card.", MN_YELLOW);
    }
    return y;
}
static char s_slot_title[40];
static const MnPage k_pg_slotc = { s_slot_title, nullptr, 0, B_SlotC, "ENTER: install   ROM: RIGHT = choose another file", X_SlotC, nullptr };
static bool Pg_SlotContent(void)
{
    if (g_slotcfg.mpi) snprintf(s_slot_title, sizeof s_slot_title, "MENU > CART SLOT > SLOT %d", s_mn_slot + 1);
    else               snprintf(s_slot_title, sizeof s_slot_title, "MENU > CART SLOT > CARTRIDGE");
    return Mn_Page(&k_pg_slotc);
}

static const char *const k_bb_lbl[BB_MODE_COUNT] = {
    "OFF", "PRINTER -> SD CARD", "DRIVEWIRE BUILT-IN SERVER", "UART PINS 41 / 42", "DRIVEWIRE ON A PC (Wi-Fi)", "MODEM (Wi-Fi): BBS, TELNET" };
static const uint8_t k_bb_mode_of[BB_MODE_COUNT] = { BB_OFF, BB_PRINTER, BB_DRIVEWIRE, BB_UART, BB_NETDW, BB_MODEM };
static void V_BbM(int i, char *b, size_t n, uint8_t &c) { if (g_bb_mode == k_bb_mode_of[i]) snprintf(b, n, "SELECTED"); else b[0] = 0; c = MN_GREEN; }
static bool E_BbM(int i) { g_bb_mode = k_bb_mode_of[i]; Bb_Reset(); if (g_bb_mode == BB_MODEM) Modem_Use(); return false; }
#define MN_BB_FNS(i) \
    static void V_BbM##i(char *b, size_t n, uint8_t &c) { V_BbM(i, b, n, c); } \
    static bool E_BbM##i(void) { return E_BbM(i); }
MN_BB_FNS(0)
MN_BB_FNS(1)
MN_BB_FNS(2)
MN_BB_FNS(3)
MN_BB_FNS(4)
MN_BB_FNS(5)
static void V_BbBaud(char *b, size_t n, uint8_t &c)
{
    if (g_bb_speed) snprintf(b, n, "%lu (fixed)", (unsigned long)k_bb_speed[g_bb_speed]);
    else
    {
        const uint32_t r = Bb_CurrentBaud();
        if (r) snprintf(b, n, "AUTO (now %lu)", (unsigned long)r); else snprintf(b, n, "AUTO");
    }
    c = MN_GREEN;
}
static void C_BbBaud(int dir) { g_bb_speed = (uint8_t)((g_bb_speed + (dir < 0 ? BB_SPEED_COUNT - 1 : 1)) % BB_SPEED_COUNT); Bb_Reset(); }
static const MnItem k_mn_bb[] = {
    { k_bb_lbl[0], 28, V_BbM0, nullptr, E_BbM0, nullptr, false, nullptr },
    { k_bb_lbl[1], 28, V_BbM1, nullptr, E_BbM1, nullptr, false, nullptr },
    { k_bb_lbl[2], 28, V_BbM2, nullptr, E_BbM2, nullptr, false, nullptr },
    { k_bb_lbl[3], 28, V_BbM3, nullptr, E_BbM3, nullptr, false, nullptr },
    { k_bb_lbl[4], 28, V_BbM4, nullptr, E_BbM4, nullptr, false, nullptr },
    { k_bb_lbl[5], 28, V_BbM5, nullptr, E_BbM5, nullptr, false, nullptr },
    { "",          28, nullptr, nullptr, nullptr, nullptr, true, nullptr },
    { "BAUD RATE", 28, V_BbBaud, C_BbBaud, nullptr, nullptr, false, nullptr },
};
static int X_Bb(int y)
{
    y = Mn_Note(y, "PRINTER: LLIST, PRINT #-2 -> /PRINTS/PRTnnnn.TXT");
    y = Mn_Note(y, "DRIVEWIRE: NitrOS-9 'dw' disks, without a PC.");
    y = Mn_Note(y, "UART: 3.3 V TTL serial (PC DriveWire, terminal).");
    y = Mn_Note(y, "Wi-Fi: PC DriveWire server set in NETWORK.");
    y = Mn_Note(y, "AUTO measures the speed sent by the CoCo.");
    if (g_bb_mode == BB_UART && Bb_UartBlocked()) y = Mn_Note(y, "UART busy: used by the RS-232 Pak.", MN_RED);
    if (g_bb_mode == BB_NETDW && !NetDw_Enabled()) y = Mn_Note(y, "Turn DRIVEWIRE BY Wi-Fi ON in NETWORK first.", MN_RED);
    if (g_bb_mode == BB_MODEM) y = Mdm_Notes(y, Bb_ModemBlocked());
    return y;
}
static bool P_Bb(void)
{
    static uint32_t last = 0xFFFFFFFFu;
    const uint32_t now = g_bb_speed ? 0 : Bb_CurrentBaud();
    const bool ch = now != last;
    last = now;
    return ch;
}
static const MnPage k_pg_bb = { "MENU > CART SLOT > BIT BANGER", k_mn_bb, 7, nullptr, "ENTER: select", X_Bb, P_Bb };
static bool Pg_BitBang(void) { return Mn_Page(&k_pg_bb); }

static uint8_t Mouse_PortSel(void) { return g_mouse_mode == 0 ? 0 : (g_mouse_mode <= 2 ? 1 : (g_mouse_mode <= 4 ? 2 : 3)); }
extern uint8_t Mouse_HiMask(void);
extern uint8_t Mouse_ModeFrom(uint8_t mask, uint8_t hi);
static bool Mouse_HiSel(void)      { return Mouse_HiMask() != 0 || (g_mouse_mode == 0 && g_mouse_hires_pref); }
static void Mouse_Set(uint8_t port, bool hires)
{
    g_mouse_hires_pref = hires;
    g_mouse_mode = port == 0 ? 0 : port == 1 ? (hires ? 2 : 1) : port == 2 ? (hires ? 4 : 3) : (hires ? 6 : 5);
}
static __attribute__((unused)) void V_MsPort(char *b, size_t n, uint8_t &c) { const uint8_t p = Mouse_PortSel(); snprintf(b, n, "%s", p == 0 ? "OFF" : (p == 1 ? "RIGHT JOYSTICK" : "LEFT JOYSTICK")); c = p ? MN_GREEN : MN_RED; }
static __attribute__((unused)) void C_MsPort(int dir)  { Mouse_Set((uint8_t)((Mouse_PortSel() + (dir < 0 ? 2 : 1)) % 3), Mouse_HiSel()); }
static void V_MsRes(char *b, size_t n, uint8_t &c)
{
    const uint8_t h = Mouse_HiMask();
    if (Mouse_PortSel() == 3) snprintf(b, n, "R %s / L %s", (h & 1) ? "HIGH" : "LOW", (h & 2) ? "HIGH" : "LOW");
    else snprintf(b, n, "%s", Mouse_HiSel() ? "HIGH (Hi-Res interface)" : "LOW (Tandy mouse, 64 steps)");
    c = MN_GREEN;
}
static void C_MsRes(int dir)
{
    if (Mouse_PortSel() != 3) { Mouse_Set(Mouse_PortSel(), !Mouse_HiSel()); return; }
    const uint8_t h = (uint8_t)((Mouse_HiMask() + (dir < 0 ? 3 : 1)) & 3);
    g_mouse_hires_pref = h != 0;
    g_mouse_mode = Mouse_ModeFrom(3, h);
}
static void V_MsSens(char *b, size_t n, uint8_t &c)
{
    char bar[10];
    for (int i = 0; i < 8; i++) bar[i] = (i < g_mouse_sens) ? '#' : '.';
    bar[8] = 0;
    snprintf(b, n, "%s %u", bar, (unsigned)g_mouse_sens);
    c = MN_GREEN;
}
static void C_MsSens(int dir)  { if (dir > 0 && g_mouse_sens < 8) g_mouse_sens++; if (dir < 0 && g_mouse_sens > 1) g_mouse_sens--; }
static void V_MsRange(char *b, size_t n, uint8_t &c) { snprintf(b, n, "%u %%", 100u + 10u * g_mouse_hr_range); c = MN_GREEN; }
static void C_MsRange(int dir) { g_mouse_hr_range = (uint8_t)((g_mouse_hr_range + (dir < 0 ? 3 : 1)) & 3); }
static const MnItem k_mn_mouse[] = {
    { "RESOLUTION",  16, V_MsRes,  C_MsRes,  nullptr, nullptr, false, nullptr },
    { "SENSITIVITY", 16, V_MsSens, C_MsSens, nullptr, nullptr, false, nullptr },
    { "HI-RES RANGE", 16, V_MsRange, C_MsRange, nullptr, nullptr, false, nullptr },
};
static int X_Mouse(int y)
{
    y += 4;
    y = Mn_Note(y, "OS-9 / Multi-Vue / GShell default:");
    y = Mn_Note(y, "RIGHT joystick, LOW resolution.");
    y = Mn_Note(y, "HIGH needs the Hi-Res setting in OS-9.");
    y = Mn_Note(y, "HI-RES RANGE: 110 % or more if the pointer");
    y = Mn_Note(y, "stops before the right edge.");
    y = Mn_Note(y, "Left button = fire 1, right button = fire 2.");
    return y;
}
static const MnPage k_pg_mouse = { "MENU > USB DEVICES > MOUSE", k_mn_mouse, 3, nullptr, nullptr, X_Mouse, nullptr };
static bool Pg_Mouse(void) { return Mn_Page(&k_pg_mouse); }

static const char *const k_kj_sets[3][3] = {
    { "ARROW KEYS",     "Move: arrow keys",                   "Fire: F1 / F2" },
    { "NUMERIC KEYPAD", "Move: 8 2 4 6 (7 9 1 3 diagonals)", "Fire: 0 / keypad ENTER" },
    { "W A S D",        "Move: W A S D",                      "Fire: SPACE / F" } };

static void V_NWifi(char *b, size_t n, uint8_t &c)  { snprintf(b, n, "%s", Net_Enabled() ? "ON" : "OFF"); c = Net_Enabled() ? MN_GREEN : MN_RED; }
static void C_NWifi(int)       { Net_SetEnabled(!Net_Enabled()); }
static void V_NStat(char *b, size_t n, uint8_t &c)  { Net_StatusLine(b, n); c = Net_Connected() ? MN_GREEN : MN_YELLOW; }
static void V_NSsid(char *b, size_t n, uint8_t &c)  { snprintf(b, n, "%s", Net_Ssid()[0] ? Net_Ssid() : "(none)"); c = Net_Ssid()[0] ? MN_GREEN : MN_RED; }
static bool E_NSsid(void)
{
    NetScanAndConnect();
    Menu_KeySync();
    if (Net_Enabled() && Net_Ssid()[0]) { s_mn_msg = "Connecting... (status updates every second)"; s_mn_msg_color = MN_YELLOW; }
    return false;
}
static void V_NTime(char *b, size_t n, uint8_t &c)
{
    struct tm t;
    if (Net_LocalTime(&t)) { snprintf(b, n, "%04d-%02d-%02d %02d:%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min); c = MN_GREEN; }
    else { snprintf(b, n, "unknown (needs Wi-Fi)"); c = MN_RED; }
}
static void V_NTz(char *b, size_t n, uint8_t &c)    { snprintf(b, n, "%s", k_net_tz_label[Net_Tz() < NET_TZ_COUNT ? Net_Tz() : 0]); c = MN_GREEN; }
static void C_NTz(int dir)     { Net_SetTz((uint8_t)((Net_Tz() + (dir < 0 ? NET_TZ_COUNT - 1 : 1)) % NET_TZ_COUNT)); }
static void V_NDw(char *b, size_t n, uint8_t &c)    { snprintf(b, n, "%s", NetDw_Enabled() ? "ON" : "OFF"); c = NetDw_Enabled() ? MN_GREEN : MN_RED; }
static void C_NDw(int)         { NetDw_SetEnabled(!NetDw_Enabled()); }
static void V_NDwSt(char *b, size_t n, uint8_t &c)  { NetDw_StatusLine(b, n); c = NetDw_Linked() ? MN_GREEN : (NetDw_Enabled() ? MN_YELLOW : MN_RED); }
static void V_NDwSrv(char *b, size_t n, uint8_t &c) { snprintf(b, n, "%s", NetDw_Server()[0] ? NetDw_Server() : "(none)"); c = NetDw_Server()[0] ? MN_GREEN : MN_RED; }
static bool E_NDwSrv(void)
{
    char hp[64];
    strncpy(hp, NetDw_Server(), sizeof hp - 1); hp[sizeof hp - 1] = 0;
    if (Menu_TextInput("Server IP or name (:port if not 65504):", hp, sizeof hp, 21))
    {
        NetDw_SetServer(hp);
        s_mn_msg = "Server saved."; s_mn_msg_color = MN_GREEN;
    }
    Menu_KeySync();
    return false;
}
static void V_NWeb(char *b, size_t n, uint8_t &c)   { snprintf(b, n, "%s", Web_Enabled() ? "ON" : "OFF"); c = Web_Enabled() ? MN_GREEN : MN_RED; }
static void C_NWeb(int)        { Web_SetEnabled(!Web_Enabled()); }
static void V_NWebAd(char *b, size_t n, uint8_t &c) { Web_StatusLine(b, n); c = !Web_Enabled() ? MN_RED : (strncmp(b, "http", 4) == 0 ? MN_GREEN : MN_YELLOW); }
static void V_NWebPin(char *b, size_t n, uint8_t &c) { snprintf(b, n, "%s  (ENTER: new PIN)", Web_Pin()); c = MN_GREEN; }
static bool E_NWebPin(void)    { Web_NewPin(); s_mn_msg = "New PIN saved: type it in the browser."; s_mn_msg_color = MN_GREEN; return false; }
static const MnItem k_mn_net[] = {
    { "Wi-Fi",              20, V_NWifi,  C_NWifi, nullptr,  nullptr, false, nullptr },
    { "  STATUS",           20, V_NStat,  nullptr, nullptr,  nullptr, true,  nullptr },
    { "NETWORK (SSID)",     20, V_NSsid,  nullptr, E_NSsid,  nullptr, false, nullptr },
    { "TIME ZONE",          20, V_NTz,    C_NTz,   nullptr,  nullptr, false, nullptr },
    { "  TIME",             20, V_NTime,  nullptr, nullptr,  nullptr, true,  nullptr },
    { "",                   20, nullptr,  nullptr, nullptr,  nullptr, true,  nullptr },
    { "DRIVEWIRE BY Wi-Fi", 20, V_NDw,    C_NDw,   nullptr,  nullptr, false, nullptr },
    { "  STATUS",           20, V_NDwSt,  nullptr, nullptr,  nullptr, true,  nullptr },
    { "DRIVEWIRE SERVER",   20, V_NDwSrv, nullptr, E_NDwSrv, nullptr, false, nullptr },
    { "",                   20, nullptr,  nullptr, nullptr,  nullptr, true,  nullptr },
    { "WEB PAGE (SD CARD)", 20, V_NWeb,   C_NWeb,  nullptr,  nullptr, false, nullptr },
    { "  ADDRESS",          20, V_NWebAd, nullptr, nullptr,  nullptr, true,  nullptr },
    { "  PIN",              20, V_NWebPin, nullptr, E_NWebPin, nullptr, false, nullptr },
};
static int X_Net(int y)
{
    if (g_bb_mode == BB_NETDW) y = Mn_Note(y, "DriveWire by Wi-Fi is used by the bit banger.", MN_YELLOW);
    else y = Mn_Note(y, "When ON, the Becker port ($FF41) goes to the PC.");
    y = Mn_Note(y, "Name and password are kept in the ESP32 flash.");
    return y;
}
static bool P_Net(void)
{
    static char shown[176] = "";
    char now[176], st[48], dws[48];
    struct tm t;
    Net_StatusLine(st, sizeof st);
    NetDw_StatusLine(dws, sizeof dws);
    char ws[48]; Web_StatusLine(ws, sizeof ws);
    snprintf(now, sizeof now, "%s|%s|%s|%d", st, dws, ws, Net_LocalTime(&t) ? t.tm_hour * 60 + t.tm_min : -1);
    if (strcmp(now, shown) == 0) return false;
    strcpy(shown, now);
    return true;
}
static const MnPage k_pg_net = { "MENU > NETWORK", k_mn_net, MN_N(k_mn_net), nullptr, "ENTER on NETWORK: search and connect", X_Net, P_Net };
static bool Pg_Net(void) { return Mn_Page(&k_pg_net); }

static uint8_t s_kj_port = 0;
static UsbDevView s_usb_rows[16];

static const char *Usb_TagText(const UsbDevView &d)
{
    switch (d.tag)
    {
    case UTAG_SET: return "WSET";
    case UTAG_NEW: return "YNEW";
    case UTAG_KBD: return "WKBD";
    default:       return d.type == UDEV_MOUSE ? "WMOUSE" : "WAUTO";
    }
}
static void Usb_DevName(const UsbDevView &d, char *b, size_t n)
{
    if (d.type == UDEV_PAD && d.npads > 1) snprintf(b, n, "%.20s #%u", d.name, (unsigned)d.pad);
    else snprintf(b, n, "%s", d.name);
}

static void V_UKbd(char *b, size_t n, uint8_t &c)
{
    UsbDevView d;
    if (!UsbKbd_Get(d)) { snprintf(b, n, "(none)"); c = MN_RED; return; }
    snprintf(b, n, "%s", d.name);
    c = d.online ? MN_GREEN : MN_RED;
}
static void C_UKbd(int dir)
{
    UsbDevView ch[6];
    const int n = UsbKbd_Choices(ch, 6);
    if (n <= 0) return;
    UsbDevView cur;
    int i = -1;
    if (UsbKbd_Get(cur)) for (int k = 0; k < n; k++) if (UsbDev_SameDev(cur, ch[k])) i = k;
    i = (i < 0) ? 0 : (i + (dir < 0 ? n - 1 : 1)) % n;
    UsbKbd_Set(ch[i]);
}
static void V_UKbdWarn(char *b, size_t n, uint8_t &c)
{
    snprintf(b, n, "KEYBOARD CHANGED: select it, then check JOY keys");
    c = MN_RED;
}

static void V_UJoy(uint8_t p, char *b, size_t n, uint8_t &c)
{
    UsbDevView d;
    if (!UsbPort_Device(p, d)) { snprintf(b, n, "ANY GAMEPAD (AUTO)"); c = MN_GREEN; return; }
    char nm[32];
    Usb_DevName(d, nm, sizeof nm);
    if (d.type == UDEV_KBD)
    {
        static const char *const k_set[3] = { "ARROWS", "KEYPAD", "WASD" };
        const uint8_t set = (p == 0 ? g_kbjoy_set : g_kbjoy_set2) % 3;
        snprintf(b, n, "%.14s %s\t%s", nm, k_set[set], Usb_TagText(d));
    }
    else if (d.type == UDEV_MOUSE)
        snprintf(b, n, "%.16s %s\t%s", nm, ((Mouse_HiMask() >> p) & 1) ? "HI-RES" : "LOW-RES", Usb_TagText(d));
    else snprintf(b, n, "%s\t%s", nm, Usb_TagText(d));
    c = d.online ? MN_GREEN : MN_RED;
}
static void C_UJoy(uint8_t p, int dir)
{
    static UsbDevView *ch = UsbDev_Scratch(12);
    const int n = ch ? UsbPort_Choices(p, ch, 12) : 0;
    if (n <= 0) return;
    UsbDevView cur;
    int i = 0;
    if (UsbPort_Device(p, cur))
        for (int k = 1; k < n; k++)
            if (ch[k].type == cur.type && (cur.type != UDEV_PAD || UsbDev_SameDev(cur, ch[k]))) { i = k; break; }
    i = (i + (dir < 0 ? n - 1 : 1)) % n;
    UsbPort_Set(p, ch[i]);
    if (ch[i].type == UDEV_PAD && ch[i].tag == UTAG_NEW) { s_mn_msg = "New gamepad: press ENTER to set it up."; s_mn_msg_color = MN_YELLOW; }
    else s_mn_msg = nullptr;
}
static bool Pg_KbJoyPort(void);
static bool E_UJoy(uint8_t p)
{
    switch (UsbPort_Kind(p))
    {
    case UPORT_KBD:   s_kj_port = p; return Pg_KbJoyPort();
    case UPORT_MOUSE: return Pg_Mouse();
    case UPORT_PAD:
    {
        UsbDevView d;
        UsbPort_Device(p, d);
        if (!d.online || !d.key) { s_mn_msg = "Gamepad offline: plug it in first."; s_mn_msg_color = MN_RED; return false; }
        JoyWizard_ForDevice(p, d);
        Menu_KeySync();
        return false;
    }
    default:
        s_mn_msg = "LEFT / RIGHT: choose a device first."; s_mn_msg_color = MN_YELLOW;
        return false;
    }
}
static void V_UJoyR(char *b, size_t n, uint8_t &c) { V_UJoy(0, b, n, c); }
static void V_UJoyL(char *b, size_t n, uint8_t &c) { V_UJoy(1, b, n, c); }
static void C_UJoyR(int dir) { C_UJoy(0, dir); }
static void C_UJoyL(int dir) { C_UJoy(1, dir); }
static bool E_UJoyR(void) { return E_UJoy(0); }
static bool E_UJoyL(void) { return E_UJoy(1); }

static void V_Ur(int i, char *b, size_t n, uint8_t &c)
{
    const UsbDevView &d = s_usb_rows[i];
    char nm[32];
    Usb_DevName(d, nm, sizeof nm);
    snprintf(b, n, "%-22.22s %s\t%s", nm, !d.online ? "OFFLINE" : d.nochan == 2 ? "NO MEMORY" : d.nochan ? "NO CHANNEL" : "ONLINE", Usb_TagText(d));
    c = !d.online ? MN_RED : d.nochan ? MN_YELLOW : MN_GREEN;
}
static void K_Ur(int i)
{
    UsbDev_Forget(s_usb_rows[i]);
    s_mn_msg = "Device forgotten."; s_mn_msg_color = MN_GREEN;
}
#define MN_UR_FNS(i) \
    static void V_Ur##i(char *b, size_t n, uint8_t &c) { V_Ur(i, b, n, c); } \
    static void K_Ur##i(void) { K_Ur(i); }
MN_UR_FNS(0)  MN_UR_FNS(1)  MN_UR_FNS(2)  MN_UR_FNS(3)
MN_UR_FNS(4)  MN_UR_FNS(5)  MN_UR_FNS(6)  MN_UR_FNS(7)
MN_UR_FNS(8)  MN_UR_FNS(9)  MN_UR_FNS(10) MN_UR_FNS(11)
MN_UR_FNS(12) MN_UR_FNS(13) MN_UR_FNS(14) MN_UR_FNS(15)
static void (*const k_ur_v[16])(char *, size_t, uint8_t &) = {
    V_Ur0, V_Ur1, V_Ur2, V_Ur3, V_Ur4, V_Ur5, V_Ur6, V_Ur7, V_Ur8, V_Ur9, V_Ur10, V_Ur11, V_Ur12, V_Ur13, V_Ur14, V_Ur15 };
static void (*const k_ur_k[16])(void) = {
    K_Ur0, K_Ur1, K_Ur2, K_Ur3, K_Ur4, K_Ur5, K_Ur6, K_Ur7, K_Ur8, K_Ur9, K_Ur10, K_Ur11, K_Ur12, K_Ur13, K_Ur14, K_Ur15 };
static const char *Usb_TypeLabel(uint8_t t) { return t == UDEV_KBD ? "KEYBOARD" : t == UDEV_MOUSE ? "MOUSE" : "GAMEPAD"; }

static int B_Usb(MnItem *o, int max)
{
    (void)max;
    int k = 0;
    o[k++] = MnItem{ "COCO KEYBOARD", 24, V_UKbd, C_UKbd, nullptr, nullptr, false, nullptr };
    o[k++] = MnItem{ "LOWERCASE 32 COL. (T1)", 24, V_Lc, C_Lc, nullptr, nullptr, false, nullptr };
    const bool warn = UsbKbd_Changed();
    if (warn) o[k++] = MnItem{ "", 1, V_UKbdWarn, nullptr, nullptr, nullptr, true, nullptr };
    o[k++] = MnItem{ "JOY (R)", 24, V_UJoyR, C_UJoyR, E_UJoyR, nullptr, false, nullptr };
    o[k++] = MnItem{ "JOY (L)", 24, V_UJoyL, C_UJoyL, E_UJoyL, nullptr, false, nullptr };
    o[k++] = MnItem{ k_mn_sep, 0, nullptr, nullptr, nullptr, nullptr, true, nullptr };
    s_mn_dyn_compact = (uint8_t)k;
    o[k++] = MnItem{ "USB STATUS", 12, V_UsbSt, nullptr, nullptr, nullptr, true, nullptr };
    const int ntop = warn ? 5 : 4;
    int room = (180 - (16 + ntop * MN_PITCH + 5 + 9 + 5)) / 9;
    int non = 0;
    const int nall = UsbDev_List(s_usb_rows, 16, &non);
    int r = 0;
    uint8_t lastType = 0;
    for (; r < non && r < nall && room > 0 && k < MN_DYN_MAX; r++, room--)
    {
        const UsbDevView &d = s_usb_rows[r];
        o[k++] = MnItem{ d.type != lastType ? Usb_TypeLabel(d.type) : "", 12, k_ur_v[r], nullptr, nullptr, nullptr, true, nullptr };
        lastType = d.type;
    }
    if (nall > non && room > 0 && k < MN_DYN_MAX)
    {
        o[k++] = MnItem{ k_mn_sep, 0, nullptr, nullptr, nullptr, nullptr, true, nullptr };
        lastType = 0;
        for (r = non; r < nall && room > 0 && k < MN_DYN_MAX; r++, room--)
        {
            const UsbDevView &d = s_usb_rows[r];
            o[k++] = MnItem{ d.type != lastType ? Usb_TypeLabel(d.type) : "", 12, k_ur_v[r], nullptr, nullptr, nullptr, false, k_ur_k[r] };
            lastType = d.type;
        }
    }
    return k;
}
static bool P_Usb(void)
{
    static uint32_t last = 0;
    static UsbDevView *d = UsbDev_Scratch(16);
    if (!d) return false;
    int non = 0;
    const int n = UsbDev_List(d, 16, &non);
    uint32_t h = (uint32_t)n * 131u + (uint32_t)non;
    for (int i = 0; i < n; i++) h = h * 33u + d[i].vid * 7u + d[i].pid + d[i].pad + (d[i].online ? 1000u : 0u) + (d[i].nochan ? 5000u : 0u);
    { extern int Usb_StalledPorts(char *, size_t); h = h * 33u + (uint32_t)Usb_StalledPorts(nullptr, 0); }
    const bool ch = h != last;
    last = h;
    return ch;
}
static const MnPage k_pg_usbd = { "MENU > USB DEVICES", nullptr, 0, B_Usb, nullptr, nullptr, P_Usb, 0xFF };
static bool Pg_Usb(void) { return Mn_Page(&k_pg_usbd); }

static void V_KjSetP(char *b, size_t n, uint8_t &c)
{
    snprintf(b, n, "%s", k_kj_sets[(s_kj_port == 0 ? g_kbjoy_set : g_kbjoy_set2) % 3][0]);
    c = MN_GREEN;
}
static void C_KjSetP(int dir)
{
    uint8_t &set = s_kj_port == 0 ? g_kbjoy_set : g_kbjoy_set2;
    set = (uint8_t)((set % 3 + (dir < 0 ? 2 : 1)) % 3);
}
static int X_KbJoyP(int y)
{
    const uint8_t set = (s_kj_port == 0 ? g_kbjoy_set : g_kbjoy_set2) % 3;
    y += 4;
    y = Mn_Note(y, k_kj_sets[set][1], MN_WHITE);
    y = Mn_Note(y, k_kj_sets[set][2], MN_WHITE);
    y += 6;
    y = Mn_Note(y, "These keys go to the joystick only, not to");
    y = Mn_Note(y, "the CoCo keyboard. The same keyboard can drive");
    y = Mn_Note(y, "both ports (same or other keys).");
    return y;
}
static const MnItem k_mn_kjp[] = {
    { "KEYS", 16, V_KjSetP, C_KjSetP, nullptr, nullptr, false, nullptr },
};
static char s_kj_title[40];
static const MnPage k_pg_kjp = { s_kj_title, k_mn_kjp, 1, nullptr, nullptr, X_KbJoyP, nullptr, 0 };
static bool Pg_KbJoyPort(void)
{
    snprintf(s_kj_title, sizeof s_kj_title, "MENU > USB > JOY (%c) KEYBOARD", s_kj_port == 0 ? 'R' : 'L');
    return Mn_Page(&k_pg_kjp);
}
