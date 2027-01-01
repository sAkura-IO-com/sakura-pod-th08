#include "core/hardware/audio/audio.h"
#include "core/hardware/audio/cs43131.h"
#include "core/hardware/audio/eq.h"
#include "core/hardware/board_pins.h"

#include <stdatomic.h>
#include <string.h>

#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "audio";

/* I2S0 留给 PDM；CS43131 使用板载晶振，不接 MCLK。 */
#define AUDIO_I2S_NUM       I2S_NUM_1
#define AUDIO_BUF_FRAMES    512u
#define AUDIO_FRAME_BYTES   (2u * sizeof(int32_t))
#define I2S_DMA_DESC_NUM    6u
#define I2S_DMA_FRAME_NUM   384u
#define I2S_DMA_BUF_BYTES   (I2S_DMA_FRAME_NUM * AUDIO_FRAME_BYTES)
#define I2S_DRAIN_EOFS      (I2S_DMA_DESC_NUM + 1u)

/* 仅 renderer 操作以下硬件/转换状态；ISR 不访问这些变量。 */
static i2s_chan_handle_t s_tx;
static bool s_enabled;
static bool s_dac_initialized;
static uint32_t s_sample_rate;
static DRAM_ATTR int32_t s_pcm[AUDIO_BUF_FRAMES * 2u];
static size_t s_partial_bytes;
static float s_partial_frame[2];
static int32_t s_partial_s32[2];
static atomic_bool s_volume_unlock;
static atomic_uint s_replay_gain = AUDIO_REPLAY_GAIN_UNITY;
static uint8_t s_last_volume = AUDIO_VOL_LEVEL_DEFAULT;
static eq_runtime_t s_eq_rt;

#define AUDIO_S32_SCALE 2147483648.0f

static inline int32_t audio_f32_to_s32(float v)
{
    if (v >= 1.0f) return INT32_MAX;
    if (v <= -1.0f) return INT32_MIN;
    if (!(v > -1.0f && v < 1.0f)) return 0; /* 防 NaN 溢出转 s32 未定义行为 */
    return (int32_t)(v * AUDIO_S32_SCALE);
}

/* ISR 水位放内部 RAM，用短临界区避免 64bit libatomic 调用。 */
static DRAM_ATTR portMUX_TYPE s_progress_lock = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR struct {
    bool active;
    unsigned next;
    uint64_t submitted;
    uint64_t completed;
    uint64_t due[I2S_DRAIN_EOFS];
} s_progress;

/* DMA EOF 含静音，实际提交水位必须等完整描述符周期再加 1 个 EOF 才保守确认。 */
static bool IRAM_ATTR audio_on_sent(i2s_chan_handle_t handle,
                                    i2s_event_data_t *event, void *user_data)
{
    (void)handle;
    (void)user_data;
    portENTER_CRITICAL_ISR(&s_progress_lock);
    if (s_progress.active && event->size == I2S_DMA_BUF_BYTES) {
        uint64_t due = s_progress.due[s_progress.next];
        s_progress.due[s_progress.next] = 0;
        if (due > s_progress.completed) {
            s_progress.completed = due;
        }
        if (++s_progress.next == I2S_DRAIN_EOFS) {
            s_progress.next = 0;
        }
    }
    portEXIT_CRITICAL_ISR(&s_progress_lock);
    return false;
}

static void progress_reset(void)
{
    portENTER_CRITICAL(&s_progress_lock);
    s_progress.active = false;
    s_progress.next = 0;
    s_progress.submitted = 0;
    s_progress.completed = 0;
    for (unsigned i = 0; i < I2S_DRAIN_EOFS; ++i) {
        s_progress.due[i] = 0;
    }
    portEXIT_CRITICAL(&s_progress_lock);
    s_partial_bytes = 0;
}

