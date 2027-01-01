/**
 * @file main.cpp
 * @brief SakuraPod TH08 独立固件入口：开机直接进入 TH08 弹幕游戏。
 *
 * 没有 LVGL / 应用列表 / 音乐播放器：面板由 danmaku 会话独占。
 * 硬件栈复用 SakuraPod 的驱动（QSPI AMOLED、CST820 触摸、CS43131+I2S 音频、
 * AXP2101 PMU、SD 卡），资源包优先读 /sdcard/th08/game_pack.bin，
 * 缺失时回退到内嵌的 flash 瘦包。
 */
#include <cstdio>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "danmaku.h"

#include "core/api/pod_audio.h"
#include "core/api/pod_config.h"
#include "core/hardware/display.h"
#include "core/hardware/power/battery.h"
#include "core/hardware/power/button_service.h"
#include "core/hardware/sd_card.h"
#include "core/hardware/touch.h"
#include "core/utils/deep_worker.h"
#include "core/utils/task_psram.h"

static const char *TAG = "main";

/* 游戏任务：独占面板并运行会话；退出/失败后重启，保持“开机即游戏”的固件语义。 */
static void game_task(void *arg)
{
    (void)arg;
    for (;;) {
        const bool ok = danmaku_session_run();
        ESP_LOGI(TAG, "session %s (%s)", ok ? "ended" : "failed",
                 danmaku_last_error());
        vTaskDelay(pdMS_TO_TICKS(1000));
        /* 会话退出或 pack/PSRAM 出错后整机重启，回收碎片并重新读盘 */
        esp_restart();
    }
}

static void on_button(button_event_t event, void *ctx)
{
    (void)ctx;
    /* button_event_t 顺序与 danmaku_session_button_event() 约定一致 */
    danmaku_session_button_event(int(event));
}

static void show_boot_error(const char *what)
{
    ESP_LOGE(TAG, "%s", what);
    display_fill_black();
    display_set_brightness(DISPLAY_BRIGHTNESS_DEFAULT);
}

extern "C" void app_main(void)
{
    /* 0. 配置存储（与 SakuraPod 同一 NVS 命名空间，存档/最高分沿用） */
    pod_config_init();

    /* 1. 深路径执行器必须在内部 RAM 碎片化前创建（NVS 读写都在它的大栈上跑） */
    deep_worker_init();

    /* 2. 面板：初始化后亮度为 0（全黑），先刷一帧黑再点亮 */
    esp_lcd_panel_handle_t panel = display_init();
    if (panel == nullptr) {
        ESP_LOGE(TAG, "display init failed");
        return;
    }
    display_fill_black();
    display_set_brightness(DISPLAY_BRIGHTNESS_DEFAULT);

    /* 3. SD 卡（失败不致命：可回退内置包，BGM 降级为仅音效） */
    const esp_err_t sd_err = sd_card_init();
    if (sd_err != ESP_OK && !sd_card_is_mounted()) {
        ESP_LOGW(TAG, "SD card not mounted (%s): using embedded pack only",
                 esp_err_to_name(sd_err));
    }

    /* 4. 触摸建立 I2C0 总线；PMU/电池复用同一条总线 */
    touch_init();
    for (int i = 0; i < 200 && touch_get_handle() == nullptr; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (touch_get_handle() == nullptr) {
        show_boot_error("touch not ready");
    }
    battery_init();

    /* 5. 按键服务：上键=PMU PWRON（短按暂停 / 长按退出重开），下键=GPIO61（炸弹） */
    button_service_init();
    button_service_register_cb(on_button, nullptr);

    /* 6. 音频流按需在 dm_audio::start 时打开；这里只预先读出音量档位 */
    pod_audio_init();

    /* 7. 游戏会话任务（512KB PSRAM 栈，Core0；音频渲染任务在 Core1） */
    BaseType_t ret = task_create_psram_stack(
        game_task, "th08_game", 512 * 1024, nullptr, 6, nullptr, 0);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "failed to create game task (internal free=%u, psram=%u)",
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
        show_boot_error("game task allocation failed");
        vTaskDelay(pdMS_TO_TICKS(5000));
        esp_restart();
    }
}
