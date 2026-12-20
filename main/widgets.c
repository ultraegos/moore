#include "widgets.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net.h"
#include "widget_parse.h"

static const char *TAG = "widgets";

#define MAX_REQ 24
#define RESP_MAX 6144
#define WEATHER_EVERY_S  (15 * 60)
#define CURRENCY_EVERY_S (60 * 60)
#define STOCK_EVERY_S    (5 * 60)

typedef enum { R_WEATHER = 1, R_CURRENCY, R_STOCK } req_kind_t;

typedef struct {
    req_kind_t kind;
    char key[56];
    float lat, lon; bool fahrenheit;     /* weather */
    char from[4], to[4];                 /* currency */
    char symbol[16]; uint8_t provider;   /* stock */
    /* result */
    bool valid;
    float v1, v2;                        /* weather: temp, - | currency: rate, - | stock: price, change % */
    int i1;                              /* weather code */
    int64_t updated_us, next_us;
    int fails;
    char err[28];
} req_t;

static req_t s_req[MAX_REQ];
static int s_nreq;
static SemaphoreHandle_t s_mtx;
static uint32_t s_seen_gen;
static char s_ntp1[48], s_ntp2[48];
static bool s_sntp_on;
static volatile bool s_force;

#define LOCK()   xSemaphoreTake(s_mtx, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_mtx)

bool widgets_time_valid(void) { return time(NULL) > 1700000000; }

/* ----------------------------------------------------------------- requests */
static void make_key(req_t *r)
{
    switch (r->kind) {
    case R_WEATHER:  snprintf(r->key, sizeof(r->key), "w:%.3f,%.3f,%d", r->lat, r->lon, r->fahrenheit); break;
    case R_CURRENCY: snprintf(r->key, sizeof(r->key), "c:%s>%s", r->from, r->to); break;
    case R_STOCK:    snprintf(r->key, sizeof(r->key), "s:%d:%s", r->provider, r->symbol); break;
    }
}

static req_t *find_key(const char *key)
{
    for (int i = 0; i < s_nreq; i++) if (!strcmp(s_req[i].key, key)) return &s_req[i];
    return NULL;
}

/* Rebuild the request list from the layout, keeping results for requests that did not change. */
static void rebuild_requests(void)
{
    static req_t fresh[MAX_REQ];
    int n = 0;
    settings_t st; config_get_settings(&st);
    for (int p = 0; p < config_page_count(); p++) {
        for (int i = 0; i < CFG_SLOTS; i++) {
            btn_cfg_t b;
            if (!config_get_button(p, i, &b) || b.type != BTN_WIDGET || b.widget == WID_CLOCK) continue;
            req_t r; memset(&r, 0, sizeof(r));
            if (b.widget == WID_WEATHER) { r.kind = R_WEATHER; r.lat = b.lat; r.lon = b.lon; r.fahrenheit = b.fahrenheit; }
            else if (b.widget == WID_CURRENCY) { r.kind = R_CURRENCY; strlcpy(r.from, b.cur_from, sizeof(r.from)); strlcpy(r.to, b.cur_to, sizeof(r.to)); }
            else { r.kind = R_STOCK; r.provider = st.stock_provider; for (int k = 0; b.symbol[k] && k < 15; k++) r.symbol[k] = (char)toupper((unsigned char)b.symbol[k]); }
            make_key(&r);
            bool dup = false;
            for (int k = 0; k < n; k++) if (!strcmp(fresh[k].key, r.key)) dup = true;
            if (!dup && n < MAX_REQ) fresh[n++] = r;
        }
    }
    LOCK();
    for (int k = 0; k < n; k++) {
        req_t *old = find_key(fresh[k].key);
        if (old) fresh[k] = *old;                         /* same request as before: keep value + schedule */
    }
    memcpy(s_req, fresh, sizeof(req_t) * n);
    s_nreq = n;
    UNLOCK();
    ESP_LOGI(TAG, "%d data request(s) for widgets", n);
}

/* -------------------------------------------------------------------- HTTP */
typedef struct { char *buf; size_t len; } body_t;

