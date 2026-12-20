#pragma once
#include <stdbool.h>

/* Loads a saved touch calibration (after NVS is up, before the LVGL task starts). */
void touchcal_init(void);
/* Starts the on-screen 4-point calibration. Safe to call from any task. */
void touchcal_start(void);
/* Forgets the calibration and goes back to the default mapping. Safe to call from any task. */
void touchcal_reset(void);
bool touchcal_is_calibrated(void);
/* Least-squares affine fit: scr = M * raw for n >= 3 point pairs. Returns false if degenerate or inconsistent
 * (max error above max_err_px). Exposed for testing. */
bool touchcal_fit(const float raw[][2], const float scr[][2], int n, float m[6], float max_err_px);
