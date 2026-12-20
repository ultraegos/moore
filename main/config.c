#include "config.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

static const char *TAG = "config";
#define NVS_NS "macro"

#define MOD_CTRL  0x01
#define MOD_SHIFT 0x02
#define MOD_ALT   0x04
#define MOD_GUI   0x08
#define MAX_STORED_BYTES 24000

typedef struct { char name[16]; int count; btn_cfg_t b[CFG_SLOTS]; } page_cfg_t;
typedef struct { int npages; page_cfg_t p[CFG_MAX_PAGES]; settings_t set; } layout_t;

static layout_t *s_lay;            /* the live configuration (PSRAM) */
static char s_stock_key[48];
static uint32_t s_gen = 1;
static SemaphoreHandle_t s_mtx;

/* ------------------------------------------------------------------ key names */
static const struct { const char *name; uint8_t code; } k_named[] = {
    {"Enter", 40}, {"Esc", 41}, {"Backspace", 42}, {"Tab", 43}, {"Space", 44},
    {"-", 45}, {"=", 46}, {"[", 47}, {"]", 48}, {"\\", 49}, {";", 51}, {"'", 52}, {"`", 53},
    {",", 54}, {".", 55}, {"/", 56}, {"CapsLock", 57},
    {"PrintScreen", 70}, {"ScrollLock", 71}, {"Pause", 72}, {"Insert", 73}, {"Home", 74},
    {"PageUp", 75}, {"Delete", 76}, {"End", 77}, {"PageDown", 78},
    {"Right", 79}, {"Left", 80}, {"Down", 81}, {"Up", 82}, {"NumLock", 83}, {"Menu", 101},
};
#define N_NAMED (sizeof(k_named) / sizeof(k_named[0]))
/* friendly spellings people actually type */
static const struct { const char *alias; const char *name; } k_alias[] = {
    {"return", "Enter"}, {"escape", "Esc"}, {"bksp", "Backspace"}, {"spacebar", "Space"}, {"caps", "CapsLock"},
    {"prtsc", "PrintScreen"}, {"prtscr", "PrintScreen"}, {"printscr", "PrintScreen"}, {"del", "Delete"}, {"ins", "Insert"},
    {"pgup", "PageUp"}, {"pgdn", "PageDown"}, {"pgdown", "PageDown"}, {"arrowup", "Up"}, {"arrowdown", "Down"},
    {"arrowleft", "Left"}, {"arrowright", "Right"}, {"minus", "-"}, {"plus", "="}, {"comma", ","}, {"period", "."},
};

static const struct { const char *name; uint16_t usage; } k_media[] = {
    {"mute", 0xE2}, {"vol_up", 0xE9}, {"vol_down", 0xEA}, {"play_pause", 0xCD},
    {"next", 0xB5}, {"prev", 0xB6}, {"stop", 0xB7},
    {"brightness_up", 0x6F}, {"brightness_down", 0x70},
    {"calculator", 0x192}, {"mail", 0x18A}, {"browser_home", 0x223}, {"search", 0x221},
};
#define N_MEDIA (sizeof(k_media) / sizeof(k_media[0]))

/* How to open a "run a program" prompt on the PC. Typing the command + Enter then starts it. */
static const struct { const char *id; const char *name; uint8_t mods; uint8_t key; uint16_t delay_ms; } k_launch[] = {
    {"win_run",       "Windows - Run dialog (Win+R)",        MOD_GUI, 21, 700},
    {"win_start",     "Windows - Start menu search (Win)",   MOD_GUI, 0,  1000},
    {"linux_run",     "Linux - Run dialog (Alt+F2)",         MOD_ALT, 59, 800},
    {"linux_super",   "Linux - Activities/launcher (Super)", MOD_GUI, 0,  1000},
    {"mac_spotlight", "macOS - Spotlight (Cmd+Space)",       MOD_GUI, 44, 800},
};
#define N_LAUNCH (sizeof(k_launch) / sizeof(k_launch[0]))

static const char *const k_widget_names[] = { "clock", "weather", "currency", "stock" };
static const struct { const char *id; const char *name; } k_action[ACT_COUNT] = {
    {"rotate",    "Rotate screen (landscape / portrait)"},
    {"flip",      "Flip screen upside-down"},
    {"page_next", "Next page"},
    {"page_prev", "Previous page"},
    {"dim",       "Cycle screen brightness"},
    {"bt_pair",   "Bluetooth: start pairing (2 minutes)"},
};
static const char *const k_orient_names[] = { "landscape", "portrait", "landscape_flipped", "portrait_flipped" };
static const char *const k_out_names[] = { "auto", "usb", "ble", "both" };

static int launcher_from_id(const char *id)
{
    for (size_t i = 0; id && i < N_LAUNCH; i++) if (!strcasecmp(id, k_launch[i].id)) return (int)i;
    return -1;
}

