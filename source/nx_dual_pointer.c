/* nx_dual_pointer.c -- AstroDX NX Pad+ dual-stick ring touch + GLES overlay.
 *
 * Features:
 *  - Full 10-finger real touchscreen HID ring draining (identical timing fidelity
 *    to stock astrodx_nx).
 *  - Auto-show / auto-hide dual-stick circular ring mapping:
 *      * Left Stick  -> LEFT dot  (finger id 10), trigger L or ZL
 *      * Right Stick -> RIGHT dot (finger id 11), trigger R or ZR
 *      * Moving either stick past deadzone or pressing L/ZL/R/ZR immediately
 *        wakes both dots; touching the real touchscreen immediately hides them
 *        (and cleanly releases virtual fingers); idling fades them out.
 *  - Built-in native GLES2 quick-settings overlay toggled with '-' (Minus):
 *      * D-pad Up/Down selects item, Left/Right adjusts live with immediate
 *        visual preview of dots and calibration ring on top of the game.
 *      * B or '-' closes the overlay and flushes <data_dir>/gamepad.cfg.
 */
#include <switch.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

#include "config.h"
#include "util.h"
#include "nx_dual_pointer.h"
#include "nx_hud_font_zh.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define LEFT   0
#define RIGHT  1

/* ------------------------------------------------------------------ defaults */
#define DEF_STYLE         NXDP_STYLE_DOT
#define DEF_TRAIL_MODE    TRAIL_MEDIUM
#define DEF_DOT_SIZE      0.75f
#define DEF_DOT_ALPHA     0.65f
#define DEF_LEFT_RGB      0x3373FFu
#define DEF_RIGHT_RGB     0xFF4040u
#define DEF_RING_RADIUS   0.44f
#define DEF_RING_Y_OFF    0.00f
#define DEF_DEADZONE      0.08f
#define DEF_IDLE_HIDE_SEC 3.0f

#define SETTINGS_DEBOUNCE_NS 1500000000ULL  /* 1.5s */
#define FADE_OUT_SEC         0.35
#define TOAST_SHOW_SEC       2.2
#define TOAST_FADE_SEC       0.35

/* ADOFAI-style glowing tapered trail presets */
#define TRAIL_MAX 24
enum {
  TRAIL_OFF = 0,
  TRAIL_SHORT,
  TRAIL_MEDIUM,
  TRAIL_LONG,
  TRAIL_COUNT
};
static const char *kTrailNames[TRAIL_COUNT] = { "OFF", "SHORT", "MEDIUM", "LONG" };
static const char *kTrailZh[TRAIL_COUNT]    = { "关闭", "短", "中", "长" };
static const int   kTrailLen[TRAIL_COUNT]   = { 0, 10, 16, 24 };

/* Curated vivid color presets for in-overlay Left/Right Color cycling.
 * Arbitrary #RRGGBB values written in gamepad.cfg are also preserved. */
typedef struct { const char *name; const char *zh; uint32_t rgb; } ColorPreset;
static const ColorPreset kPalette[] = {
  { "BLUE",   "蓝色", 0x3373FFu },
  { "CYAN",   "青色", 0x00D4FFu },
  { "MINT",   "薄荷", 0x00E676u },
  { "LIME",   "黄绿", 0xAEEA00u },
  { "YELLOW", "黄色", 0xFFD600u },
  { "ORANGE", "橙色", 0xFF9100u },
  { "RED",    "红色", 0xFF4040u },
  { "PINK",   "粉色", 0xFF4DA6u },
  { "PURPLE", "紫色", 0xB366FFu },
  { "WHITE",  "白色", 0xFFFFFFu },
};
#define PALETTE_COUNT ((int)(sizeof(kPalette) / sizeof(kPalette[0])))

static const char *kStyleNames[NXDP_STYLE_COUNT] = {
  "DOT", "RING", "CROSS", "DIAMOND"
};
static const char *kStyleZh[NXDP_STYLE_COUNT] = {
  "圆点", "圆环", "十字", "菱形"
};

enum {
  MENU_STYLE = 0,
  MENU_TRAIL,
  MENU_SIZE,
  MENU_ALPHA,
  MENU_LEFT_COLOR,
  MENU_RIGHT_COLOR,
  MENU_RING_RADIUS,
  MENU_RING_Y_OFF,
  MENU_DEADZONE,
  MENU_IDLE_HIDE,
  MENU_DUMP_LOG,
  MENU_RESET,
  MENU_ITEM_COUNT
};

/* ------------------------------------------------------------------ state */
static NxdpConfig s_cfg;
static int        s_ready = 0;

static PadState   s_pad;
static int        s_rotation     = 0;
static int        s_handle_touch = 0;

/* Real touchscreen tracking */
#define NO_FID 0xFFFFFFFFu
static int      s_touch_active[16];
static uint32_t s_touch_fid[16];
static int      s_touch_slots = 10;
static float    s_touch_x[16], s_touch_y[16];
static unsigned s_touch_saturated = 0;
static int      s_touch_seen_frame = 0;

unsigned nxdp_touch_saturated(void) { return s_touch_saturated; }

/* Virtual dual-stick state */
static int   s_id[2];
static float s_cx[2], s_cy[2];
static float s_sent_x[2], s_sent_y[2];
static int   s_tap_prev[2] = { 0, 0 };
static int   s_tap_now[2]  = { 0, 0 };

/* Auto-show / auto-hide state (independent per stick/side!) */
static int   s_side_active[2] = { 0, 0 };
static float s_side_alpha[2]  = { 0.0f, 0.0f };
static u64   s_side_tick[2]   = { 0, 0 };

/* Per-side ADOFAI trail history ([0] = newest head position) */
static float s_trail_x[2][TRAIL_MAX];
static float s_trail_y[2][TRAIL_MAX];
static int   s_trail_n[2] = { 0, 0 };

/* Snapshot-log export feedback (HUD row + global L3+R3 toast) */
static int   s_dump_status = 0;  /* 0=idle, 1=saved, -1=failed */
static u64   s_dump_tick   = 0;
static int   s_toast_ok    = 0;  /* 0=none, 1=saved, -1=failed */
static u64   s_toast_tick  = 0;

/* Overlay settings menu state */
static int   s_menu_open       = 0;
static int   s_menu_sel        = 0;
static int   s_block_back_held = 0; /* suppress B->BACK until B released after menu close */
static int   s_dpad_hold_v     = 0;
static int   s_dpad_hold_h     = 0;

/* User-customizable settings (persisted in gamepad.cfg) */
static int      s_style         = DEF_STYLE;
static int      s_trail_mode    = DEF_TRAIL_MODE;
static float    s_dot_size      = DEF_DOT_SIZE;
static float    s_dot_alpha     = DEF_DOT_ALPHA;
static uint32_t s_left_rgb      = DEF_LEFT_RGB;
static uint32_t s_right_rgb     = DEF_RIGHT_RGB;
static float    s_ring_radius   = DEF_RING_RADIUS;
static float    s_ring_y_off    = DEF_RING_Y_OFF;
static float    s_deadzone      = DEF_DEADZONE;
static float    s_idle_hide_sec = DEF_IDLE_HIDE_SEC;

static int s_settings_dirty = 0;
static u64 s_settings_tick  = 0;

/* Output events for this frame */
static NxdpEvent s_ev[NXDP_MAX_EVENTS];
static int       s_nev = 0;

/* Thread-safe draw snapshot shared between UnityMain (nxdp_update) and GL thread (nxdp_draw) */
typedef struct {
  int      visible;
  float    side_alpha[2];
  float    cx[2], cy[2];
  int      tap[2];
  int      trail_mode;
  int      trail_n[2];
  float    trail_x[2][TRAIL_MAX];
  float    trail_y[2][TRAIL_MAX];
  int      menu_open;
  int      menu_sel;
  int      style;
  float    dot_size;
  float    dot_alpha;
  uint32_t left_rgb;
  uint32_t right_rgb;
  float    ring_radius;
  float    ring_y_off;
  float    deadzone;
  float    idle_hide_sec;
  int      dump_status;
  int      toast_ok;
  float    toast_alpha;
} DrawSnap;

static Mutex    s_snap_lock;
static DrawSnap s_snap;
static volatile int s_snap_visible = 0;

static void logf_(const char *fmt, ...) {
  if (!s_cfg.log) return;
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  s_cfg.log(buf);
}

static FILE *cfg_fopen(const char *path, const char *mode) {
  return s_cfg.fopen_fn ? s_cfg.fopen_fn(path, mode) : fopen(path, mode);
}
static int cfg_fclose(FILE *f) {
  return s_cfg.fclose_fn ? s_cfg.fclose_fn(f) : fclose(f);
}

