#include "touchcal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#ifndef TOUCHCAL_HOST_TEST
#include "board.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "nvs.h"
#endif

/* ----------------------------------------------------------------- the math */
static bool solve3(double a[3][4])
{
    for (int c = 0; c < 3; c++) {
        int piv = c;
        for (int r = c + 1; r < 3; r++) if (fabs(a[r][c]) > fabs(a[piv][c])) piv = r;
        if (fabs(a[piv][c]) < 1e-9) return false;
        if (piv != c) for (int k = 0; k < 4; k++) { double t = a[c][k]; a[c][k] = a[piv][k]; a[piv][k] = t; }
        for (int r = 0; r < 3; r++) {
            if (r == c) continue;
            double f = a[r][c] / a[c][c];
            for (int k = c; k < 4; k++) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 3; r++) a[r][3] /= a[r][r];
    return true;
}

bool touchcal_fit(const float raw[][2], const float scr[][2], int n, float m[6], float max_err_px)
{
    if (n < 3) return false;
    double sxx = 0, sxy = 0, sx = 0, syy = 0, sy = 0;
    for (int i = 0; i < n; i++) {
        sxx += (double)raw[i][0] * raw[i][0]; sxy += (double)raw[i][0] * raw[i][1]; sx += raw[i][0];
        syy += (double)raw[i][1] * raw[i][1]; sy += raw[i][1];
    }
    for (int axis = 0; axis < 2; axis++) {
        double bx = 0, by = 0, b1 = 0;
        for (int i = 0; i < n; i++) { bx += raw[i][0] * (double)scr[i][axis]; by += raw[i][1] * (double)scr[i][axis]; b1 += scr[i][axis]; }
        double a[3][4] = { { sxx, sxy, sx, bx }, { sxy, syy, sy, by }, { sx, sy, (double)n, b1 } };
        if (!solve3(a)) return false;
        m[axis * 3 + 0] = (float)a[0][3]; m[axis * 3 + 1] = (float)a[1][3]; m[axis * 3 + 2] = (float)a[2][3];
    }
    for (int i = 0; i < n; i++) {
        float px = m[0] * raw[i][0] + m[1] * raw[i][1] + m[2];
        float py = m[3] * raw[i][0] + m[4] * raw[i][1] + m[5];
        if (hypotf(px - scr[i][0], py - scr[i][1]) > max_err_px) return false;
    }
    return true;
}

#ifndef TOUCHCAL_HOST_TEST
/* ----------------------------------------------------------------- the UI */
static const char *TAG = "touchcal";
#define NVS_NS "macro"
#define NVS_KEY "touchcal"
#define NPTS 4

static bool s_calibrated;

static struct {
    bool active;
    int step;
    lv_obj_t *overlay, *title, *hint, *cross_h, *cross_v, *ring;
    lv_timer_t *timer;
    float raw[NPTS][2], scr[NPTS][2];
    double acc_x, acc_y; int acc_n;
    bool was_down;
    int64_t last_activity_us;
} cal;

static void save_matrix(const float m[6])
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, NVS_KEY, m, 6 * sizeof(float));
    nvs_commit(h);
    nvs_close(h);
}

void touchcal_init(void)
{
    nvs_handle_t h;
    float m[6];
    size_t len = sizeof(m);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, NVS_KEY, m, &len) == ESP_OK && len == sizeof(m)) {
        bool sane = true;
        for (int i = 0; i < 6; i++) if (!isfinite(m[i])) sane = false;
        if (sane) { board_touch_set_matrix(m); s_calibrated = true; ESP_LOGI(TAG, "loaded saved touch calibration"); }
    }
    nvs_close(h);
}

bool touchcal_is_calibrated(void) { return s_calibrated; }

static void place_target(void)
{
    lv_display_t *disp = lv_display_get_default();
    int32_t w = lv_display_get_horizontal_resolution(disp);
    int32_t h = lv_display_get_vertical_resolution(disp);
    static const float fx[NPTS] = { 0.10f, 0.90f, 0.90f, 0.10f };
    static const float fy[NPTS] = { 0.12f, 0.12f, 0.88f, 0.88f };
    int32_t lx = (int32_t)(w * fx[cal.step]), ly = (int32_t)(h * fy[cal.step]);
    lv_obj_set_pos(cal.ring, lx - 36, ly - 36);
    lv_obj_set_pos(cal.cross_h, lx - 30, ly - 2);
    lv_obj_set_pos(cal.cross_v, lx - 2, ly - 30);
    /* the panel position of that logical point: this is what the touch must report there */
    lv_area_t a = { lx, ly, lx, ly };
    lv_display_rotate_area(disp, &a);
    cal.scr[cal.step][0] = (float)a.x1;
    cal.scr[cal.step][1] = (float)a.y1;
    char buf[80];
    snprintf(buf, sizeof(buf), "Touch the crosshair, then lift your finger  (%d of %d)", cal.step + 1, NPTS);
    lv_label_set_text(cal.hint, buf);
}

static void close_overlay(void)
{
    if (cal.timer) { lv_timer_delete(cal.timer); cal.timer = NULL; }
    if (cal.overlay) { lv_obj_delete(cal.overlay); cal.overlay = NULL; }
    cal.active = false;
}

