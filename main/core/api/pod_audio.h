/**
 * @file pod_audio.h
 * @brief Minimal audio-stream API for the standalone TH08 firmware.
 *
 * Only what dm_audio.cpp needs: one 44100 Hz stereo float sink on top of
 * hardware/audio (I2S + CS43131). No music player, playlists or mixer here.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int pod_audio_stream_t;

typedef struct {
    uint32_t sample_rate;
    uint8_t channels;
    int usage;
    int session;
    bool paused;
} audio_stream_config_t;

typedef audio_stream_config_t pod_audio_stream_config_t;

/* usage 占位值（单流固件不区分用途） */
enum { AUDIO_USAGE_SYSTEM = 0 };

/** 初始化配置读取（从 NVS 复用主固件的 volume 档位）；可选，stream_open 会懒初始化。 */
void pod_audio_init(void);

esp_err_t pod_audio_stream_open(const audio_stream_config_t *config,
                                pod_audio_stream_t *stream);
esp_err_t pod_audio_stream_write(pod_audio_stream_t stream, const float *pcm,
                                  size_t frames, uint32_t timeout_ms,
                                  size_t *written);
esp_err_t pod_audio_stream_close(pod_audio_stream_t stream);
/** gain_q15：32768 = 1.0 */
esp_err_t pod_audio_stream_set_gain(pod_audio_stream_t stream, uint16_t gain_q15);

/** 主固件在进入游戏前会暂停音乐播放器；独立固件没有播放器，空操作。 */
void pod_audio_pause(void);

#ifdef __cplusplus
}
#endif