/* ------------------------------------------------------------------ config */
static void clamp_settings(void) {
  if (s_style < 0 || s_style >= NXDP_STYLE_COUNT) s_style = DEF_STYLE;
  if (s_trail_mode < 0 || s_trail_mode >= TRAIL_COUNT) s_trail_mode = DEF_TRAIL_MODE;
  if (s_dot_size      < 0.40f) s_dot_size      = 0.40f;
  if (s_dot_size      > 2.00f) s_dot_size      = 2.00f;
  if (s_dot_alpha     < 0.15f) s_dot_alpha     = 0.15f;
  if (s_dot_alpha     > 1.00f) s_dot_alpha     = 1.00f;
  if (s_ring_radius   < 0.25f) s_ring_radius   = 0.25f;
  if (s_ring_radius   > 0.55f) s_ring_radius   = 0.55f;
  if (s_ring_y_off    < -0.15f) s_ring_y_off   = -0.15f;
  if (s_ring_y_off    >  0.15f) s_ring_y_off   =  0.15f;
  if (s_deadzone      < 0.02f) s_deadzone      = 0.02f;
  if (s_deadzone      > 0.25f) s_deadzone      = 0.25f;
  if (s_idle_hide_sec < 0.0f)  s_idle_hide_sec = 0.0f;
  if (s_idle_hide_sec > 15.0f) s_idle_hide_sec = 15.0f;
  s_left_rgb  &= 0xFFFFFFu;
  s_right_rgb &= 0xFFFFFFu;
}

static void reset_defaults(void) {
  s_style         = DEF_STYLE;
  s_trail_mode    = DEF_TRAIL_MODE;
  s_dot_size      = DEF_DOT_SIZE;
  s_dot_alpha     = DEF_DOT_ALPHA;
  s_left_rgb      = DEF_LEFT_RGB;
  s_right_rgb     = DEF_RIGHT_RGB;
  s_ring_radius   = DEF_RING_RADIUS;
  s_ring_y_off    = DEF_RING_Y_OFF;
  s_deadzone      = DEF_DEADZONE;
  s_idle_hide_sec = DEF_IDLE_HIDE_SEC;
}

static void settings_path(char *out, size_t n) {
  snprintf(out, n, "%s/gamepad.cfg", s_cfg.data_dir ? s_cfg.data_dir : ".");
}

static int parse_hex_rgb(const char *s, uint32_t *out) {
  while (*s == ' ' || *s == '\t') s++;
  if (*s == '#') s++;
  else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
  unsigned int v = 0;
  if (sscanf(s, "%6x", &v) != 1) return 0;
  *out = (uint32_t)(v & 0xFFFFFFu);
  return 1;
}

static int parse_style(const char *s) {
  while (*s == ' ' || *s == '\t') s++;
  char tmp[16];
  size_t i = 0;
  while (s[i] && s[i] != '\r' && s[i] != '\n' && s[i] != ' ' && i < sizeof(tmp) - 1) {
    tmp[i] = (char)toupper((unsigned char)s[i]);
    i++;
  }
  tmp[i] = '\0';
  for (int k = 0; k < NXDP_STYLE_COUNT; k++) {
    if (!strcmp(tmp, kStyleNames[k])) return k;
  }
  if (!strcmp(tmp, "CROSSHAIR")) return NXDP_STYLE_CROSS;
  return -1;
}

static int parse_trail(const char *s) {
  while (*s == ' ' || *s == '\t') s++;
  char tmp[16];
  size_t i = 0;
  while (s[i] && s[i] != '\r' && s[i] != '\n' && s[i] != ' ' && i < sizeof(tmp) - 1) {
    tmp[i] = (char)toupper((unsigned char)s[i]);
    i++;
  }
  tmp[i] = '\0';
  for (int k = 0; k < TRAIL_COUNT; k++) {
    if (!strcmp(tmp, kTrailNames[k])) return k;
  }
  return -1;
}

void nxdp_save_settings(void) {
  if (!s_ready || !s_cfg.data_dir) return;
  char path[512];
  settings_path(path, sizeof path);

  FILE *f = cfg_fopen(path, "w");
  if (!f) { s_settings_dirty = 0; return; }

  fprintf(f, "# AstroDX NX Pad+ configuration (editable or press '-' in-game)\n");
  fprintf(f, "# style: dot | ring | cross | diamond\n");
  fprintf(f, "# trail: off | short | medium | long\n");
  fprintf(f, "style=%s\n",          kStyleNames[s_style]);
  fprintf(f, "trail=%s\n",          kTrailNames[s_trail_mode]);
  fprintf(f, "dot_size=%.2f\n",     s_dot_size);
  fprintf(f, "dot_alpha=%.2f\n",    s_dot_alpha);
  fprintf(f, "left_color=#%06X\n",  (unsigned)s_left_rgb);
  fprintf(f, "right_color=#%06X\n", (unsigned)s_right_rgb);
  fprintf(f, "ring_radius=%.3f\n",  s_ring_radius);
  fprintf(f, "ring_y_offset=%.3f\n",s_ring_y_off);
  fprintf(f, "deadzone=%.2f\n",     s_deadzone);
  fprintf(f, "idle_hide_sec=%.1f\n",s_idle_hide_sec);
  cfg_fclose(f);

  s_settings_dirty = 0;
  logf_("nxdp: saved gamepad.cfg (style=%s trail=%s size=%.2f alpha=%.2f R=%.3f)\n",
        kStyleNames[s_style], kTrailNames[s_trail_mode], s_dot_size, s_dot_alpha, s_ring_radius);
}

static void settings_load(void) {
  reset_defaults();
  if (!s_cfg.data_dir) return;
  char path[512];
  settings_path(path, sizeof path);

  FILE *f = cfg_fopen(path, "r");
  if (!f) {
    /* Seed default gamepad.cfg on first boot so users can discover/edit it. */
    nxdp_save_settings();
    return;
  }

  char line[160];
  while (fgets(line, sizeof line, f)) {
    if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
    char *eq = strchr(line, '=');
    if (!eq) continue;
    *eq = '\0';
    const char *k = line;
    const char *v = eq + 1;
    while (*k == ' ' || *k == '\t') k++;
    float fv = 0.0f;
    uint32_t cv = 0;
    if (!strncmp(k, "style", 5)) {
      int st = parse_style(v);
      if (st >= 0) s_style = st;
    } else if (!strncmp(k, "trail", 5)) {
      int tm = parse_trail(v);
      if (tm >= 0) s_trail_mode = tm;
    } else if (!strncmp(k, "dot_size", 8)      && sscanf(v, "%f", &fv) == 1) s_dot_size      = fv;
    else if   (!strncmp(k, "dot_alpha", 9)     && sscanf(v, "%f", &fv) == 1) s_dot_alpha     = fv;
    else if   (!strncmp(k, "left_color", 10)   && parse_hex_rgb(v, &cv))     s_left_rgb      = cv;
    else if   (!strncmp(k, "right_color", 11)  && parse_hex_rgb(v, &cv))     s_right_rgb     = cv;
    else if   (!strncmp(k, "ring_radius", 11)  && sscanf(v, "%f", &fv) == 1) s_ring_radius   = fv;
    else if   (!strncmp(k, "ring_y_offset", 13)&& sscanf(v, "%f", &fv) == 1) s_ring_y_off    = fv;
    else if   (!strncmp(k, "deadzone", 8)      && sscanf(v, "%f", &fv) == 1) s_deadzone      = fv;
    else if   (!strncmp(k, "idle_hide_sec", 13)&& sscanf(v, "%f", &fv) == 1) s_idle_hide_sec = fv;
  }
  cfg_fclose(f);
  clamp_settings();
  logf_("nxdp: loaded gamepad.cfg (style=%s size=%.2f alpha=%.2f R=%.3f)\n",
        kStyleNames[s_style], s_dot_size, s_dot_alpha, s_ring_radius);
}

static void settings_touch(void) {
  s_settings_dirty = 1;
  s_settings_tick  = armGetSystemTick();
}

static void settings_tick(void) {
  if (!s_settings_dirty) return;
  if (armTicksToNs(armGetSystemTick() - s_settings_tick) >= SETTINGS_DEBOUNCE_NS)
    nxdp_save_settings();
}

static int find_palette_index(uint32_t rgb) {
  for (int i = 0; i < PALETTE_COUNT; i++)
    if (kPalette[i].rgb == rgb) return i;
  return -1;
}

static uint32_t cycle_palette(uint32_t cur, int step) {
  int idx = find_palette_index(cur);
  if (idx < 0) idx = (step > 0) ? 0 : (PALETTE_COUNT - 1);
  else         idx = (idx + step + PALETTE_COUNT) % PALETTE_COUNT;
  return kPalette[idx].rgb;
}

/* ------------------------------------------------------------------ helpers */
static void push(int id, float x, float y, int phase) {
  if (s_nev >= NXDP_MAX_EVENTS) return;
  s_ev[s_nev].id    = id;
  s_ev[s_nev].x     = x;
  s_ev[s_nev].y     = y;
  s_ev[s_nev].phase = phase;
  s_nev++;
}

static void release_virtual_fingers(void) {
  for (int c = 0; c < 2; c++) {
    if (s_tap_prev[c]) {
      push(s_id[c], s_cx[c], s_cy[c], NXDP_UP);
      s_tap_prev[c] = 0;
    }
    s_tap_now[c] = 0;
  }
}

