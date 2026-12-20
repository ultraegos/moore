#include "net.h"
#include "ipcheck.h"

#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "net";
#define NVS_NS "macro"

static net_status_t s_st;
static char s_webpw[16];
static char s_pass[65];
static int s_retry;
static bool s_inited;
static esp_timer_handle_t s_retry_timer;
static esp_netif_t *s_sta_netif;
static net_ip_cfg_t s_ipcfg;

static void nvs_get_str_safe(nvs_handle_t h, const char *key, char *buf, size_t len)
{
    size_t n = len;
    if (nvs_get_str(h, key, buf, &n) != ESP_OK) buf[0] = 0;
}

static void load_or_create_password(nvs_handle_t h)
{
    nvs_get_str_safe(h, "webpw", s_webpw, sizeof(s_webpw));
    if (strlen(s_webpw) >= 8) return;
    static const char cs[] = "abcdefghjkmnpqrstuvwxyz23456789";
    for (int i = 0; i < 10; i++) s_webpw[i] = cs[esp_random() % (sizeof(cs) - 1)];
    s_webpw[10] = 0;
    nvs_set_str(h, "webpw", s_webpw);
    nvs_commit(h);
    ESP_LOGW(TAG, "generated web password: %s", s_webpw);
}

static void apply_sta_config(void)
{
    wifi_config_t c = { 0 };
    strlcpy((char *)c.sta.ssid, s_st.ssid, sizeof(c.sta.ssid));
    strlcpy((char *)c.sta.password, s_pass, sizeof(c.sta.password));
    c.sta.threshold.authmode = s_pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    c.sta.pmf_cfg.capable = true;
    esp_wifi_set_config(WIFI_IF_STA, &c);
}

static void start_ap(bool with_sta)
{
    wifi_config_t ap = { 0 };
    uint8_t mac[6] = { 0 };
    esp_wifi_get_mac(WIFI_IF_AP, mac);
    snprintf(s_st.ap_ssid, sizeof(s_st.ap_ssid), "MacroPanel-%02X%02X", mac[4], mac[5]);
    strlcpy((char *)ap.ap.ssid, s_st.ap_ssid, sizeof(ap.ap.ssid));
    ap.ap.ssid_len = strlen(s_st.ap_ssid);
    strlcpy((char *)ap.ap.password, s_webpw, sizeof(ap.ap.password));
    ap.ap.channel = 1;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    esp_wifi_set_mode(with_sta ? WIFI_MODE_APSTA : WIFI_MODE_AP);
    esp_wifi_set_config(WIFI_IF_AP, &ap);
    s_st.ap_active = true;
    ESP_LOGW(TAG, "setup hotspot \"%s\" up (WPA2, password = web password)", s_st.ap_ssid);
}

static void apply_ip_cfg(void)
{
    if (!s_sta_netif) return;
    if (s_ipcfg.use_static) {
        esp_netif_dhcpc_stop(s_sta_netif);               /* "already stopped" is fine */
        esp_netif_ip_info_t info = { 0 };
        esp_netif_str_to_ip4(s_ipcfg.ip, &info.ip);
        esp_netif_str_to_ip4(s_ipcfg.mask, &info.netmask);
        if (s_ipcfg.gw[0]) esp_netif_str_to_ip4(s_ipcfg.gw, &info.gw);
        esp_netif_set_ip_info(s_sta_netif, &info);
        const char *dns = s_ipcfg.dns[0] ? s_ipcfg.dns : s_ipcfg.gw;
        if (dns[0]) {
            esp_netif_dns_info_t d = { 0 };
            if (esp_netif_str_to_ip4(dns, &d.ip.u_addr.ip4) == ESP_OK) {
                d.ip.type = ESP_IPADDR_TYPE_V4;
                esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &d);
            }
        }
        ESP_LOGI(TAG, "static IP %s / %s gw %s", s_ipcfg.ip, s_ipcfg.mask, s_ipcfg.gw);
    } else {
        esp_netif_dhcpc_start(s_sta_netif);              /* "already started" is fine */
    }
}

static void retry_timer_cb(void *arg)
{
    s_retry = 0;
    esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            if (s_st.have_credentials) esp_wifi_connect();
            break;
        case WIFI_EVENT_STA_CONNECTED:
            if (s_ipcfg.use_static) {                      /* no DHCP exchange, so announce the address ourselves */
                strlcpy(s_st.ip, s_ipcfg.ip, sizeof(s_st.ip));
                s_st.sta_connected = true;
                s_retry = 0;
                ESP_LOGI(TAG, "joined \"%s\", static IP %s", s_st.ssid, s_st.ip);
                if (s_st.ap_active) { esp_wifi_set_mode(WIFI_MODE_STA); s_st.ap_active = false; }
            }
            break;
        case WIFI_EVENT_STA_DISCONNECTED:
            s_st.sta_connected = false;
            s_st.ip[0] = 0;
            if (!s_st.have_credentials) break;
            if (++s_retry < 6) {
                esp_wifi_connect();
            } else {
                ESP_LOGW(TAG, "cannot join \"%s\"; opening setup hotspot, retrying in 30 s", s_st.ssid);
                if (!s_st.ap_active) start_ap(true);
                esp_timer_start_once(s_retry_timer, 30 * 1000000ULL);
            }
            break;
        case WIFI_EVENT_AP_STOP:
            s_st.ap_active = false;
            break;
        default: break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(s_st.ip, sizeof(s_st.ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_st.sta_connected = true;
        s_retry = 0;
        ESP_LOGI(TAG, "joined \"%s\", IP %s", s_st.ssid, s_st.ip);
        if (s_st.ap_active) {
            esp_wifi_set_mode(WIFI_MODE_STA);
            s_st.ap_active = false;
        }
    }
}

esp_err_t storage_init(void)
{
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        e = nvs_flash_init();
    }
    return e;
}

