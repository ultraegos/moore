#include "esp_chip_info.h"
#include "esp_log.h"
#include "ble_kb.h"
#include "board.h"
#include "config.h"
#include "net.h"
#include "touchcal.h"
#include "ui.h"
#include "usb_hid.h"
#include "web.h"
#include "widgets.h"

static const char *TAG = "macropanel";

void app_main(void)
{
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    ESP_LOGI(TAG, "boot: chip rev v%d.%d", ci.revision / 100, ci.revision % 100);

    ESP_ERROR_CHECK(board_init());          /* display, touch, LVGL */
    ESP_ERROR_CHECK(storage_init());        /* NVS */
    touchcal_init();                        /* saved touch calibration */
    config_init();                          /* button layout from flash */
    { settings_t st; config_get_settings(&st); usb_hid_set_output(st.output); }
    if (usb_hid_init() != ESP_OK) ESP_LOGE(TAG, "USB HID init failed, continuing without USB");
    ui_create();
    board_start_lvgl_task();                /* the panel is usable from here on */

    widgets_init();                         /* NTP + weather / currency / stock fetcher (waits for Wi-Fi) */
    if (net_init() != ESP_OK) ESP_LOGE(TAG, "Wi-Fi not available (is the C6 co-processor responding?)");
    web_start();
    { settings_t st; config_get_settings(&st); ble_kb_init(&st); }   /* Bluetooth keyboard, after Wi-Fi is up on the same C6 link */
    ESP_LOGI(TAG, "stage 2 running; web password: %s", net_web_password());
}
