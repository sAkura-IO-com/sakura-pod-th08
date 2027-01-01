#pragma once

#include "driver/gpio.h"
#include "core/hardware/board_pins.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_qspi_amoled.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief AMOLED LCD 硬件抽象（QSPI 接口，鱼鹰光电屏）
 *
 * 本模块负责：
 *  - LCD 引脚定义
 *  - 屏幕尺寸选择（CURRENT_SCREEN_SIZE）
 *  - SPI 总线 / 面板 IO / 面板驱动初始化
 */

#define LCD_HOST    SPI2_HOST

/* 纯 RGB565（16 位）显示；本固件不使用 LVGL */
#define LCD_BIT_PER_PIXEL       (16)

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
//////////////////// Please update the following configuration according to your LCD spec //////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
#define EXAMPLE_LCD_BK_LIGHT_ON_LEVEL  1
#define EXAMPLE_LCD_BK_LIGHT_OFF_LEVEL !EXAMPLE_LCD_BK_LIGHT_ON_LEVEL

/* ESP32-S31 / FakePodNano Pro V1 的 QSPI AMOLED 引脚
   （来源：ideas_and_exps/reference_docs/hardware_v1.md §2） */
#define EXAMPLE_PIN_NUM_LCD_CS            (BOARD_LCD_CS)
#define EXAMPLE_PIN_NUM_LCD_PCLK          (BOARD_LCD_PCLK)
#define EXAMPLE_PIN_NUM_LCD_DATA0         (BOARD_LCD_DATA0)
#define EXAMPLE_PIN_NUM_LCD_DATA1         (BOARD_LCD_DATA1)
#define EXAMPLE_PIN_NUM_LCD_DATA2         (BOARD_LCD_DATA2)
#define EXAMPLE_PIN_NUM_LCD_DATA3         (BOARD_LCD_DATA3)
#define EXAMPLE_PIN_NUM_LCD_RST           (BOARD_LCD_RST)
/* AMOLED 电源使能（高有效）。S31 板把屏幕供电改成受 GPIO 控制，必须在
   SPI 初始化/发命令之前拉高，否则面板无供电、命令全部无响应。 */
#define EXAMPLE_PIN_NUM_LCD_VCI_EN        (BOARD_LCD_VCI_EN)
/* 屏幕刷新同步（TE），硬件参考文档列出但当前固件未使用（保留定义备查） */
#define EXAMPLE_PIN_NUM_LCD_TE            (BOARD_LCD_TE)

#define CST816_ID   1
#define CST820_ID   2
#define CHSC6417_ID 3

// 屏幕型号枚举：S31 迁移后只保留本机这一款（CO5300，460x460）
#define AM200Q460460LK_200_460x460   1

// 设置当前屏幕尺寸
#define CURRENT_SCREEN_SIZE AM200Q460460LK_200_460x460

#if CURRENT_SCREEN_SIZE == AM200Q460460LK_200_460x460
  #define EXAMPLE_LCD_H_RES              460
  #define EXAMPLE_LCD_V_RES              460
  #define EXAMPLE_LCD_X_GAP              10
  #define EXAMPLE_LCD_Y_GAP              0
  #define TOUCH_IC_CONFIG                CST820_ID
  /* QSPI 像素时钟。**这是全局刷屏带宽的硬上限，直接决定能跑多少帧**：
     4 条数据线 × pclk，40 MHz ≈ 16 MB/s；一帧全屏 = 460×460×2B = 423 KB，
     列表滚动时每帧都要重发整个视口（约 340 KB），40 MHz 下光传输就要 21 ms
     以上，帧间隔被压在 45~60 ms（约 20 fps）——这是本机当前的带宽天花板。
     ⚠ **2026-11 实测：80 MHz 在这块屏上会留下"偶发 1px 黑竖线"残留**
       （表现为被局部重绘的区域左边缘多出一条 1px 黑线，对象变宽后才被清掉；
       连 LVGL 自带的 FPS 监视器、进度时长标签都有，与小尺寸局部刷新强相关，
       说明是传输时序边际而非绘制逻辑）。同一固件回到 40 MHz 即完全消失，
       故**保持 40 MHz**，不要为几毫秒 render 去冒这个风险。
     ⚠ 只在这块屏的排线过长 / 杜邦线飞线时才需要再降（症状是花屏/噪点）。 */
  /* 2026-11 S31 实测：40MHz 滚动约 30fps；LVGL 刷新周期改 16ms 保留。
     ⚠ 80MHz 实测**复现了 S3 的"局部 1px 黑竖线"**（对象重绘区域左边缘、
     随宽度累积），退回 40MHz 即消失。
     时钟由 Kconfig（DISPLAY_QSPI_CLK）选择：40MHz 最稳；60MHz 写屏更快、
     撕裂更轻，需确认无黑线；80MHz 有黑线，不推荐。 */
  #if CONFIG_DISPLAY_QSPI_80M
    #define AMOLED_QSPI_MAX_PCLK         (80 * 1000 * 1000)
  #elif CONFIG_DISPLAY_QSPI_60M
    #define AMOLED_QSPI_MAX_PCLK         (60 * 1000 * 1000)
  #else
    #define AMOLED_QSPI_MAX_PCLK         (40 * 1000 * 1000)
  #endif