static int key_from_name(const char *n)
{
    if (!n || !*n) return 0;
    if (!n[1]) {
        char c = (char)toupper((unsigned char)n[0]);
        if (c >= 'A' && c <= 'Z') return 4 + (c - 'A');
        if (c >= '1' && c <= '9') return 30 + (c - '1');
        if (c == '0') return 39;
    }
    if ((n[0] == 'F' || n[0] == 'f') && isdigit((unsigned char)n[1])) {
        int f = atoi(n + 1);
        if (f >= 1 && f <= 12) return 57 + f;
        if (f >= 13 && f <= 24) return 104 + (f - 13);
    }
    for (size_t i = 0; i < N_NAMED; i++) if (strcasecmp(n, k_named[i].name) == 0) return k_named[i].code;
    for (size_t i = 0; i < sizeof(k_alias) / sizeof(k_alias[0]); i++)
        if (strcasecmp(n, k_alias[i].alias) == 0) return key_from_name(k_alias[i].name);
    return 0;
}

static void key_to_name(int code, char *out, size_t len)
{
    out[0] = 0;
    if (code >= 4 && code <= 29) snprintf(out, len, "%c", 'A' + (code - 4));
    else if (code >= 30 && code <= 38) snprintf(out, len, "%c", '1' + (code - 30));
    else if (code == 39) snprintf(out, len, "0");
    else if (code >= 58 && code <= 69) snprintf(out, len, "F%d", code - 57);
    else if (code >= 104 && code <= 115) snprintf(out, len, "F%d", 13 + code - 104);
    else for (size_t i = 0; i < N_NAMED; i++)
        if (k_named[i].code == code) { snprintf(out, len, "%s", k_named[i].name); break; }
}

static int media_from_name(const char *n)
{
    for (size_t i = 0; n && i < N_MEDIA; i++) if (strcasecmp(n, k_media[i].name) == 0) return k_media[i].usage;
    return 0;
}
static const char *media_to_name(int usage)
{
    for (size_t i = 0; i < N_MEDIA; i++) if (k_media[i].usage == usage) return k_media[i].name;
    return "";
}

/* ------------------------------------------------------------------- defaults */
static void set_hot(btn_cfg_t *b, const char *l, const char *s, uint8_t mods, uint8_t key)
{
    memset(b, 0, sizeof(*b));
    b->type = BTN_HOTKEY; b->mods = mods; b->key = key;
    snprintf(b->label, sizeof(b->label), "%s", l);
    snprintf(b->sub, sizeof(b->sub), "%s", s);
}
static void set_media(btn_cfg_t *b, const char *l, uint16_t usage)
{
    memset(b, 0, sizeof(*b));
    b->type = BTN_MEDIA; b->usage = usage;
    snprintf(b->label, sizeof(b->label), "%s", l);
}

static void default_settings(settings_t *s)
{
    memset(s, 0, sizeof(*s));
    snprintf(s->ntp1, sizeof(s->ntp1), "pool.ntp.org");
    snprintf(s->ntp2, sizeof(s->ntp2), "time.cloudflare.com");
    snprintf(s->tz, sizeof(s->tz), "UTC0");
    s->clock24 = true;
    s->orientation = ORIENT_LANDSCAPE;
    s->output = OUT_AUTO;
    s->ble_enabled = true;
    snprintf(s->ble_name, sizeof(s->ble_name), "Macro Panel");
}

static void load_defaults(layout_t *l)
{
    memset(l, 0, sizeof(*l));
    default_settings(&l->set);
    l->npages = 1;
    page_cfg_t *p = &l->p[0];
    snprintf(p->name, sizeof(p->name), "Main");
    p->count = 12;
    set_hot(&p->b[0], "Copy", "Ctrl+C", MOD_CTRL, 6);
    set_hot(&p->b[1], "Paste", "Ctrl+V", MOD_CTRL, 25);
    set_hot(&p->b[2], "Undo", "Ctrl+Z", MOD_CTRL, 29);
    set_hot(&p->b[3], "Save", "Ctrl+S", MOD_CTRL, 22);
    set_hot(&p->b[4], "Desktop", "Win+D", MOD_GUI, 7);
    set_hot(&p->b[5], "Switch", "Alt+Tab", MOD_ALT, 43);
    set_hot(&p->b[6], "Lock", "Win+L", MOD_GUI, 15);
    set_hot(&p->b[7], "Run", "Win+R", MOD_GUI, 21);
    set_media(&p->b[8], "Mute", 0xE2);
    set_media(&p->b[9], "Vol -", 0xEA);
    set_media(&p->b[10], "Vol +", 0xE9);
    memset(&p->b[11], 0, sizeof(p->b[11]));
    p->b[11].type = BTN_TEXT;
    snprintf(p->b[11].label, sizeof(p->b[11].label), "Type");
    snprintf(p->b[11].sub, sizeof(p->b[11].sub), "Hello");
    snprintf(p->b[11].text, sizeof(p->b[11].text), "Hello from ESP32-P4");
}