static void progress_submit(size_t frames)
{
    if (frames == 0) return;
    portENTER_CRITICAL(&s_progress_lock);
    s_progress.submitted += frames;
    /* next 在下一次 EOF 消费；其前一桶在第 9 次 EOF 才消费。 */
    unsigned slot = s_progress.next ? s_progress.next - 1u : I2S_DRAIN_EOFS - 1u;
    s_progress.due[slot] = s_progress.submitted;
    portEXIT_CRITICAL(&s_progress_lock);
}

/* 有线输出校准：1..30 -> 40..90%（解锁后延伸到 100% / 0dB）；0x00 为 DAC 最大音量。 */
static uint8_t volume_reg(uint8_t volume)
{
    if (volume == AUDIO_VOL_LEVEL_MUTE) return 0xFF;
    if (volume > AUDIO_VOL_LEVEL_MAX) volume = AUDIO_VOL_LEVEL_MAX;
    uint32_t max_pct = atomic_load(&s_volume_unlock) ? 100u : AUDIO_VOL_PERCENT_MAX;
    uint32_t percent = AUDIO_VOL_PERCENT_MIN +
                       (uint32_t)(volume - AUDIO_VOL_LEVEL_MIN) *
                       (max_pct - AUDIO_VOL_PERCENT_MIN) /
                       (AUDIO_VOL_LEVEL_MAX - AUDIO_VOL_LEVEL_MIN);
    if (percent > 100u) percent = 100u;
    return (uint8_t)(255u - percent * 255u / 100u);
}

static esp_err_t i2s_prepare(uint32_t sample_rate)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(AUDIO_I2S_NUM, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = I2S_DMA_DESC_NUM;
    chan_cfg.dma_frame_num = I2S_DMA_FRAME_NUM;
    /* 回调后、将空闲描述符交还 write 前清零；欠载不得循环重播旧样本。 */
    chan_cfg.auto_clear_after_cb = true;
    esp_err_t ret = i2s_new_channel(&chan_cfg, &s_tx, NULL);
    if (ret != ESP_OK) return ret;

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = BOARD_I2S_BCLK,
            .ws = BOARD_I2S_WS,
            .dout = BOARD_I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .bclk_inv = false,
                .mclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_XTAL;
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_128;
    std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    ret = i2s_channel_init_std_mode(s_tx, &std_cfg);
    if (ret != ESP_OK) return ret;

    /* 水位保护周期和字节帧边界依赖该几何，不能静默接受 SDK 调整尺寸。 */
    i2s_chan_info_t info = {0};
    ret = i2s_channel_get_info(s_tx, &info);
    if (ret != ESP_OK) return ret;
    if (info.total_dma_buf_size != I2S_DMA_DESC_NUM * I2S_DMA_BUF_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    const i2s_event_callbacks_t callbacks = { .on_sent = audio_on_sent };
    ret = i2s_channel_register_event_callback(s_tx, &callbacks, NULL);
    if (ret != ESP_OK) return ret;

    /* preload 游标跨调用延续；必须填满整链，避免 enable 后覆盖尚未发送的末描述符。 */
    memset(s_pcm, 0, sizeof(s_pcm));
    size_t remaining = info.total_dma_buf_size;
    while (remaining != 0) {
        size_t chunk = remaining < sizeof(s_pcm) ? remaining : sizeof(s_pcm);
        size_t loaded = 0;
        ret = i2s_channel_preload_data(s_tx, s_pcm, chunk, &loaded);
        if (ret != ESP_OK) return ret;
        if (loaded != chunk) return ESP_FAIL;
        remaining -= loaded;
    }
    return ESP_OK;
}

void audio_wired_stop(void)
{
    s_sample_rate = 0;
    /* 先禁止迟到 ISR 推进上一代水位；硬件操作仍严格先 mute 再断时钟。 */
    progress_reset();
    if (s_dac_initialized) {
        esp_err_t ret = cs43131_set_mute(true);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "DAC mute failed: %s; hold reset", esp_err_to_name(ret));
            cs43131_reset_for_sleep();
            s_dac_initialized = false;
        }
    }
    if (s_tx && s_enabled) {
        esp_err_t ret = i2s_channel_disable(s_tx);
        if (ret == ESP_OK || ret == ESP_ERR_INVALID_STATE) {
            s_enabled = false;
        } else {
            ESP_LOGE(TAG, "I2S disable failed: %s", esp_err_to_name(ret));
        }
    }
    if (s_tx && !s_enabled) {
        esp_err_t ret = i2s_del_channel(s_tx);
        if (ret == ESP_OK) {
            s_tx = NULL;
        } else {
            /* 不丢弃句柄，后续 stop/start 仍可尝试回收。 */
            ESP_LOGE(TAG, "I2S delete failed: %s", esp_err_to_name(ret));
        }
    }
}