#else
  #error "Unsupported screen size"
#endif

/* 开机默认亮度（最亮）。
   开机流程：display_init() 以亮度 0（全黑）初始化，避免面板 RAM 未初始化时
   闪白屏（init 序列中 0x51 在 DISPON 前为 0x00）；LVGL 首帧渲染完成后由
   app_main 调用 display_set_brightness() 恢复该值。
   ⚠ display_set_brightness() 必须在本模块没有在途整帧 DMA 时调用：亮度命令
   与刷屏共用 SPI 总线，并发执行会冲突。 */
#define DISPLAY_BRIGHTNESS_DEFAULT (0xFF)

/**
 * @brief 初始化 AMOLED 显示屏（SPI 总线 + 面板 IO + 面板驱动）
 *
 * 初始化后亮度为 0（全黑），调用方刷一帧黑屏后自行点亮。
 *
 * @return esp_lcd_panel_handle_t 面板句柄
 */
esp_lcd_panel_handle_t display_init(void);

/**
 * @brief 设置屏幕亮度
 *
 * @param brightness 亮度值 0x00~0xFF（0 最暗，255 最亮）
 * @return esp_err_t
 */
esp_err_t display_set_brightness(uint8_t brightness);

/**
 * @brief 获取当前屏幕亮度
 *
 * @return 当前亮度值（0x00~0xFF）
 */
uint8_t display_get_brightness(void);

/**
 * @brief 息屏：AMOLED 进入低功耗休眠（DISPOFF + SLEEP IN，可逆）
 *
 * 先发 0x28 关显示（像素熄灭），再发 0x10 SLEEP IN：驱动 IC 停止 DC/DC、
 * 振荡器与扫描（显示 RAM 保留），这才是 AMOLED 真正的低功耗态——仅亮度 0
 * 或仅 DISPOFF 时驱动 IC 仍满负荷运行（实测息屏电流大头）。
 * 与 display_power_off() 命令序列相同，但语义为"可逆息屏"，由
 * display_sleep_exit() 恢复；深度休眠（deepsleep）场景仍用 display_power_off
 * （唤醒即重启，走 display_init 全初始化）。
 *
 * ⚠ 命令与刷屏共用 SPI 总线，必须在没有在途整帧 DMA 时调用。
 * 幂等：已休眠时重复调用直接返回。
 */
void display_sleep_enter(void);

/**
 * @brief 亮屏：退出 AMOLED 休眠并恢复显示（可逆）
 *
 * 实测该面板 SLEEP OUT 后仅发 0x11 + DISPON **无法恢复显示**（屏黑），必须
 * 重新初始化：先 0x11 唤醒并等 120ms（规格书恢复时间，与 display_init 中
 * 0x11 后等待同规格，不可省），再 esp_lcd_panel_init() 重发完整初始化
 * （MADCTL/COLMOD + display_init 的 lcd_init_cmds，含 0x51=0 全黑、0x29
 * DISPON；不含硬件 reset）。重初始化会重置显示 RAM → 调用方须随后全屏重刷
 * 并恢复亮度。
 *
 * 幂等：未休眠时重复调用直接返回。
 */
void display_sleep_exit(void);

/**
 * @brief 关闭显示屏（深度休眠前调用，等效 display_sleep_enter）
 *
 * 发送 0x28 关显示 + 0x10 SLEEP IN（驱动 IC 停 DC/DC/振荡器，内存保留）。
 * 唤醒/重启后由 display_init() 重新初始化恢复。
 */
void display_power_off(void);

/* ==================== 整帧直写接口 ====================
 * 本固件由 TH08 会话独占面板：把 RGB565（已按面板要求做大端字节序）
 * 整帧数据直接写进面板，可异步提交（双缓冲，配 display_wait_frame_raw）。 */

/**
 * @brief 整帧直写面板（阻塞到传输完成）
 * @param buf RGB565 大端像素，尺寸 = width * height * 2
 * @param x_start/y_start 面板 GRAM 起点
 * @param width/height 写入窗口尺寸
 */
esp_err_t display_draw_frame_raw(const void *buf, int x_start, int y_start,
                                 int width, int height);

/** @brief 启动整帧直写但不等待 DMA 完成（双缓冲调用方使用） */
esp_err_t display_draw_frame_raw_async(const void *buf, int x_start, int y_start,
                                       int width, int height);

/** @brief 等待上一次直写 DMA 完成 */
esp_err_t display_wait_frame_raw(void);

/** @brief 用 PSRAM 零缓冲刷一帧纯黑（点亮前防止面板 RAM 未初始化内容外露） */
esp_err_t display_fill_black(void);

#ifdef __cplusplus
}
#endif