/* ---------------------------------------------------------------- JSON <-> cfg */
static void add_mods(cJSON *o, uint8_t mods)
{
    cJSON *m = cJSON_AddArrayToObject(o, "mods");
    if (mods & MOD_CTRL)  cJSON_AddItemToArray(m, cJSON_CreateString("ctrl"));
    if (mods & MOD_SHIFT) cJSON_AddItemToArray(m, cJSON_CreateString("shift"));
    if (mods & MOD_ALT)   cJSON_AddItemToArray(m, cJSON_CreateString("alt"));
    if (mods & MOD_GUI)   cJSON_AddItemToArray(m, cJSON_CreateString("gui"));
}

static cJSON *button_to_cjson(const btn_cfg_t *b)
{
    cJSON *o = cJSON_CreateObject();
    const char *ts = b->type == BTN_HOTKEY ? "hotkey" : b->type == BTN_MEDIA ? "media" : b->type == BTN_TEXT ? "text" :
                     b->type == BTN_LAUNCH ? "launch" : b->type == BTN_WIDGET ? "widget" : b->type == BTN_ACTION ? "action" : "none";
    cJSON_AddStringToObject(o, "type", ts);
    if (b->type == BTN_NONE) return o;
    cJSON_AddStringToObject(o, "label", b->label);
    cJSON_AddStringToObject(o, "sub", b->sub);
    if (b->color) { char col[10]; snprintf(col, sizeof(col), "#%06X", (unsigned)b->color); cJSON_AddStringToObject(o, "color", col); }
    switch (b->type) {
    case BTN_HOTKEY: {
        add_mods(o, b->mods);
        char kn[16]; key_to_name(b->key, kn, sizeof(kn));
        cJSON_AddStringToObject(o, "key", kn);
        break;
    }
    case BTN_MEDIA: cJSON_AddStringToObject(o, "media", media_to_name(b->usage)); break;
    case BTN_TEXT:
        cJSON_AddStringToObject(o, "text", b->text);
        cJSON_AddBoolToObject(o, "enter", b->enter);
        break;
    case BTN_LAUNCH:
        cJSON_AddStringToObject(o, "launcher", k_launch[b->launcher < N_LAUNCH ? b->launcher : 0].id);
        cJSON_AddStringToObject(o, "text", b->text);
        break;
    case BTN_ACTION:
        cJSON_AddStringToObject(o, "action", k_action[b->action < ACT_COUNT ? b->action : 0].id);
        break;
    case BTN_WIDGET:
        cJSON_AddStringToObject(o, "widget", k_widget_names[b->widget < 4 ? b->widget : 0]);
        if (b->widget == WID_CLOCK) {
            cJSON_AddStringToObject(o, "tz", b->tz);
            cJSON_AddBoolToObject(o, "h12", b->h12);
            cJSON_AddBoolToObject(o, "seconds", b->seconds);
        } else if (b->widget == WID_WEATHER) {
            cJSON_AddNumberToObject(o, "lat", b->lat);
            cJSON_AddNumberToObject(o, "lon", b->lon);
            cJSON_AddBoolToObject(o, "fahrenheit", b->fahrenheit);
        } else if (b->widget == WID_CURRENCY) {
            cJSON_AddStringToObject(o, "from", b->cur_from);
            cJSON_AddStringToObject(o, "to", b->cur_to);
            cJSON_AddNumberToObject(o, "amount", b->amount);
        } else {
            cJSON_AddStringToObject(o, "symbol", b->symbol);
        }
        break;
    default: break;
    }
    return o;
}

static cJSON *page_to_cjson(const page_cfg_t *p)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", p->name);
    cJSON *arr = cJSON_AddArrayToObject(o, "buttons");
    for (int i = 0; i < p->count; i++) cJSON_AddItemToArray(arr, button_to_cjson(&p->b[i]));
    return o;
}

static cJSON *settings_to_cjson(const settings_t *s, bool key_set)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "ntp1", s->ntp1);
    cJSON_AddStringToObject(o, "ntp2", s->ntp2);
    cJSON_AddStringToObject(o, "tz", s->tz);
    cJSON_AddBoolToObject(o, "clock24", s->clock24);
    cJSON_AddStringToObject(o, "stock_provider", s->stock_provider ? "finnhub" : "stooq");
    cJSON_AddBoolToObject(o, "stock_key_set", key_set);
    cJSON_AddStringToObject(o, "orientation", k_orient_names[s->orientation < 4 ? s->orientation : 0]);
    cJSON_AddStringToObject(o, "output", k_out_names[s->output < 4 ? s->output : 0]);
    cJSON_AddBoolToObject(o, "ble_enabled", s->ble_enabled);
    cJSON_AddStringToObject(o, "ble_name", s->ble_name);
    return o;
}

static void copy_str(char *dst, size_t dstlen, const cJSON *item)
{
    dst[0] = 0;
    if (cJSON_IsString(item) && item->valuestring) snprintf(dst, dstlen, "%s", item->valuestring);
}

static bool tz_ok(const char *s)
{
    if (strlen(s) > 47) return false;
    for (; *s; s++) if (!(isalnum((unsigned char)*s) || strchr("<>+-:,./_ ", *s))) return false;
    return true;
}
static bool host_ok(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n > 47) return false;
    for (; *s; s++) if (!(isalnum((unsigned char)*s) || *s == '.' || *s == '-')) return false;
    return true;
}