/* ------------------------------------------------------------------ init */
void nxdp_init(const NxdpConfig *cfg) {
  if (!cfg) return;
  s_cfg          = *cfg;
  s_rotation     = cfg->rotation;
  s_handle_touch = cfg->handle_touch;

  s_touch_slots = (cfg->max_touch_slots > 0 && cfg->max_touch_slots <= 16)
                    ? cfg->max_touch_slots : 8;
  s_id[LEFT]    = cfg->left_id  ? cfg->left_id  : 100;
  s_id[RIGHT]   = cfg->right_id ? cfg->right_id : 101;

  for (int i = 0; i < 16; i++) {
    s_touch_active[i] = 0;
    s_touch_fid[i]    = NO_FID;
  }

  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  padInitializeDefault(&s_pad);
  if (s_handle_touch) hidInitializeTouchScreen();

  s_ready = 1;
  settings_load();

  float cx0 = (float)s_cfg.screen_w * 0.5f;
  float cy0 = (float)s_cfg.screen_h * (0.5f + s_ring_y_off);
  s_cx[LEFT]  = s_sent_x[LEFT]  = cx0;
  s_cy[LEFT]  = s_sent_y[LEFT]  = cy0;
  s_cx[RIGHT] = s_sent_x[RIGHT] = cx0;
  s_cy[RIGHT] = s_sent_y[RIGHT] = cy0;

  s_side_active[LEFT] = s_side_active[RIGHT] = 0;
  s_side_alpha[LEFT]  = s_side_alpha[RIGHT]  = 0.0f;
  s_side_tick[LEFT]   = s_side_tick[RIGHT]   = armGetSystemTick();
  s_trail_n[LEFT]     = s_trail_n[RIGHT]     = 0;
  s_dump_status   = 0;
  s_toast_ok      = 0;
  s_menu_open     = 0;
  s_menu_sel      = 0;
  s_block_back_held = 0;

  mutexLock(&s_snap_lock);
  memset(&s_snap, 0, sizeof s_snap);
  s_snap_visible = 0;
  mutexUnlock(&s_snap_lock);

  logf_("nxdp: AstroDX Pad+ ready (%dx%d, touch 0..%d, sticks %d/%d)\n",
        s_cfg.screen_w, s_cfg.screen_h, s_touch_slots - 1, s_id[LEFT], s_id[RIGHT]);
}

/* ---------------------------------------------------------- real touchscreen */
static void do_touch_state(const HidTouchScreenState *stp) {
  const float sw = (float)s_cfg.screen_w, sh = (float)s_cfg.screen_h;
  const float pw = s_cfg.panel_w > 0 ? (float)s_cfg.panel_w : 1280.0f;
  const float ph = s_cfg.panel_h > 0 ? (float)s_cfg.panel_h :  720.0f;

  int now[16] = { 0 };
  const int slots = s_touch_slots;
  int count = (int)stp->count;
  if (count > 16) count = 16;
  if (count > 0) s_touch_seen_frame = 1;

  for (int i = 0; i < count; i++) {
    const uint32_t fid = stp->touches[i].finger_id;
    int slot = -1;
    for (int k = 0; k < slots; k++)
      if (s_touch_active[k] && s_touch_fid[k] == fid) { slot = k; break; }
    if (slot < 0)
      for (int k = 0; k < slots; k++)
        if (!s_touch_active[k] && !now[k]) { slot = k; break; }
    if (slot < 0) continue;

    float px = (float)stp->touches[i].x, py = (float)stp->touches[i].y;
    float x, y;
    if      (s_rotation == 1) { x =        py * (sw / ph); y = (pw - px) * (sh / pw); }
    else if (s_rotation == 2) { x = (ph - py) * (sw / ph); y =       px  * (sh / pw); }
    else                      { x =        px * (sw / pw); y =       py  * (sh / ph); }
    if (x < 0.0f) x = 0.0f;
    if (y < 0.0f) y = 0.0f;
    if (x > sw - 1.0f) x = sw - 1.0f;
    if (y > sh - 1.0f) y = sh - 1.0f;

    now[slot] = 1;
    const int moved = (x != s_touch_x[slot]) || (y != s_touch_y[slot]);
    if (!s_touch_active[slot]) push(slot, x, y, NXDP_DOWN);
    else if (moved)            push(slot, x, y, NXDP_MOVE);
    s_touch_x[slot] = x;
    s_touch_y[slot] = y;
    s_touch_fid[slot] = fid;
    s_touch_active[slot] = 1;
  }
  for (int i = 0; i < slots; i++) {
    if (s_touch_active[i] && !now[i]) {
      push(i, s_touch_x[i], s_touch_y[i], NXDP_UP);
      s_touch_fid[i] = NO_FID;
    }
    s_touch_active[i] = now[i];
  }
}

static void do_touch(void) {
  s_touch_seen_frame = 0;
  if (!s_handle_touch) return;
  static HidTouchScreenState st[PHI_INPUT_STATES];
  static u64 s_last_sample = 0;

  const int n = (int)hidGetTouchScreenStates(st, PHI_INPUT_STATES);
  if (n <= 0) return;
  if (n >= PHI_INPUT_STATES) s_touch_saturated++;

  static int primed = 0;
  if (!primed) {
    primed = 1;
    s_last_sample = st[0].sampling_number;
    return;
  }

  for (int i = n - 1; i >= 0; i--) {
    if (st[i].sampling_number <= s_last_sample) continue;
    do_touch_state(&st[i]);
  }
  if (st[0].sampling_number > s_last_sample)
    s_last_sample = st[0].sampling_number;

  /* Also note if any real finger is currently held down even if no new sample arrived */
  for (int k = 0; k < s_touch_slots; k++)
    if (s_touch_active[k]) { s_touch_seen_frame = 1; break; }
}

static void trigger_snapshot_dump(int show_toast) {
  int ok = debugLogDumpFlight("snapshot.log");
  u64 now = armGetSystemTick();
  s_dump_status = ok ? 1 : -1;
  s_dump_tick   = now;
  if (show_toast) {
    s_toast_ok   = ok ? 1 : -1;
    s_toast_tick = now;
  }
}

/* ----------------------------------------------------- overlay menu input */
static void menu_adjust(int item, int step) {
  switch (item) {
    case MENU_STYLE:
      s_style = (s_style + step + NXDP_STYLE_COUNT) % NXDP_STYLE_COUNT;
      break;
    case MENU_TRAIL:
      s_trail_mode = (s_trail_mode + step + TRAIL_COUNT) % TRAIL_COUNT;
      if (s_trail_mode == TRAIL_OFF) s_trail_n[LEFT] = s_trail_n[RIGHT] = 0;
      break;
    case MENU_SIZE:
      s_dot_size += (float)step * 0.05f;
      break;
    case MENU_ALPHA:
      s_dot_alpha += (float)step * 0.05f;
      break;
    case MENU_LEFT_COLOR:
      s_left_rgb = cycle_palette(s_left_rgb, step);
      break;
    case MENU_RIGHT_COLOR:
      s_right_rgb = cycle_palette(s_right_rgb, step);
      break;
    case MENU_RING_RADIUS:
      s_ring_radius += (float)step * 0.005f;
      break;
    case MENU_RING_Y_OFF:
      s_ring_y_off += (float)step * 0.005f;
      break;
    case MENU_DEADZONE:
      s_deadzone += (float)step * 0.01f;
      break;
    case MENU_IDLE_HIDE:
      if (s_idle_hide_sec <= 0.01f && step > 0) s_idle_hide_sec = 0.5f;
      else if (s_idle_hide_sec <= 0.51f && step < 0) s_idle_hide_sec = 0.0f;
      else s_idle_hide_sec += (float)step * 0.5f;
      break;
    case MENU_DUMP_LOG:
      trigger_snapshot_dump(0);
      return;
    case MENU_RESET:
      reset_defaults();
      break;
    default:
      break;
  }
  clamp_settings();
  settings_touch();
}

static void update_menu(u64 held, u64 pressed) {
  /* Vertical D-pad navigation */
  const u64 any_v = HidNpadButton_Up | HidNpadButton_Down;
  int rep_v = 0;
  if (held & any_v) {
    s_dpad_hold_v++;
    if (s_dpad_hold_v > 20 && (s_dpad_hold_v % 5) == 0) rep_v = 1;
  } else {
    s_dpad_hold_v = 0;
  }
  int dv = 0;
  if ((pressed & HidNpadButton_Up)   || (rep_v && (held & HidNpadButton_Up)))   dv = -1;
  if ((pressed & HidNpadButton_Down) || (rep_v && (held & HidNpadButton_Down))) dv = +1;
  if (dv) s_menu_sel = (s_menu_sel + dv + MENU_ITEM_COUNT) % MENU_ITEM_COUNT;

  /* Horizontal D-pad value edit */
  const u64 any_h = HidNpadButton_Left | HidNpadButton_Right;
  int rep_h = 0;
  if (held & any_h) {
    s_dpad_hold_h++;
    if (s_dpad_hold_h > 18 && (s_dpad_hold_h % 3) == 0) rep_h = 1;
  } else {
    s_dpad_hold_h = 0;
  }
  int dh = 0;
  if ((pressed & HidNpadButton_Left)  || (rep_h && (held & HidNpadButton_Left)))  dh = -1;
  if ((pressed & HidNpadButton_Right) || (rep_h && (held & HidNpadButton_Right))) dh = +1;
  if (dh && s_menu_sel != MENU_RESET && s_menu_sel != MENU_DUMP_LOG)
    menu_adjust(s_menu_sel, dh);

  /* A button triggers Dump Log / Reset or cycles forward on Style/Trail/Colors */
  if (pressed & HidNpadButton_A) {
    if (s_menu_sel == MENU_DUMP_LOG || s_menu_sel == MENU_RESET ||
        s_menu_sel == MENU_STYLE || s_menu_sel == MENU_TRAIL ||
        s_menu_sel == MENU_LEFT_COLOR || s_menu_sel == MENU_RIGHT_COLOR) {
      menu_adjust(s_menu_sel, +1);
    }
  }
}