static void cal_timer_cb(lv_timer_t *t)
{
    (void)t;
    int rx, ry;
    bool down = board_touch_raw(&rx, &ry);
    int64_t now = esp_timer_get_time();
    if (down) {
        cal.last_activity_us = now;
        cal.acc_x += rx; cal.acc_y += ry; cal.acc_n++;
    } else if (cal.was_down && cal.acc_n >= 3) {          /* finger lifted: record the average of the press */
        cal.raw[cal.step][0] = (float)(cal.acc_x / cal.acc_n);
        cal.raw[cal.step][1] = (float)(cal.acc_y / cal.acc_n);
        ESP_LOGI(TAG, "point %d: raw (%.0f, %.0f) -> panel (%.0f, %.0f)", cal.step + 1,
                 cal.raw[cal.step][0], cal.raw[cal.step][1], cal.scr[cal.step][0], cal.scr[cal.step][1]);
        cal.acc_x = cal.acc_y = 0; cal.acc_n = 0;
        if (++cal.step < NPTS) {
            place_target();
        } else {
            float m[6];
            if (touchcal_fit(cal.raw, cal.scr, NPTS, m, 80.0f)) {
                board_touch_set_matrix(m);
                save_matrix(m);
                s_calibrated = true;
                ESP_LOGI(TAG, "calibration saved: [%.4f %.4f %.1f | %.4f %.4f %.1f]", m[0], m[1], m[2], m[3], m[4], m[5]);
                lv_label_set_text(cal.title, "Calibration saved");
                lv_label_set_text(cal.hint, "");
                lv_obj_add_flag(cal.ring, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(cal.cross_h, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(cal.cross_v, LV_OBJ_FLAG_HIDDEN);
                cal.step = 99;
                cal.last_activity_us = now - 59 * 1000000LL;   /* closes in about a second */
            } else {
                ESP_LOGW(TAG, "taps were inconsistent, starting over");
                cal.step = 0;
                lv_label_set_text(cal.title, "Those taps did not agree - try again");
                place_target();
            }
        }
    } else if (!down) {
        cal.acc_x = cal.acc_y = 0; cal.acc_n = 0;
    }
    cal.was_down = down;
    if (now - cal.last_activity_us > 60 * 1000000LL) {      /* idle timeout or finished */
        if (cal.step < NPTS) ESP_LOGW(TAG, "calibration timed out, nothing changed");
        close_overlay();
    }
}

static lv_obj_t *mk_bar(lv_obj_t *parent, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(0xffd23f), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

static void start_locked(void)
{
    if (cal.active) return;
    memset(&cal, 0, sizeof(cal));
    cal.active = true;
    cal.last_activity_us = esp_timer_get_time();
    lv_display_t *disp = lv_display_get_default();
    int32_t w = lv_display_get_horizontal_resolution(disp);
    int32_t h = lv_display_get_vertical_resolution(disp);

    cal.overlay = lv_obj_create(lv_layer_top());           /* covers and swallows all touches */
    lv_obj_remove_style_all(cal.overlay);
    lv_obj_set_size(cal.overlay, w, h);
    lv_obj_set_style_bg_color(cal.overlay, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(cal.overlay, LV_OPA_COVER, 0);
    lv_obj_add_flag(cal.overlay, LV_OBJ_FLAG_CLICKABLE);

    cal.title = lv_label_create(cal.overlay);
    lv_label_set_text(cal.title, "Touch calibration");
    lv_obj_set_style_text_font(cal.title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(cal.title, lv_color_white(), 0);
    lv_obj_align(cal.title, LV_ALIGN_CENTER, 0, -30);
    cal.hint = lv_label_create(cal.overlay);
    lv_obj_set_style_text_font(cal.hint, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(cal.hint, lv_color_hex(0xaab2c0), 0);
    lv_obj_align(cal.hint, LV_ALIGN_CENTER, 0, 20);

    cal.ring = lv_obj_create(cal.overlay);
    lv_obj_remove_style_all(cal.ring);
    lv_obj_set_size(cal.ring, 72, 72);
    lv_obj_set_style_radius(cal.ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(cal.ring, 3, 0);
    lv_obj_set_style_border_color(cal.ring, lv_color_hex(0xffd23f), 0);
    cal.cross_h = mk_bar(cal.overlay, 60, 4);
    cal.cross_v = mk_bar(cal.overlay, 4, 60);

    cal.timer = lv_timer_create(cal_timer_cb, 30, NULL);
    place_target();
    ESP_LOGI(TAG, "calibration started");
}

void touchcal_start(void)
{
    board_lvgl_lock();
    start_locked();
    board_lvgl_unlock();
}

void touchcal_reset(void)
{
    board_lvgl_lock();
    float m[6];
    board_touch_default_matrix(m);
    board_touch_set_matrix(m);
    s_calibrated = false;
    if (cal.active) close_overlay();
    board_lvgl_unlock();
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) { nvs_erase_key(h, NVS_KEY); nvs_commit(h); nvs_close(h); }
    ESP_LOGI(TAG, "touch mapping reset to default");
}
#endif /* !TOUCHCAL_HOST_TEST */