static esp_err_t http_ev(esp_http_client_event_t *e)
{
    body_t *b = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b && e->data_len > 0 && b->len + e->data_len < RESP_MAX) {
        memcpy(b->buf + b->len, e->data, e->data_len);
        b->len += e->data_len;
        b->buf[b->len] = 0;
    }
    return ESP_OK;
}

static int http_get(const char *url, const char *hdr, const char *val, char *buf)
{
    body_t body = { buf, 0 };
    buf[0] = 0;
    esp_http_client_config_t cfg = {
        .url = url, .timeout_ms = 10000, .event_handler = http_ev, .user_data = &body,
        .crt_bundle_attach = esp_crt_bundle_attach, .buffer_size = 2048, .buffer_size_tx = 1024,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;
    esp_http_client_set_header(c, "User-Agent", "MacroPanel/1.0");
    if (hdr) esp_http_client_set_header(c, hdr, val);
    esp_err_t e = esp_http_client_perform(c);
    int status = e == ESP_OK ? esp_http_client_get_status_code(c) : -1;
    esp_http_client_cleanup(c);
    return status;
}

static bool fetch(req_t *r, char *buf)
{
    char url[200];
    int status;
    char key[48];
    switch (r->kind) {
    case R_WEATHER:
        snprintf(url, sizeof(url), "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f&current=temperature_2m,weather_code&temperature_unit=%s",
                 r->lat, r->lon, r->fahrenheit ? "fahrenheit" : "celsius");
        status = http_get(url, NULL, NULL, buf);
        if (status == 200 && wp_weather(buf, &r->v1, &r->i1)) return true;
        break;
    case R_CURRENCY:
        snprintf(url, sizeof(url), "https://api.frankfurter.dev/v1/latest?base=%s&symbols=%s", r->from, r->to);
        status = http_get(url, NULL, NULL, buf);
        if (status == 200 && wp_currency(buf, r->to, &r->v1)) return true;
        break;
    default:
        if (r->provider == 1) {
            config_get_stock_key(key, sizeof(key));
            if (!key[0]) { snprintf(r->err, sizeof(r->err), "no API key"); return false; }
            snprintf(url, sizeof(url), "https://finnhub.io/api/v1/quote?symbol=%s", r->symbol);
            status = http_get(url, "X-Finnhub-Token", key, buf);
            if (status == 200 && wp_finnhub(buf, &r->v1, &r->v2)) return true;
            if (status == 401 || status == 403) { snprintf(r->err, sizeof(r->err), "API key rejected"); return false; }
            if (status == 200) { snprintf(r->err, sizeof(r->err), "unknown symbol"); return false; }
        } else {
            char sym[16]; int k = 0;
            for (; r->symbol[k]; k++) sym[k] = (char)tolower((unsigned char)r->symbol[k]);
            sym[k] = 0;
            snprintf(url, sizeof(url), "https://stooq.com/q/l/?s=%s%s&f=sd2t2ohlcv&h&e=csv", sym, strchr(sym, '.') ? "" : ".us");
            status = http_get(url, NULL, NULL, buf);
            if (status == 200 && wp_stooq(buf, &r->v1, &r->v2)) return true;
            if (status == 200) { snprintf(r->err, sizeof(r->err), "no quote (try Finnhub)"); return false; }
        }
        break;
    }
    snprintf(r->err, sizeof(r->err), status < 0 ? "no connection" : status == 200 ? "bad reply" : "HTTP %d", status);
    return false;
}

/* --------------------------------------------------------------------- SNTP */
static void apply_sntp(void)
{
    settings_t st; config_get_settings(&st);
    if (s_sntp_on && !strcmp(s_ntp1, st.ntp1) && !strcmp(s_ntp2, st.ntp2)) return;
    if (s_sntp_on) esp_sntp_stop();
    strlcpy(s_ntp1, st.ntp1, sizeof(s_ntp1));
    strlcpy(s_ntp2, st.ntp2, sizeof(s_ntp2));
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, s_ntp1);
    esp_sntp_setservername(1, s_ntp2);
    esp_sntp_init();
    s_sntp_on = true;
    ESP_LOGI(TAG, "NTP servers: %s, %s", s_ntp1, s_ntp2);
}

