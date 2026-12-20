#include "ui.h"

#include <stdio.h>
#include <string.h>
#include "ble_kb.h"
#include "board.h"
#include "config.h"
#include "lvgl.h"
#include "net.h"
#include "usb_hid.h"
#include "widgets.h"

#define GAP  16
#define TAB_H 64

static lv_obj_t *s_grid, *s_tabs, *s_title;
static lv_obj_t *s_usb_label, *s_net_label, *s_last_label, *s_clock_label;   /* s_last_label = Bluetooth + last-button line */
static char s_last[48] = "-";
static int s_page;
void ui_rebuild_tabs_and_grid(void);

/* ----------------------------------------------------------------- orientation */
static bool portrait(void)
{
    lv_display_t *d = lv_display_get_default();
    return lv_display_get_horizontal_resolution(d) < lv_display_get_vertical_resolution(d);
}
static int cols(void) { return portrait() ? 3 : 4; }
static int rows(void) { return portrait() ? 4 : 3; }
static int header_h(void) { return portrait() ? 176 : 96; }

static lv_display_rotation_t rotation_for(uint8_t o)
{
    switch (o) {
    case ORIENT_PORTRAIT:           return LV_DISPLAY_ROTATION_0;
    case ORIENT_LANDSCAPE_FLIPPED:  return LV_DISPLAY_ROTATION_270;
    case ORIENT_PORTRAIT_FLIPPED:   return LV_DISPLAY_ROTATION_180;
    default:                        return LV_DISPLAY_ROTATION_90;
    }
}

/* make the display rotation match the saved setting; returns true when it had to change */
static bool sync_orientation(void)
{
    settings_t st;
    config_get_settings(&st);
    lv_display_rotation_t want = rotation_for(st.orientation);
    if (board_get_rotation() == want) return false;
    board_set_rotation(want);
    return true;
}

typedef struct { lv_obj_t *cap, *big, *det; btn_cfg_t cfg; } wtile_t;
static wtile_t s_wt[CFG_SLOTS];
static int s_nwt;

static uint32_t default_color(const btn_cfg_t *b)
{
    switch (b->type) {
    case BTN_MEDIA:  return 0x2b6b4f;
    case BTN_TEXT:   return 0x7a4a8f;
    case BTN_LAUNCH: return 0x8a5a2b;
    case BTN_ACTION: return 0x5a5f73;
    case BTN_WIDGET:
        switch (b->widget) {
        case WID_CLOCK:    return 0x1f6f78;
        case WID_WEATHER:  return 0x34609a;
        case WID_CURRENCY: return 0x7a6a2a;
        default:           return 0x5b3a6b;
        }
    default: return 0x2f4f8f;
    }
}

static void set_text(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t) != 0) lv_label_set_text(l, t);
}

/* ------------------------------------------------------------------ actions */
static void tile_cb(lv_event_t *e)
{
    int code = (int)(intptr_t)lv_event_get_user_data(e);
    btn_cfg_t b;
    if (!config_get_button(code >> 8, code & 0xFF, &b)) return;
    usb_macro_t m;
    if (config_button_to_macro(&b, &m)) {
        bool ok = usb_hid_post(&m);
        char buf[64];
        snprintf(s_last, sizeof(s_last), "%s%s", b.label, ok ? "" : " (busy)");
        (void)buf;
    }
}

static void do_action(int act)
{
    settings_t st;
    config_get_settings(&st);
    switch (act) {
    case ACT_ROTATE: config_set_orientation(st.orientation ^ 1); sync_orientation(); ui_rebuild_tabs_and_grid(); break;
    case ACT_FLIP:   config_set_orientation(st.orientation ^ 2); sync_orientation(); ui_rebuild_tabs_and_grid(); break;
    case ACT_PAGE_NEXT: s_page = (s_page + 1) % config_page_count(); ui_rebuild_tabs_and_grid(); break;
    case ACT_PAGE_PREV: s_page = (s_page + config_page_count() - 1) % config_page_count(); ui_rebuild_tabs_and_grid(); break;
    case ACT_DIM: {
        uint8_t cur = board_backlight_get();
        board_backlight_set(cur > 60 ? 60 : cur > 30 ? 30 : 100);
        break;
    }
    case ACT_BT_PAIR: ble_kb_start_pairing(120); snprintf(s_last, sizeof(s_last), "pairing for 2 min"); break;
    default: break;
    }
}

