# Macro panel - stage 1 (JC8012P4A1C, ESP32-P4, ESP-IDF 6.1.x)

Stage 1 = hardware bring-up + a 4x3 touch grid that sends USB HID shortcuts and media keys.

- Display: JD9365, 2-lane MIPI-DSI, 800x1280 native, shown rotated (1280x800 landscape)
- Touch: GSL3680 on I2C (GPIO7/8, RST 22, INT 21), new `i2c_master` driver
- USB: TinyUSB HID (keyboard + consumer) on the P4 high-speed port
- UI: LVGL 9.2, partial render, software rotation, buffers in PSRAM

## Build
    . $HOME/esp/esp-idf/export.sh        # ESP-IDF 6.1.x
    tools/setup_vendor.sh                 # fetch + port vendor LCD/touch drivers
    idf.py set-target esp32p4
    idf.py build
    idf.py -p /dev/ttyACM0 flash monitor

Managed components (`lvgl/lvgl ~9.2.2`, `espressif/esp_tinyusb ^3.0.1`) are resolved by the component manager.

## Notes
- IDF 6.1 defaults to ESP32-P4 chip revision v3.1+. For an older chip revision, change
  Component config -> Hardware Settings -> Chip revision in menuconfig.
- Landscape direction: set `BOARD_UI_ROTATION` (LV_DISPLAY_ROTATION_90 or _270) in board.h.
- Use the board's USB High Speed Type-C port for HID (not the UART/JTAG one).
- `board.c` pins come from profi-max/JC8012P4A1_BSP_ESP32P4.