static bool parse_button(const cJSON *o, btn_cfg_t *b, int page, int idx, char *err, size_t errlen)
{
    memset(b, 0, sizeof(*b));
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(o, "type");
    const char *ts = cJSON_IsString(t) ? t->valuestring : "none";
    copy_str(b->label, sizeof(b->label), cJSON_GetObjectItemCaseSensitive(o, "label"));
    copy_str(b->sub, sizeof(b->sub), cJSON_GetObjectItemCaseSensitive(o, "sub"));
    const cJSON *col = cJSON_GetObjectItemCaseSensitive(o, "color");
    if (cJSON_IsString(col) && col->valuestring[0] == '#' && strlen(col->valuestring) == 7) b->color = (uint32_t)strtoul(col->valuestring + 1, NULL, 16) & 0xFFFFFF;
#define FAIL(...) do { snprintf(err, errlen, "page %d, button %d: ", page + 1, idx + 1); size_t o_ = strlen(err); snprintf(err + o_, errlen - o_, __VA_ARGS__); return false; } while (0)
    if (!strcmp(ts, "hotkey")) {
        b->type = BTN_HOTKEY;
        const cJSON *m;
        cJSON_ArrayForEach(m, cJSON_GetObjectItemCaseSensitive(o, "mods")) {
            if (!cJSON_IsString(m)) continue;
            if (!strcasecmp(m->valuestring, "ctrl")) b->mods |= MOD_CTRL;
            else if (!strcasecmp(m->valuestring, "shift")) b->mods |= MOD_SHIFT;
            else if (!strcasecmp(m->valuestring, "alt")) b->mods |= MOD_ALT;
            else if (!strcasecmp(m->valuestring, "gui") || !strcasecmp(m->valuestring, "win") || !strcasecmp(m->valuestring, "cmd")) b->mods |= MOD_GUI;
        }
        const cJSON *k = cJSON_GetObjectItemCaseSensitive(o, "key");
        const char *kn = cJSON_IsString(k) ? k->valuestring : "";
        int code = key_from_name(kn);
        if (!code && kn[0]) FAIL("unknown key \"%s\"", kn);
        if (!code && b->mods == 0) FAIL("choose a key (or at least one modifier)");
        b->key = (uint8_t)code;
    } else if (!strcmp(ts, "media")) {
        b->type = BTN_MEDIA;
        const cJSON *m = cJSON_GetObjectItemCaseSensitive(o, "media");
        b->usage = (uint16_t)(cJSON_IsString(m) ? media_from_name(m->valuestring) : 0);
        if (!b->usage) FAIL("choose a media action");
    } else if (!strcmp(ts, "text")) {
        b->type = BTN_TEXT;
        copy_str(b->text, sizeof(b->text), cJSON_GetObjectItemCaseSensitive(o, "text"));
        b->enter = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "enter"));
    } else if (!strcmp(ts, "launch")) {
        b->type = BTN_LAUNCH;
        const cJSON *l = cJSON_GetObjectItemCaseSensitive(o, "launcher");
        int li = cJSON_IsString(l) ? launcher_from_id(l->valuestring) : -1;
        if (li < 0) FAIL("choose how to open the program prompt");
        b->launcher = (uint8_t)li;
        copy_str(b->text, sizeof(b->text), cJSON_GetObjectItemCaseSensitive(o, "text"));
        if (!b->text[0]) FAIL("enter the program to launch");
    } else if (!strcmp(ts, "action")) {
        b->type = BTN_ACTION;
        const cJSON *a = cJSON_GetObjectItemCaseSensitive(o, "action");
        int ai = -1;
        for (int i = 0; cJSON_IsString(a) && i < ACT_COUNT; i++) if (!strcasecmp(a->valuestring, k_action[i].id)) ai = i;
        if (ai < 0) FAIL("choose a panel action");
        b->action = (uint8_t)ai;
    } else if (!strcmp(ts, "widget")) {
        b->type = BTN_WIDGET;
        const cJSON *w = cJSON_GetObjectItemCaseSensitive(o, "widget");
        int wk = -1;
        for (int i = 0; cJSON_IsString(w) && i < 4; i++) if (!strcasecmp(w->valuestring, k_widget_names[i])) wk = i;
        if (wk < 0) FAIL("choose a widget");
        b->widget = (uint8_t)wk;
        if (wk == WID_CLOCK) {
            copy_str(b->tz, sizeof(b->tz), cJSON_GetObjectItemCaseSensitive(o, "tz"));
            if (!tz_ok(b->tz)) FAIL("invalid time zone");
            b->h12 = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "h12"));
            b->seconds = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "seconds"));
        } else if (wk == WID_WEATHER) {
            const cJSON *la = cJSON_GetObjectItemCaseSensitive(o, "lat"), *lo = cJSON_GetObjectItemCaseSensitive(o, "lon");
            if (!cJSON_IsNumber(la) || !cJSON_IsNumber(lo)) FAIL("pick a location for the weather");
            if (la->valuedouble < -90 || la->valuedouble > 90 || lo->valuedouble < -180 || lo->valuedouble > 180) FAIL("latitude/longitude out of range");
            b->lat = (float)la->valuedouble; b->lon = (float)lo->valuedouble;
            b->fahrenheit = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "fahrenheit"));
        } else if (wk == WID_CURRENCY) {
            char f[8], t2[8];
            copy_str(f, sizeof(f), cJSON_GetObjectItemCaseSensitive(o, "from"));
            copy_str(t2, sizeof(t2), cJSON_GetObjectItemCaseSensitive(o, "to"));
            if (strlen(f) != 3 || strlen(t2) != 3 || !isalpha((unsigned char)f[0]) || !isalpha((unsigned char)t2[0])) FAIL("use 3-letter currency codes such as USD and EUR");
            for (int i = 0; i < 3; i++) { b->cur_from[i] = (char)toupper((unsigned char)f[i]); b->cur_to[i] = (char)toupper((unsigned char)t2[i]); }
            const cJSON *am = cJSON_GetObjectItemCaseSensitive(o, "amount");
            b->amount = cJSON_IsNumber(am) ? (float)am->valuedouble : 1.0f;
            if (!(b->amount > 0 && b->amount < 1e9)) FAIL("amount must be greater than 0");
        } else {
            copy_str(b->symbol, sizeof(b->symbol), cJSON_GetObjectItemCaseSensitive(o, "symbol"));
            if (!b->symbol[0]) FAIL("enter a stock symbol");
            for (const char *s = b->symbol; *s; s++) if (!(isalnum((unsigned char)*s) || strchr(".^-_", *s))) FAIL("invalid stock symbol");
        }
    } else {
        b->type = BTN_NONE;
        b->label[0] = b->sub[0] = 0;
        b->color = 0;
    }