/* ----------------------------------------------------- ring stick mapping */
static int map_stick_to_ring(int side, int stick_idx) {
  HidAnalogStickState s = padGetStickPos(&s_pad, stick_idx);
  const float sx = (float)s.x / 32767.0f;
  const float sy = (float)s.y / 32767.0f;
  const float mag = sqrtf(sx * sx + sy * sy);

  float ux = 0.0f, uy = 0.0f;
  int deflected = 0;
  if (mag > s_deadzone) {
    deflected = 1;
    float span = 0.94f - s_deadzone;
    if (span < 0.10f) span = 0.10f;
    float t = (mag - s_deadzone) / span;
    if (t > 1.0f) t = 1.0f;
    ux = (sx / mag) * t;
    uy = (sy / mag) * t;
  }

  const float sw  = (float)s_cfg.screen_w;
  const float sh  = (float)s_cfg.screen_h;
  const float rad = s_ring_radius * sh;
  const float cx0 = sw * 0.5f;
  const float cy0 = sh * (0.5f + s_ring_y_off);

  float x = cx0 + ux * rad;
  float y = cy0 - uy * rad; /* Switch stick +Y is UP; screen +Y is DOWN */
  if (x < 0.0f) x = 0.0f;
  if (y < 0.0f) y = 0.0f;
  if (x > sw - 1.0f) x = sw - 1.0f;
  if (y > sh - 1.0f) y = sh - 1.0f;

  s_cx[side] = x;
  s_cy[side] = y;
  return deflected;
}

/* ----------------------------------------------------------------- update */
void nxdp_update(void) {
  if (!s_ready) return;
  padUpdate(&s_pad);

  const u64 held    = padGetButtons(&s_pad);
  const u64 pressed = padGetButtonsDown(&s_pad);
  const u64 now     = armGetSystemTick();

  /* Release Back-suppression latch once B is no longer held */
  if (s_block_back_held && !(held & HidNpadButton_B))
    s_block_back_held = 0;

  s_nev = 0;
  do_touch();

#if PHI_VIRTUAL_CURSOR
  /* Global L3 + R3 hotkey: snapshot 512 KB flight recorder to snapshot.log */
  {
    const u64 l3r3 = HidNpadButton_StickL | HidNpadButton_StickR;
    if ((held & l3r3) == l3r3 && (pressed & l3r3)) {
      trigger_snapshot_dump(1);
    }
  }

  /* Toggle quick-settings overlay with '-' (Minus), or close with 'B' */
  if (pressed & HidNpadButton_Minus) {
    s_menu_open = !s_menu_open;
    if (s_menu_open) {
      release_virtual_fingers();
      for (int c = 0; c < 2; c++) {
        s_side_active[c] = 1;
        s_side_alpha[c]  = 1.0f;
        s_side_tick[c]   = now;
        s_trail_n[c]     = 0;
      }
    } else {
      nxdp_save_settings();
      /* Hide resting sticks cleanly upon exiting settings overlay */
      for (int c = 0; c < 2; c++) {
        s_side_active[c] = 0;
        s_side_alpha[c]  = 0.0f;
        s_side_tick[c]   = now;
        s_trail_n[c]     = 0;
      }
    }
  } else if (s_menu_open && (pressed & HidNpadButton_B)) {
    s_menu_open       = 0;
    s_block_back_held = 1;
    nxdp_save_settings();
    for (int c = 0; c < 2; c++) {
      s_side_active[c] = 0;
      s_side_alpha[c]  = 0.0f;
      s_side_tick[c]   = now;
      s_trail_n[c]     = 0;
    }
  }

  /* Map both sticks every frame so preview & gameplay positions stay zero-latency */
  const int def[2]  = { map_stick_to_ring(LEFT, 0), map_stick_to_ring(RIGHT, 1) };
  const int trig[2] = {
    (held & (HidNpadButton_L | HidNpadButton_ZL)) ? 1 : 0,
    (held & (HidNpadButton_R | HidNpadButton_ZR)) ? 1 : 0
  };

  float draw_cx[2] = { s_cx[LEFT], s_cx[RIGHT] };
  float draw_cy[2] = { s_cy[LEFT], s_cy[RIGHT] };

  if (s_menu_open) {
    /* Overlay open: edit settings, show live preview + press highlight, no game touches */
    update_menu(held, pressed);
    for (int c = 0; c < 2; c++) {
      s_side_active[c] = 1;
      s_side_alpha[c]  = 1.0f;
      s_tap_now[c]     = trig[c];
    }
    /* When both sticks rest at center during menu preview, separate slightly so
     * both Left and Right colors/styles are clearly visible side-by-side. */
    if (!def[LEFT] && !def[RIGHT]) {
      const float sep = 26.0f * ((float)s_cfg.screen_h / 720.0f);
      draw_cx[LEFT]  -= sep;
      draw_cx[RIGHT] += sep;
    }
  } else {
    /* Independent per-side auto-show / auto-hide and touch emission */
    for (int c = 0; c < 2; c++) {
      const int used = def[c] || trig[c];

      if (s_touch_seen_frame && !used) {
        if (s_tap_prev[c]) {
          push(s_id[c], s_cx[c], s_cy[c], NXDP_UP);
          s_tap_prev[c] = 0;
        }
        s_side_active[c] = 0;
        s_side_alpha[c]  = 0.0f;
      } else if (used) {
        if (!s_side_active[c]) s_trail_n[c] = 0;
        s_side_active[c] = 1;
        s_side_alpha[c]  = 1.0f;
        s_side_tick[c]   = now;
      } else if (s_side_active[c] && s_idle_hide_sec > 0.05f) {
        const double idle_s = (double)armTicksToNs(now - s_side_tick[c]) * 1e-9;
        if (idle_s >= (double)s_idle_hide_sec) {
          const double over = idle_s - (double)s_idle_hide_sec;
          if (over >= FADE_OUT_SEC) {
            s_side_alpha[c]  = 0.0f;
            s_side_active[c] = 0;
          } else {
            s_side_alpha[c] = (float)(1.0 - over / FADE_OUT_SEC);
          }
        }
      }

      const int tap = trig[c];
      s_tap_now[c] = tap;
      if (tap && !s_tap_prev[c]) {
        push(s_id[c], s_cx[c], s_cy[c], NXDP_DOWN);
        s_sent_x[c] = s_cx[c];
        s_sent_y[c] = s_cy[c];
      } else if (tap && s_tap_prev[c]) {
        if (s_cx[c] != s_sent_x[c] || s_cy[c] != s_sent_y[c]) {
          push(s_id[c], s_cx[c], s_cy[c], NXDP_MOVE);
          s_sent_x[c] = s_cx[c];
          s_sent_y[c] = s_cy[c];
        }
      } else if (!tap && s_tap_prev[c]) {
        push(s_id[c], s_cx[c], s_cy[c], NXDP_UP);
      }
      s_tap_prev[c] = tap;
    }
  }

  /* Update per-side ADOFAI trail history */
  const int max_t = kTrailLen[s_trail_mode];
  for (int c = 0; c < 2; c++) {
    if (max_t <= 0 || !s_side_active[c] || s_side_alpha[c] <= 0.01f) {
      s_trail_n[c] = 0;
    } else {
      int n = s_trail_n[c];
      if (n >= max_t) n = max_t - 1;
      for (int i = n; i > 0; i--) {
        s_trail_x[c][i] = s_trail_x[c][i - 1];
        s_trail_y[c][i] = s_trail_y[c][i - 1];
      }
      s_trail_x[c][0] = draw_cx[c];
      s_trail_y[c][0] = draw_cy[c];
      s_trail_n[c] = n + 1;
    }
  }

  /* Expire dump status / compute toast alpha (use fresh tick + underflow guard,
   * since trigger_snapshot_dump runs after the frame's initial `now` sample!) */
  const u64 now_post = armGetSystemTick();
  if (s_dump_status != 0) {
    u64 diff = (now_post > s_dump_tick) ? (now_post - s_dump_tick) : 0;
    double dt = (double)armTicksToNs(diff) * 1e-9;
    if (dt >= 2.5) s_dump_status = 0;
  }
  float toast_alpha = 0.0f;
  if (s_toast_ok != 0) {
    u64 diff = (now_post > s_toast_tick) ? (now_post - s_toast_tick) : 0;
    double dt = (double)armTicksToNs(diff) * 1e-9;
    if (dt >= TOAST_SHOW_SEC + TOAST_FADE_SEC) {
      s_toast_ok = 0;
    } else if (dt > TOAST_SHOW_SEC) {
      toast_alpha = (float)(1.0 - (dt - TOAST_SHOW_SEC) / TOAST_FADE_SEC);
    } else {
      toast_alpha = 1.0f;
    }
  }

  /* Publish thread-safe snapshot for GL render thread */
  const int vis = (s_menu_open || toast_alpha > 0.01f ||
                   (s_side_active[LEFT]  && s_side_alpha[LEFT]  > 0.01f) ||
                   (s_side_active[RIGHT] && s_side_alpha[RIGHT] > 0.01f)) ? 1 : 0;
  mutexLock(&s_snap_lock);
  s_snap.visible           = vis;
  s_snap.side_alpha[LEFT]  = s_side_alpha[LEFT];
  s_snap.side_alpha[RIGHT] = s_side_alpha[RIGHT];
  s_snap.cx[LEFT]          = draw_cx[LEFT];
  s_snap.cy[LEFT]          = draw_cy[LEFT];
  s_snap.cx[RIGHT]         = draw_cx[RIGHT];
  s_snap.cy[RIGHT]         = draw_cy[RIGHT];
  s_snap.tap[LEFT]         = s_tap_now[LEFT];
  s_snap.tap[RIGHT]        = s_tap_now[RIGHT];
  s_snap.trail_mode        = s_trail_mode;
  s_snap.trail_n[LEFT]     = s_trail_n[LEFT];
  s_snap.trail_n[RIGHT]    = s_trail_n[RIGHT];
  if (s_trail_n[LEFT] > 0) {
    memcpy(s_snap.trail_x[LEFT], s_trail_x[LEFT], (size_t)s_trail_n[LEFT] * sizeof(float));
    memcpy(s_snap.trail_y[LEFT], s_trail_y[LEFT], (size_t)s_trail_n[LEFT] * sizeof(float));
  }
  if (s_trail_n[RIGHT] > 0) {
    memcpy(s_snap.trail_x[RIGHT], s_trail_x[RIGHT], (size_t)s_trail_n[RIGHT] * sizeof(float));
    memcpy(s_snap.trail_y[RIGHT], s_trail_y[RIGHT], (size_t)s_trail_n[RIGHT] * sizeof(float));
  }
  s_snap.menu_open         = s_menu_open;
  s_snap.menu_sel          = s_menu_sel;
  s_snap.style             = s_style;
  s_snap.dot_size          = s_dot_size;
  s_snap.dot_alpha         = s_dot_alpha;
  s_snap.left_rgb          = s_left_rgb;
  s_snap.right_rgb         = s_right_rgb;
  s_snap.ring_radius       = s_ring_radius;
  s_snap.ring_y_off        = s_ring_y_off;
  s_snap.deadzone          = s_deadzone;
  s_snap.idle_hide_sec     = s_idle_hide_sec;
  s_snap.dump_status       = s_dump_status;
  s_snap.toast_ok          = s_toast_ok;
  s_snap.toast_alpha       = toast_alpha;
  __atomic_store_n(&s_snap_visible, vis, __ATOMIC_RELEASE);
  mutexUnlock(&s_snap_lock);
#endif /* PHI_VIRTUAL_CURSOR */

  settings_tick();
}

