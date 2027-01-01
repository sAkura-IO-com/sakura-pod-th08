#include "core/hardware/touch.h"
#include "core/hardware/display.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "touch";

/* I2C 总线（IDF 6.1 driver/i2c_master.h） */
static i2c_master_bus_handle_t s_i2c_bus = NULL;

#if EXAMPLE_USE_TOUCH

#include "esp_lcd_touch_cst820.h"

static esp_lcd_touch_handle_t tp = NULL;
static TaskHandle_t s_touch_init_task = NULL;
static volatile bool s_touch_ready = false;

static touch_ready_cb_t s_ready_cb = NULL;
static void *s_ready_ctx = NULL;
static portMUX_TYPE s_cb_mux = portMUX_INITIALIZER_UNLOCKED;

/* 触摸完整初始化含约 400ms 复位等待，放后台任务避免阻塞开机 */
static void touch_init_task(void *arg)
{
    esp_lcd_panel_io_handle_t tp_io_handle = (esp_lcd_panel_io_handle_t)arg;

    const esp_lcd_touch_config_t tp_cfg = {
        /* CST820 输出已是 460x460 逻辑坐标，直接用屏幕分辨率 */
        .x_max = EXAMPLE_LCD_H_RES - 1,
        .y_max = EXAMPLE_LCD_V_RES - 1,
        .rst_gpio_num = EXAMPLE_PIN_NUM_TOUCH_RST,
        .int_gpio_num = EXAMPLE_PIN_NUM_TOUCH_INT,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };

    ESP_LOGI(TAG, "Initialize touch controller (background)");
    esp_err_t err = esp_lcd_touch_new_i2c_cst820(tp_io_handle, &tp_cfg, &tp);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "touch init failed: %s", esp_err_to_name(err));
        tp = NULL;
        portENTER_CRITICAL(&s_cb_mux);
        s_touch_init_task = NULL;
        portEXIT_CRITICAL(&s_cb_mux);
        vTaskDelete(NULL);
        return;
    }

    portENTER_CRITICAL(&s_cb_mux);
    s_touch_ready = true;
    touch_ready_cb_t cb = s_ready_cb;
    void *ctx = s_ready_ctx;
    s_touch_init_task = NULL;
    portEXIT_CRITICAL(&s_cb_mux);

    ESP_LOGI(TAG, "Touch controller ready");
    if (cb != NULL) {
        cb(tp, ctx);
    }
    vTaskDelete(NULL);
}

static void i2c_scan(void)
{
    ESP_LOGI(TAG, "Scanning I2C bus...");
    for (uint8_t addr = 1; addr < 0x78; addr++) {
        if (i2c_master_probe(s_i2c_bus, addr, 50) == ESP_OK) {
            ESP_LOGI(TAG, "Found I2C device at address 0x%02x", addr);
        }
    }
    ESP_LOGI(TAG, "I2C scan completed.");
}

i2c_master_bus_handle_t touch_get_i2c_bus(void)
{
    return s_i2c_bus;
}

esp_lcd_touch_handle_t touch_init(void)
{
    ESP_LOGI(TAG, "Initialize I2C bus (i2c_master)");

    const i2c_master_bus_config_t bus_conf = {
        .i2c_port   = I2C_NUM_0,
        .sda_io_num = EXAMPLE_PIN_NUM_TOUCH_SDA,
        .scl_io_num = EXAMPLE_PIN_NUM_TOUCH_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = {
            .enable_internal_pullup = 1,
        },
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_conf, &s_i2c_bus));

    i2c_scan();

    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_CST820_CONFIG();
    tp_io_config.scl_speed_hz = 400 * 1000;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(s_i2c_bus, &tp_io_config, &tp_io_handle));

    /* 用内部 RAM 栈：触摸任务不写 flash，但栈很小无需占 PSRAM */
    BaseType_t ret = xTaskCreate(touch_init_task, "touch_init", 4096,
                                 tp_io_handle, 5, &s_touch_init_task);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create touch init task");
        return NULL;
    }

    return NULL;
}

void touch_register_ready_cb(touch_ready_cb_t cb, void *ctx)
{
    portENTER_CRITICAL(&s_cb_mux);
    s_ready_cb = cb;
    s_ready_ctx = ctx;
    bool ready = s_touch_ready;
    esp_lcd_touch_handle_t handle = tp;
    portEXIT_CRITICAL(&s_cb_mux);
    /* 注册晚于初始化完成时补发一次 */
    if (ready && cb != NULL) {
        cb(handle, ctx);
    }
}

esp_lcd_touch_handle_t touch_get_handle(void)
{
    return tp;
}

void touch_power_off(void)
{
    if (s_touch_init_task != NULL && !s_touch_ready) {
        ESP_LOGI(TAG, "touch init task still running, waiting...");
        for (int i = 0; i < 100 && s_touch_init_task != NULL && !s_touch_ready; i++) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    /* RST 拉低，控制器进入复位低功耗 */
    gpio_config_t rst_cfg = {
        .pin_bit_mask = 1ULL << EXAMPLE_PIN_NUM_TOUCH_RST,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&rst_cfg);
    gpio_set_level(EXAMPLE_PIN_NUM_TOUCH_RST, 0);

    if (s_i2c_bus != NULL) {
        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
    }
    ESP_LOGI(TAG, "touch powered off (RST low, I2C bus released)");
}

#else // !EXAMPLE_USE_TOUCH

esp_lcd_touch_handle_t touch_init(void)
{
    return NULL;
}

void touch_register_ready_cb(touch_ready_cb_t cb, void *ctx)
{
    (void)cb;
    (void)ctx;
}

esp_lcd_touch_handle_t touch_get_handle(void)
{
    return NULL;
}

i2c_master_bus_handle_t touch_get_i2c_bus(void)
{
    return NULL;
}

#endif // EXAMPLE_USE_TOUCH