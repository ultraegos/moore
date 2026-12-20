#include "ble_kb.h"

#include <stdio.h>
#include <string.h>
#include "esp_check.h"
#include "esp_hid_common.h"
#include "esp_hidd.h"
#include "esp_hosted_bt_host_stack.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "store/config/ble_store_config.h"
#include "usb_hid.h"

static const char *TAG = "ble_kb";
void ble_store_config_init(void);          /* NimBLE NVS-backed bond storage (declared by the examples the same way) */

#define MAX_BONDS 8
#define APPEARANCE_KEYBOARD 0x03C1
#define RID_KEYBOARD 1
#define RID_CONSUMER 2

static ble_status_t s;
static esp_hidd_dev_t *s_dev;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint8_t s_own_addr_type;
static bool s_synced;
static int64_t s_pair_until_us;
static ble_addr_t s_snap[MAX_BONDS];       /* who was already paired when the link came up */
static int s_snap_n;
static char s_name[24] = "Macro Panel";
static esp_timer_handle_t s_pair_timer, s_link_timer;
static bool s_link_ok;
static esp_hid_raw_report_map_t s_maps[1];

static bool pairing_open(void) { return esp_timer_get_time() < s_pair_until_us; }

static void refresh_bonds(void)
{
    ble_addr_t a[MAX_BONDS];
    int n = 0;
    if (ble_store_util_bonded_peers(a, &n, MAX_BONDS) != 0) n = 0;
    s.bonded = n;
}

static void snapshot_bonds(void)
{
    s_snap_n = 0;
    if (ble_store_util_bonded_peers(s_snap, &s_snap_n, MAX_BONDS) != 0) s_snap_n = 0;
}

static bool in_snapshot(const ble_addr_t *a)
{
    for (int i = 0; i < s_snap_n; i++)
        if (s_snap[i].type == a->type && !memcmp(s_snap[i].val, a->val, 6)) return true;
    return false;
}

static void set_pairing_security(bool open)
{
    /* Just-Works needs MITM off. Outside the pairing window MITM is demanded, which a no-IO device cannot satisfy,
     * so the stack refuses new pairings from strangers. Bonded hosts reconnect with their stored keys. */
    ble_hs_cfg.sm_mitm = open ? 0 : 1;
}

static int gap_event(struct ble_gap_event *ev, void *arg);

static void adv_start(void)
{
    if (!s_synced || !s.enabled || s_conn != BLE_HS_CONN_HANDLE_NONE) return;
    refresh_bonds();
    bool window = pairing_open();
    if (!ble_policy_should_advertise(window, s.bonded)) { s.advertising = false; return; }
    if (ble_gap_adv_active()) ble_gap_adv_stop();

    struct ble_hs_adv_fields f = { 0 };
    f.flags = BLE_HS_ADV_F_BREDR_UNSUP | (window ? BLE_HS_ADV_F_DISC_GEN : 0);
    f.appearance = APPEARANCE_KEYBOARD; f.appearance_is_present = 1;
    static ble_uuid16_t hid_uuid = BLE_UUID16_INIT(0x1812);
    f.uuids16 = &hid_uuid; f.num_uuids16 = 1; f.uuids16_is_complete = 1;
    struct ble_hs_adv_fields r = { 0 };
    r.name = (uint8_t *)s_name; r.name_len = strlen(s_name); r.name_is_complete = 1;
    if (ble_gap_adv_set_fields(&f) != 0 || ble_gap_adv_rsp_set_fields(&r) != 0) { ESP_LOGE(TAG, "cannot set advertising data"); return; }

    struct ble_gap_adv_params p = { 0 };
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = window ? BLE_GAP_DISC_MODE_GEN : BLE_GAP_DISC_MODE_NON;
    p.itvl_min = BLE_GAP_ADV_ITVL_MS(30);
    p.itvl_max = BLE_GAP_ADV_ITVL_MS(50);
    int rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    s.advertising = rc == 0;
    if (rc) ESP_LOGE(TAG, "advertising failed (%d)", rc);
    else ESP_LOGI(TAG, "advertising: %s", window ? "pairing window (discoverable)" : "reconnect to paired hosts");
}