void audio_wired_power_off(void)
{
    if (s_dac_initialized) {
        /* 软斜坡静音需要 I2S 时钟仍在运行，必须在 audio_wired_stop() 之前调用。 */
        cs43131_power_off();
        s_dac_initialized = false;
    }
    audio_wired_stop();
}

esp_err_t audio_wired_start(uint32_t sample_rate, uint8_t volume)
{
    if (sample_rate != 32000 && sample_rate != 44100 && sample_rate != 48000 &&
        sample_rate != 88200 && sample_rate != 96000) {
        return ESP_ERR_INVALID_ARG;
    }
    s_last_volume = volume;
    if (audio_wired_ready() && s_sample_rate == sample_rate) {
        return audio_wired_volume(volume);
    }
    audio_wired_stop();
    if (s_tx) return ESP_ERR_INVALID_STATE;

    eq_notify_sample_rate(sample_rate);

    esp_err_t ret;
    if (!s_dac_initialized) {
        ret = cs43131_init();
        if (ret != ESP_OK) {
            /* 初始化可能只写完部分寄存器，重试前复位但保留可复用总线。 */
            cs43131_reset_for_sleep();
            goto fail;
        }
        s_dac_initialized = true;
    }
    ret = cs43131_set_mute(true);
    if (ret != ESP_OK) goto fail;
    ret = cs43131_set_sample_rate(sample_rate);
    if (ret != ESP_OK) goto fail;
    ret = cs43131_set_volume(volume_reg(volume));
    if (ret != ESP_OK) goto fail;

    ret = i2s_prepare(sample_rate);
    if (ret != ESP_OK) goto fail;
    portENTER_CRITICAL(&s_progress_lock);
    s_progress.active = true;
    portEXIT_CRITICAL(&s_progress_lock);
    ret = i2s_channel_enable(s_tx);
    if (ret != ESP_OK) goto fail;
    s_enabled = true;
    ret = cs43131_set_mute(volume == AUDIO_VOL_LEVEL_MUTE);
    if (ret != ESP_OK) goto fail;
    s_sample_rate = sample_rate;
    return ESP_OK;

fail:
    ESP_LOGW(TAG, "wired start failed: %s", esp_err_to_name(ret));
    audio_wired_stop();
    return ret;
}

