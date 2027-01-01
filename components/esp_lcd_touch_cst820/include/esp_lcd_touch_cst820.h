/*
 * SPDX-FileCopyrightText: 2023 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/** ESP LCD touch: CST820 */

#pragma once

#include "esp_lcd_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ESP_LCD_TOUCH_CST820_VER_MAJOR    (1)
#define ESP_LCD_TOUCH_CST820_VER_MINOR    (0)
#define ESP_LCD_TOUCH_CST820_VER_PATCH    (3)

/** Create a new CST820 touch driver */
esp_err_t esp_lcd_touch_new_i2c_cst820(const esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *tp);

/** I2C address of the CST820 controller */
#define ESP_LCD_TOUCH_IO_I2C_CST820_ADDRESS    (0x15)  // CST820

/** Touch IO configuration structure */
#define ESP_LCD_TOUCH_IO_I2C_CST820_CONFIG()               \
    {                                                      \
        .dev_addr = ESP_LCD_TOUCH_IO_I2C_CST820_ADDRESS,   \
        .control_phase_bytes = 1,                          \
        .dc_bit_offset = 0,                                \
        .lcd_cmd_bits = 8,                                 \
        .flags =                                           \
        {                                                  \
            .disable_control_phase = 1,                    \
        }                                                  \
    }

#ifdef __cplusplus
}
#endif
