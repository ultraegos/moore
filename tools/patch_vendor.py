#!/usr/bin/env python3
"""Port the vendor JD9365 / GSL3680 drivers (written for ESP-IDF 5.x) to ESP-IDF 6.1."""
import re, sys
root = sys.argv[1]

# 1) lcd/esp_lcd_jd9365.c: color_space was removed from esp_lcd_panel_dev_config_t
p = root + '/lcd/esp_lcd_jd9365.c'
s = open(p).read()
s = s.replace('panel_dev_config->color_space', 'panel_dev_config->rgb_ele_order')
open(p, 'w').write(s)

# 2) lcd/esp_lcd_jd9365.h: DPI config uses in/out_color_format; use_dma2d flag is gone
p = root + '/lcd/esp_lcd_jd9365.h'
s = open(p).read()
s = re.sub(r'\.pixel_format\s*=\s*px_format,\s*\\',
           '.in_color_format = px_format,                    \\\\\n        .out_color_format = px_format,                   \\\\', s)
s = re.sub(r'\n\s*\.flags\s*=\s*\{\s*\\\n\s*\.use_dma2d\s*=\s*true,\s*\\\n\s*\},\s*\\', '', s)
# DSI bus: the legacy PHY clock alias selects a pre-v3 clock source and aborts on v3 chips.
# Leaving phy_clk_src unset (0) lets IDF choose the right default for the chip revision.
s = re.sub(r'\n\s*\.phy_clk_src\s*=\s*MIPI_DSI_PHY_CLK_SRC_DEFAULT,\s*\\', '', s)
open(p, 'w').write(s)
print("vendor drivers patched for ESP-IDF 6.1")
