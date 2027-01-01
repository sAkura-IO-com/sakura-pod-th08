# esp_driver_gpio 为显式依赖 2026-11 迁移 IDF 6.1 时补…
idf_component_register(SRCS "esp_lcd_touch.c" INCLUDE_DIRS "include"
                       PRIV_REQUIRES "esp_driver_gpio"
                       REQUIRES "driver" "esp_lcd")