#undef FAIL
    return true;
}

static bool parse_page(const cJSON *po, page_cfg_t *p, int page, char *err, size_t errlen)
{
    memset(p, 0, sizeof(*p));
    copy_str(p->name, sizeof(p->name), cJSON_GetObjectItemCaseSensitive(po, "name"));
    if (!p->name[0]) snprintf(p->name, sizeof(p->name), "Page %d", page + 1);
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(po, "buttons");
    if (!cJSON_IsArray(arr)) { snprintf(err, errlen, "page %d: missing \"buttons\" array", page + 1); return false; }
    int n = cJSON_GetArraySize(arr);
    if (n > CFG_SLOTS) { snprintf(err, errlen, "page %d: at most %d buttons per page", page + 1, CFG_SLOTS); return false; }
    int last = 0;
    for (int i = 0; i < n; i++) {
        if (!parse_button(cJSON_GetArrayItem(arr, i), &p->b[i], page, i, err, errlen)) return false;
        if (p->b[i].type != BTN_NONE) last = i + 1;
    }
    p->count = last;                      /* trailing empty slots are not stored */
    return true;
}

static bool parse_settings(const cJSON *so, settings_t *s, char *new_key, bool *clear_key, bool *has_new_key, char *err, size_t errlen)
{
    default_settings(s);
    *has_new_key = false; *clear_key = false;
    if (!cJSON_IsObject(so)) return true;
    char tmp[64];
    copy_str(tmp, sizeof(tmp), cJSON_GetObjectItemCaseSensitive(so, "ntp1"));
    if (tmp[0]) { if (!host_ok(tmp)) { snprintf(err, errlen, "invalid NTP server 1"); return false; } snprintf(s->ntp1, sizeof(s->ntp1), "%s", tmp); }
    copy_str(tmp, sizeof(tmp), cJSON_GetObjectItemCaseSensitive(so, "ntp2"));
    if (tmp[0]) { if (!host_ok(tmp)) { snprintf(err, errlen, "invalid NTP server 2"); return false; } snprintf(s->ntp2, sizeof(s->ntp2), "%s", tmp); }
    copy_str(tmp, sizeof(tmp), cJSON_GetObjectItemCaseSensitive(so, "tz"));
    if (tmp[0]) { if (!tz_ok(tmp)) { snprintf(err, errlen, "invalid time zone"); return false; } snprintf(s->tz, sizeof(s->tz), "%s", tmp); }
    const cJSON *c24 = cJSON_GetObjectItemCaseSensitive(so, "clock24");
    s->clock24 = cJSON_IsBool(c24) ? cJSON_IsTrue(c24) : true;
    const cJSON *sp = cJSON_GetObjectItemCaseSensitive(so, "stock_provider");
    s->stock_provider = (cJSON_IsString(sp) && !strcasecmp(sp->valuestring, "finnhub")) ? 1 : 0;
    copy_str(new_key, 48, cJSON_GetObjectItemCaseSensitive(so, "stock_key"));
    if (new_key[0]) {
        for (const char *k = new_key; *k; k++) if (!isalnum((unsigned char)*k)) { snprintf(err, errlen, "the API key has unexpected characters"); return false; }
        *has_new_key = true;
    }
    *clear_key = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(so, "stock_key_clear"));
    const cJSON *ori = cJSON_GetObjectItemCaseSensitive(so, "orientation");
    if (cJSON_IsString(ori)) {
        int oi = -1;
        for (int i = 0; i < 4; i++) if (!strcasecmp(ori->valuestring, k_orient_names[i])) oi = i;
        if (oi < 0) { snprintf(err, errlen, "unknown screen orientation"); return false; }
        s->orientation = (uint8_t)oi;
    }
    const cJSON *out = cJSON_GetObjectItemCaseSensitive(so, "output");
    if (cJSON_IsString(out)) {
        int oi = -1;
        for (int i = 0; i < 4; i++) if (!strcasecmp(out->valuestring, k_out_names[i])) oi = i;
        if (oi < 0) { snprintf(err, errlen, "unknown output mode"); return false; }
        s->output = (uint8_t)oi;
    }
    const cJSON *be = cJSON_GetObjectItemCaseSensitive(so, "ble_enabled");
    if (cJSON_IsBool(be)) s->ble_enabled = cJSON_IsTrue(be);
    copy_str(tmp, sizeof(tmp), cJSON_GetObjectItemCaseSensitive(so, "ble_name"));
    if (tmp[0]) {
        size_t n = strlen(tmp);
        bool good = n <= 20;
        for (size_t i = 0; i < n; i++) if (!(isalnum((unsigned char)tmp[i]) || tmp[i] == ' ' || tmp[i] == '-' || tmp[i] == '_')) good = false;
        if (!good) { snprintf(err, errlen, "Bluetooth name: up to 20 letters, digits, spaces, - or _"); return false; }
        snprintf(s->ble_name, sizeof(s->ble_name), "%.23s", tmp);
    }
    return true;
}

