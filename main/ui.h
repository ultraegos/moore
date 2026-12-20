#pragma once
/* Builds the header, button grid and page tabs. Call once before the LVGL task starts. */
void ui_create(void);
/* Rebuilds tabs and grid from the current configuration. Safe to call from any task. */
void ui_reload(void);
/* Shows another page of buttons. Safe to call from any task; out-of-range values are ignored. */
void ui_set_page(int page);
int ui_current_page(void);
