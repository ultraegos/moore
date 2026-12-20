#include "web.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"
#include "config.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "net.h"
#include "touchcal.h"
#include "ui.h"
#include "usb_hid.h"
#include "ble_kb.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "widgets.h"

static const char *TAG = "web";

extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[]   asm("_binary_index_html_end");

/* ---------------------------------------------------------------- auth */
static int b64val(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}
static size_t b64decode(const char *in, char *out, size_t outlen)
{
    size_t o = 0; int acc = 0, bits = 0;
    for (; *in && *in != '='; in++) {
        int v = b64val((unsigned char)*in);
        if (v < 0) return 0;
        acc = (acc << 6) | v; bits += 6;
        if (bits >= 8) { bits -= 8; if (o + 1 >= outlen) return 0; out[o++] = (char)((acc >> bits) & 0xFF); }
    }
    out[o] = 0;
    return o;
}

static bool authorized(httpd_req_t *req)
{
    char hdr[200];
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) != ESP_OK) return false;
    if (strncmp(hdr, "Basic ", 6) != 0) return false;
    char dec[96];
    if (!b64decode(hdr + 6, dec, sizeof(dec))) return false;
    char want[64];
    snprintf(want, sizeof(want), "admin:%s", net_web_password());
    size_t n = strlen(want);
    if (strlen(dec) != n) return false;
    unsigned diff = 0;                      /* constant-time compare */
    for (size_t i = 0; i < n; i++) diff |= (unsigned)(dec[i] ^ want[i]);
    return diff == 0;
}

static esp_err_t deny(httpd_req_t *req)
{
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"Macro Panel\"");
    return httpd_resp_send(req, "Login required (user: admin, password: shown on the panel)", HTTPD_RESP_USE_STRLEN);
}

/* -------------------------------------------------------------- helpers */
static char *read_body(httpd_req_t *req, size_t *len)
{
    size_t total = req->content_len;
    if (total == 0 || total > 32768) return NULL;
    char *buf = malloc(total + 1);
    if (!buf) return NULL;
    size_t got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, total - got);
        if (r <= 0) { free(buf); return NULL; }
        got += (size_t)r;
    }
    buf[total] = 0;
    *len = total;
    return buf;
}

static esp_err_t reply_json(httpd_req_t *req, const char *status, cJSON *obj)
{
    char *s = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t e = httpd_resp_send(req, s ? s : "{}", HTTPD_RESP_USE_STRLEN);
    free(s);
    return e;
}

static esp_err_t reply_ok(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    return reply_json(req, "200 OK", o);
}

static esp_err_t reply_err(httpd_req_t *req, const char *status, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", false);
    cJSON_AddStringToObject(o, "error", msg);
    return reply_json(req, status, o);
}

/* ------------------------------------------------------------- handlers */
static esp_err_t h_index(httpd_req_t *req)
{
    if (!authorized(req)) return deny(req);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)index_html_start, index_html_end - index_html_start);
}

static esp_err_t h_state(httpd_req_t *req)
{
    if (!authorized(req)) return deny(req);
    net_status_t st; net_get_status(&st);
    cJSON *o = cJSON_CreateObject();
    cJSON *w = cJSON_AddObjectToObject(o, "wifi");
    cJSON_AddBoolToObject(w, "connected", st.sta_connected);
    cJSON_AddStringToObject(w, "ip", st.ip);
    cJSON_AddStringToObject(w, "ssid", st.ssid);
    cJSON_AddBoolToObject(w, "hotspot", st.ap_active);
    cJSON_AddStringToObject(w, "hotspot_ssid", st.ap_ssid);
    cJSON_AddBoolToObject(o, "usb", usb_hid_mounted());
    cJSON_AddBoolToObject(o, "output_ready", usb_hid_output_ready());
    ble_status_t bs; ble_kb_get_status(&bs);
    cJSON *bt = cJSON_AddObjectToObject(o, "bt");
    cJSON_AddBoolToObject(bt, "enabled", bs.enabled);
    cJSON_AddBoolToObject(bt, "available", bs.available);
    cJSON_AddBoolToObject(bt, "advertising", bs.advertising);
    cJSON_AddBoolToObject(bt, "pairing", bs.pairing);
    cJSON_AddNumberToObject(bt, "pairing_left_s", bs.pairing_left_s);
    cJSON_AddBoolToObject(bt, "connected", bs.connected);
    cJSON_AddNumberToObject(bt, "bonded", bs.bonded);
    cJSON_AddStringToObject(bt, "peer", bs.peer);
    cJSON_AddStringToObject(bt, "error", bs.error);
    net_ip_cfg_t ic; net_get_ip_cfg(&ic);
    cJSON *ipo = cJSON_AddObjectToObject(o, "ipcfg");
    cJSON_AddBoolToObject(ipo, "static", ic.use_static);
    cJSON_AddStringToObject(ipo, "ip", ic.ip);
    cJSON_AddStringToObject(ipo, "mask", ic.mask);
    cJSON_AddStringToObject(ipo, "gateway", ic.gw);
    cJSON_AddStringToObject(ipo, "dns", ic.dns);
    cJSON_AddBoolToObject(o, "touch_calibrated", touchcal_is_calibrated());
    cJSON_AddNumberToObject(o, "page", ui_current_page());
    char *ws = widgets_status_json();
    if (ws) { cJSON *w2 = cJSON_Parse(ws); if (w2) cJSON_AddItemToObject(o, "widgets", w2); free(ws); }
    char *cfg = config_to_json();
    char *cat = config_key_catalog_json();
    if (cfg) { cJSON *c = cJSON_Parse(cfg); if (c) cJSON_AddItemToObject(o, "config", c); free(cfg); }
    if (cat) { cJSON *c = cJSON_Parse(cat); if (c) cJSON_AddItemToObject(o, "catalog", c); free(cat); }
    return reply_json(req, "200 OK", o);
}

