#!/usr/bin/env bash
# Fetch the JD9365 (LCD) and GSL3680 (touch) drivers from the board vendor's BSP repo
# and port them to ESP-IDF 6.1. Run once from the project root.
set -euo pipefail
cd "$(dirname "$0")/.."
VENDOR_URL=https://github.com/profi-max/JC8012P4A1_BSP_ESP32P4
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
git clone --depth 1 "$VENDOR_URL" "$TMP/bsp"
SRC="$TMP/bsp/LVGL Widgets example/src"
DST=components/board_drivers
mkdir -p "$DST/lcd" "$DST/touch"
cp "$SRC"/lcd/esp_lcd_jd9365.[ch] "$DST/lcd/"
cp "$SRC"/touch/{esp_lcd_gsl3680.c,esp_lcd_gsl3680.h,gsl_point_id.c,gsl_point_id.h,esp_lcd_touch.c,esp_lcd_touch.h} "$DST/touch/"
python3 tools/patch_vendor.py "$DST"
echo "Vendor drivers ready in $DST. Next: idf.py set-target esp32p4 && idf.py build"