#define LOCK()   xSemaphoreTake(s_mtx, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_mtx)
#define LOCK_()   LOCK()
#define UNLOCK_() UNLOCK()

/* ------------------------------------------------------------------- storage */
static esp_err_t store_layout(const layout_t *l, const char *new_key, bool clear_key, bool has_new_key, char *err, size_t errlen)
{
    /* serialise everything first so a size problem is found before any flash is touched */
    char *blobs[CFG_MAX_PAGES] = { 0 };
    size_t total = 0;
    esp_err_t e = ESP_OK;
    for (int i = 0; i < l->npages; i++) {
        cJSON *j = page_to_cjson(&l->p[i]);
        blobs[i] = cJSON_PrintUnformatted(j);
        cJSON_Delete(j);
        if (!blobs[i]) { snprintf(err, errlen, "out of memory"); e = ESP_ERR_NO_MEM; goto done; }
        total += strlen(blobs[i]);
    }
    if (total > MAX_STORED_BYTES) { snprintf(err, errlen, "layout too large (%u bytes, limit %d) - shorten some texts or remove widgets", (unsigned)total, MAX_STORED_BYTES); e = ESP_ERR_INVALID_SIZE; goto done; }
    cJSON *sj = settings_to_cjson(&l->set, false);
    char *sblob = cJSON_PrintUnformatted(sj);
    cJSON_Delete(sj);
    nvs_handle_t h;
    e = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (e != ESP_OK) { snprintf(err, errlen, "flash unavailable"); free(sblob); goto done; }
    for (int i = 0; i < l->npages && e == ESP_OK; i++) {
        char key[16]; snprintf(key, sizeof(key), "pg%d", i);
        e = nvs_set_blob(h, key, blobs[i], strlen(blobs[i]));
    }
    for (int i = l->npages; i < CFG_MAX_PAGES; i++) { char key[16]; snprintf(key, sizeof(key), "pg%d", i); nvs_erase_key(h, key); }
    if (e == ESP_OK) e = nvs_set_u8(h, "pgcount", (uint8_t)l->npages);
    if (e == ESP_OK && sblob) e = nvs_set_blob(h, "settings", sblob, strlen(sblob));
    if (e == ESP_OK) { nvs_erase_key(h, "layout"); }                       /* old single-page format */
    if (e == ESP_OK && has_new_key) e = nvs_set_str(h, "stockkey", new_key);
    if (e == ESP_OK && clear_key) nvs_erase_key(h, "stockkey");
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    free(sblob);
    if (e != ESP_OK) snprintf(err, errlen, "flash write failed (%s)", esp_err_to_name(e));
done:
    for (int i = 0; i < CFG_MAX_PAGES; i++) free(blobs[i]);
    return e;
}

static bool blob_json(nvs_handle_t h, const char *key, cJSON **out)
{
    size_t len = 0;
    if (nvs_get_blob(h, key, NULL, &len) != ESP_OK || len < 2 || len > 8000) return false;
    char *buf = malloc(len + 1);
    if (!buf) return false;
    bool ok = false;
    if (nvs_get_blob(h, key, buf, &len) == ESP_OK) { buf[len] = 0; *out = cJSON_Parse(buf); ok = *out != NULL; }
    free(buf);
    return ok;
}