static esp_err_t h_config_post(httpd_req_t *req)
{
    if (!authorized(req)) return deny(req);
    size_t len;
    char *body = read_body(req, &len);
    if (!body) return reply_err(req, "400 Bad Request", "empty or oversized body");
    char err[80] = "";
    esp_err_t e = config_set_json(body, len, err, sizeof(err));
    free(body);
    if (e != ESP_OK) return reply_err(req, "400 Bad Request", err[0] ? err : "rejected");
    { settings_t st; config_get_settings(&st); usb_hid_set_output(st.output); }
    ui_reload();
    ESP_LOGI(TAG, "layout updated from web");
    return reply_ok(req);
}

static esp_err_t h_wifi_post(httpd_req_t *req)
{
    if (!authorized(req)) return deny(req);
    size_t len;
    char *body = read_body(req, &len);
    if (!body) return reply_err(req, "400 Bad Request", "empty or oversized body");
    cJSON *j = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *s = j ? cJSON_GetObjectItemCaseSensitive(j, "ssid") : NULL;
    const cJSON *p = j ? cJSON_GetObjectItemCaseSensitive(j, "password") : NULL;
    esp_err_t e = ESP_ERR_INVALID_ARG;
    if (cJSON_IsString(s)) e = net_set_credentials(s->valuestring, cJSON_IsString(p) ? p->valuestring : "");
    cJSON_Delete(j);
    if (e != ESP_OK) return reply_err(req, "400 Bad Request", "invalid SSID or password");
    return reply_ok(req);
}

static esp_err_t h_press_post(httpd_req_t *req)
{
    if (!authorized(req)) return deny(req);
    size_t len;
    char *body = read_body(req, &len);
    if (!body) return reply_err(req, "400 Bad Request", "empty body");
    cJSON *j = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *i = j ? cJSON_GetObjectItemCaseSensitive(j, "index") : NULL;
    const cJSON *pg = j ? cJSON_GetObjectItemCaseSensitive(j, "page") : NULL;
    const cJSON *lb = j ? cJSON_GetObjectItemCaseSensitive(j, "label") : NULL;
    int page = cJSON_IsNumber(pg) ? pg->valueint : ui_current_page();
    int idx = cJSON_IsNumber(i) ? i->valueint : -1;
    if (idx < 0 && cJSON_IsString(lb) && !config_find_by_label(lb->valuestring, &page, &idx)) idx = -1;   /* by label, any page */
    cJSON_Delete(j);
    btn_cfg_t b;
    usb_macro_t m;
    if (idx < 0 || !config_get_button(page, idx, &b) || !config_button_to_macro(&b, &m)) return reply_err(req, "400 Bad Request", "no such button");
    if (!usb_hid_output_ready()) return reply_err(req, "409 Conflict", "no host connected (USB or Bluetooth)");
    usb_hid_post(&m);
    return reply_ok(req);
}

static esp_err_t h_page_post(httpd_req_t *req)
{
    if (!authorized(req)) return deny(req);
    size_t len;
    char *body = read_body(req, &len);
    if (!body) return reply_err(req, "400 Bad Request", "empty body");
    cJSON *j = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *pg = j ? cJSON_GetObjectItemCaseSensitive(j, "page") : NULL;
    int page = cJSON_IsNumber(pg) ? pg->valueint : -1;
    cJSON_Delete(j);
    if (page < 0 || page >= config_page_count()) return reply_err(req, "400 Bad Request", "no such page");
    ui_set_page(page);
    return reply_ok(req);
}

static esp_err_t h_refresh_post(httpd_req_t *req)
{
    if (!authorized(req)) return deny(req);
    widgets_refresh_now();
    return reply_ok(req);
}