esp_err_t audio_wired_write(const float *pcm, size_t frames,
                            uint32_t timeout_ms, size_t *written_frames)
{
    if (!written_frames) return ESP_ERR_INVALID_ARG;
    *written_frames = 0;
    if (frames > AUDIO_BUF_FRAMES || (frames != 0 && !pcm) || timeout_ms == UINT32_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!audio_wired_ready()) return ESP_ERR_INVALID_STATE;
    if (frames == 0) return ESP_OK;
    if (s_partial_bytes &&
        (pcm[0] != s_partial_frame[0] || pcm[1] != s_partial_frame[1])) {
        return ESP_ERR_INVALID_ARG;  /* 不允许把上一帧的后半段换成新 PCM。 */
    }

    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    eq_snapshot(&s_eq_rt);
    uint32_t gain_q16 = atomic_load(&s_replay_gain);
    float gain_f = (float)gain_q16 * (1.0f / 65536.0f);
    bool bypass = (s_eq_rt.band_count == 0) && (gain_q16 == AUDIO_REPLAY_GAIN_UNITY);

    size_t start_frame = 0;
    if (s_partial_bytes) {
        s_pcm[0] = s_partial_s32[0];
        s_pcm[1] = s_partial_s32[1];
        start_frame = 1;
    }
    if (bypass) {
        for (size_t i = start_frame * 2u; i < frames * 2u; ++i) {
            s_pcm[i] = audio_f32_to_s32(pcm[i]);
        }
    } else {
        for (size_t f = start_frame; f < frames; ++f) {
            float l = eq_process_sample(&s_eq_rt, 0, pcm[2u * f]) * gain_f;
            float r = eq_process_sample(&s_eq_rt, 1, pcm[2u * f + 1u]) * gain_f;
            s_pcm[2u * f] = audio_f32_to_s32(l);
            s_pcm[2u * f + 1u] = audio_f32_to_s32(r);
        }
    }
    size_t total = frames * AUDIO_FRAME_BYTES;
    size_t offset = s_partial_bytes;
    for (;;) {
        size_t bytes = 0;
        /* IDF 会对每个描述符重计 timeout，改用非阻塞写和统一 deadline。 */
        esp_err_t ret = i2s_channel_write(s_tx, (const uint8_t *)s_pcm + offset,
                                          total - offset, &bytes, 0);
        offset += bytes;
        size_t whole_frames = offset / AUDIO_FRAME_BYTES;
        progress_submit(whole_frames - *written_frames);
        *written_frames = whole_frames;
        s_partial_bytes = offset % AUDIO_FRAME_BYTES;
        if (s_partial_bytes) {
            s_partial_frame[0] = pcm[whole_frames * 2u];
            s_partial_frame[1] = pcm[whole_frames * 2u + 1u];
            s_partial_s32[0] = s_pcm[whole_frames * 2u];
            s_partial_s32[1] = s_pcm[whole_frames * 2u + 1u];
        }
        if (ret != ESP_OK && ret != ESP_ERR_TIMEOUT) return ret;
        if (offset == total) return ESP_OK;
        if (esp_timer_get_time() >= deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
        if (esp_timer_get_time() >= deadline) return ESP_ERR_TIMEOUT;
    }
}

esp_err_t audio_wired_volume(uint8_t volume)
{
    s_last_volume = volume;
    if (!audio_wired_ready()) return ESP_ERR_INVALID_STATE;
    esp_err_t ret = cs43131_set_volume(volume_reg(volume));
    if (ret == ESP_OK) {
        ret = cs43131_set_mute(volume == AUDIO_VOL_LEVEL_MUTE);
    }
    if (ret != ESP_OK) {
        /* 音量/静音写失败不继续以未知音量发声。 */
        audio_wired_stop();
    }
    return ret;
}

void audio_set_volume_unlock(bool unlock)
{
    if (atomic_exchange(&s_volume_unlock, unlock) != unlock && audio_wired_ready()) {
        cs43131_set_volume(volume_reg(s_last_volume));
    }
}

bool audio_get_volume_unlock(void)
{
    return atomic_load(&s_volume_unlock);
}

void audio_set_replay_gain(uint32_t gain_q16)
{
    if (gain_q16 == 0 || gain_q16 > (AUDIO_REPLAY_GAIN_UNITY * 16u)) {
        gain_q16 = AUDIO_REPLAY_GAIN_UNITY;
    }
    atomic_store(&s_replay_gain, gain_q16);
}

uint64_t audio_wired_completed_frames(void)
{
    portENTER_CRITICAL(&s_progress_lock);
    uint64_t result = s_progress.completed;
    portEXIT_CRITICAL(&s_progress_lock);
    return result;
}

uint64_t audio_wired_submitted_frames(void)
{
    portENTER_CRITICAL(&s_progress_lock);
    uint64_t result = s_progress.submitted;
    portEXIT_CRITICAL(&s_progress_lock);
    return result;
}

bool audio_wired_ready(void)
{
    return s_enabled && s_sample_rate != 0;
}