int nxdp_poll(NxdpEvent *out, int max) {
  int n = s_nev < max ? s_nev : max;
  if (n > 0) memcpy(out, s_ev, (size_t)n * sizeof(NxdpEvent));
  return n;
}

void  nxdp_left_pos(float *x, float *y)  { if (x) *x = s_cx[LEFT];  if (y) *y = s_cy[LEFT]; }
void  nxdp_right_pos(float *x, float *y) { if (x) *x = s_cx[RIGHT]; if (y) *y = s_cy[RIGHT]; }
float nxdp_stick_speed(void)             { return 0.0f; }
float nxdp_gyro_sens(void)               { return 0.0f; }
int   nxdp_gyro_enabled(void)            { return 0; }

int nxdp_cursor_visible(void) {
  return s_ready && (__atomic_load_n(&s_snap_visible, __ATOMIC_ACQUIRE) != 0);
}

int nxdp_consume_back(void) {
  return (s_menu_open || s_block_back_held) ? 1 : 0;
}

int nxdp_tapping_fingers(NxdpFinger *out, int max) {
  int n = 0;
  for (int c = 0; c < 2 && n < max; c++) {
    if (s_tap_now[c] && !s_menu_open) {
      out[n].id = s_id[c];
      out[n].x  = s_cx[c];
      out[n].y  = s_cy[c];
      n++;
    }
  }
  return n;
}

/* ==========================================================================
 * Embedded anti-aliased Chinese + ASCII font atlas (source/nx_hud_font_zh.h)
 * ========================================================================== */
static uint32_t utf8_next(const char **pp) {
  const unsigned char *s = (const unsigned char *)(*pp);
  if (!s || !*s) return 0;
  unsigned char c = *s++;
  if (c < 0x80) { *pp = (const char *)s; return c; }
  if ((c & 0xE0) == 0xC0 && s[0]) {
    uint32_t cp = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(s[0] & 0x3F);
    *pp = (const char *)(s + 1);
    return cp;
  }
  if ((c & 0xF0) == 0xE0 && s[0] && s[1]) {
    uint32_t cp = ((uint32_t)(c & 0x0F) << 12) |
                  ((uint32_t)(s[0] & 0x3F) << 6) |
                  (uint32_t)(s[1] & 0x3F);
    *pp = (const char *)(s + 2);
    return cp;
  }
  if ((c & 0xF8) == 0xF0 && s[0] && s[1] && s[2]) {
    uint32_t cp = ((uint32_t)(c & 0x07) << 18) |
                  ((uint32_t)(s[0] & 0x3F) << 12) |
                  ((uint32_t)(s[1] & 0x3F) << 6) |
                  (uint32_t)(s[2] & 0x3F);
    *pp = (const char *)(s + 3);
    return cp;
  }
  *pp = (const char *)s;
  return '?';
}

static const HudGlyph *find_hud_glyph(uint32_t cp) {
  int lo = 0, hi = HUD_FONT_COUNT - 1;
  while (lo <= hi) {
    int mid = (lo + hi) >> 1;
    uint32_t m = kHudGlyphs[mid].cp;
    if (m == cp) return &kHudGlyphs[mid];
    if (m < cp) lo = mid + 1;
    else        hi = mid - 1;
  }
  return &kHudGlyphs[0]; /* space fallback */
}

/* ==========================================================================
 * GLES2 overlay renderer (dots + calibration ring + quick-settings HUD)
 * ========================================================================== */
static GLuint s_prog = 0;
static GLint  s_u_screen, s_u_colour, s_u_tex, s_u_use_tex, s_u_use_va;
static GLuint s_font_tex = 0;
static int    s_gl_failed = 0;

static GLuint mkshader(GLenum t, const char *src) {
  GLuint s = glCreateShader(t);
  glShaderSource(s, 1, &src, NULL);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) { glDeleteShader(s); return 0; }
  return s;
}

static void init_font_atlas(void) {
  if (s_font_tex) return;
  const int W = HUD_FONT_ATLAS_W, H = HUD_FONT_ATLAS_H;
  const size_t npix = (size_t)W * (size_t)H;
  uint8_t *rgba = (uint8_t *)malloc(npix * 4);
  if (!rgba) return;
  for (size_t i = 0; i < npix; i++) {
    rgba[i * 4 + 0] = 255;
    rgba[i * 4 + 1] = 255;
    rgba[i * 4 + 2] = 255;
    rgba[i * 4 + 3] = kHudFontAlpha[i];
  }
  GLint prev_tex = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
  glGenTextures(1, &s_font_tex);
  glBindTexture(GL_TEXTURE_2D, s_font_tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
  glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
  free(rgba);
}

static int gl_init(void) {
  if (s_prog) return 1;
  if (s_gl_failed) return 0;

  static const char *vs =
    "attribute vec2 aPos;\n"
    "attribute vec2 aUV;\n"
    "attribute float aAlpha;\n"
    "varying vec2 vUV;\n"
    "varying float vAlpha;\n"
    "uniform vec2 uScreen;\n"
    "void main() {\n"
    "  vUV = aUV;\n"
    "  vAlpha = aAlpha;\n"
    "  gl_Position = vec4((aPos.x/uScreen.x)*2.0-1.0, 1.0-(aPos.y/uScreen.y)*2.0, 0.0, 1.0);\n"
    "}\n";
  static const char *fs =
    "precision mediump float;\n"
    "varying vec2 vUV;\n"
    "varying float vAlpha;\n"
    "uniform vec4 uColour;\n"
    "uniform sampler2D uTex;\n"
    "uniform float uUseTex;\n"
    "uniform float uUseVertAlpha;\n"
    "void main() {\n"
    "  vec4 c = uColour;\n"
    "  if (uUseTex > 0.5) c = texture2D(uTex, vUV) * c;\n"
    "  if (uUseVertAlpha > 0.5) c.a *= vAlpha;\n"
    "  gl_FragColor = c;\n"
    "}\n";

  GLuint v = mkshader(GL_VERTEX_SHADER, vs), f = mkshader(GL_FRAGMENT_SHADER, fs);
  if (!v || !f) { s_gl_failed = 1; return 0; }

  GLuint p = glCreateProgram();
  glAttachShader(p, v);
  glAttachShader(p, f);
  glBindAttribLocation(p, 0, "aPos");
  glBindAttribLocation(p, 1, "aUV");
  glBindAttribLocation(p, 2, "aAlpha");
  glLinkProgram(p);
  glDeleteShader(v);
  glDeleteShader(f);

  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) { glDeleteProgram(p); s_gl_failed = 1; return 0; }

  s_prog      = p;
  s_u_screen  = glGetUniformLocation(p, "uScreen");
  s_u_colour  = glGetUniformLocation(p, "uColour");
  s_u_tex     = glGetUniformLocation(p, "uTex");
  s_u_use_tex = glGetUniformLocation(p, "uUseTex");
  s_u_use_va  = glGetUniformLocation(p, "uUseVertAlpha");
  init_font_atlas();
  return 1;
}