static void time_synced_cb(struct timeval *tv) { ESP_LOGI(TAG, "time synchronised"); }

/* --------------------------------------------------------------------- task */
static int interval_s(const req_t *r)
{
    return r->kind == R_WEATHER ? WEATHER_EVERY_S : r->kind == R_CURRENCY ? CURRENCY_EVERY_S : STOCK_EVERY_S;
}

static void widgets_task(void *arg)
{
    char *buf = malloc(RESP_MAX);
    esp_sntp_set_time_sync_notification_cb(time_synced_cb);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1500));
        net_status_t ns; net_get_status(&ns);
        if (!ns.sta_connected) continue;

        uint32_t gen = config_generation();
        if (gen != s_seen_gen) { s_seen_gen = gen; rebuild_requests(); }
        apply_sntp();
        if (s_force) {
            s_force = false;
            LOCK(); for (int i = 0; i < s_nreq; i++) { s_req[i].next_us = 0; s_req[i].fails = 0; } UNLOCK();
        }
        if (!buf) continue;

        int64_t now = esp_timer_get_time();
        for (int i = 0; i < MAX_REQ; i++) {
            req_t r; bool due = false;
            LOCK();
            if (i < s_nreq && s_req[i].next_us <= now) { r = s_req[i]; due = true; }
            UNLOCK();
            if (!due) continue;
            r.err[0] = 0;
            bool ok = fetch(&r, buf);
            LOCK();
            req_t *cur = find_key(r.key);                      /* the list may have been rebuilt meanwhile */
            if (cur) {
                if (ok) { cur->v1 = r.v1; cur->v2 = r.v2; cur->i1 = r.i1; cur->valid = true; cur->updated_us = esp_timer_get_time(); cur->fails = 0; cur->err[0] = 0;
                          cur->next_us = esp_timer_get_time() + (int64_t)interval_s(cur) * 1000000; }
                else { int back = 60 << (cur->fails < 4 ? cur->fails : 4); if (back > 600) back = 600;
                       cur->fails++; strlcpy(cur->err, r.err, sizeof(cur->err)); cur->next_us = esp_timer_get_time() + (int64_t)back * 1000000; }
            }
            UNLOCK();
            ESP_LOGI(TAG, "%s -> %s%s%s", r.key, ok ? "ok" : "failed: ", ok ? "" : r.err, "");
            break;                                             /* one fetch per round keeps the task responsive */
        }
    }
}

void widgets_init(void)
{
    s_mtx = xSemaphoreCreateMutex();
    xTaskCreate(widgets_task, "widgets", 12288, NULL, 3, NULL);
}

void widgets_refresh_now(void) { s_force = true; s_seen_gen = 0; }

/* ----------------------------------------------------------------- formatting */
static void local_tm(const char *tz, struct tm *tm)
{
    setenv("TZ", tz && tz[0] ? tz : "UTC0", 1);
    tzset();
    time_t now = time(NULL);
    localtime_r(&now, tm);
}

static void default_tz(char *out, size_t n) { settings_t s; config_get_settings(&s); snprintf(out, n, "%s", s.tz); }

void widgets_header_clock(char *out, size_t n)
{
    out[0] = 0;
    if (!widgets_time_valid()) return;
    settings_t s; config_get_settings(&s);
    struct tm tm; local_tm(s.tz, &tm);
    char t[24];
    strftime(t, sizeof(t), s.clock24 ? "%H:%M" : "%I:%M %p", &tm);
    char d[24];
    strftime(d, sizeof(d), "%a %d %b", &tm);
    snprintf(out, n, "%s  %s", d, (!s.clock24 && t[0] == '0') ? t + 1 : t);
}

static const char *age_note(const req_t *r)
{
    int64_t age_s = (esp_timer_get_time() - r->updated_us) / 1000000;
    return age_s > 2 * 3600 ? "old data" : "";
}

