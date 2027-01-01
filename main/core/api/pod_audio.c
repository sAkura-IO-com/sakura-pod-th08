/**
 * @file pod_audio.c
 * @brief Single-stream audio sink for the standalone TH08 firmware.
 */
#include "core/api/pod_audio.h"

#include "esp_log.h"
#include "nvs.h"
#include "core/hardware/audio/audio.h"

static const char *TAG = "pod_audio";

static bool s_loaded = false;
static bool s_started = false;
static uint8_t s_volume = AUDIO_VOL_LEVEL_DEFAULT;

/* 复用主固件 NVS 里的音量档位（u8，1..30）；读不到就用默认 16。
 * 只在 app_main（内部 RAM 栈）调用一次：PSRAM 栈上的音频任务不碰 flash。 */
static void load_volume(void)
{
    s_loaded = true;
    nvs_handle_t nvs = 0;
    if (nvs_open("config", NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    uint8_t v = 0;
    if (nvs_get_u8(nvs, "volume", &v) == ESP_OK &&
        v >= AUDIO_VOL_LEVEL_MIN && v <= AUDIO_VOL_LEVEL_MAX) {
        s_volume = v;
    }
    nvs_close(nvs);
}

void pod_audio_init(void)
{
    if (!s_loaded) {
        load_volume();
    }
    ESP_LOGI(TAG, "standalone sink ready, volume=%u/%u", (unsigned)s_volume,
             (unsigned)AUDIO_VOL_LEVEL_MAX);
}

esp_err_t pod_audio_stream_open(const audio_stream_config_t *config,
                                pod_audio_stream_t *stream)
{
    if (config == NULL || stream == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_loaded) {
        load_volume();
    }
    const esp_err_t err = audio_wired_start(config ? config->sample_rate : 44100,
                                            s_volume);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "audio_wired_start failed: %s", esp_err_to_name(err));
        return err;
    }
    s_started = true;
    *stream = 1;
    return ESP_OK;
}

esp_err_t pod_audio_stream_write(pod_audio_stream_t stream, const float *pcm,
                                  size_t frames, uint32_t timeout_ms,
                                  size_t *written)
{
    if (stream != 1 || !s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    return audio_wired_write(pcm, frames, timeout_ms, written);
}

esp_err_t pod_audio_stream_close(pod_audio_stream_t stream)
{
    if (stream != 1) {
        return ESP_ERR_INVALID_ARG;
    }
    audio_wired_stop();
    s_started = false;
    return ESP_OK;
}

esp_err_t pod_audio_stream_set_gain(pod_audio_stream_t stream, uint16_t gain_q15)
{
    if (stream != 1) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Q15 (32768 = unity) -> Q16 (65536 = unity) */
    audio_set_replay_gain((uint32_t)gain_q15 * 2u);
    return ESP_OK;
}

void pod_audio_pause(void) {}