typedef struct {
  GLint enabled, size, type, norm, stride, buf;
  void *ptr;
} AttribState;

static void attrib_save(GLuint i, AttribState *a) {
  glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &a->enabled);
  glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_SIZE, &a->size);
  glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_TYPE, &a->type);
  glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &a->norm);
  glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &a->stride);
  glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &a->buf);
  glGetVertexAttribPointerv(i, GL_VERTEX_ATTRIB_ARRAY_POINTER, &a->ptr);
}

static void attrib_restore(GLuint i, const AttribState *a) {
  glBindBuffer(GL_ARRAY_BUFFER, (GLuint)a->buf);
  if (a->size > 0)
    glVertexAttribPointer(i, a->size, (GLenum)a->type,
                          (GLboolean)(a->norm ? GL_TRUE : GL_FALSE),
                          a->stride, a->ptr);
  if (a->enabled) glEnableVertexAttribArray(i);
  else            glDisableVertexAttribArray(i);
}

static void draw_rect(float x, float y, float w, float h,
                      float r, float g, float b, float a) {
  const GLfloat v[8] = { x, y,  x + w, y,  x, y + h,  x + w, y + h };
  glUniform1f(s_u_use_tex, 0.0f);
  glUniform4f(s_u_colour, r, g, b, a);
  glDisableVertexAttribArray(1);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, v);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void draw_filled_circle(float cx, float cy, float radius,
                               float r, float g, float b, float a) {
  enum { SEGS = 28 };
  GLfloat v[(SEGS + 2) * 2];
  v[0] = cx; v[1] = cy;
  for (int i = 0; i <= SEGS; i++) {
    float ang = (float)i * (2.0f * (float)M_PI / (float)SEGS);
    v[(i + 1) * 2 + 0] = cx + cosf(ang) * radius;
    v[(i + 1) * 2 + 1] = cy + sinf(ang) * radius;
  }
  glUniform1f(s_u_use_tex, 0.0f);
  glUniform4f(s_u_colour, r, g, b, a);
  glDisableVertexAttribArray(1);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, v);
  glDrawArrays(GL_TRIANGLE_FAN, 0, SEGS + 2);
}

static void draw_ring_band(float cx, float cy, float r_inner, float r_outer,
                           int segs, float r, float g, float b, float a) {
  if (segs > 64) segs = 64;
  GLfloat v[(64 + 1) * 4];
  for (int i = 0; i <= segs; i++) {
    float ang = (float)i * (2.0f * (float)M_PI / (float)segs);
    float ca = cosf(ang), sa = sinf(ang);
    v[i * 4 + 0] = cx + ca * r_outer;
    v[i * 4 + 1] = cy + sa * r_outer;
    v[i * 4 + 2] = cx + ca * r_inner;
    v[i * 4 + 3] = cy + sa * r_inner;
  }
  glUniform1f(s_u_use_tex, 0.0f);
  glUniform4f(s_u_colour, r, g, b, a);
  glDisableVertexAttribArray(1);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, v);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, (segs + 1) * 2);
}

static void draw_diamond(float cx, float cy, float radius,
                         float r, float g, float b, float a) {
  const GLfloat v[12] = {
    cx, cy,
    cx, cy - radius,
    cx + radius, cy,
    cx, cy + radius,
    cx - radius, cy,
    cx, cy - radius
  };
  glUniform1f(s_u_use_tex, 0.0f);
  glUniform4f(s_u_colour, r, g, b, a);
  glDisableVertexAttribArray(1);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, v);
  glDrawArrays(GL_TRIANGLE_FAN, 0, 6);
}

static void draw_text(float x, float y, float scale, const char *str,
                      float r, float g, float b, float a) {
  if (!s_font_tex || !str || !*str) return;
  const float inv_w = 1.0f / (float)HUD_FONT_ATLAS_W;
  const float inv_h = 1.0f / (float)HUD_FONT_ATLAS_H;

  glUniform1i(s_u_tex, 0);
  glUniform1f(s_u_use_tex, 1.0f);
  glUniform4f(s_u_colour, r, g, b, a);
  glEnableVertexAttribArray(1);

  float cur_x = x;
  const char *p = str;
  while (*p) {
    uint32_t cp = utf8_next(&p);
    const HudGlyph *gl = find_hud_glyph(cp);
    if (cp != ' ') {
      const float gw = (float)gl->w * scale;
      const float gh = (float)gl->h * scale;
      const float u0 = (float)gl->x * inv_w;
      const float v0 = (float)gl->y * inv_h;
      const float u1 = (float)(gl->x + gl->w) * inv_w;
      const float v1 = (float)(gl->y + gl->h) * inv_h;
      const GLfloat pos[8] = {
        cur_x, y,   cur_x + gw, y,   cur_x, y + gh,   cur_x + gw, y + gh
      };
      const GLfloat uv[8] = {
        u0, v0,   u1, v0,   u0, v1,   u1, v1
      };
      glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, pos);
      glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, uv);
      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    cur_x += (float)gl->adv * scale;
  }
}

static void draw_adofai_trail(const DrawSnap *sn, int side, float fade_alpha,
                              uint32_t rgb_hex, int pressed, float ui_sc) {
  if (sn->trail_mode == TRAIL_OFF) return;

  const float r = (float)((rgb_hex >> 16) & 0xFFu) / 255.0f;
  const float g = (float)((rgb_hex >>  8) & 0xFFu) / 255.0f;
  const float b = (float)((rgb_hex      ) & 0xFFu) / 255.0f;

  float alpha = sn->dot_alpha * fade_alpha;
  if (pressed) {
    alpha += 0.28f;
    if (alpha > 1.0f) alpha = 1.0f;
  }

  const float base_r = 9.0f * ui_sc * sn->dot_size;
  const float draw_r = pressed ? (base_r * 1.18f) : base_r;
  const float cx     = sn->cx[side];
  const float cy     = sn->cy[side];

  /* Soft additive radial bloom around orb head (ADOFAI Fire & Ice glow) */
  glBlendFunc(GL_SRC_ALPHA, GL_ONE);
  draw_filled_circle(cx, cy, draw_r * 1.85f, r, g, b, alpha * 0.18f);
  draw_filled_circle(cx, cy, draw_r * 1.30f, r, g, b, alpha * 0.26f);

  const int n = sn->trail_n[side];
  if (n >= 2) {
    const float *px = sn->trail_x[side];
    const float *py = sn->trail_y[side];

    /* Check total movement length so a completely stationary orb skips the ribbon */
    float total_len = 0.0f;
    for (int i = 0; i < n - 1; i++) {
      float dx = px[i] - px[i + 1];
      float dy = py[i] - py[i + 1];
      total_len += sqrtf(dx * dx + dy * dy);
    }

    if (total_len > 1.0f) {
      float nx[TRAIL_MAX], ny[TRAIL_MAX];
      float last_nx = 0.0f, last_ny = 1.0f;
      for (int i = 0; i < n; i++) {
        float tx, ty;
        if (i == 0) {
          tx = px[0] - px[1];
          ty = py[0] - py[1];
        } else if (i == n - 1) {
          tx = px[n - 2] - px[n - 1];
          ty = py[n - 2] - py[n - 1];
        } else {
          tx = px[i - 1] - px[i + 1];
          ty = py[i - 1] - py[i + 1];
        }
        float len = sqrtf(tx * tx + ty * ty);
        if (len > 0.001f) {
          last_nx = -ty / len;
          last_ny =  tx / len;
        }
        nx[i] = last_nx;
        ny[i] = last_ny;
      }

      GLfloat pos_out[TRAIL_MAX * 4];
      GLfloat alp_out[TRAIL_MAX * 2];
      GLfloat pos_in[TRAIL_MAX * 4];
      GLfloat alp_in[TRAIL_MAX * 2];
      const float inv_nm1 = 1.0f / (float)(n - 1);

      for (int i = 0; i < n; i++) {
        float t = 1.0f - (float)i * inv_nm1;
        if (t < 0.0f) t = 0.0f;
        float hw_out = draw_r * 1.48f * powf(t, 0.72f);
        float hw_in  = draw_r * 0.80f * powf(t, 0.90f);
        float a_out  = powf(t, 1.55f);
        float a_in   = powf(t, 1.20f);

        pos_out[i * 4 + 0] = px[i] + nx[i] * hw_out;
        pos_out[i * 4 + 1] = py[i] + ny[i] * hw_out;
        pos_out[i * 4 + 2] = px[i] - nx[i] * hw_out;
        pos_out[i * 4 + 3] = py[i] - ny[i] * hw_out;
        alp_out[i * 2 + 0] = a_out;
        alp_out[i * 2 + 1] = a_out;

        pos_in[i * 4 + 0] = px[i] + nx[i] * hw_in;
        pos_in[i * 4 + 1] = py[i] + ny[i] * hw_in;
        pos_in[i * 4 + 2] = px[i] - nx[i] * hw_in;
        pos_in[i * 4 + 3] = py[i] - ny[i] * hw_in;
        alp_in[i * 2 + 0] = a_in;
        alp_in[i * 2 + 1] = a_in;
      }

      glUniform1f(s_u_use_tex, 0.0f);
      glUniform1f(s_u_use_va, 1.0f);
      glDisableVertexAttribArray(1);
      glEnableVertexAttribArray(2);

      /* Pass 1: wide additive outer neon glow ribbon */
      glBlendFunc(GL_SRC_ALPHA, GL_ONE);
      glUniform4f(s_u_colour, r, g, b, alpha * 0.42f);
      glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, pos_out);
      glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, 0, alp_out);
      glDrawArrays(GL_TRIANGLE_STRIP, 0, n * 2);

      /* Pass 2: bright tapered inner comet core ribbon */
      glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
      const float cr = r * 0.76f + 0.24f;
      const float cg = g * 0.76f + 0.24f;
      const float cb = b * 0.76f + 0.24f;
      glUniform4f(s_u_colour, cr, cg, cb, alpha * 0.80f);
      glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, pos_in);
      glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, 0, alp_in);
      glDrawArrays(GL_TRIANGLE_STRIP, 0, n * 2);

      glUniform1f(s_u_use_va, 0.0f);
      glDisableVertexAttribArray(2);
    }
  }

  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

