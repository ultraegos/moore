#include "board.h"

#include <string.h>
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_ldo_regulator.h"
#include "driver/ledc.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_jd9365.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_gsl3680.h"
#include "hal/axi_icm_ll.h"
#include "jd9365_init_v2.h"

static const char *TAG = "board";

/* Pins from the JC8012P4A1 vendor BSP (profi-max/JC8012P4A1_BSP_ESP32P4) */
#define PIN_LCD_RST   GPIO_NUM_27
#define PIN_LCD_LED   GPIO_NUM_23
#define PIN_TP_RST    GPIO_NUM_22
#define PIN_TP_INT    GPIO_NUM_21
#define PIN_I2C_SDA   GPIO_NUM_7
#define PIN_I2C_SCL   GPIO_NUM_8

#define MIPI_DSI_PHY_LDO_CHAN 3
#define MIPI_DSI_PHY_LDO_MV   2500

#define LVGL_BUF_LINES 80   /* partial render buffer height, in physical lines */

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_touch;
static i2c_master_bus_handle_t s_i2c;
static SemaphoreHandle_t s_lvgl_mtx;
static uint8_t *s_rot_buf;
static lv_display_t *s_disp;
static uint8_t s_bl_pct;

/* raw -> physical touch map (see board.h). Default = what the vendor BSP does (mirror Y). */
static float s_tm[6] = { 1, 0, 0, 0, -1, PANEL_NATIVE_H - 1 };
static volatile int s_raw_x, s_raw_y;
static volatile bool s_raw_down;

/* DSI link settings. Defaults match the vendor BSP; the sweep build overrides them per boot. */
typedef struct { int lane_mbps; int dpi_mhz; } dsi_cfg_t;
static dsi_cfg_t s_cfg = { 1500, PANEL_V2 ? 70 : 60 };
#if BOARD_SWEEP
static const dsi_cfg_t k_cfgs[] = {
    { 1500, 60 }, { 1000, 60 }, { 832, 60 }, { 1200, 50 }, { 900, 45 },
    { 700, 40 },  { 600, 30 },  { 1500, 40 }, { 1000, 40 }, { 1200, 60 },
};
RTC_NOINIT_ATTR static uint32_t s_sweep_magic;
RTC_NOINIT_ATTR static uint32_t s_sweep_next;
#endif

/* ---------------------------------------------------------------- backlight */
static esp_err_t backlight_init(void)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_1,
        .freq_hz = 20000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "ledc timer");
    const ledc_channel_config_t ch = {
        .gpio_num = PIN_LCD_LED,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_6,
        .timer_sel = LEDC_TIMER_1,
        .duty = 0,
        .hpoint = 0,
    };
    return ledc_channel_config(&ch);
}

void board_backlight_set(uint8_t percent)
{
    if (percent > 100) percent = 100;
    s_bl_pct = percent;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6, (1023 * percent) / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6);
}

/* ------------------------------------------------------------------ display */
static esp_err_t display_init(void)
{
    esp_ldo_channel_handle_t ldo = NULL;
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id = MIPI_DSI_PHY_LDO_CHAN,
        .voltage_mv = MIPI_DSI_PHY_LDO_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &ldo), TAG, "mipi ldo");

    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_cfg = JD9365_PANEL_BUS_DSI_2CH_CONFIG();
    bus_cfg.lane_bit_rate_mbps = s_cfg.lane_mbps;
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &dsi_bus), TAG, "dsi bus");

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_cfg = JD9365_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_cfg, &io), TAG, "dbi io");

    esp_lcd_dpi_panel_config_t dpi_cfg = JD9365_800_1280_PANEL_60HZ_DPI_CONFIG(PANEL_RGB888 ? LCD_COLOR_FMT_RGB888 : LCD_COLOR_FMT_RGB565);
    dpi_cfg.num_fbs = 1;
    dpi_cfg.dpi_clock_freq_mhz = s_cfg.dpi_mhz;
#if PANEL_V2
    dpi_cfg.video_timing.vsync_back_porch = 10;   /* V2 panel: VBP 10 (older panel: 8) */
#endif

    jd9365_vendor_config_t vendor_cfg = {
#if PANEL_V2
        .init_cmds = jd9365_v2_init,
        .init_cmds_size = sizeof(jd9365_v2_init) / sizeof(jd9365_v2_init[0]),
#endif
        .mipi_config = {
            .dsi_bus = dsi_bus,
            .dpi_config = &dpi_cfg,
            .lane_num = 2,
        },
    };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = PANEL_BPP * 8,
        .vendor_config = &vendor_cfg,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_jd9365(io, &panel_cfg, &s_panel), TAG, "jd9365");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");
    /* The panel streams its framebuffer from PSRAM via DW-GDMA. Give those reads the top AXI priority so CPU/PSRAM
     * traffic cannot starve the display into a corrupt frame (same measure as ESPHome's mipi_dsi driver). */
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(0, 0, 15);
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(1, 0, 15);
    return ESP_OK;
}

