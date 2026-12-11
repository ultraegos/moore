idf_component_register(
    SRCS "main.c" "board.c" "usb_hid.c" "ui.c"
    INCLUDE_DIRS "."
    REQUIRES board_drivers lvgl esp_tinyusb
    PRIV_REQUIRES esp_lcd esp_driver_gpio esp_driver_i2c esp_driver_ledc esp_timer esp_mm)