static void draw_pointer(const DrawSnap *sn, float cx, float cy, float fade_alpha,
                         uint32_t rgb_hex, int pressed, float ui_sc) {
  const float r = (float)((rgb_hex >> 16) & 0xFFu) / 255.0f;
  const float g = (float)((rgb_hex >>  8) & 0xFFu) / 255.0f;
  const float b = (float)((rgb_hex      ) & 0xFFu) / 255.0f;

  float alpha = sn->dot_alpha * fade_alpha;
  if (pressed) {
    alpha = alpha + 0.30f;
    if (alpha > 1.0f) alpha = 1.0f;
  }
  const float base_r = 9.0f * ui_sc * sn->dot_size;
  const float draw_r = pressed ? (base_r * 1.18f) : base_r;
  const float ol_w   = 1.6f * ui_sc;

  if (sn->style == NXDP_STYLE_DOT) {
    draw_filled_circle(cx, cy, draw_r + ol_w, 0.0f, 0.0f, 0.0f, alpha * 0.72f);
    draw_filled_circle(cx, cy, draw_r,        r,    g,    b,    alpha);
    if (sn->trail_mode != TRAIL_OFF) {
      draw_filled_circle(cx, cy, draw_r * 0.44f, 1.0f, 1.0f, 1.0f, alpha * 0.34f);
    }
  } else if (sn->style == NXDP_STYLE_RING) {
    float thick = (pressed ? 3.2f : 2.3f) * ui_sc * sn->dot_size;
    float outer = draw_r * 1.35f;
    float inner = outer - thick;
    if (inner < 1.0f) inner = 1.0f;
    draw_ring_band(cx, cy, inner - ol_w, outer + ol_w, 32, 0.0f, 0.0f, 0.0f, alpha * 0.65f);
    draw_ring_band(cx, cy, inner,        outer,        32, r,    g,    b,    alpha);
    draw_filled_circle(cx, cy, 2.2f * ui_sc, r, g, b, alpha);
  } else if (sn->style == NXDP_STYLE_CROSS) {
    float arm = draw_r * 1.55f;
    float gap = draw_r * 0.35f;
    float th  = (pressed ? 3.0f : 2.2f) * ui_sc * sn->dot_size;
    float ht  = th * 0.5f;
    /* dark outlines */
    draw_rect(cx - arm - ol_w, cy - ht - ol_w, (arm - gap) + 2*ol_w, th + 2*ol_w, 0,0,0, alpha * 0.7f);
    draw_rect(cx + gap - ol_w, cy - ht - ol_w, (arm - gap) + 2*ol_w, th + 2*ol_w, 0,0,0, alpha * 0.7f);
    draw_rect(cx - ht - ol_w, cy - arm - ol_w, th + 2*ol_w, (arm - gap) + 2*ol_w, 0,0,0, alpha * 0.7f);
    draw_rect(cx - ht - ol_w, cy + gap - ol_w, th + 2*ol_w, (arm - gap) + 2*ol_w, 0,0,0, alpha * 0.7f);
    /* colored arms */
    draw_rect(cx - arm, cy - ht, arm - gap, th, r, g, b, alpha);
    draw_rect(cx + gap, cy - ht, arm - gap, th, r, g, b, alpha);
    draw_rect(cx - ht, cy - arm, th, arm - gap, r, g, b, alpha);
    draw_rect(cx - ht, cy + gap, th, arm - gap, r, g, b, alpha);
    draw_filled_circle(cx, cy, 2.0f * ui_sc, 1.0f, 1.0f, 1.0f, alpha);
  } else { /* NXDP_STYLE_DIAMOND */
    float dr = draw_r * 1.25f;
    draw_diamond(cx, cy, dr + ol_w * 1.3f, 0.0f, 0.0f, 0.0f, alpha * 0.72f);
    draw_diamond(cx, cy, dr,               r,    g,    b,    alpha);
  }

  /* Crisp white pulse ring on active button press */
  if (pressed) {
    float pr = draw_r * 1.55f + 2.0f * ui_sc;
    draw_ring_band(cx, cy, pr, pr + 2.0f * ui_sc, 32, 1.0f, 1.0f, 1.0f, alpha * 0.90f);
  }
}

static void draw_toast(const DrawSnap *sn, float ui_sc) {
  if (sn->toast_alpha <= 0.01f || sn->toast_ok == 0) return;
  const float a  = sn->toast_alpha;
  const float pw = 258.0f * ui_sc;
  const float ph = 34.0f * ui_sc;
  /* Place top-right so it never overlaps the top-left HUD menu */
  const float x0 = (float)s_cfg.screen_w - pw - 20.0f * ui_sc;
  const float y0 = 20.0f * ui_sc;
  const int ok   = (sn->toast_ok > 0);
  draw_rect(x0 - 2.0f * ui_sc, y0 - 2.0f * ui_sc, pw + 4.0f * ui_sc, ph + 4.0f * ui_sc,
            ok ? 0.20f : 0.95f, ok ? 0.88f : 0.30f, ok ? 0.45f : 0.30f, 0.85f * a);
  draw_rect(x0, y0, pw, ph, 0.06f, 0.09f, 0.13f, 0.92f * a);
  draw_text(x0 + 12.0f * ui_sc, y0 + 7.0f * ui_sc, 1.08f * ui_sc,
            ok ? "日志已保存: snapshot.log" : "日志保存失败",
            ok ? 0.55f : 1.0f, ok ? 1.0f : 0.55f, ok ? 0.70f : 0.55f, a);
}

