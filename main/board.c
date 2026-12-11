#include "board.h"

#include <string.h>
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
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

static const char *TAG = "board";

/* Pins for Guition JC8012P4A1C_I_W_Y */
#define PIN_LCD_RST       GPIO_NUM_27
#define PIN_LCD_LED       GPIO_NUM_23
#define PIN_LCD_LED_ALT   GPIO_NUM_26
#define PIN_TP_RST        GPIO_NUM_22
#define PIN_TP_INT        GPIO_NUM_21
#define PIN_I2C_SDA       GPIO_NUM_7
#define PIN_I2C_SCL       GPIO_NUM_8

#define MIPI_DSI_PHY_LDO_CHAN 3
#define MIPI_DSI_PHY_LDO_MV   2500

#define LVGL_BUF_LINES 80

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_touch;
static i2c_master_bus_handle_t s_i2c;
static SemaphoreHandle_t s_lvgl_mtx;
static uint8_t *s_rot_buf;

/* ---------------------------------------------------------------- backlight */
static esp_err_t backlight_init(void)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_1,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "ledc timer");

    const ledc_channel_config_t ch0 = {
        .gpio_num = PIN_LCD_LED,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_6,
        .timer_sel = LEDC_TIMER_1,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ch0), TAG, "backlight ch0");

    const ledc_channel_config_t ch1 = {
        .gpio_num = PIN_LCD_LED_ALT,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_7,
        .timer_sel = LEDC_TIMER_1,
        .duty = 0,
        .hpoint = 0,
    };
    return ledc_channel_config(&ch1);
}

void board_backlight_set(uint8_t percent)
{
    if (percent > 100) percent = 100;
    uint32_t duty = (1023 * percent) / 100;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_7, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_7);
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
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &dsi_bus), TAG, "dsi bus");

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi_cfg = JD9365_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_cfg, &io), TAG, "dbi io");

    esp_lcd_dpi_panel_config_t dpi_cfg = JD9365_800_1280_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_FMT_RGB565);
    dpi_cfg.num_fbs = 1;

    jd9365_vendor_config_t vendor_cfg = {
        .mipi_config = {
            .dsi_bus = dsi_bus,
            .dpi_config = &dpi_cfg,
            .lane_num = 2,
        },
    };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor_cfg,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_jd9365(io, &panel_cfg, &s_panel), TAG, "jd9365");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");
    /* Required: turn display output ON (0x29) after init */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "disp on");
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
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 1 },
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
    esp_lcd_panel_draw_bitmap(s_panel, a.x1, a.y1, a.x2 + 1, a.y2 + 1, px_map);
    lv_display_flush_ready(disp);
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    uint16_t x[1], y[1];
    uint8_t cnt = 0;
    if (!s_touch) { data->state = LV_INDEV_STATE_RELEASED; return; }
    esp_lcd_touch_read_data(s_touch);
    if (esp_lcd_touch_get_coordinates(s_touch, x, y, NULL, &cnt, 1) && cnt > 0) {
        data->point.x = x[0];
        data->point.y = y[0];
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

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
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);

    size_t buf_bytes = PANEL_NATIVE_W * LVGL_BUF_LINES * 2;
    void *b1 = heap_caps_aligned_alloc(128, buf_bytes, MALLOC_CAP_SPIRAM);
    void *b2 = heap_caps_aligned_alloc(128, buf_bytes, MALLOC_CAP_SPIRAM);
    s_rot_buf = heap_caps_aligned_alloc(128, buf_bytes, MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(b1 && b2 && s_rot_buf, ESP_ERR_NO_MEM, TAG, "lvgl buffers");

    lv_display_set_buffers(disp, b1, b2, buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_set_rotation(disp, BOARD_UI_ROTATION);

    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_read_cb);
    lv_indev_set_display(indev, disp);
    return ESP_OK;
}

static void test_pattern(void)
{
    uint16_t *line = heap_caps_malloc(PANEL_NATIVE_W * 2, MALLOC_CAP_DMA);
    if (!line) return;
    static const uint16_t colors[4] = { 0xF800, 0x07E0, 0x001F, 0xFFFF };
    for (int x = 0; x < PANEL_NATIVE_W; x++) line[x] = colors[x / (PANEL_NATIVE_W / 4)];
    for (int y = 0; y < PANEL_NATIVE_H; y++) {
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, PANEL_NATIVE_W, y + 1, line);
    }
    free(line);
}

esp_err_t board_init(void)
{
    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "backlight");
    board_backlight_set(100);
    ESP_LOGI(TAG, "initializing display");
    ESP_RETURN_ON_ERROR(display_init(), TAG, "display");
    ESP_LOGI(TAG, "display up, showing test pattern");
    test_pattern();
    vTaskDelay(pdMS_TO_TICKS(1500));

    ESP_LOGI(TAG, "initializing touch");
    esp_err_t terr = touch_init();
    if (terr != ESP_OK) {
        ESP_LOGE(TAG, "touch init failed (%s), continuing without touch", esp_err_to_name(terr));
        s_touch = NULL;
    }
    ESP_RETURN_ON_ERROR(lvgl_setup(), TAG, "lvgl");
    return ESP_OK;
}

void board_start_lvgl_task(void)
{
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 12288, NULL, 5, NULL, 1);
    board_backlight_set(100);
}
