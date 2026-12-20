#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MACRO_HOTKEY,    /* modifiers + one key */
    MACRO_CONSUMER,  /* media / system usage */
    MACRO_TEXT,      /* type ASCII text, US layout */
    MACRO_LAUNCH,    /* open a launcher (hotkey), wait, type a command, press Enter */
} macro_type_t;

typedef struct {
    macro_type_t type;
    uint8_t mods;      /* HID modifier bitmask (KEYBOARD_MODIFIER_*) */
    uint8_t key;       /* HID keycode (HID_KEY_*) */
    uint16_t usage;    /* consumer usage (HID_USAGE_CONSUMER_*) */
    char text[96];
    uint16_t delay_ms; /* MACRO_LAUNCH: wait after the launcher hotkey */
    bool enter;        /* MACRO_TEXT: press Enter afterwards (MACRO_LAUNCH always does) */
} usb_macro_t;

esp_err_t usb_hid_init(void);
/* Which transports receive keystrokes: OUT_AUTO (USB when plugged in, otherwise Bluetooth), OUT_USB, OUT_BLE, OUT_BOTH. */
void usb_hid_set_output(int mode);
/* True when a host can receive keystrokes right now through the selected transport(s). */
bool usb_hid_output_ready(void);
/* The HID report descriptor (keyboard + consumer control), shared with the Bluetooth keyboard. */
const uint8_t *usb_hid_report_desc(size_t *len);
/* True once the host has enumerated and configured the device. */
bool usb_hid_mounted(void);
/* Queue a macro for the USB worker task; returns false if the queue is full. */
bool usb_hid_post(const usb_macro_t *m);

#ifdef __cplusplus
}
#endif