static void close_window(void)
{
    s_pair_until_us = 0;
    s.pairing = false;
    set_pairing_security(false);
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) {
        if (ble_gap_adv_active()) ble_gap_adv_stop();
        s.advertising = false;
        adv_start();                                   /* back to reconnect-only advertising, or off */
    }
}

static void pair_timer_cb(void *arg) { ESP_LOGI(TAG, "pairing window closed"); close_window(); }

static void link_timer_cb(void *arg)
{
    if (s_conn != BLE_HS_CONN_HANDLE_NONE && !s_link_ok) {
        ESP_LOGW(TAG, "link was not secured in time, dropping it");
        ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    }
}

static void check_link(uint16_t conn)
{
    struct ble_gap_conn_desc d;
    if (ble_gap_conn_find(conn, &d) != 0) return;
    bool was_bonded = in_snapshot(&d.peer_id_addr);
    if (ble_policy_link_allowed(d.sec_state.encrypted, was_bonded, pairing_open())) {
        s_link_ok = true;
        refresh_bonds();
        snprintf(s.peer, sizeof(s.peer), "%02X:%02X:%02X:%02X:%02X:%02X", d.peer_id_addr.val[5], d.peer_id_addr.val[4],
                 d.peer_id_addr.val[3], d.peer_id_addr.val[2], d.peer_id_addr.val[1], d.peer_id_addr.val[0]);
        ESP_LOGI(TAG, "%s %s", was_bonded ? "paired host connected:" : "NEW host paired:", s.peer);
        if (!was_bonded) {                             /* pairing done: close the window right away */
            esp_timer_stop(s_pair_timer);
            close_window();
        }
    } else {
        ESP_LOGW(TAG, "refusing an unpaired host outside the pairing window");
        if (!was_bonded) ble_store_util_delete_peer(&d.peer_id_addr);
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    }
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn = ev->connect.conn_handle;
            s_link_ok = false;
            s.advertising = false;
            snapshot_bonds();
            esp_timer_start_once(s_link_timer, 15 * 1000000ULL);
            if (pairing_open()) ble_gap_security_initiate(s_conn);       /* nudge hosts that do not start pairing themselves */
        } else {
            s_conn = BLE_HS_CONN_HANDLE_NONE;
            adv_start();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_link_ok = false;
        s.peer[0] = 0;
        refresh_bonds();
        ESP_LOGI(TAG, "disconnected");
        adv_start();
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        if (ev->enc_change.status == 0) check_link(ev->enc_change.conn_handle);
        else { ESP_LOGW(TAG, "encryption failed (%d)", ev->enc_change.status); ble_gap_terminate(ev->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM); }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        struct ble_gap_conn_desc d;
        if (pairing_open() && ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) {
            ble_store_util_delete_peer(&d.peer_id_addr);             /* the user re-pairs a known host: replace its old keys */
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
        return BLE_GAP_REPEAT_PAIRING_IGNORE;
    }
    case BLE_GAP_EVENT_ADV_COMPLETE:
        s.advertising = false;
        adv_start();
        break;
    default: break;
    }
    return 0;
}

static void on_sync(void)
{
    if (ble_hs_util_ensure_addr(0) != 0 || ble_hs_id_infer_auto(0, &s_own_addr_type) != 0) { snprintf(s.error, sizeof(s.error), "no Bluetooth address"); return; }
    s_synced = true;
    refresh_bonds();
    ESP_LOGI(TAG, "Bluetooth ready, %d paired host(s)", s.bonded);
    adv_start();
}
static void on_reset(int reason) { s_synced = false; s.advertising = false; ESP_LOGW(TAG, "host reset (%d)", reason); }

static void host_task(void *p)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void hid_cb(void *handler_args, esp_event_base_t base, int32_t id, void *event_data)
{
    if (id == ESP_HIDD_START_EVENT) ESP_LOGI(TAG, "HID service started");
}