void widgets_format(const btn_cfg_t *b, char *cap, size_t cn, char *big, size_t bn, char *det, size_t dn, int *trend)
{
    cap[0] = big[0] = det[0] = 0;
    *trend = 0;
    settings_t st; config_get_settings(&st);

    if (b->widget == WID_CLOCK) {
        char tz[48];
        if (b->tz[0]) strlcpy(tz, b->tz, sizeof(tz)); else default_tz(tz, sizeof(tz));
        snprintf(cap, cn, "%s", b->label);
        if (!widgets_time_valid()) { snprintf(big, bn, "--:--"); snprintf(det, dn, "syncing time..."); return; }
        struct tm tm; local_tm(tz, &tm);
        char t[24];
        if (b->h12) strftime(t, sizeof(t), b->seconds ? "%I:%M:%S %p" : "%I:%M %p", &tm);
        else strftime(t, sizeof(t), b->seconds ? "%H:%M:%S" : "%H:%M", &tm);
        snprintf(big, bn, "%s", (b->h12 && t[0] == '0') ? t + 1 : t);
        strftime(det, dn, "%a %d %b", &tm);
        return;
    }

    char key[56];
    req_t r; memset(&r, 0, sizeof(r)); bool have = false;
    if (b->widget == WID_WEATHER) snprintf(key, sizeof(key), "w:%.3f,%.3f,%d", b->lat, b->lon, b->fahrenheit);
    else if (b->widget == WID_CURRENCY) snprintf(key, sizeof(key), "c:%s>%s", b->cur_from, b->cur_to);
    else { char sym[16] = ""; for (int k = 0; b->symbol[k] && k < 15; k++) sym[k] = (char)toupper((unsigned char)b->symbol[k]); snprintf(key, sizeof(key), "s:%d:%s", st.stock_provider, sym); }
    LOCK();
    req_t *p = find_key(key);
    if (p) { r = *p; have = true; }
    UNLOCK();

    if (b->widget == WID_WEATHER) snprintf(cap, cn, "%s", b->label[0] ? b->label : "Weather");
    else if (b->widget == WID_CURRENCY) snprintf(cap, cn, "%s", b->label[0] ? b->label : "");
    else snprintf(cap, cn, "%s", b->label[0] ? b->label : b->symbol);
    if (b->widget == WID_CURRENCY && !cap[0]) snprintf(cap, cn, "%s to %s", b->cur_from, b->cur_to);

    if (!have || !r.valid) {
        snprintf(big, bn, "...");
        net_status_t ns; net_get_status(&ns);
        snprintf(det, dn, "%s", have && r.err[0] ? r.err : ns.sta_connected ? "loading..." : "no Wi-Fi");
        return;
    }
    if (b->widget == WID_WEATHER) {
        snprintf(big, bn, "%.0f\xC2\xB0%s", r.v1, b->fahrenheit ? "F" : "C");
        snprintf(det, dn, "%s", wp_weather_text(r.i1));
    } else if (b->widget == WID_CURRENCY) {
        char v[24]; wp_format_price(r.v1 * b->amount, v, sizeof(v));
        snprintf(big, bn, "%s", v);
        if (b->amount == 1.0f) snprintf(det, dn, "1 %s in %s", b->cur_from, b->cur_to);
        else snprintf(det, dn, "%g %s in %s", b->amount, b->cur_from, b->cur_to);
    } else {
        wp_format_price(r.v1, big, bn);
        snprintf(det, dn, "%+.2f%%", r.v2);
        *trend = r.v2 > 0.005f ? 1 : r.v2 < -0.005f ? -1 : 0;
    }
    if (age_note(&r)[0]) snprintf(det, dn, "%s", age_note(&r));
}

char *widgets_status_json(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "time_synced", widgets_time_valid());
    cJSON *arr = cJSON_AddArrayToObject(o, "requests");
    LOCK();
    for (int i = 0; i < s_nreq; i++) {
        cJSON *q = cJSON_CreateObject();
        cJSON_AddStringToObject(q, "key", s_req[i].key);
        cJSON_AddBoolToObject(q, "ok", s_req[i].valid);
        cJSON_AddStringToObject(q, "error", s_req[i].err);
        if (s_req[i].valid) cJSON_AddNumberToObject(q, "age_s", (double)((esp_timer_get_time() - s_req[i].updated_us) / 1000000));
        cJSON_AddItemToArray(arr, q);
    }
    UNLOCK();
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}
