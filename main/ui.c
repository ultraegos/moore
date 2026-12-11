#include "ui.h"

#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "tusb.h"
#include "usb_hid.h"

#define COLS 4
#define ROWS 3
#define GAP  16
#define HEADER_H 90

typedef struct {
    const char *label;
    usb_macro_t macro;
} tile_t;

#define HOTKEY(lbl, m, k) { lbl, { .type = MACRO_HOTKEY, .mods = (m), .key = (k) } }
#define MEDIA(lbl, u)     { lbl, { .type = MACRO_CONSUMER, .usage = (u) } }

static const tile_t s_tiles[COLS * ROWS] = {
    HOTKEY("Copy\nCtrl+C",    KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_C),
    HOTKEY("Paste\nCtrl+V",   KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_V),
    HOTKEY("Undo\nCtrl+Z",    KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_Z),
    HOTKEY("Save\nCtrl+S",    KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_S),
    HOTKEY("Desktop\nWin+D",  KEYBOARD_MODIFIER_LEFTGUI,  HID_KEY_D),
    HOTKEY("Switch\nAlt+Tab", KEYBOARD_MODIFIER_LEFTALT,  HID_KEY_TAB),
    HOTKEY("Lock\nWin+L",     KEYBOARD_MODIFIER_LEFTGUI,  HID_KEY_L),
    HOTKEY("Run\nWin+R",      KEYBOARD_MODIFIER_LEFTGUI,  HID_KEY_R),
    MEDIA ("Mute",            HID_USAGE_CONSUMER_MUTE),
    MEDIA ("Vol -",           HID_USAGE_CONSUMER_VOLUME_DECREMENT),
    MEDIA ("Vol +",           HID_USAGE_CONSUMER_VOLUME_INCREMENT),
    { "Type\nHello", { .type = MACRO_TEXT, .text = "Hello from ESP32-P4" } },
};

static lv_obj_t *s_usb_label;
static lv_obj_t *s_last_label;

static void tile_cb(lv_event_t *e)
{
    const tile_t *t = lv_event_get_user_data(e);
    bool ok = usb_hid_post(&t->macro);
    char buf[64];
    char name[24];
    strncpy(name, t->label, sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;
    for (char *p = name; *p; p++) if (*p == '\n') *p = ' ';
    snprintf(buf, sizeof(buf), "Last: %s%s", name, ok ? "" : " (queue full)");
    lv_label_set_text(s_last_label, buf);
}

static void status_timer_cb(lv_timer_t *t)
{
    (void)t;
    bool up = usb_hid_mounted();
    lv_label_set_text(s_usb_label, up ? "USB: READY" : "USB: WAIT");
    lv_obj_set_style_text_color(s_usb_label,
        up ? lv_palette_main(LV_PALETTE_GREEN) : lv_palette_main(LV_PALETTE_ORANGE), 0);
}

void ui_create(void)
{
    lv_display_t *disp = lv_display_get_default();
    int32_t w = lv_display_get_horizontal_resolution(disp);
    int32_t h = lv_display_get_vertical_resolution(disp);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x10131a), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "Macro Panel - stage 1");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, GAP, GAP);

    s_last_label = lv_label_create(scr);
    lv_label_set_text(s_last_label, "Last: -");
    lv_obj_set_style_text_font(s_last_label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_last_label, lv_color_hex(0xaab2c0), 0);
    lv_obj_align(s_last_label, LV_ALIGN_TOP_LEFT, GAP, GAP + 40);

    s_usb_label = lv_label_create(scr);
    lv_label_set_text(s_usb_label, "USB: WAIT");
    lv_obj_set_style_text_font(s_usb_label, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_usb_label, lv_palette_main(LV_PALETTE_ORANGE), 0);
    lv_obj_align(s_usb_label, LV_ALIGN_TOP_RIGHT, -GAP, GAP);

    int32_t tile_w = (w - (COLS + 1) * GAP) / COLS;
    int32_t tile_h = (h - HEADER_H - (ROWS + 1) * GAP) / ROWS;

    for (int i = 0; i < COLS * ROWS; i++) {
        int r = i / COLS, c = i % COLS;
        lv_obj_t *b = lv_button_create(scr);
        lv_obj_set_size(b, tile_w, tile_h);
        lv_obj_set_pos(b, GAP + c * (tile_w + GAP), HEADER_H + GAP + r * (tile_h + GAP));
        lv_obj_set_style_radius(b, 18, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(s_tiles[i].macro.type == MACRO_CONSUMER ? 0x2b6b4f : 0x2f4f8f), 0);
        lv_obj_add_event_cb(b, tile_cb, LV_EVENT_CLICKED, (void *)&s_tiles[i]);

        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, s_tiles[i].label);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(l);
    }

    lv_timer_create(status_timer_cb, 500, NULL);
}
