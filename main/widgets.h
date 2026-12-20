#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "config.h"

/* Starts the background task: NTP time sync and the data fetches for weather / currency / stock widgets. */
void widgets_init(void);
/* Forget retry back-off and fetch everything again as soon as possible. */
void widgets_refresh_now(void);
bool widgets_time_valid(void);

/* What a widget tile shows. Call from the LVGL task only (it switches the process time zone).
 * trend: -1 / 0 / +1 for stocks (down / flat / up), 0 otherwise. */
void widgets_format(const btn_cfg_t *b, char *caption, size_t cn, char *big, size_t bn, char *detail, size_t dn, int *trend);
/* "Wed 16 Dec  21:45" in the global time zone, or "" until the time is known. LVGL task only. */
void widgets_header_clock(char *out, size_t n);
/* Per-request status for the web page, as JSON; caller free()s. */
char *widgets_status_json(void);
