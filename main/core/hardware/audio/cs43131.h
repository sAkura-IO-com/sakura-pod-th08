#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** CS43131 DAC 驱动（I2C 控制 + 复位，依据官方数据手册 DS1155 编写） */

/* 电源控制寄存器（0x020000）各电源域 PDN 位（置 1 = 掉电） */
#define CS43131_PWR_ASP    (1U << 6)
#define CS43131_PWR_HP     (1U << 4)
#define CS43131_PWR_XTAL   (1U << 3)

/** 初始化 CS43131（复位 → 晶振 → 直通 MCLK → ASP → HP → PCM 路径） */
esp_err_t cs43131_init(void);

/** 设置 ASP 采样率（仅写 0x01000B，不切换 MCLK） */
esp_err_t cs43131_set_sample_rate(uint32_t sample_rate);

/** 设置 PCM 数字音量（双通道） */
esp_err_t cs43131_set_volume(uint8_t vol);

/** 设置 PCM 静音 */
esp_err_t cs43131_set_mute(bool mute);

/** PCM 内插滤波器档位（0x090000，数据手册 7.5.2） */
typedef enum {
    CS43131_FILTER_FAST_LL = 0x02,   /* 快速滚降 + 最小相位（默认） */
    CS43131_FILTER_FAST_PC = 0x42,   /* 快速滚降 + 线性相位 */
    CS43131_FILTER_SLOW_LL = 0x82,   /* 慢速滚降 + 最小相位 */
    CS43131_FILTER_SLOW_PC = 0xC2,   /* 慢速滚降 + 线性相位 */
    CS43131_FILTER_NOS     = 0x22,   /* 无过采样 NOS（实验性） */
} cs43131_filter_t;

/** 设置 PCM 过采样滤波器（运行时切换，内部含 150ms 软斜坡静音保护） */
esp_err_t cs43131_set_pcm_filter(cs43131_filter_t f);

/** 当前记录/生效的 PCM 过采样滤波器档位 */
cs43131_filter_t cs43131_get_pcm_filter(void);

/** 获取当前配置的采样率 */
uint32_t cs43131_get_sample_rate(void);

/** 优雅掉电（关机路径专用，避免耳机爆音；需在停 I2S 之前调用） */
esp_err_t cs43131_power_off(void);

/** 深度休眠前复位 CS43131（RESET# 拉低硬件复位，供 deepsleep 使用） */
esp_err_t cs43131_reset_for_sleep(void);

/** 把本设备句柄从 I2C 总线上摘除（供 deepsleep 前释放总线用） */
void cs43131_bus_detach(void);

#ifdef __cplusplus
}
#endif
