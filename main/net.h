#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

typedef struct {
    bool sta_connected;
    bool ap_active;
    bool have_credentials;
    char ip[16];
    char ssid[33];      /* network we are (or try to be) joined to */
    char ap_ssid[33];   /* our own setup hotspot, when active */
} net_status_t;

/* Initialises NVS (safe to call more than once). */
esp_err_t storage_init(void);
/* Initialises NVS, Wi-Fi (through the C6 co-processor) and the web password. Wi-Fi failure is non-fatal. */
esp_err_t net_init(void);
void net_get_status(net_status_t *out);
/* Web UI password (user name is "admin"). Also the password of the setup hotspot. */
const char *net_web_password(void);
typedef struct {
    bool use_static;    /* false = DHCP */
    char ip[16];
    char mask[16];
    char gw[16];
    char dns[16];
} net_ip_cfg_t;

void net_get_ip_cfg(net_ip_cfg_t *out);
/* Validates, saves and applies DHCP / static addressing, then reconnects. err explains a rejection. */
esp_err_t net_set_ip_cfg(const net_ip_cfg_t *cfg, char *err, size_t errlen);

/* Saves new Wi-Fi credentials and starts connecting. */
esp_err_t net_set_credentials(const char *ssid, const char *password);