void config_init(void)
{
    s_mtx = xSemaphoreCreateMutex();
    s_lay = heap_caps_calloc(1, sizeof(layout_t), MALLOC_CAP_SPIRAM);
    if (!s_lay) s_lay = calloc(1, sizeof(layout_t));
    load_defaults(s_lay);

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    char err[80];
    uint8_t n = 0;
    layout_t *tmp = calloc(1, sizeof(layout_t));
    if (tmp && nvs_get_u8(h, "pgcount", &n) == ESP_OK && n >= 1 && n <= CFG_MAX_PAGES) {
        default_settings(&tmp->set);
        bool good = true;
        for (int i = 0; i < n && good; i++) {
            char key[16]; snprintf(key, sizeof(key), "pg%d", i);
            cJSON *j = NULL;
            good = blob_json(h, key, &j) && parse_page(j, &tmp->p[i], i, err, sizeof(err));
            cJSON_Delete(j);
        }
        if (good) {
            tmp->npages = n;
            cJSON *sj = NULL;
            char nk[48]; bool cl, hn;
            if (blob_json(h, "settings", &sj)) { parse_settings(sj, &tmp->set, nk, &cl, &hn, err, sizeof(err)); cJSON_Delete(sj); }
            *s_lay = *tmp;
            ESP_LOGI(TAG, "loaded %d page(s) from flash", n);
        } else ESP_LOGW(TAG, "saved layout is invalid (%s), using defaults", err);
    } else if (tmp) {
        cJSON *j = NULL;                                              /* stage-2 single-page layout */
        if (blob_json(h, "layout", &j)) {
            cJSON *wrap = cJSON_CreateObject();
            cJSON_AddItemToObject(wrap, "buttons", cJSON_DetachItemFromObjectCaseSensitive(j, "buttons"));
            default_settings(&tmp->set);
            if (parse_page(wrap, &tmp->p[0], 0, err, sizeof(err))) {
                snprintf(tmp->p[0].name, sizeof(tmp->p[0].name), "Main");
                tmp->npages = 1;
                *s_lay = *tmp;
                ESP_LOGI(TAG, "migrated the old single-page layout");
            }
            cJSON_Delete(wrap); cJSON_Delete(j);
        }
    }
    free(tmp);
    size_t kl = sizeof(s_stock_key);
    if (nvs_get_str(h, "stockkey", s_stock_key, &kl) != ESP_OK) s_stock_key[0] = 0;
    nvs_close(h);
}

void config_set_orientation(uint8_t o)
{
    if (o > 3) return;
    LOCK_();
    s_lay->set.orientation = o;
    settings_t copy = s_lay->set;
    UNLOCK_();
    cJSON *sj = settings_to_cjson(&copy, s_stock_key[0] != 0);
    char *blob = cJSON_PrintUnformatted(sj);
    cJSON_Delete(sj);
    nvs_handle_t h;
    if (blob && nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "settings", blob, strlen(blob));
        nvs_commit(h);
        nvs_close(h);
    }
    free(blob);
    s_gen++;
}

/* ---------------------------------------------------------------- accessors */

uint32_t config_generation(void) { return s_gen; }
int config_page_count(void) { LOCK(); int n = s_lay->npages; UNLOCK(); return n; }
bool config_page_name(int p, char *out, size_t n)
{
    LOCK(); bool ok = p >= 0 && p < s_lay->npages; if (ok) snprintf(out, n, "%s", s_lay->p[p].name); UNLOCK(); return ok;
}
bool config_get_button(int p, int i, btn_cfg_t *out)
{
    LOCK();
    bool ok = p >= 0 && p < s_lay->npages && i >= 0 && i < s_lay->p[p].count && s_lay->p[p].b[i].type != BTN_NONE;
    if (ok) *out = s_lay->p[p].b[i];
    UNLOCK();
    return ok;
}
void config_get_settings(settings_t *out) { LOCK(); *out = s_lay->set; UNLOCK(); }
void config_get_stock_key(char *out, size_t n) { LOCK(); snprintf(out, n, "%s", s_stock_key); UNLOCK(); }
bool config_find_by_label(const char *label, int *page, int *idx)
{
    bool found = false;
    LOCK();
    for (int p = 0; p < s_lay->npages && !found; p++)
        for (int i = 0; i < s_lay->p[p].count; i++)
            if (s_lay->p[p].b[i].type != BTN_NONE && !strcasecmp(s_lay->p[p].b[i].label, label)) { *page = p; *idx = i; found = true; break; }
    UNLOCK();
    return found;
}