static void draw_menu_hud(const DrawSnap *sn, float ui_sc) {
  const float x0   = 20.0f * ui_sc;
  const float y0   = 18.0f * ui_sc;
  const float pw   = 342.0f * ui_sc;
  const float rowh = 26.0f * ui_sc;
  const float hdrh = 34.0f * ui_sc;
  const float ftrh = 26.0f * ui_sc;
  const float ph   = hdrh + rowh * MENU_ITEM_COUNT + ftrh + 10.0f * ui_sc;
  const float ts   = 1.12f * ui_sc;

  /* Panel background + border */
  draw_rect(x0 - 2.0f * ui_sc, y0 - 2.0f * ui_sc, pw + 4.0f * ui_sc, ph + 4.0f * ui_sc,
            0.25f, 0.65f, 1.0f, 0.72f);
  draw_rect(x0, y0, pw, ph, 0.06f, 0.08f, 0.13f, 0.89f);
  draw_rect(x0, y0, pw, hdrh, 0.10f, 0.16f, 0.28f, 0.95f);

  draw_text(x0 + 14.0f * ui_sc, y0 + 7.0f * ui_sc, 1.20f * ui_sc, "AstroDX 手柄增强设置",
            0.92f, 0.97f, 1.0f, 1.0f);

  static const char *kLabels[MENU_ITEM_COUNT] = {
    "触点样式", "拖尾效果", "触点大小", "不透明度", "左点颜色", "右点颜色",
    "判定环半径", "圆心纵偏", "摇杆死区", "自动隐藏", "导出运行日志", "恢复默认"
  };

  for (int i = 0; i < MENU_ITEM_COUNT; i++) {
    float ry = y0 + hdrh + 4.0f * ui_sc + (float)i * rowh;
    int sel = (i == sn->menu_sel);
    if (sel) {
      draw_rect(x0 + 6.0f * ui_sc, ry, pw - 12.0f * ui_sc, rowh - 2.0f * ui_sc,
                0.22f, 0.50f, 0.95f, 0.44f);
    }

    float tr = sel ? 1.0f : 0.84f;
    float tg = sel ? 1.0f : 0.88f;
    float tb = sel ? 1.0f : 0.94f;
    draw_text(x0 + 14.0f * ui_sc, ry + 3.0f * ui_sc, ts, kLabels[i], tr, tg, tb, 1.0f);

    char val[48];
    val[0] = '\0';
    int show_swatch = 0;
    uint32_t sw_rgb = 0;
    float vr = sel ? 1.0f : 0.76f;
    float vg = sel ? 0.96f : 0.87f;
    float vb = sel ? 0.56f : 0.96f;

    switch (i) {
      case MENU_STYLE:
        snprintf(val, sizeof val, "< %s >", kStyleZh[sn->style]);
        break;
      case MENU_TRAIL:
        snprintf(val, sizeof val, "< %s >", kTrailZh[sn->trail_mode]);
        break;
      case MENU_SIZE:
        snprintf(val, sizeof val, "< %.2f >", sn->dot_size);
        break;
      case MENU_ALPHA:
        snprintf(val, sizeof val, "< %d%% >", (int)(sn->dot_alpha * 100.0f + 0.5f));
        break;
      case MENU_LEFT_COLOR: {
        int pi = find_palette_index(sn->left_rgb);
        if (pi >= 0) snprintf(val, sizeof val, "< %s >", kPalette[pi].zh);
        else         snprintf(val, sizeof val, "#%06X", (unsigned)sn->left_rgb);
        show_swatch = 1; sw_rgb = sn->left_rgb;
        break;
      }
      case MENU_RIGHT_COLOR: {
        int pi = find_palette_index(sn->right_rgb);
        if (pi >= 0) snprintf(val, sizeof val, "< %s >", kPalette[pi].zh);
        else         snprintf(val, sizeof val, "#%06X", (unsigned)sn->right_rgb);
        show_swatch = 1; sw_rgb = sn->right_rgb;
        break;
      }
      case MENU_RING_RADIUS:
        snprintf(val, sizeof val, "< %.3f >", sn->ring_radius);
        break;
      case MENU_RING_Y_OFF:
        snprintf(val, sizeof val, "< %+.3f >", sn->ring_y_off);
        break;
      case MENU_DEADZONE:
        snprintf(val, sizeof val, "< %d%% >", (int)(sn->deadzone * 100.0f + 0.5f));
        break;
      case MENU_IDLE_HIDE:
        if (sn->idle_hide_sec <= 0.05f) snprintf(val, sizeof val, "< 关闭 >");
        else                            snprintf(val, sizeof val, "< %.1f秒 >", sn->idle_hide_sec);
        break;
      case MENU_DUMP_LOG:
        if (sn->dump_status > 0) {
          snprintf(val, sizeof val, "[已保存!]");
          vr = 0.45f; vg = 1.0f; vb = 0.62f;
        } else if (sn->dump_status < 0) {
          snprintf(val, sizeof val, "[保存失败]");
          vr = 1.0f; vg = 0.45f; vb = 0.45f;
        } else {
          snprintf(val, sizeof val, "[按 A 保存]");
        }
        break;
      case MENU_RESET:
        snprintf(val, sizeof val, "[按 A 重置]");
        break;
    }

    float vx = x0 + 190.0f * ui_sc;
    if (show_swatch) {
      float sr = (float)((sw_rgb >> 16) & 0xFFu) / 255.0f;
      float sg = (float)((sw_rgb >>  8) & 0xFFu) / 255.0f;
      float sb = (float)((sw_rgb      ) & 0xFFu) / 255.0f;
      draw_rect(vx - 24.0f * ui_sc, ry + 5.0f * ui_sc, 16.0f * ui_sc, 14.0f * ui_sc, 1,1,1, 0.85f);
      draw_rect(vx - 22.0f * ui_sc, ry + 7.0f * ui_sc, 12.0f * ui_sc, 10.0f * ui_sc, sr,sg,sb, 1.0f);
    }
    draw_text(vx, ry + 3.0f * ui_sc, ts, val, vr, vg, vb, 1.0f);
  }

  float fy = y0 + hdrh + 8.0f * ui_sc + (float)MENU_ITEM_COUNT * rowh;
  draw_text(x0 + 12.0f * ui_sc, fy + 2.0f * ui_sc, 0.92f * ui_sc,
            "十字键:调节  L/ZL+R/ZR:测试  -/B:保存并关闭", 0.68f, 0.78f, 0.90f, 0.95f);
}

void nxdp_draw(void) {
  if (!s_ready) return;

  DrawSnap sn;
  mutexLock(&s_snap_lock);
  sn = s_snap;
  mutexUnlock(&s_snap_lock);

  if (!sn.visible) return;
  if (!gl_init()) return;

  /* Save every GLES2 state we touch */
  AttribState a0, a1, a2;
  attrib_save(0, &a0);
  attrib_save(1, &a1);
  attrib_save(2, &a2);

  GLint prev_prog = 0, prev_buf = 0, prev_active = 0, prev_tex0 = 0;
  GLint bs_rgb = 0, bd_rgb = 0, bs_a = 0, bd_a = 0;
  glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
  glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_buf);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
  glActiveTexture(GL_TEXTURE0);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex0);
  glGetIntegerv(GL_BLEND_SRC_RGB, &bs_rgb);
  glGetIntegerv(GL_BLEND_DST_RGB, &bd_rgb);
  glGetIntegerv(GL_BLEND_SRC_ALPHA, &bs_a);
  glGetIntegerv(GL_BLEND_DST_ALPHA, &bd_a);
  const GLboolean was_blend   = glIsEnabled(GL_BLEND);
  const GLboolean was_depth   = glIsEnabled(GL_DEPTH_TEST);
  const GLboolean was_cull    = glIsEnabled(GL_CULL_FACE);
  const GLboolean was_scissor = glIsEnabled(GL_SCISSOR_TEST);

  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_SCISSOR_TEST);
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

  glUseProgram(s_prog);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glEnableVertexAttribArray(0);
  glDisableVertexAttribArray(2);
  glUniform1f(s_u_use_va, 0.0f);
  if (s_font_tex) glBindTexture(GL_TEXTURE_2D, s_font_tex);

  GLint prev_vp[4] = { 0, 0, 0, 0 };
  glGetIntegerv(GL_VIEWPORT, prev_vp);
  glViewport(0, 0, s_cfg.screen_w, s_cfg.screen_h);
  glUniform2f(s_u_screen, (GLfloat)s_cfg.screen_w, (GLfloat)s_cfg.screen_h);

  const float ui_sc = (float)s_cfg.screen_h / 720.0f;

  /* While quick-settings overlay is open, draw live calibration ring + center cross */
  if (sn.menu_open) {
    const float cx0 = (float)s_cfg.screen_w * 0.5f;
    const float cy0 = (float)s_cfg.screen_h * (0.5f + sn.ring_y_off);
    const float rad = sn.ring_radius * (float)s_cfg.screen_h;
    draw_ring_band(cx0, cy0, rad - 1.5f * ui_sc, rad + 1.5f * ui_sc, 64,
                   1.0f, 1.0f, 1.0f, 0.55f);
    draw_ring_band(cx0, cy0, rad * 0.50f - 1.0f * ui_sc, rad * 0.50f + 1.0f * ui_sc, 48,
                   1.0f, 1.0f, 1.0f, 0.22f);
    draw_rect(cx0 - 8.0f * ui_sc, cy0 - 1.0f * ui_sc, 16.0f * ui_sc, 2.0f * ui_sc, 1,1,1, 0.45f);
    draw_rect(cx0 - 1.0f * ui_sc, cy0 - 8.0f * ui_sc, 2.0f * ui_sc, 16.0f * ui_sc, 1,1,1, 0.45f);
  }

  /* Draw ADOFAI glowing trails behind active indicators, then indicators on top */
  if (sn.side_alpha[LEFT] > 0.01f) {
    draw_adofai_trail(&sn, LEFT, sn.side_alpha[LEFT], sn.left_rgb, sn.tap[LEFT], ui_sc);
  }
  if (sn.side_alpha[RIGHT] > 0.01f) {
    draw_adofai_trail(&sn, RIGHT, sn.side_alpha[RIGHT], sn.right_rgb, sn.tap[RIGHT], ui_sc);
  }
  if (sn.side_alpha[LEFT] > 0.01f) {
    draw_pointer(&sn, sn.cx[LEFT], sn.cy[LEFT], sn.side_alpha[LEFT],
                 sn.left_rgb, sn.tap[LEFT], ui_sc);
  }
  if (sn.side_alpha[RIGHT] > 0.01f) {
    draw_pointer(&sn, sn.cx[RIGHT], sn.cy[RIGHT], sn.side_alpha[RIGHT],
                 sn.right_rgb, sn.tap[RIGHT], ui_sc);
  }

  /* Draw quick-settings HUD panel and/or floating L3+R3 toast */
  if (sn.menu_open) {
    draw_menu_hud(&sn, ui_sc);
  }
  if (sn.toast_alpha > 0.01f) {
    draw_toast(&sn, ui_sc);
  }

  /* Restore all GLES2 state */
  glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
  glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex0);
  glActiveTexture((GLenum)prev_active);
  attrib_restore(0, &a0);
  attrib_restore(1, &a1);
  attrib_restore(2, &a2);
  glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev_buf);
  glUseProgram((GLuint)prev_prog);
  glBlendFuncSeparate((GLenum)bs_rgb, (GLenum)bd_rgb, (GLenum)bs_a, (GLenum)bd_a);
  if (!was_blend) glDisable(GL_BLEND); else glEnable(GL_BLEND);
  if (was_depth)   glEnable(GL_DEPTH_TEST);
  if (was_cull)    glEnable(GL_CULL_FACE);
  if (was_scissor) glEnable(GL_SCISSOR_TEST);
}