static void init_task(void *arg)
{
    esp_hosted_bt_host_stack_cfg_t cfg = ESP_HOSTED_BT_HOST_STACK_CONFIG_DEFAULT();
    esp_err_t e = esp_hosted_bt_host_stack_setup(&cfg);
    if (e != ESP_OK) {
        snprintf(s.error, sizeof(s.error), "C6 did not start Bluetooth (%s)", esp_err_to_name(e));
        ESP_LOGE(TAG, "%s - the C6 firmware may not include Bluetooth", s.error);
        vTaskDelete(NULL);
        return;
    }
    nimble_port_init();
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    set_pairing_security(false);
    ble_svc_gap_device_name_set(s_name);
    ble_svc_gap_device_appearance_set(APPEARANCE_KEYBOARD);

    size_t len = 0;
    s_maps[0].data = usb_hid_report_desc(&len);
    s_maps[0].len = (uint16_t)len;
    esp_hid_device_config_t hc = {
        .vendor_id = 0x303A, .product_id = 0x4002, .version = 0x0100,
        .device_name = s_name, .manufacturer_name = "ESP Macro Panel", .serial_number = "000001",
        .report_maps = s_maps, .report_maps_len = 1,
    };
    e = esp_hidd_dev_init(&hc, ESP_HID_TRANSPORT_BLE, hid_cb, &s_dev);
    if (e != ESP_OK) {
        snprintf(s.error, sizeof(s.error), "HID service failed (%s)", esp_err_to_name(e));
        ESP_LOGE(TAG, "%s", s.error);
        vTaskDelete(NULL);
        return;
    }
    ble_store_config_init();
    s.available = true;
    nimble_port_freertos_init(host_task);
    vTaskDelete(NULL);
}

void ble_kb_init(const settings_t *st)
{
    memset(&s, 0, sizeof(s));
    s.enabled = st->ble_enabled;
    snprintf(s_name, sizeof(s_name), "%s", st->ble_name[0] ? st->ble_name : "Macro Panel");
    if (!s.enabled) return;
    const esp_timer_create_args_t a1 = { .callback = pair_timer_cb, .name = "ble_pair" };
    const esp_timer_create_args_t a2 = { .callback = link_timer_cb, .name = "ble_link" };
    esp_timer_create(&a1, &s_pair_timer);
    esp_timer_create(&a2, &s_link_timer);
    xTaskCreate(init_task, "ble_init", 8192, NULL, 4, NULL);
}

void ble_kb_start_pairing(int seconds)
{
    if (!s.enabled || !s.available) return;
    if (seconds < 10) seconds = 10;
    if (seconds > 300) seconds = 300;
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);   /* free the single link */
    s_pair_until_us = esp_timer_get_time() + (int64_t)seconds * 1000000;
    s.pairing = true;
    set_pairing_security(true);
    esp_timer_stop(s_pair_timer);
    esp_timer_start_once(s_pair_timer, (uint64_t)seconds * 1000000ULL);
    ESP_LOGI(TAG, "pairing window open for %d s: add \"%s\" in the PC's Bluetooth settings", seconds, s_name);
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) adv_start();     /* otherwise the disconnect event restarts advertising */
}

void ble_kb_stop_pairing(void) { if (s.enabled && s.available) { esp_timer_stop(s_pair_timer); close_window(); } }

void ble_kb_forget_all(void)
{
    if (!s.available) return;
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    ble_store_clear();
    refresh_bonds();
    if (ble_gap_adv_active() && !pairing_open()) { ble_gap_adv_stop(); s.advertising = false; }
    ESP_LOGW(TAG, "all pairings removed");
}

void ble_kb_get_status(ble_status_t *out)
{
    *out = s;
    out->connected = s_link_ok && s_conn != BLE_HS_CONN_HANDLE_NONE;
    out->pairing = pairing_open();
    out->pairing_left_s = out->pairing ? (int)((s_pair_until_us - esp_timer_get_time()) / 1000000) : 0;
}

bool ble_kb_connected(void) { return s.available && s_link_ok && s_conn != BLE_HS_CONN_HANDLE_NONE && s_dev; }

bool ble_kb_keyboard_report(uint8_t mods, const uint8_t keys[6])
{
    if (!ble_kb_connected()) return false;
    uint8_t r[8] = { mods, 0, 0, 0, 0, 0, 0, 0 };
    if (keys) memcpy(&r[2], keys, 6);
    return esp_hidd_dev_input_set(s_dev, 0, RID_KEYBOARD, r, sizeof(r)) == ESP_OK;
}

bool ble_kb_consumer_report(uint16_t usage)
{
    if (!ble_kb_connected()) return false;
    uint8_t r[2] = { (uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8) };
    return esp_hidd_dev_input_set(s_dev, 0, RID_CONSUMER, r, sizeof(r)) == ESP_OK;
}