/* run actions outside the tapped button's own event so rebuilding the grid cannot delete it mid-callback */
static void action_async(void *arg) { do_action((int)(intptr_t)arg); }
static void action_tile_cb(lv_event_t *e) { lv_async_call(action_async, lv_event_get_user_data(e)); }

static void widget_tap_cb(lv_event_t *e)
{
    (void)e;
    widgets_refresh_now();
    snprintf(s_last, sizeof(s_last), "refreshing data");
}

/* ------------------------------------------------------------------- layout */
static bool tabs_visible(void) { return config_page_count() > 1; }

static void geometry(int32_t *tw, int32_t *th)
{
    lv_display_t *disp = lv_display_get_default();
    int32_t w = lv_display_get_horizontal_resolution(disp);
    int32_t h = lv_display_get_vertical_resolution(disp);
    int32_t avail = h - header_h() - (tabs_visible() ? TAB_H + GAP : 0);
    *tw = (w - (cols() + 1) * GAP) / cols();
    *th = (avail - (rows() + 1) * GAP) / rows();
}

static lv_obj_t *mk_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
}

static void build_grid(void)
{
    int32_t tw, th;
    geometry(&tw, &th);
    int32_t w = lv_display_get_horizontal_resolution(lv_display_get_default());
    int32_t h = lv_display_get_vertical_resolution(lv_display_get_default());
    lv_obj_set_pos(s_grid, 0, header_h());
    lv_obj_set_size(s_grid, w, h - header_h() - (tabs_visible() ? TAB_H + GAP : 0));
    lv_obj_clean(s_grid);
    s_nwt = 0;

    int shown = 0;
    for (int i = 0; i < CFG_SLOTS; i++) {
        btn_cfg_t bc;
        if (!config_get_button(s_page, i, &bc)) continue;
        shown++;
        int r = i / cols(), col = i % cols();
        lv_obj_t *b = lv_button_create(s_grid);
        lv_obj_set_size(b, tw, th);
        lv_obj_set_pos(b, GAP + col * (tw + GAP), GAP + r * (th + GAP));
        lv_obj_set_style_radius(b, 18, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(bc.color ? bc.color : default_color(&bc)), 0);
        if (bc.type == BTN_WIDGET) {
            lv_obj_add_event_cb(b, widget_tap_cb, LV_EVENT_CLICKED, NULL);
            wtile_t *wt = &s_wt[s_nwt++];
            wt->cfg = bc;
            wt->cap = mk_label(b, &lv_font_montserrat_20, 0xd5dbe8);
            wt->big = mk_label(b, &lv_font_montserrat_48, 0xffffff);
            wt->det = mk_label(b, &lv_font_montserrat_20, 0xd5dbe8);
            lv_label_set_text(wt->cap, ""); lv_label_set_text(wt->big, ""); lv_label_set_text(wt->det, "");
            lv_obj_align(wt->cap, LV_ALIGN_TOP_MID, 0, 12);
            lv_obj_align(wt->big, LV_ALIGN_CENTER, 0, 0);
            lv_obj_align(wt->det, LV_ALIGN_BOTTOM_MID, 0, -12);
        } else if (bc.type == BTN_ACTION) {
            lv_obj_add_event_cb(b, action_tile_cb, LV_EVENT_CLICKED, (void *)(intptr_t)bc.action);
            char text[52];
            if (bc.sub[0]) snprintf(text, sizeof(text), "%s\n%s", bc.label, bc.sub);
            else snprintf(text, sizeof(text), "%s", bc.label);
            lv_obj_t *l = lv_label_create(b);
            lv_label_set_text(l, text);
            lv_obj_set_style_text_font(l, &lv_font_montserrat_28, 0);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_center(l);
        } else {
            lv_obj_add_event_cb(b, tile_cb, LV_EVENT_CLICKED, (void *)(intptr_t)((s_page << 8) | i));
            char text[52];
            if (bc.sub[0]) snprintf(text, sizeof(text), "%s\n%s", bc.label, bc.sub);
            else snprintf(text, sizeof(text), "%s", bc.label);
            lv_obj_t *l = lv_label_create(b);
            lv_label_set_text(l, text);
            lv_obj_set_style_text_font(l, &lv_font_montserrat_28, 0);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_center(l);
        }
    }
    if (!shown) {
        lv_obj_t *l = mk_label(s_grid, &lv_font_montserrat_28, 0x7d8696);
        lv_label_set_text(l, "This page is empty. Add buttons in the web editor.");
        lv_obj_center(l);
    }
}