/* -------------------------------------------------------------------- touch */
static esp_err_t touch_init(void)
{
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_i2c), TAG, "i2c bus");

    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_GSL3680_CONFIG();
    io_cfg.scl_speed_hz = 400000;
    esp_lcd_panel_io_handle_t tp_io = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(s_i2c, &io_cfg, &tp_io), TAG, "touch io");

    esp_lcd_touch_config_t tp_cfg = {
        .x_max = PANEL_NATIVE_W,
        .y_max = PANEL_NATIVE_H,
        .rst_gpio_num = PIN_TP_RST,
        .int_gpio_num = PIN_TP_INT,
        .levels = { .reset = 0, .interrupt = 0 },
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },   /* raw; orientation is handled by the affine map */
    };
    return esp_lcd_touch_new_i2c_gsl3680(tp_io, &tp_cfg, &s_touch);
}

/* --------------------------------------------------------------------- LVGL */
static uint32_t tick_cb(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    lv_display_rotation_t rot = lv_display_get_rotation(disp);
    lv_area_t a = *area;

    if (rot != LV_DISPLAY_ROTATION_0) {
        lv_color_format_t cf = lv_display_get_color_format(disp);
        lv_display_rotate_area(disp, &a);
        int32_t src_w = lv_area_get_width(area);
        int32_t src_h = lv_area_get_height(area);
        uint32_t src_stride = lv_draw_buf_width_to_stride(src_w, cf);
        uint32_t dst_stride = lv_draw_buf_width_to_stride(lv_area_get_width(&a), cf);
        lv_draw_sw_rotate(px_map, s_rot_buf, src_w, src_h, src_stride, dst_stride, rot, cf);
        px_map = s_rot_buf;
    }
    esp_err_t fe = esp_lcd_panel_draw_bitmap(s_panel, a.x1, a.y1, a.x2 + 1, a.y2 + 1, px_map);
    static int n;
    if (n < 3 || fe != ESP_OK) {
        ESP_LOGI(TAG, "flush #%d: lvgl area (%d,%d)-(%d,%d) -> panel (%d,%d)-(%d,%d) rot=%d ret=%s", n,
                 (int)area->x1, (int)area->y1, (int)area->x2, (int)area->y2,
                 (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2, (int)rot, esp_err_to_name(fe));
    }
    n++;
    lv_display_flush_ready(disp);
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    uint16_t x[1], y[1];
    uint8_t cnt = 0;
    if (!s_touch) { data->state = LV_INDEV_STATE_RELEASED; return; }
    esp_lcd_touch_read_data(s_touch);
    static bool was_down;
    static int logged;
    if (esp_lcd_touch_get_coordinates(s_touch, x, y, NULL, &cnt, 1) && cnt > 0) {
        s_raw_x = x[0];
        s_raw_y = y[0];
        s_raw_down = true;
        float fx = s_tm[0] * x[0] + s_tm[1] * y[0] + s_tm[2];
        float fy = s_tm[3] * x[0] + s_tm[4] * y[0] + s_tm[5];
        data->point.x = (int32_t)clampf(fx, 0, PANEL_NATIVE_W - 1);
        data->point.y = (int32_t)clampf(fy, 0, PANEL_NATIVE_H - 1);
        data->state = LV_INDEV_STATE_PRESSED;
        if (!was_down && logged < 80) {
            ESP_LOGI(TAG, "touch down: raw x=%u y=%u -> panel x=%d y=%d", x[0], y[0], (int)data->point.x, (int)data->point.y);
            logged++;
        }
        was_down = true;
    } else {
        s_raw_down = false;
        data->state = LV_INDEV_STATE_RELEASED;
        was_down = false;
    }
}

void board_touch_set_matrix(const float m[6]) { memcpy(s_tm, m, sizeof(s_tm)); }
void board_touch_get_matrix(float m[6]) { memcpy(m, s_tm, sizeof(s_tm)); }
void board_touch_default_matrix(float m[6])
{
    const float d[6] = { 1, 0, 0, 0, -1, PANEL_NATIVE_H - 1 };
    memcpy(m, d, sizeof(d));
}
bool board_touch_raw(int *x, int *y) { *x = s_raw_x; *y = s_raw_y; return s_raw_down; }

static void lvgl_task(void *arg)
{
    for (;;) {
        xSemaphoreTakeRecursive(s_lvgl_mtx, portMAX_DELAY);
        uint32_t wait_ms = lv_timer_handler();
        xSemaphoreGiveRecursive(s_lvgl_mtx);
        if (wait_ms < 2) wait_ms = 2;
        if (wait_ms > 30) wait_ms = 30;
        vTaskDelay(pdMS_TO_TICKS(wait_ms));
    }
}

uint8_t board_backlight_get(void) { return s_bl_pct; }
void board_set_rotation(lv_display_rotation_t r)
{
    if (s_disp && lv_display_get_rotation(s_disp) != r) lv_display_set_rotation(s_disp, r);
}
lv_display_rotation_t board_get_rotation(void) { return s_disp ? lv_display_get_rotation(s_disp) : BOARD_UI_ROTATION; }

void board_lvgl_lock(void)   { xSemaphoreTakeRecursive(s_lvgl_mtx, portMAX_DELAY); }
void board_lvgl_unlock(void) { xSemaphoreGiveRecursive(s_lvgl_mtx); }

static esp_err_t lvgl_setup(void)
{
    s_lvgl_mtx = xSemaphoreCreateRecursiveMutex();
    ESP_RETURN_ON_FALSE(s_lvgl_mtx, ESP_ERR_NO_MEM, TAG, "mutex");

    lv_init();
    lv_tick_set_cb(tick_cb);

    lv_display_t *disp = lv_display_create(PANEL_NATIVE_W, PANEL_NATIVE_H);
    ESP_RETURN_ON_FALSE(disp, ESP_ERR_NO_MEM, TAG, "display");
    lv_display_set_color_format(disp, PANEL_RGB888 ? LV_COLOR_FORMAT_RGB888 : LV_COLOR_FORMAT_RGB565);

    size_t buf_bytes = PANEL_NATIVE_W * LVGL_BUF_LINES * PANEL_BPP;
    void *b1 = heap_caps_aligned_alloc(128, buf_bytes, MALLOC_CAP_SPIRAM);
    void *b2 = heap_caps_aligned_alloc(128, buf_bytes, MALLOC_CAP_SPIRAM);
    s_rot_buf = heap_caps_aligned_alloc(128, buf_bytes, MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(b1 && b2 && s_rot_buf, ESP_ERR_NO_MEM, TAG, "lvgl buffers");

    lv_display_set_buffers(disp, b1, b2, buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_set_rotation(disp, BOARD_UI_ROTATION);
    s_disp = disp;

    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_read_cb);
    lv_indev_set_display(indev, disp);
    return ESP_OK;
}

/* ---- bring-up test patterns -------------------------------------------------
 * A: vertical stripes (identical on every line)      - drawn line by line
 * B: horizontal bands (changes line to line)         - drawn line by line
 * C: 1px vertical lines | 1px horizontal lines       - one full-frame draw from PSRAM
 * D: corner squares + diagonal (checks stride/shear) - one full-frame draw from PSRAM
 * C and D use the same path LVGL uses (PSRAM source buffer -> draw_bitmap). */
#define W PANEL_NATIVE_W
#define H PANEL_NATIVE_H
static const uint16_t C_RED = 0xF800, C_GRN = 0x07E0, C_BLU = 0x001F, C_WHT = 0xFFFF, C_BLK = 0x0000,
                      C_YEL = 0xFFE0, C_CYN = 0x07FF, C_MAG = 0xF81F;

/* Write one pixel given as RGB565 into a buffer of the active panel format. */
static inline void put_px(uint8_t *base, size_t idx, uint16_t c)
{
#if PANEL_RGB888
    uint8_t *p = base + idx * 3;
    p[0] = (c & 31) * 255 / 31;          /* B */
    p[1] = ((c >> 5) & 63) * 255 / 63;   /* G */
    p[2] = ((c >> 11) & 31) * 255 / 31;  /* R */
#else
    ((uint16_t *)base)[idx] = c;
#endif
}

static void draw_lines(uint16_t (*fn)(int x, int y))
{
    uint8_t *line = heap_caps_malloc(W * PANEL_BPP, MALLOC_CAP_DEFAULT);
    if (!line) return;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) put_px(line, x, fn(x, y));
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, W, y + 1, line);
    }
    free(line);
}
static uint16_t pat_black(int x, int y) { (void)x; (void)y; return C_BLK; }
static uint16_t pat_a(int x, int y) { static const uint16_t c[4] = { C_RED, C_GRN, C_BLU, C_WHT }; return c[x / (W / 4)]; }
static uint16_t pat_b(int x, int y) { static const uint16_t c[8] = { C_RED, C_GRN, C_BLU, C_WHT, C_BLK, C_YEL, C_CYN, C_MAG }; return c[y / (H / 8)]; }

