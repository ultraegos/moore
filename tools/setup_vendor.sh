#!/usr/bin/env bash
# Fetch V2 (New_Panel) JD9365 LCD driver from Guition SDK and GSL3680 touch driver
# from profi-max's BSP, then port them to ESP-IDF 6.1.
set -euo pipefail
cd "$(dirname "$0")/.."

TOUCH_URL=https://github.com/profi-max/JC8012P4A1_BSP_ESP32P4
LCD_URL=https://github.com/Massmore/GuitionP4_10.1_JC8012P4A1C_SKU-0249-6

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

git clone --depth 1 "$TOUCH_URL" "$TMP/bsp"
git clone --depth 1 "$LCD_URL" "$TMP/guition"

DST=components/board_drivers
mkdir -p "$DST/lcd" "$DST/touch"

# 1) Copy GSL3680 touch driver from profi-max BSP
SRC_TP="$TMP/bsp/LVGL Widgets example/src/touch"
cp "$SRC_TP"/{esp_lcd_gsl3680.c,esp_lcd_gsl3680.h,gsl_point_id.c,gsl_point_id.h,esp_lcd_touch.c,esp_lcd_touch.h} "$DST/touch/"

# 2) Locate and copy the V2 (New_Panel) JD9365 LCD driver from Guition's repo
NEW_PANEL_JD9365=$(find "$TMP/guition" -path "*New_Panel*" -name "esp_lcd_jd9365.c" | head -n 1)
if [ -z "$NEW_PANEL_JD9365" ]; then
  echo "ERROR: Could not find New_Panel esp_lcd_jd9365.c in Guition repo" >&2
  exit 1
fi
LCD_DIR="$(dirname "$NEW_PANEL_JD9365")"
cp "$LCD_DIR"/esp_lcd_jd9365.[ch] "$DST/lcd/"

python3 tools/patch_vendor.py "$DST"
echo "V2 panel + touch drivers ready in $DST."
