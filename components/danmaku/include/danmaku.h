/**
 * @file danmaku.h
 * @brief SakuraPod danmaku engine public API (session side).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Blocking game session; call from a dedicated task, never the LVGL task. */
bool danmaku_session_run(void);

void danmaku_session_request_stop(void);
bool danmaku_session_is_active(void);

/* Hardware key routing while the game owns the screen.
 * 0 = up short, 1 = up long, 2 = down short, 3 = down long, 4 = both. */
bool danmaku_session_button_event(int event);

/** True when a sprite pack is available (SD override or built-in). */
bool danmaku_data_available(char *reason, unsigned reason_size);

const char *danmaku_last_error(void);

/** Built-in pack blob (flash mapped). Returns null when none was embedded. */
const unsigned char *danmaku_embedded_pack(size_t *size);

#ifdef __cplusplus
}
#endif
