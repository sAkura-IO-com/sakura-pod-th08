#pragma once

#include "driver/gpio.h"
#include "core/hardware/board_pins.h"
#include "driver/i2c_master.h"
#include "esp_lcd_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

/** CST820 触摸控制器（I2C0） */

#define EXAMPLE_USE_TOUCH               1

#define EXAMPLE_PIN_NUM_TOUCH_SCL         (BOARD_TOUCH_SCL)
#define EXAMPLE_PIN_NUM_TOUCH_SDA         (BOARD_TOUCH_SDA)
#define EXAMPLE_PIN_NUM_TOUCH_RST         (BOARD_TOUCH_RST)
#define EXAMPLE_PIN_NUM_TOUCH_INT         (BOARD_TOUCH_INT)

/** 初始化 I2C 总线并异步启动触摸控制器，成功返回 NULL（就绪后走回调/查询） */
esp_lcd_touch_handle_t touch_init(void);

typedef void (*touch_ready_cb_t)(esp_lcd_touch_handle_t tp, void *ctx);

/** 注册触摸就绪回调；若已就绪则立即补发一次 */
void touch_register_ready_cb(touch_ready_cb_t cb, void *ctx);

esp_lcd_touch_handle_t touch_get_handle(void);

i2c_master_bus_handle_t touch_get_i2c_bus(void);

/** 复位触摸并释放 I2C 总线（深度休眠前调用） */
void touch_power_off(void);

#ifdef __cplusplus
}
#endif
