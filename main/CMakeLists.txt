idf_component_register(
    SRCS "main.c" "board.c" "usb_hid.c" "ui.c" "config.c" "net.c" "web.c" "touchcal.c" "ipcheck.c" "widgets.c" "ble_kb.c" "widget_parse.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html"
    REQUIRES board_drivers lvgl esp_tinyusb cjson nvs_flash esp_wifi esp_netif esp_event esp_http_server esp_hid bt esp_hosted esp_http_client esp-tls mbedtls lwip
    PRIV_REQUIRES hal esp_lcd esp_driver_gpio esp_driver_i2c esp_driver_ledc esp_timer esp_mm)
