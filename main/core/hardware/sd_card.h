#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** SD 卡驱动（SDMMC 4-bit 模式 + FAT 文件系统挂载） */

/** SD 卡挂载点（后续音乐播放通过此路径访问文件） */
#define SD_MOUNT_POINT "/sdcard"

/** 初始化 SD 卡（探测 → 4-bit 初始化 → 挂载 FAT → 打印卡信息 + 列根目录） */
esp_err_t sd_card_init(void);

/** 查询 SD 卡是否已成功挂载 */
bool sd_card_is_mounted(void);

/** 获取当前 SD 卡的稳定身份标识（CID 派生，64 位） */
uint64_t sd_card_get_id(void);

/** 卸载 SD 卡（FAT 文件系统 + SDMMC 主机释放），供深度休眠前调用 */
esp_err_t sd_card_deinit(void);

#ifdef __cplusplus
}
#endif
