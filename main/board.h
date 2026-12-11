#pragma once
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Native panel resolution (portrait). The UI runs rotated, 1280x800 landscape. */
#define PANEL_NATIVE_W 800
#define PANEL_NATIVE_H 1280

/* Landscape orientation: LV_DISPLAY_ROTATION_90 or LV_DISPLAY_ROTATION_270 */
#ifndef BOARD_UI_ROTATION
#define BOARD_UI_ROTATION LV_DISPLAY_ROTATION_90
#endif

/* Brings up LDO, MIPI-DSI, JD9365, backlight, GSL3680 touch, LVGL and its task. */
esp_err_t board_init(void);
void board_backlight_set(uint8_t percent);
/* Start the LVGL task and turn the backlight on; call after the UI is built. */
void board_start_lvgl_task(void);

/* Hold this while touching LVGL objects from any task other than LVGL's own. */
void board_lvgl_lock(void);
void board_lvgl_unlock(void);

#ifdef __cplusplus
}
#endif
