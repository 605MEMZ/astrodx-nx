/* nx_dual_pointer.h -- AstroDX NX Pad+ dual-stick ring touch + GLES overlay.
 *
 * Maps Left Stick (blue dot, pointer id 10) and Right Stick (red dot, pointer
 * id 11) 1:1 onto AstroDX's centered circular judgement ring, feeding the
 * engine's existing multi-touch MotionEvent pipeline alongside real touch (0..9).
 *
 * Controls
 * --------
 *   Touchscreen    always live (touching the screen hides virtual dots)
 *   Left Stick     position LEFT virtual touch on the judgement ring
 *   L / ZL         tap / hold LEFT virtual touch (independent finger)
 *   Right Stick    position RIGHT virtual touch on the judgement ring
 *   R / ZR         tap / hold RIGHT virtual touch (independent finger)
 *   '-' (Minus)    open / close native GLES quick-settings overlay
 *   D-pad (menu)   Up/Down select item, Left/Right adjust value live
 *   B (menu)       close overlay (suppressed from leaking Back to the game)
 *
 * Settings persist to <data_dir>/gamepad.cfg.
 */
#ifndef NX_DUAL_POINTER_H
#define NX_DUAL_POINTER_H

#include "config.h"   /* PHI_INPUT_STATES, PHI_TOUCH_SLOTS */

#define NXDP_MAX_EVENTS ((PHI_INPUT_STATES + 1) * (PHI_TOUCH_SLOTS + 4))

#if NXDP_MAX_EVENTS < (PHI_INPUT_STATES * PHI_TOUCH_SLOTS + 8)
#error "NXDP_MAX_EVENTS too small: a frame could produce more input events than the queue holds."
#endif

#include <stdint.h>
#include <stdio.h>

enum { NXDP_DOWN = 1, NXDP_MOVE = 2, NXDP_UP = 3 };

/* Visual styles for the two virtual touch indicators. */
enum {
  NXDP_STYLE_DOT     = 0,  /* compact filled circle with dark outline (default) */
  NXDP_STYLE_RING    = 1,  /* hollow aiming ring + tiny center pip              */
  NXDP_STYLE_CROSS   = 2,  /* crisp crosshair with center gap                   */
  NXDP_STYLE_DIAMOND = 3,  /* rotated diamond marker                            */
  NXDP_STYLE_COUNT   = 4
};

typedef struct { int id; float x, y; int phase; } NxdpEvent;

typedef struct {
  int   screen_w, screen_h;
  int   panel_w,  panel_h;
  const char *data_dir;
  int   left_id;
  int   right_id;
  int   max_touch_slots;
  float stick_speed;
  int   rotation;
  int   handle_touch;
  void (*log)(const char *msg);
  FILE *(*fopen_fn)(const char *path, const char *mode);
  int   (*fclose_fn)(FILE *f);
} NxdpConfig;

void nxdp_init(const NxdpConfig *cfg);
void nxdp_update(void);
int  nxdp_poll(NxdpEvent *out, int max);
void nxdp_draw(void);

/* Queries */
void  nxdp_left_pos(float *x, float *y);
void  nxdp_right_pos(float *x, float *y);
float nxdp_stick_speed(void);
float nxdp_gyro_sens(void);
int   nxdp_gyro_enabled(void);

/* Nonzero when either virtual dots or the quick-settings overlay need drawing. */
int   nxdp_cursor_visible(void);

/* Nonzero when the quick-settings overlay consumed the B button (or is open),
 * telling android_native_unity.c not to forward B as AKEYCODE_BACK. */
int   nxdp_consume_back(void);

typedef struct { int id; float x, y; } NxdpFinger;
int   nxdp_tapping_fingers(NxdpFinger *out, int max);

void  nxdp_save_settings(void);
unsigned nxdp_touch_saturated(void);

#endif /* NX_DUAL_POINTER_H */
