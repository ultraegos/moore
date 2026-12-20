#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "usb_hid.h"

#define CFG_MAX_PAGES 8
#define CFG_SLOTS     12      /* 4 x 3 grid */

typedef enum { BTN_NONE = 0, BTN_HOTKEY, BTN_MEDIA, BTN_TEXT, BTN_LAUNCH, BTN_WIDGET, BTN_ACTION } btn_type_t;
typedef enum { ACT_ROTATE = 0, ACT_FLIP, ACT_PAGE_NEXT, ACT_PAGE_PREV, ACT_DIM, ACT_BT_PAIR, ACT_COUNT } panel_action_t;
/* screen orientation setting values */
enum { ORIENT_LANDSCAPE = 0, ORIENT_PORTRAIT = 1, ORIENT_LANDSCAPE_FLIPPED = 2, ORIENT_PORTRAIT_FLIPPED = 3 };
/* where keystrokes go */
enum { OUT_AUTO = 0, OUT_USB, OUT_BLE, OUT_BOTH };
typedef enum { WID_CLOCK = 0, WID_WEATHER, WID_CURRENCY, WID_STOCK } widget_kind_t;

typedef struct {
    btn_type_t type;
    char label[24];      /* main caption (for widgets: the caption, e.g. a city name) */
    char sub[24];        /* optional second line */
    uint32_t color;      /* 0xRRGGBB, 0 = default for the type */
    /* button actions */
    uint8_t mods;        /* HID modifier bitmask */
    uint8_t key;         /* HID keycode */
    uint16_t usage;      /* consumer usage */
    char text[96];       /* text to type, or the program/command to launch */
    uint8_t launcher;    /* BTN_LAUNCH: index into the launcher table */
    bool enter;          /* BTN_TEXT: press Enter after typing */
    /* widgets */
    uint8_t widget;      /* widget_kind_t */
    char tz[48];         /* clock: POSIX TZ string, "" = the global default */
    bool h12, seconds;   /* clock */
    float lat, lon;      /* weather */
    bool fahrenheit;     /* weather */
    char cur_from[4], cur_to[4];   /* currency */
    float amount;        /* currency */
    char symbol[16];     /* stock */
    /* panel actions */
    uint8_t action;      /* panel_action_t */
} btn_cfg_t;

typedef struct {
    char ntp1[48], ntp2[48];
    char tz[48];         /* POSIX TZ string used by the header clock and clock widgets without their own */
    bool clock24;
    uint8_t stock_provider;   /* 0 = Stooq (no key, experimental), 1 = Finnhub (free key) */
    uint8_t orientation;      /* ORIENT_* */
    uint8_t output;           /* OUT_*: auto = USB when plugged in, otherwise Bluetooth */
    bool ble_enabled;
    char ble_name[24];        /* name the PC sees when pairing */
} settings_t;

/* Loads from flash, or fills in the defaults. */
void config_init(void);
uint32_t config_generation(void);            /* changes whenever the layout or settings change */
int  config_page_count(void);
bool config_page_name(int page, char *out, size_t n);
bool config_get_button(int page, int idx, btn_cfg_t *out);   /* false if out of range or empty slot */
void config_get_settings(settings_t *out);
void config_get_stock_key(char *out, size_t n);
bool config_find_by_label(const char *label, int *page, int *idx);

/* Changes only the orientation setting and saves it (used by the on-panel rotate buttons). */
void config_set_orientation(uint8_t orientation);

/* Parses + validates JSON ({"pages":[...],"settings":{...}}, or the old {"buttons":[...]}), saves to flash and makes it
 * current. On failure err explains why and nothing changes. */
esp_err_t config_set_json(const char *json, size_t len, char *err, size_t errlen);
/* Current layout + settings as JSON (never includes the stock API key); caller free()s. */
char *config_to_json(void);
/* Converts one button to a macro for the USB worker. Returns false for BTN_NONE / BTN_WIDGET. */
bool config_button_to_macro(const btn_cfg_t *b, usb_macro_t *m);
/* Names for the web UI dropdowns, as a JSON object; caller free()s. */
char *config_key_catalog_json(void);