static void switch_page_async(void *arg)
{
    int p = (int)(intptr_t)arg;
    if (p < 0 || p >= config_page_count()) return;
    s_page = p;
    ui_rebuild_tabs_and_grid();
}

static void tab_cb(lv_event_t *e)
{
    lv_async_call(switch_page_async, lv_event_get_user_data(e));   /* never rebuild from inside the tapped button */
}

static void build_tabs(void)
{
    lv_obj_clean(s_tabs);
    int n = config_page_count();
    if (n <= 1) { lv_obj_add_flag(s_tabs, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_clear_flag(s_tabs, LV_OBJ_FLAG_HIDDEN);
    int32_t w = lv_display_get_horizontal_resolution(lv_display_get_default());
    int32_t tw = (w - (n + 1) * GAP) / n;
    if (tw > 230) tw = 230;
    for (int i = 0; i < n; i++) {
        char name[16];
        config_page_name(i, name, sizeof(name));
        lv_obj_t *b = lv_button_create(s_tabs);
        lv_obj_set_size(b, tw, TAB_H);
        lv_obj_set_pos(b, GAP + i * (tw + GAP), 0);
        lv_obj_set_style_radius(b, 14, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(i == s_page ? 0x3b6fd6 : 0x232a3a), 0);
        lv_obj_add_event_cb(b, tab_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, name);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_width(l, tw - 12);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_center(l);
    }
}

static void apply_header_layout(void)
{
    lv_display_t *disp = lv_display_get_default();
    int32_t w = lv_display_get_horizontal_resolution(disp);
    int32_t h = lv_display_get_vertical_resolution(disp);
    lv_obj_align(s_title, LV_ALIGN_TOP_LEFT, GAP, GAP);
    lv_obj_align(s_usb_label, LV_ALIGN_TOP_RIGHT, -GAP, GAP);
    if (portrait()) {
        lv_obj_align(s_clock_label, LV_ALIGN_TOP_LEFT, GAP, GAP + 42);
        lv_label_set_long_mode(s_net_label, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(s_net_label, w - 2 * GAP);
        lv_obj_align(s_net_label, LV_ALIGN_TOP_LEFT, GAP, GAP + 86);
        lv_obj_set_width(s_last_label, w - 2 * GAP);
        lv_obj_set_style_text_align(s_last_label, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_align(s_last_label, LV_ALIGN_TOP_LEFT, GAP, GAP + 140);
    } else {
        lv_obj_align(s_clock_label, LV_ALIGN_TOP_MID, 120, GAP);
        lv_label_set_long_mode(s_net_label, LV_LABEL_LONG_DOT);
        lv_obj_set_width(s_net_label, w - 560);
        lv_obj_align(s_net_label, LV_ALIGN_TOP_LEFT, GAP, GAP + 42);
        lv_obj_set_width(s_last_label, 520);
        lv_obj_set_style_text_align(s_last_label, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(s_last_label, LV_ALIGN_TOP_RIGHT, -GAP, GAP + 42);
    }
    lv_obj_set_size(s_tabs, w, TAB_H);
    lv_obj_set_pos(s_tabs, 0, h - TAB_H - GAP);
}

void ui_rebuild_tabs_and_grid(void)
{
    if (s_page >= config_page_count()) s_page = 0;
    apply_header_layout();
    build_tabs();
    build_grid();
}

/* ------------------------------------------------------------------- status */
static void status_timer_cb(lv_timer_t *t)
{
    (void)t;
    bool up = usb_hid_mounted();
    set_text(s_usb_label, up ? "USB: READY" : "USB: WAIT");
    lv_obj_set_style_text_color(s_usb_label,
        up ? lv_palette_main(LV_PALETTE_GREEN) : lv_palette_main(LV_PALETTE_ORANGE), 0);

    net_status_t st;
    net_get_status(&st);
    char buf[160];
    if (st.sta_connected) {
        snprintf(buf, sizeof(buf), "http://%s   user: admin   password: %s", st.ip, net_web_password());
    } else if (st.ap_active) {
        snprintf(buf, sizeof(buf), "Join Wi-Fi \"%s\" (password %s), open http://192.168.4.1  user: admin",
                 st.ap_ssid, net_web_password());
    } else if (st.have_credentials) {
        snprintf(buf, sizeof(buf), "Connecting to %s ...", st.ssid);
    } else {
        snprintf(buf, sizeof(buf), "Wi-Fi starting ...");
    }
    set_text(s_net_label, buf);

    {
        ble_status_t bs;
        ble_kb_get_status(&bs);
        char bt[40];
        if (!bs.enabled) snprintf(bt, sizeof(bt), "BT: off");
        else if (!bs.available) snprintf(bt, sizeof(bt), bs.error[0] ? "BT: unavailable" : "BT: starting");
        else if (bs.pairing) snprintf(bt, sizeof(bt), "BT: pairing %ds", bs.pairing_left_s);
        else if (bs.connected) snprintf(bt, sizeof(bt), "BT: connected");
        else if (bs.bonded) snprintf(bt, sizeof(bt), "BT: ready (%d paired)", bs.bonded);
        else snprintf(bt, sizeof(bt), "BT: not paired");
        snprintf(buf, sizeof(buf), "%s   |   Last: %s", bt, s_last);
        set_text(s_last_label, buf);
    }
    widgets_header_clock(buf, sizeof(buf));
    set_text(s_clock_label, buf);

    for (int i = 0; i < s_nwt; i++) {
        char cap[32], big[24], det[40];
        int trend;
        widgets_format(&s_wt[i].cfg, cap, sizeof(cap), big, sizeof(big), det, sizeof(det), &trend);
        set_text(s_wt[i].cap, cap);
        set_text(s_wt[i].big, big);
        set_text(s_wt[i].det, det);
        lv_obj_set_style_text_color(s_wt[i].det, lv_color_hex(trend > 0 ? 0x7dffa8 : trend < 0 ? 0xff8f8f : 0xd5dbe8), 0);
        lv_obj_align(s_wt[i].cap, LV_ALIGN_TOP_MID, 0, 12);
        lv_obj_align(s_wt[i].big, LV_ALIGN_CENTER, 0, 0);
        lv_obj_align(s_wt[i].det, LV_ALIGN_BOTTOM_MID, 0, -12);
    }
}

void ui_create(void)
{
    sync_orientation();
    lv_display_t *disp = lv_display_get_default();

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x10131a), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    (void)disp;

    s_title = mk_label(scr, &lv_font_montserrat_28, 0xffffff);
    lv_label_set_text(s_title, "Macro Panel");

    s_net_label = mk_label(scr, &lv_font_montserrat_20, 0xaab2c0);
    lv_label_set_text(s_net_label, "Wi-Fi starting ...");

    s_clock_label = mk_label(scr, &lv_font_montserrat_28, 0xe6e9ef);
    lv_label_set_text(s_clock_label, "");

    s_usb_label = mk_label(scr, &lv_font_montserrat_28, 0xffa940);
    lv_label_set_text(s_usb_label, "USB: WAIT");

    s_last_label = mk_label(scr, &lv_font_montserrat_20, 0xaab2c0);
    lv_label_set_text(s_last_label, "");

    s_grid = lv_obj_create(scr);
    lv_obj_remove_style_all(s_grid);
    lv_obj_clear_flag(s_grid, LV_OBJ_FLAG_SCROLLABLE);

    s_tabs = lv_obj_create(scr);
    lv_obj_remove_style_all(s_tabs);
    lv_obj_clear_flag(s_tabs, LV_OBJ_FLAG_SCROLLABLE);

    s_page = 0;
    ui_rebuild_tabs_and_grid();
    lv_timer_create(status_timer_cb, 1000, NULL);
    status_timer_cb(NULL);
}

void ui_reload(void)
{
    board_lvgl_lock();
    sync_orientation();                      /* the web page may have changed the orientation setting */
    ui_rebuild_tabs_and_grid();
    status_timer_cb(NULL);
    board_lvgl_unlock();
}

void ui_set_page(int page)
{
    board_lvgl_lock();
    if (page >= 0 && page < config_page_count()) { s_page = page; ui_rebuild_tabs_and_grid(); status_timer_cb(NULL); }
    board_lvgl_unlock();
}

int ui_current_page(void) { return s_page; }
