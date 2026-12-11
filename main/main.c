#include "esp_log.h"
#include "board.h"
#include "ui.h"
#include "usb_hid.h"

static const char *TAG = "macropanel";

void app_main(void)
{
    ESP_LOGI(TAG, "boot");
    ESP_ERROR_CHECK(board_init());
    if (usb_hid_init() != ESP_OK) {
        ESP_LOGE(TAG, "USB HID init failed, continuing without USB");
    }
    ui_create();
    board_start_lvgl_task();
    ESP_LOGI(TAG, "stage 1 running");
}