static void draw_full(const char *name, uint8_t *buf)
{
    esp_err_t e = esp_lcd_panel_draw_bitmap(s_panel, 0, 0, W, H, buf);
    ESP_LOGI(TAG, "pattern %s: full-frame draw_bitmap -> %s", name, esp_err_to_name(e));
}

static void test_pattern(void)
{
    ESP_LOGI(TAG, "pattern A: vertical stripes R G B W");
    draw_lines(pat_a);
    vTaskDelay(pdMS_TO_TICKS(2500));
    ESP_LOGI(TAG, "pattern B: horizontal bands R G B W K Y C M (top to bottom)");
    draw_lines(pat_b);
    vTaskDelay(pdMS_TO_TICKS(2500));

    uint8_t *full = heap_caps_aligned_alloc(128, (size_t)W * H * PANEL_BPP, MALLOC_CAP_SPIRAM);
    if (!full) { ESP_LOGE(TAG, "no PSRAM for full-frame test"); return; }

    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            put_px(full, y * W + x, (x < W / 2) ? ((x & 1) ? C_BLK : C_WHT) : ((y & 1) ? C_BLK : C_WHT));
    ESP_LOGI(TAG, "pattern C: left half 1px vertical lines, right half 1px horizontal lines");
    draw_full("C", full);
    vTaskDelay(pdMS_TO_TICKS(2500));

    for (int i = 0; i < W * H; i++) put_px(full, i, 0x0010); /* dark blue */
    for (int y = 0; y < 120; y++)
        for (int x = 0; x < 120; x++) {
            put_px(full, y * W + x, C_WHT);                         /* top-left: white  */
            put_px(full, y * W + (W - 1 - x), C_RED);               /* top-right: red   */
            put_px(full, (H - 1 - y) * W + x, C_GRN);               /* bottom-left: green */
            put_px(full, (H - 1 - y) * W + (W - 1 - x), C_YEL);     /* bottom-right: yellow */
        }
    for (int y = 0; y < H; y++) {
        int dx = y * W / H;
        for (int k = 0; k < 4 && dx + k < W; k++) put_px(full, y * W + dx + k, C_WHT); /* diagonal */
    }
    ESP_LOGI(TAG, "pattern D: corner squares W(top-left) R(top-right) G(bottom-left) Y(bottom-right) + diagonal");
    draw_full("D", full);
    vTaskDelay(pdMS_TO_TICKS(3500));
    free(full);
}

