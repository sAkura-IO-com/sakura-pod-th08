#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "core/hardware/power/axp2101.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 电池信息（应用层）：AXP2101 电压/电量计 + 充放电状态 */

/* 电量百分比估算区间（锂电池，单位 mV），保留给低电策略/UI 颜色分档使用 */
#define BAT_EMPTY_MV      3000
#define BAT_FULL_MV       4200

/* 临界低电压（mV）：低于此值视为"电池电压过低"（约对应 OCV 表 4%） */
#define BATTERY_CRITICAL_LOW_MV 3450

/* 电池健康保护（软件限充）阈值：充到 4.1V 停止、放电到 4.0V 恢复。
   ⚠ 实现方式是写 0x18[1] 抑制充电，CV 始终 4.2V（降 CV 会让 PMU 在
     电池电压高于目标时断开 BATFET，拔电瞬间直接掉电）。 */
#define BATTERY_CARE_STOP_MV    4100u
#define BATTERY_CARE_RESUME_MV  4000u

/** 一次完整电池快照（UI 状态栏/控制中心一次读取即可） */
typedef struct {
    bool     available;             /* AXP2101 是否就绪 */
    bool     vbus_present;          /* 是否插着 USB/VBUS */
    bool     battery_present;       /* 电池是否在位（0x00[3]） */
    bool     charging;              /* 是否正在充电（方向或阶段） */
    uint16_t vbat_mv;               /* 电池电压（mV） */
    uint16_t vsys_mv;               /* 系统电压（mV，诊断用；0=读失败） */
    uint8_t  gauge_percent;         /* 电量计原值 0xA4；0xFF = 不可用 */
    uint8_t  percent;               /* 融合后的展示值 0~100；0xFF = 不可用 */
    bool     percent_from_voltage;  /* true = 本次展示值来自电压兜底（gauge 不可信） */
    axp2101_charge_stage_t  charge_stage;   /* 充电阶段 */
    axp2101_current_dir_t   current_dir;    /* 电流方向 */
} battery_info_t;

/** 初始化电池模块（内部初始化 AXP2101，复用触摸建立的 I²C0 总线） */
void battery_init(void);

/** @brief AXP2101 是否可用（init 成功且芯片应答过） */
bool battery_is_available(void);

/** @brief 读取电池电压（mV）；失败返回 -1.0f */
float battery_read_voltage_mv(void);

/** 读取融合后的电量百分比（0~100） */
uint8_t battery_read_percent(void);

/** @brief 是否正在充电（PMU 不可用时返回 false） */
bool battery_is_charging(void);

/** @brief 读取完整电池快照（含电压/电量/充电状态） */
esp_err_t battery_read_info(battery_info_t *info);
/* ⚠ 不提供电池温度：本板 TS 脚是固定电阻（无 NTC），读数恒定无意义，设置页已移除「电池温度」一项 */

/** 应用/取消"电池健康保护"（充电到约 4.1V 后软件停充）
 *  ⚠ 不能改成"把 CV 降到 4.1V" */
esp_err_t battery_set_health_protection(bool on);

/** 电池健康保护的周期检查（建议 1s 调一次） */
void battery_health_protection_tick(void);

/** 当前是否处于"保护性停止充电"状态（保护开启且已到 4.1V 停充） */
bool battery_health_protection_is_stopped(void);

/* ---------------------------- 纯函数（可自检） -------------------------- */

/** 融合 E-Gauge 百分比与电压估算（参考文档 §6.3 的判据层） */
uint8_t battery_fuse_percent(uint8_t gauge, uint16_t vbat_mv, bool charging,
                             axp2101_charge_stage_t stage, bool *used_voltage);

#ifdef __cplusplus
}
#endif
