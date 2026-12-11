#include "usb_hid.h"

#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tusb.h"

static const char *TAG = "usb_hid";

#define RID_KEYBOARD 1
#define RID_CONSUMER 2

static const uint8_t s_report_desc[] = {
    TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(RID_KEYBOARD)),
    TUD_HID_REPORT_DESC_CONSUMER(HID_REPORT_ID(RID_CONSUMER)),
};

#define CFG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_HID_DESC_LEN)
#define EP_HID_IN     0x81

/* Full speed: bInterval is in ms. High speed: bInterval is an exponent (4 = 1 ms). */
static const uint8_t s_fs_cfg[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, CFG_TOTAL_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_HID_DESCRIPTOR(0, 4, HID_ITF_PROTOCOL_NONE, sizeof(s_report_desc), EP_HID_IN, 16, 1),
};
static const uint8_t s_hs_cfg[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, CFG_TOTAL_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_HID_DESCRIPTOR(0, 4, HID_ITF_PROTOCOL_NONE, sizeof(s_report_desc), EP_HID_IN, 16, 4),
};

static const char *s_strings[] = {
    (char[]){0x09, 0x04},   /* 0: language = English (US) */
    "ESP Macro Panel",      /* 1: manufacturer */
    "JC8012P4A1 Macro Panel", /* 2: product */
    "000001",               /* 3: serial */
    "Macro Panel HID",      /* 4: HID interface */
};

static QueueHandle_t s_queue;

/* ---- TinyUSB HID callbacks (required by the stack) ---- */
uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    (void)instance;
    return s_report_desc;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen)
{
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)reqlen;
    return 0;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize)
{
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)bufsize;
}

/* ---- sending ---- */
static void wait_ready(void)
{
    for (int i = 0; i < 200 && !tud_hid_ready(); i++) {
        vTaskDelay(1);
    }
}

static void send_key(uint8_t mods, uint8_t key)
{
    uint8_t keys[6] = { key };
    wait_ready();
    tud_hid_keyboard_report(RID_KEYBOARD, mods, keys);
    vTaskDelay(pdMS_TO_TICKS(12));
    wait_ready();
    tud_hid_keyboard_report(RID_KEYBOARD, 0, NULL);
    vTaskDelay(pdMS_TO_TICKS(12));
}

static void send_consumer(uint16_t usage)
{
    wait_ready();
    tud_hid_report(RID_CONSUMER, &usage, sizeof(usage));
    vTaskDelay(pdMS_TO_TICKS(12));
    uint16_t zero = 0;
    wait_ready();
    tud_hid_report(RID_CONSUMER, &zero, sizeof(zero));
    vTaskDelay(pdMS_TO_TICKS(12));
}

static void send_text(const char *s)
{
    static const uint8_t conv[128][2] = { HID_ASCII_TO_KEYCODE };
    for (; *s; s++) {
        uint8_t c = (uint8_t)*s;
        if (c >= 128) continue;
        uint8_t mods = conv[c][0] ? KEYBOARD_MODIFIER_LEFTSHIFT : 0;
        uint8_t key = conv[c][1];
        if (key == 0) continue;
        send_key(mods, key);
    }
}

static void usb_worker(void *arg)
{
    usb_macro_t m;
    for (;;) {
        if (xQueueReceive(s_queue, &m, portMAX_DELAY) != pdTRUE) continue;
        if (!tud_mounted()) {
            ESP_LOGW(TAG, "host not connected, macro dropped");
            continue;
        }
        switch (m.type) {
        case MACRO_HOTKEY:   send_key(m.mods, m.key); break;
        case MACRO_CONSUMER: send_consumer(m.usage);  break;
        case MACRO_TEXT:     send_text(m.text);       break;
        }
    }
}

bool usb_hid_mounted(void)
{
    return tud_mounted();
}

bool usb_hid_post(const usb_macro_t *m)
{
    return s_queue && xQueueSend(s_queue, m, 0) == pdTRUE;
}

esp_err_t usb_hid_init(void)
{
    s_queue = xQueueCreate(8, sizeof(usb_macro_t));
    if (!s_queue) return ESP_ERR_NO_MEM;

    tinyusb_config_t cfg = TINYUSB_DEFAULT_CONFIG();
    cfg.descriptor.string = s_strings;
    cfg.descriptor.string_count = sizeof(s_strings) / sizeof(s_strings[0]);
    cfg.descriptor.full_speed_config = s_fs_cfg;
    cfg.descriptor.high_speed_config = s_hs_cfg;
    esp_err_t err = tinyusb_driver_install(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "tinyusb_driver_install failed: %s", esp_err_to_name(err));
        return err;
    }
    xTaskCreate(usb_worker, "usb_macro", 4096, NULL, 4, NULL);
    return ESP_OK;
}
