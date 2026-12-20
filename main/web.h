#pragma once
#include "esp_err.h"
/* Starts the HTTP server: editor page + JSON API, protected by HTTP Basic auth (user "admin"). */
esp_err_t web_start(void);
