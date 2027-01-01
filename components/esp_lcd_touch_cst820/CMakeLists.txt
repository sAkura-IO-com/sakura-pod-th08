# esp_driver_gpio 为显式依赖…
idf_component_register(SRCS "esp_lcd_touch_cst820.c" INCLUDE_DIRS "include"
                       PRIV_REQUIRES "esp_driver_gpio"
                       REQUIRES "esp_lcd_touch")
