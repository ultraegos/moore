#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MACRO_HOTKEY,    /* modifiers + one key */
    MACRO_CONSUMER,  /* media / system usage */
    MACRO_TEXT,      /* type ASCII text, US layout */
} macro_type_t;

typedef struct {
    macro_type_t type;
    uint8_t mods;      /* HID modifier bitmask (KEYBOARD_MODIFIER_*) */
    uint8_t key;       /* HID keycode (HID_KEY_*) */
    uint16_t usage;    /* consumer usage (HID_USAGE_CONSUMER_*) */
    char text[48];
} usb_macro_t;

esp_err_t usb_hid_init(void);
/* True once the host has enumerated and configured the device. */
bool usb_hid_mounted(void);
/* Queue a macro for the USB worker task; returns false if the queue is full. */
bool usb_hid_post(const usb_macro_t *m);

#ifdef __cplusplus
}
#endif
