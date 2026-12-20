#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Native panel resolution (portrait). The UI runs rotated, 1280x800 landscape. */
#define PANEL_NATIVE_W 800
#define PANEL_NATIVE_H 1280

/* Pixel format on the DSI link: 0 = RGB565 (16 bpp), 1 = RGB888 (24 bpp). */
#ifndef PANEL_RGB888
#define PANEL_RGB888 0
#endif
#define PANEL_BPP (PANEL_RGB888 ? 3 : 2)
#define PANEL_COLMOD (PANEL_RGB888 ? 0x77 : 0x55)

/* Display panel variant. Guition JC8012P4A1 / JC8012P4A1C_I_W_Y boards were built with two different panels:
 * batch 2624 and later (the number after the SKU on the rear sticker) = 1, earlier batches = 0. */
#ifndef PANEL_V2
#define PANEL_V2 1
#endif

/* 1 = show the colour/line test patterns at boot (about 12 s) before the UI. */
#ifndef BOARD_TEST_PATTERNS
#define BOARD_TEST_PATTERNS 0
#endif

/* 1 = diagnostic build: step through DSI lane-rate / pixel-clock settings, one per boot. */
#ifndef BOARD_SWEEP
#define BOARD_SWEEP 0
#endif

/* Landscape orientation: LV_DISPLAY_ROTATION_90 or LV_DISPLAY_ROTATION_270 */
#ifndef BOARD_UI_ROTATION
#define BOARD_UI_ROTATION LV_DISPLAY_ROTATION_90
#endif

/* Brings up LDO, MIPI-DSI, JD9365, backlight, GSL3680 touch, LVGL and its task. */
esp_err_t board_init(void);
void board_backlight_set(uint8_t percent);
uint8_t board_backlight_get(void);
/* Change the display rotation at run time (hold the LVGL lock). */
void board_set_rotation(lv_display_rotation_t r);
lv_display_rotation_t board_get_rotation(void);
/* Start the LVGL task and turn the backlight on; call after the UI is built. */
void board_start_lvgl_task(void);

/* Touch mapping. Raw controller coordinates are turned into physical (800x1280) panel coordinates with an affine
 * transform: px = m[0]*rx + m[1]*ry + m[2],  py = m[3]*rx + m[4]*ry + m[5]. LVGL then applies the display rotation. */
void board_touch_set_matrix(const float m[6]);
void board_touch_get_matrix(float m[6]);
void board_touch_default_matrix(float m[6]);
/* Last raw (unmapped) controller sample. Returns true while a finger is down. */
bool board_touch_raw(int *x, int *y);

/* Hold this while touching LVGL objects from any task other than LVGL's own. */
void board_lvgl_lock(void);
void board_lvgl_unlock(void);

#ifdef __cplusplus
}
#endif