esp_err_t board_init(void)
{
    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "backlight");
    /* On immediately: if display init later fails, an uninitialized panel shows white/grey, not black. */
    board_backlight_set(100);
    ESP_LOGI(TAG, "PSRAM total: %u bytes, internal free: %u bytes",
             (unsigned)heap_caps_get_total_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
#if BOARD_SWEEP
    if (s_sweep_magic != 0xC0FFEE11u) { s_sweep_magic = 0xC0FFEE11u; s_sweep_next = 0; }
    const size_t ncfg = sizeof(k_cfgs) / sizeof(k_cfgs[0]);
    uint32_t cfg_idx = s_sweep_next % ncfg;
    s_sweep_next = cfg_idx + 1;   /* advance first, so a crash in this config still moves on */
    s_cfg = k_cfgs[cfg_idx];
    ESP_LOGW(TAG, "=== SWEEP config %u of %u: DSI lane %d Mbps, DPI clock %d MHz ===",
             (unsigned)(cfg_idx + 1), (unsigned)ncfg, s_cfg.lane_mbps, s_cfg.dpi_mhz);
#endif
    ESP_LOGI(TAG, "initializing display: panel %s, pixel format %s", PANEL_V2 ? "V2 (batch 2624+)" : "original", PANEL_RGB888 ? "RGB888 (24 bpp)" : "RGB565 (16 bpp)");
    ESP_RETURN_ON_ERROR(display_init(), TAG, "display");
#if BOARD_TEST_PATTERNS || BOARD_SWEEP
    ESP_LOGI(TAG, "display up, showing test patterns");
    test_pattern();
#else
    ESP_LOGI(TAG, "display up");
    draw_lines(pat_black);   /* start from a clean black screen */
#endif
#if BOARD_SWEEP
    ESP_LOGW(TAG, "=== SWEEP config %u done, restarting for the next one ===", (unsigned)(cfg_idx + 1));
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
#endif
    board_backlight_set(100);

    ESP_LOGI(TAG, "initializing touch");
    esp_err_t terr = touch_init();
    if (terr != ESP_OK) {
        ESP_LOGE(TAG, "touch init failed (%s), continuing without touch", esp_err_to_name(terr));
        s_touch = NULL;
    }
    ESP_RETURN_ON_ERROR(lvgl_setup(), TAG, "lvgl");
    return ESP_OK;
}

/* Called by main after the UI exists, so the panel is not shown blank. */
void board_start_lvgl_task(void)
{
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 12288, NULL, 5, NULL, 1);
    board_backlight_set(100);
}
