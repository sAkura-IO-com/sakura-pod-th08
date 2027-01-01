/**
 * @file power_service.h
 * @brief Minimal power helpers for the standalone TH08 firmware.
 *
 * No auto screen-off / deep sleep while the game runs: the session holds the
 * device awake, and the PMU's own power-off key still works via AXP2101.
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 游戏会话期间保持亮屏与满频（true）；退出时释放（false）。 */
void power_service_set_hold_awake(bool hold);
bool power_service_is_hold_awake(void);

#ifdef __cplusplus
}
#endif
