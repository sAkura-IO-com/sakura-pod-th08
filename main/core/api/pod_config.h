/**
 * @file pod_config.h
 * @brief TH08 独立固件的配置持久化接口（NVS）
 *
 * 与 SakuraPod 主固件共用同一 NVS 命名空间（"config"）与键名，
 * 因此存档（dm_save）、最高分（dm_hi）和设置（dm_*）在两种固件之间沿用。
 * 键名限制 1..15 字符（NVS 限制）。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化 NVS 与配置命名空间；应在读任何键之前调用一次。 */
void pod_config_init(void);

bool pod_config_has(const char *key);

int32_t pod_config_get_int(const char *key, int32_t def);
void pod_config_set_int(const char *key, int32_t value);

bool pod_config_get_bool(const char *key, bool def);
void pod_config_set_bool(const char *key, bool value);

/** 读取字符串；不存在时写入 def（可为 NULL），返回是否读到了已保存值。 */
bool pod_config_get_str(const char *key, char *out, size_t len,
                        const char *def);
void pod_config_set_str(const char *key, const char *value);

/** blob：*len 传入缓冲大小，返回实际长度。 */
esp_err_t pod_config_get_blob(const char *key, void *out, size_t *len);
void pod_config_set_blob(const char *key, const void *data, size_t len);

void pod_config_erase(const char *key);

#ifdef __cplusplus
}
#endif
