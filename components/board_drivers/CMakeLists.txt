idf_component_register(
    SRCS "lcd/esp_lcd_jd9365.c"
         "touch/esp_lcd_gsl3680.c"
         "touch/gsl_point_id.c"
         "touch/esp_lcd_touch.c"
    INCLUDE_DIRS "lcd" "touch"
    REQUIRES esp_lcd esp_driver_gpio esp_driver_i2c
    PRIV_REQUIRES freertos esp_timer log)

# Vendor GSL3680 driver trips -Wtype-limits (signed char compare); keep it a warning.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error=type-limits)