/* ---------------------------------------------------------------- set / get JSON */
esp_err_t config_set_json(const char *json, size_t len, char *err, size_t errlen)
{
    err[0] = 0;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) { snprintf(err, errlen, "invalid JSON"); return ESP_ERR_INVALID_ARG; }
    layout_t *tmp = calloc(1, sizeof(layout_t));
    if (!tmp) { cJSON_Delete(root); snprintf(err, errlen, "out of memory"); return ESP_ERR_NO_MEM; }
    esp_err_t e = ESP_ERR_INVALID_ARG;
    char new_key[48] = ""; bool clear_key = false, has_new_key = false;

    const cJSON *pages = cJSON_GetObjectItemCaseSensitive(root, "pages");
    cJSON *legacy = NULL;
    if (!cJSON_IsArray(pages)) {                                       /* old format: a single list of buttons */
        const cJSON *b = cJSON_GetObjectItemCaseSensitive(root, "buttons");
        if (!cJSON_IsArray(b)) { snprintf(err, errlen, "missing \"pages\""); goto out; }
        legacy = cJSON_CreateObject();
        cJSON_AddStringToObject(legacy, "name", "Main");
        cJSON_AddItemToObject(legacy, "buttons", cJSON_Duplicate(b, 1));
        pages = cJSON_CreateArray();
        cJSON_AddItemToArray((cJSON *)pages, legacy);
    }
    int n = cJSON_GetArraySize(pages);
    if (n < 1) { snprintf(err, errlen, "at least one page is needed"); goto out; }
    if (n > CFG_MAX_PAGES) { snprintf(err, errlen, "at most %d pages", CFG_MAX_PAGES); goto out; }
    for (int i = 0; i < n; i++) if (!parse_page(cJSON_GetArrayItem(pages, i), &tmp->p[i], i, err, errlen)) goto out;
    tmp->npages = n;
    for (int i = 0; i < n; i++)
        for (int k = i + 1; k < n; k++)
            if (!strcasecmp(tmp->p[i].name, tmp->p[k].name)) { snprintf(err, errlen, "two pages are both called \"%s\"", tmp->p[i].name); goto out; }

    /* settings: keep the current ones when the request has none */
    const cJSON *so = cJSON_GetObjectItemCaseSensitive(root, "settings");
    if (cJSON_IsObject(so)) { if (!parse_settings(so, &tmp->set, new_key, &clear_key, &has_new_key, err, errlen)) goto out; }
    else { LOCK(); tmp->set = s_lay->set; UNLOCK(); }

    e = store_layout(tmp, new_key, clear_key, has_new_key, err, errlen);
    if (e != ESP_OK) goto out;
    LOCK();
    *s_lay = *tmp;
    if (has_new_key) snprintf(s_stock_key, sizeof(s_stock_key), "%s", new_key);
    if (clear_key) s_stock_key[0] = 0;
    s_gen++;
    UNLOCK();
out:
    if (legacy) cJSON_Delete((cJSON *)pages);                          /* we created the wrapper array */
    free(tmp);
    cJSON_Delete(root);
    return e;
}

char *config_to_json(void)
{
    LOCK();
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "pages");
    for (int i = 0; i < s_lay->npages; i++) cJSON_AddItemToArray(arr, page_to_cjson(&s_lay->p[i]));
    cJSON_AddItemToObject(root, "settings", settings_to_cjson(&s_lay->set, s_stock_key[0] != 0));
    UNLOCK();
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

bool config_button_to_macro(const btn_cfg_t *b, usb_macro_t *m)
{
    memset(m, 0, sizeof(*m));
    switch (b->type) {
    case BTN_HOTKEY:  m->type = MACRO_HOTKEY; m->mods = b->mods; m->key = b->key; return true;
    case BTN_MEDIA:   m->type = MACRO_CONSUMER; m->usage = b->usage; return true;
    case BTN_TEXT:    m->type = MACRO_TEXT; snprintf(m->text, sizeof(m->text), "%s", b->text); m->enter = b->enter; return true;
    case BTN_LAUNCH: {
        const int li = b->launcher < N_LAUNCH ? b->launcher : 0;
        m->type = MACRO_LAUNCH; m->mods = k_launch[li].mods; m->key = k_launch[li].key; m->delay_ms = k_launch[li].delay_ms;
        snprintf(m->text, sizeof(m->text), "%s", b->text);
        return true;
    }
    default: return false;
    }
}

char *config_key_catalog_json(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *keys = cJSON_AddArrayToObject(root, "keys");
    char n[16];
    for (int c = 4; c <= 115; c++) { key_to_name(c, n, sizeof(n)); if (n[0]) cJSON_AddItemToArray(keys, cJSON_CreateString(n)); }
    cJSON *media = cJSON_AddArrayToObject(root, "media");
    for (size_t i = 0; i < N_MEDIA; i++) cJSON_AddItemToArray(media, cJSON_CreateString(k_media[i].name));
    cJSON *la = cJSON_AddArrayToObject(root, "launchers");
    for (size_t i = 0; i < N_LAUNCH; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", k_launch[i].id);
        cJSON_AddStringToObject(o, "name", k_launch[i].name);
        cJSON_AddItemToArray(la, o);
    }
    cJSON *ac = cJSON_AddArrayToObject(root, "actions");
    for (int i = 0; i < ACT_COUNT; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", k_action[i].id);
        cJSON_AddStringToObject(o, "name", k_action[i].name);
        cJSON_AddItemToArray(ac, o);
    }
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}