esp_err_t net_init(void)
{
    esp_err_t e = storage_init();
    if (e != ESP_OK) return e;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        load_or_create_password(h);
        nvs_get_str_safe(h, "wifi_ssid", s_st.ssid, sizeof(s_st.ssid));
        nvs_get_str_safe(h, "wifi_pass", s_pass, sizeof(s_pass));
        uint8_t st = 0;
        nvs_get_u8(h, "ip_static", &st);
        s_ipcfg.use_static = st != 0;
        nvs_get_str_safe(h, "ip_addr", s_ipcfg.ip, sizeof(s_ipcfg.ip));
        nvs_get_str_safe(h, "ip_mask", s_ipcfg.mask, sizeof(s_ipcfg.mask));
        nvs_get_str_safe(h, "ip_gw", s_ipcfg.gw, sizeof(s_ipcfg.gw));
        nvs_get_str_safe(h, "ip_dns", s_ipcfg.dns, sizeof(s_ipcfg.dns));
        if (s_ipcfg.use_static && !s_ipcfg.ip[0]) s_ipcfg.use_static = false;
        nvs_close(h);
    }
    s_st.have_credentials = s_st.ssid[0] != 0;

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();

    const esp_timer_create_args_t ta = { .callback = retry_timer_cb, .name = "wifi_retry" };
    esp_timer_create(&ta, &s_retry_timer);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    e = esp_wifi_init(&cfg);
    if (e != ESP_OK) { ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(e)); return e; }
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);

    apply_ip_cfg();
    if (s_st.have_credentials) {
        apply_sta_config();
        esp_wifi_set_mode(WIFI_MODE_STA);
    } else {
        start_ap(false);
    }
    e = esp_wifi_start();
    if (e != ESP_OK) { ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(e)); return e; }
    s_inited = true;
    return ESP_OK;
}

void net_get_status(net_status_t *out) { *out = s_st; }
const char *net_web_password(void) { return s_webpw; }

esp_err_t net_set_credentials(const char *ssid, const char *password)
{
    if (!ssid || !ssid[0] || strlen(ssid) > 32 || (password && strlen(password) > 64)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t e = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    nvs_set_str(h, "wifi_ssid", ssid);
    nvs_set_str(h, "wifi_pass", password ? password : "");
    e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) return e;

    strlcpy(s_st.ssid, ssid, sizeof(s_st.ssid));
    strlcpy(s_pass, password ? password : "", sizeof(s_pass));
    s_st.have_credentials = true;
    if (!s_inited) return ESP_OK;
    s_retry = 0;
    apply_sta_config();
    wifi_mode_t m;
    esp_wifi_get_mode(&m);
    if (m == WIFI_MODE_AP) esp_wifi_set_mode(WIFI_MODE_APSTA);   /* keep the hotspot up while connecting */
    esp_wifi_disconnect();
    esp_wifi_connect();
    return ESP_OK;
}

void net_get_ip_cfg(net_ip_cfg_t *out) { *out = s_ipcfg; }

esp_err_t net_set_ip_cfg(const net_ip_cfg_t *in, char *err, size_t errlen)
{
    net_ip_cfg_t c = { 0 };
    c.use_static = in->use_static;
    if (c.use_static) {
        strlcpy(c.ip, in->ip, sizeof(c.ip));
        strlcpy(c.mask, in->mask[0] ? in->mask : "255.255.255.0", sizeof(c.mask));
        strlcpy(c.gw, in->gw, sizeof(c.gw));
        strlcpy(c.dns, in->dns, sizeof(c.dns));
        if (!ipcheck_validate(c.ip, c.mask, c.gw, c.dns, err, errlen)) return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t e = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (e != ESP_OK) { snprintf(err, errlen, "flash error"); return e; }
    nvs_set_u8(h, "ip_static", c.use_static ? 1 : 0);
    nvs_set_str(h, "ip_addr", c.ip);
    nvs_set_str(h, "ip_mask", c.mask);
    nvs_set_str(h, "ip_gw", c.gw);
    nvs_set_str(h, "ip_dns", c.dns);
    e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) { snprintf(err, errlen, "flash write failed"); return e; }
    s_ipcfg = c;
    if (s_inited) {
        apply_ip_cfg();
        s_retry = 0;
        if (s_st.have_credentials) { esp_wifi_disconnect(); esp_wifi_connect(); }
    }
    return ESP_OK;
}