static esp_err_t h_bt_post(httpd_req_t *req)
{
    if (!authorized(req)) return deny(req);
    size_t len;
    char *body = read_body(req, &len);
    if (!body) return reply_err(req, "400 Bad Request", "empty body");
    cJSON *j = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *a = j ? cJSON_GetObjectItemCaseSensitive(j, "action") : NULL;
    const char *act = cJSON_IsString(a) ? a->valuestring : "";
    ble_status_t bs; ble_kb_get_status(&bs);
    esp_err_t r = ESP_OK; const char *msg = "";
    if (!bs.enabled) { r = ESP_FAIL; msg = "Bluetooth is switched off in the settings (save, then restart the panel)"; }
    else if (!bs.available) { r = ESP_FAIL; msg = bs.error[0] ? bs.error : "Bluetooth is still starting"; }
    else if (!strcmp(act, "pair")) ble_kb_start_pairing(120);
    else if (!strcmp(act, "stop")) ble_kb_stop_pairing();
    else if (!strcmp(act, "forget")) ble_kb_forget_all();
    else { r = ESP_FAIL; msg = "action must be pair, stop or forget"; }
    cJSON_Delete(j);
    return r == ESP_OK ? reply_ok(req) : reply_err(req, "400 Bad Request", msg);
}

static void reboot_cb(void *arg) { esp_restart(); }

static esp_err_t h_reboot_post(httpd_req_t *req)
{
    if (!authorized(req)) return deny(req);
    static esp_timer_handle_t t;
    const esp_timer_create_args_t a = { .callback = reboot_cb, .name = "reboot" };
    if (!t) esp_timer_create(&a, &t);
    esp_timer_start_once(t, 700 * 1000);          /* let the reply go out first */
    return reply_ok(req);
}

static esp_err_t h_ip_post(httpd_req_t *req)
{
    if (!authorized(req)) return deny(req);
    size_t len;
    char *body = read_body(req, &len);
    if (!body) return reply_err(req, "400 Bad Request", "empty or oversized body");
    cJSON *j = cJSON_ParseWithLength(body, len);
    free(body);
    if (!j) return reply_err(req, "400 Bad Request", "invalid JSON");
    net_ip_cfg_t c = { 0 };
    const cJSON *m = cJSON_GetObjectItemCaseSensitive(j, "mode");
    c.use_static = cJSON_IsString(m) && !strcasecmp(m->valuestring, "static");
    const char *keys[4] = { "ip", "mask", "gateway", "dns" };
    char *dst[4] = { c.ip, c.mask, c.gw, c.dns };
    for (int k = 0; k < 4; k++) {
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, keys[k]);
        if (cJSON_IsString(v)) strlcpy(dst[k], v->valuestring, 16);
    }
    cJSON_Delete(j);
    char err[80] = "";
    if (net_set_ip_cfg(&c, err, sizeof(err)) != ESP_OK) return reply_err(req, "400 Bad Request", err[0] ? err : "rejected");
    ESP_LOGI(TAG, "IP settings changed: %s", c.use_static ? c.ip : "DHCP");
    return reply_ok(req);
}

static esp_err_t h_calibrate_post(httpd_req_t *req)
{
    if (!authorized(req)) return deny(req);
    size_t len;
    char *body = read_body(req, &len);
    if (!body) return reply_err(req, "400 Bad Request", "empty body");
    cJSON *j = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *a = j ? cJSON_GetObjectItemCaseSensitive(j, "action") : NULL;
    bool start = cJSON_IsString(a) && !strcmp(a->valuestring, "start");
    bool reset = cJSON_IsString(a) && !strcmp(a->valuestring, "reset");
    cJSON_Delete(j);
    if (start) touchcal_start();
    else if (reset) touchcal_reset();
    else return reply_err(req, "400 Bad Request", "action must be start or reset");
    return reply_ok(req);
}

esp_err_t web_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.max_uri_handlers = 14;
    cfg.lru_purge_enable = true;
    httpd_handle_t srv = NULL;
    esp_err_t e = httpd_start(&srv, &cfg);
    if (e != ESP_OK) { ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(e)); return e; }
    const httpd_uri_t routes[] = {
        { .uri = "/",           .method = HTTP_GET,  .handler = h_index },
        { .uri = "/api/state",  .method = HTTP_GET,  .handler = h_state },
        { .uri = "/api/config", .method = HTTP_POST, .handler = h_config_post },
        { .uri = "/api/wifi",   .method = HTTP_POST, .handler = h_wifi_post },
        { .uri = "/api/press",  .method = HTTP_POST, .handler = h_press_post },
        { .uri = "/api/page",   .method = HTTP_POST, .handler = h_page_post },
        { .uri = "/api/bt",     .method = HTTP_POST, .handler = h_bt_post },
        { .uri = "/api/reboot", .method = HTTP_POST, .handler = h_reboot_post },
        { .uri = "/api/refresh", .method = HTTP_POST, .handler = h_refresh_post },
        { .uri = "/api/ip",     .method = HTTP_POST, .handler = h_ip_post },
        { .uri = "/api/calibrate", .method = HTTP_POST, .handler = h_calibrate_post },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) httpd_register_uri_handler(srv, &routes[i]);
    ESP_LOGI(TAG, "web UI on port 80 (user admin)");
    return ESP_OK;
}
