/**
 * @file dm_session.cpp
 * @brief Display/touch/scheduling glue for the new danmaku engine.
 *
 * The engine itself lives in components/danmaku and knows nothing about
 * the panel. In the standalone TH08 firmware this session owns the screen
 * from boot: it feeds 60 Hz ticks and presents the double-buffered RGB565
 * framebuffer directly over QSPI.
 */
#include "danmaku.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "dm_audio.h"
#include "dm_game.h"
#include "dm_save.h"

#include "esp_heap_caps.h"
#include "esp_lcd_touch.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "core/api/pod_audio.h"
#include "core/api/pod_config.h"
#include "core/hardware/display.h"
#include "core/hardware/touch.h"
#include "core/utils/deep_worker.h"
#include "core/utils/power_service.h"

namespace {

constexpr const char *TAG = "danmaku";
constexpr int kWidth = dm::kScreenW;
constexpr int kHeight = dm::kScreenH;
constexpr size_t kFrameBytes = size_t(kWidth) * kHeight * 2;
constexpr int64_t kTickUs = 16666;
constexpr const char *kSdPackPath = "/sdcard/th08/game_pack.bin";
constexpr const char *kHighScoreKey = "dm_hi";
// The full SD pack can be large (~25 MB with all assets/backgrounds/endings):
// only compact resident blobs are copied into PSRAM, while portraits (fce_*),
// stage backgrounds (bgr_*) and ending CGs (endcg_*) are streamed from SD on
// demand. Falls back to the embedded flash pack if the subset will not fit.
constexpr size_t kMaxSdPackBytes = 64u * 1024u * 1024u;
constexpr size_t kSdPackPsramReserve = 2u * 1024u * 1024u;
constexpr size_t kSdPackPostFreeReserve = 4608u * 1024u;  // 4.5 MB after subset

std::atomic_bool s_active{false};
std::atomic_bool s_stop{false};
std::atomic_bool s_key_pause{false};
std::atomic_bool s_key_bomb{false};
std::atomic_bool s_key_quit{false};
char s_error[192] = {};

void set_error(const char *text)
{
    std::snprintf(s_error, sizeof(s_error), "%s", text != nullptr ? text : "");
    ESP_LOGE(TAG, "%s", s_error);
}

struct PackView {
    const uint8_t *data = nullptr;
    size_t size = 0;
    void *owned = nullptr;
};

struct StoredConfig {
    int32_t high_score = 0;
    int32_t difficulty = 1;
    int32_t bgm = 70;
    int32_t sfx = 85;
    int32_t touch = 100;
    bool show_fps = false;
};

/* NVS touches flash, and flash writes are illegal from a PSRAM-backed task
 * stack. All config access therefore runs on the internal-stack worker. */
void load_config_worker(void *arg)
{
    StoredConfig *cfg = static_cast<StoredConfig *>(arg);
    cfg->high_score = pod_config_get_int(kHighScoreKey, 0);
    cfg->difficulty = pod_config_get_int("dm_diff", 1);
    cfg->bgm = pod_config_get_int("dm_bgm", 70);
    cfg->sfx = pod_config_get_int("dm_sfx", 85);
    cfg->touch = pod_config_get_int("dm_touch", 100);
    cfg->show_fps = pod_config_get_bool("dm_fps", false);
}

void save_settings_worker(void *arg)
{
    const dm::Settings *st = static_cast<const dm::Settings *>(arg);
    pod_config_set_int("dm_diff", st->difficulty);
    pod_config_set_int("dm_bgm", st->bgm_volume);
    pod_config_set_int("dm_sfx", st->sfx_volume);
    pod_config_set_int("dm_touch", st->touch_speed);
    pod_config_set_bool("dm_fps", st->show_fps);
}

void save_high_worker(void *arg)
{
    const uint32_t value = *static_cast<const uint32_t *>(arg);
    pod_config_set_int(kHighScoreKey, int32_t(value));
}

constexpr const char *kSaveKey = "dm_save";
struct SaveIo {
    uint8_t buf[dm::kSaveBlobBytes];
    size_t len = 0;
};
SaveIo s_save_io;

void load_save_worker(void *arg)
{
    auto *io = static_cast<SaveIo *>(arg);
    io->len = 0;
    size_t len = sizeof(io->buf);
    if (pod_config_get_blob(kSaveKey, io->buf, &len) == ESP_OK && len > 0) {
        io->len = len;
    }
}

void store_save_worker(void *arg)
{
    auto *io = static_cast<SaveIo *>(arg);
    pod_config_set_blob(kSaveKey, io->buf, io->len);
}

void flush_save_to_nvs()
{
    if (!dm::save_dirty()) return;
    const size_t n = dm::save_encode(dm::game_save_data(), s_save_io.buf,
                                     sizeof(s_save_io.buf));
    if (n > 0) {
        s_save_io.len = n;
        if (deep_worker_call(store_save_worker, &s_save_io)) {
            dm::save_clear_dirty();
        }
    }
}

bool load_embedded_pack(PackView &out, const char *reason);

// Streamed blob categories (kept on the SD card and read on demand via callback).
bool is_streamed_category(const char *name)
{
    // Stage title text sprites (`ant1_...`..`ant8_...`): the engine renders its
    // own stage title card banner, and skipping these saves ~620 KB PSRAM.
    // (`anm_t1` script blobs start with "anm_", so they are kept.)
    const bool title_sprite = std::strncmp(name, "ant", 3) == 0 &&
                              name[3] >= '0' && name[3] <= '9';
    return std::strncmp(name, "fce_", 4) == 0 ||    // dialogue portrait ANMs
           std::strncmp(name, "bgr_", 4) == 0 ||    // per-route stage backgrounds
           std::strncmp(name, "endcg_", 6) == 0 ||  // ending CG images
           std::strncmp(name, "staff_anm", 9) == 0 ||  // staff card ANM (streamed)
           title_sprite;
}

uint32_t rd32(const uint8_t *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
           (uint32_t(p[3]) << 24);
}

void wr32(uint8_t *p, uint32_t v)
{
    p[0] = uint8_t(v & 0xFF);
    p[1] = uint8_t((v >> 8) & 0xFF);
    p[2] = uint8_t((v >> 16) & 0xFF);
    p[3] = uint8_t((v >> 24) & 0xFF);
}

struct SdDirEntry { char name[17]; uint32_t off, size; };
SdDirEntry s_sd_dir[1024];
int s_sd_dir_count = 0;
FILE *s_sd_fp = nullptr;

void close_sd_streamer()
{
    dm::game_set_pack_reader(nullptr);
    if (s_sd_fp != nullptr) {
        std::fclose(s_sd_fp);
        s_sd_fp = nullptr;
    }
    s_sd_dir_count = 0;
}

long sd_stream_reader(const char *name, uint8_t *out, size_t cap)
{
    if (s_sd_fp == nullptr || name == nullptr) return 0;
    for (int i = 0; i < s_sd_dir_count; ++i) {
        if (std::strncmp(s_sd_dir[i].name, name, 16) != 0) continue;
        const uint32_t sz = s_sd_dir[i].size;
        if (out == nullptr) return long(sz);
        if (cap < sz) return 0;
        if (std::fseek(s_sd_fp, long(s_sd_dir[i].off), SEEK_SET) != 0) return 0;
        const size_t got = std::fread(out, 1, sz, s_sd_fp);
        return got == sz ? long(sz) : 0L;
    }
    return 0;
}

void register_sd_streamer(uint8_t *table, uint32_t count)
{
    s_sd_dir_count = 0;
    for (uint32_t i = 0; i < count && s_sd_dir_count < 1024; ++i) {
        const uint8_t *e = table + size_t(i) * 32;
        const uint16_t w = uint16_t(e[16] | (e[17] << 8));
        if (w != 0xFFFF) continue;
        SdDirEntry &d = s_sd_dir[s_sd_dir_count++];
        std::memcpy(d.name, e, 16);
        d.name[16] = 0;
        d.off = rd32(e + 20);
        d.size = rd32(e + 24);
    }
    s_sd_fp = std::fopen(kSdPackPath, "rb");
    if (s_sd_fp != nullptr) {
        dm::game_set_pack_reader(sd_stream_reader);
        ESP_LOGI(TAG, "SD stream reader ready (%d blobs indexed)", s_sd_dir_count);
    }
}

struct SpanCopy { uint32_t src_off, span, dst_off; };

int add_unique_span(SpanCopy *spans, int &n, uint32_t off, uint32_t span, uint32_t file_len)
{
    if (off == 0 || span == 0 || uint64_t(off) + uint64_t(span) > uint64_t(file_len)) return -1;
    for (int i = 0; i < n; ++i) {
        if (spans[i].src_off == off) return i;
    }
    spans[n].src_off = off;
    spans[n].span = span;
    spans[n].dst_off = 0;
    ++n;
    return n - 1;
}

void sort_spans(SpanCopy *spans, int n)
{
    for (int i = 1; i < n; ++i) {
        SpanCopy key = spans[i];
        int j = i - 1;
        while (j >= 0 && spans[j].src_off > key.src_off) {
            spans[j + 1] = spans[j];
            --j;
        }
        spans[j + 1] = key;
    }
}

uint32_t span_dst_for(const SpanCopy *spans, int n, uint32_t src_off, uint32_t fallback)
{
    for (int i = 0; i < n; ++i) {
        if (spans[i].src_off == src_off) return spans[i].dst_off;
    }
    return fallback;
}

bool load_pack(PackView &out)
{
    close_sd_streamer();
    FILE *file = std::fopen(kSdPackPath, "rb");
    if (file != nullptr) {
        std::fseek(file, 0, SEEK_END);
        const long flen_long = std::ftell(file);
        std::fseek(file, 0, SEEK_SET);
        const uint32_t file_len = flen_long > 0 ? uint32_t(flen_long) : 0;
        uint8_t hdr[24];
        uint8_t *table = nullptr;
        SpanCopy *spans = nullptr;
        if (file_len > 4096 && file_len <= kMaxSdPackBytes &&
            std::fread(hdr, 1, 24, file) == 24 &&
            std::memcmp(hdr, "DMPK", 4) == 0) {
            const uint32_t count = uint16_t(hdr[6] | (hdr[7] << 8));
            if (count > 0 && count <= 1024 && 24ull + uint64_t(count) * 32ull <= file_len) {
                table = static_cast<uint8_t *>(std::malloc(size_t(count) * 32));
                spans = static_cast<SpanCopy *>(std::malloc(size_t(count) * 2 * sizeof(SpanCopy)));
            }
            if (table != nullptr && spans != nullptr &&
                std::fread(table, 1, size_t(count) * 32, file) == size_t(count) * 32) {
                const uint32_t font_off = rd32(hdr + 12);
                const uint32_t bgm_off = rd32(hdr + 16);
                uint32_t font_len = 0;
                uint32_t bgm_len = 0;
                if (font_off != 0 && font_off + 7 <= file_len) {
                    uint8_t fh[7];
                    std::fseek(file, long(font_off), SEEK_SET);
                    if (std::fread(fh, 1, 7, file) == 7) {
                        font_len = 7u + uint32_t(fh[0] | (fh[1] << 8)) *
                                       uint32_t(fh[2] | (fh[3] << 8)) * uint32_t(fh[4]);
                        if (font_off + font_len > file_len) font_len = 0;
                    }
                }
                if (bgm_off != 0 && bgm_off + 4 <= file_len) {
                    uint8_t bh[4];
                    std::fseek(file, long(bgm_off), SEEK_SET);
                    if (std::fread(bh, 1, 4, file) == 4) {
                        const uint32_t bc = rd32(bh);
                        if (bc > 0 && bc <= 64) bgm_len = 4 + bc * 36;
                    }
                }

                int span_n = 0;
                uint32_t kept_count = 0;
                for (uint32_t i = 0; i < count; ++i) {
                    const uint8_t *e = table + size_t(i) * 32;
                    char nm[17];
                    std::memcpy(nm, e, 16);
                    nm[16] = 0;
                    if (is_streamed_category(nm)) continue;
                    const uint16_t w = uint16_t(e[16] | (e[17] << 8));
                    const uint16_t h = uint16_t(e[18] | (e[19] << 8));
                    const uint32_t off = rd32(e + 20);
                    const uint32_t mask = rd32(e + 24);
                    bool ok = false;
                    if (w == 0xFFFF) {
                        ok = add_unique_span(spans, span_n, off, mask, file_len) >= 0;
                    } else if (w > 0 && h > 0) {
                        const uint32_t pb = uint32_t(w) * h * 2;
                        if (add_unique_span(spans, span_n, off, pb, file_len) >= 0) {
                            ok = true;
                            if (mask != 0) {
                                const uint32_t mb = (e[28] & 1) ?
                                    (uint32_t((w + 7) >> 3) * h) : (uint32_t(w) * h);
                                add_unique_span(spans, span_n, mask, mb, file_len);
                            }
                        }
                    }
                    if (ok) ++kept_count;
                }

                sort_spans(spans, span_n);
                uint64_t cursor = 24ull + uint64_t(kept_count) * 32ull;
                for (int i = 0; i < span_n; ++i) cursor += (spans[i].span + 3u) & ~3u;
                cursor = (cursor + 3u) & ~uint64_t(3u);
                if (font_len) cursor = ((cursor + 3u) & ~uint64_t(3u)) + font_len;
                if (bgm_len) cursor = ((cursor + 3u) & ~uint64_t(3u)) + bgm_len;
                cursor = (cursor + 3u) & ~uint64_t(3u);
                const size_t subset_bytes = size_t(cursor);

                const size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
                const size_t psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
                if (kept_count > 0 && font_len > 0 &&
                    psram_largest > subset_bytes + kSdPackPsramReserve &&
                    psram_free > subset_bytes + kSdPackPostFreeReserve) {
                    uint8_t *mem = static_cast<uint8_t *>(
                        heap_caps_malloc(subset_bytes, MALLOC_CAP_SPIRAM));
                    if (mem != nullptr) {
                        std::memset(mem, 0, size_t(24 + kept_count * 32));
                        std::memcpy(mem, hdr, 24);
                        uint8_t *wcount = mem + 6;
                        wcount[0] = uint8_t(kept_count & 0xFF);
                        wcount[1] = uint8_t((kept_count >> 8) & 0xFF);

                        uint32_t pos = uint32_t(24 + kept_count * 32);
                        for (int i = 0; i < span_n; ++i) {
                            spans[i].dst_off = pos;
                            std::fseek(file, long(spans[i].src_off), SEEK_SET);
                            const size_t got = std::fread(mem + pos, 1, spans[i].span, file);
                            if (got != spans[i].span) {
                                ESP_LOGW(TAG, "short read on span %d", i);
                                heap_caps_free(mem);
                                mem = nullptr;
                                break;
                            }
                            pos = uint32_t((pos + spans[i].span + 3u) & ~3u);
                        }

                        if (mem != nullptr) {
                            uint32_t tpos = 24;
                            for (uint32_t i = 0; i < count; ++i) {
                                const uint8_t *e = table + size_t(i) * 32;
                                char nm[17];
                                std::memcpy(nm, e, 16);
                                nm[16] = 0;
                                if (is_streamed_category(nm)) continue;
                                const uint16_t w = uint16_t(e[16] | (e[17] << 8));
                                const uint32_t off = rd32(e + 20);
                                const uint32_t mask = rd32(e + 24);
                                uint32_t new_pix = 0, new_mask = 0;
                                bool present = false;
                                for (int k = 0; k < span_n; ++k) {
                                    if (spans[k].src_off == off) {
                                        new_pix = spans[k].dst_off;
                                        present = true;
                                        break;
                                    }
                                }
                                if (!present) continue;
                                if (w != 0xFFFF && mask != 0) {
                                    new_mask = span_dst_for(spans, span_n, mask, 0);
                                }
                                uint8_t *dst = mem + tpos;
                                std::memcpy(dst, e, 32);
                                wr32(dst + 20, new_pix);
                                if (w != 0xFFFF) wr32(dst + 24, new_mask);
                                tpos += 32;
                            }

                            if (font_len > 0) {
                                pos = (pos + 3u) & ~3u;
                                std::fseek(file, long(font_off), SEEK_SET);
                                std::fread(mem + pos, 1, font_len, file);
                                wr32(mem + 12, pos);
                                pos = uint32_t((pos + font_len + 3u) & ~3u);
                            } else {
                                wr32(mem + 12, 0);
                            }
                            if (bgm_len > 0) {
                                pos = (pos + 3u) & ~3u;
                                std::fseek(file, long(bgm_off), SEEK_SET);
                                std::fread(mem + pos, 1, bgm_len, file);
                                wr32(mem + 16, pos);
                                pos = uint32_t((pos + bgm_len + 3u) & ~3u);
                            } else {
                                wr32(mem + 16, 0);
                            }
                            wr32(mem + 8, pos);

                            std::fclose(file);
                            file = nullptr;
                            register_sd_streamer(table, count);
                            std::free(table);
                            std::free(spans);
                            out.data = mem;
                            out.size = pos;
                            out.owned = mem;
                            ESP_LOGI(TAG,
                                     "SD subset pack in PSRAM: %u resident bytes (%u entries kept, %u streamed-only excluded), psram free after=%u",
                                     unsigned(pos), unsigned(kept_count),
                                     unsigned(count - kept_count),
                                     unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
                            return true;
                        }
                    } else {
                        ESP_LOGW(TAG, "subset PSRAM alloc failed (%u bytes)", unsigned(subset_bytes));
                    }
                } else {
                    ESP_LOGW(TAG, "subset too large (%u B): free=%u largest=%u",
                             unsigned(subset_bytes), unsigned(psram_free),
                             unsigned(psram_largest));
                }
                // Even on embedded fallback, expose SD streaming so portraits and
                // per-route backgrounds can be streamed from the card.
                std::fclose(file);
                file = nullptr;
                register_sd_streamer(table, count);
            }
        }
        if (table != nullptr) std::free(table);
        if (spans != nullptr) std::free(spans);
        if (file != nullptr) std::fclose(file);
    }
    return load_embedded_pack(out, "embedded fallback");
}

bool load_embedded_pack(PackView &out, const char *reason)
{
    size_t embedded_size = 0;
    const unsigned char *embedded = danmaku_embedded_pack(&embedded_size);
    if (embedded != nullptr && embedded_size > 4096) {
        out.data = embedded;
        out.size = embedded_size;
        out.owned = nullptr;
        ESP_LOGI(TAG, "pack from flash (%u bytes, %s)", unsigned(embedded_size), reason);
        return true;
    }
    set_error("缺少游戏资源包：请把 game_pack.bin 放到 /sdcard/th08/");
    return false;
}

struct TouchSample {
    bool down = false;
    float x = 0;
    float y = 0;
};

void poll_touch(esp_lcd_touch_handle_t handle, TouchSample &out)
{
    if (handle == nullptr) {
        out.down = false;
        return;
    }
    esp_lcd_touch_read_data(handle);
    esp_lcd_touch_point_data_t point = {};
    uint8_t count = 0;
    if (esp_lcd_touch_get_data(handle, &point, &count, 1) == ESP_OK &&
        count > 0) {
        out.down = true;
        out.x = float(point.x);
        out.y = float(point.y);
    } else {
        out.down = false;
    }
}

}  // namespace

extern "C" bool danmaku_data_available(char *reason, unsigned reason_size)
{
    if (reason != nullptr && reason_size > 0) reason[0] = '\0';
    FILE *file = std::fopen(kSdPackPath, "rb");
    if (file != nullptr) {
        std::fclose(file);
        if (reason != nullptr && reason_size > 0) {
            std::snprintf(reason, reason_size, "资源包就绪：SD");
        }
        return true;
    }
    size_t size = 0;
    if (danmaku_embedded_pack(&size) != nullptr && size > 4096) {
        if (reason != nullptr && reason_size > 0) {
            std::snprintf(reason, reason_size, "资源包就绪：内置");
        }
        return true;
    }
    if (reason != nullptr && reason_size > 0) {
        std::snprintf(reason, reason_size,
                      "缺少游戏资源包\n请把 game_pack.bin 放到 /sdcard/th08/");
    }
    return false;
}

extern "C" const char *danmaku_last_error(void) { return s_error; }

extern "C" bool danmaku_session_is_active(void)
{
    return s_active.load(std::memory_order_acquire);
}

extern "C" void danmaku_session_request_stop(void)
{
    s_stop.store(true, std::memory_order_release);
}

extern "C" bool danmaku_session_button_event(int event)
{
    if (!s_active.load(std::memory_order_acquire)) return false;
    switch (event) {
        case 0:  // up short
            s_key_pause.store(true, std::memory_order_release);
            return true;
        case 2:  // down short
            s_key_bomb.store(true, std::memory_order_release);
            return true;
        case 1:  // up long
            s_key_quit.store(true, std::memory_order_release);
            return true;
        case 3:  // down long
            s_key_bomb.store(true, std::memory_order_release);
            return true;
        case 4:  // both
            s_key_pause.store(true, std::memory_order_release);
            return true;
        default:
            return false;
    }
}

extern "C" bool danmaku_session_run(void)
{
    if (s_active.exchange(true, std::memory_order_acq_rel)) return false;
    s_stop.store(false, std::memory_order_release);
    s_error[0] = '\0';

    PackView pack;
    if (!load_pack(pack)) {
        s_active.store(false, std::memory_order_release);
        return false;
    }

    pod_audio_pause();
    power_service_set_hold_awake(true);
    pod_audio_init();

    uint16_t *frames[2] = {};
    for (auto *&frame : frames) {
        frame = static_cast<uint16_t *>(heap_caps_aligned_alloc(
            64, kFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (frame == nullptr) {
            set_error("帧缓冲分配失败（PSRAM 不足）");
            break;
        }
        std::memset(frame, 0, kFrameBytes);
    }

    bool ok = false;
    bool pending = false;
    int front = 0;
    TouchSample touch;
    bool prev_down = false;
    esp_lcd_touch_handle_t touch_handle = touch_get_handle();
    const char *pack_memory = pack.owned != nullptr ? "sd" : "flash";

    bool pack_ready = false;
    if (frames[0] != nullptr && frames[1] != nullptr) {
        pack_ready = dm::game_init(pack.data, pack.size);
        if (!pack_ready && pack.owned != nullptr) {
            ESP_LOGW(TAG, "SD pack init failed; falling back to embedded pack");
            dm::game_shutdown();
            heap_caps_free(pack.owned);
            pack.owned = nullptr;
            pack_memory = "flash";
            if (load_embedded_pack(pack, "after SD init failure")) {
                pack_ready = dm::game_init(pack.data, pack.size);
            }
        }
    }
    if (pack_ready) {
        StoredConfig cfg;
        if (deep_worker_call(load_config_worker, &cfg)) {
            const int32_t saved_high = cfg.high_score;
            if (saved_high > 0) {
                dm::game_set_high_score(uint32_t(saved_high));
            }
            dm::Settings &st = dm::game_settings();
            st.difficulty = uint8_t(cfg.difficulty < 0 ? 0
                                    : (cfg.difficulty > 3 ? 3 : cfg.difficulty));
            st.bgm_volume = uint8_t(cfg.bgm < 0 ? 0 : (cfg.bgm > 100 ? 100 : cfg.bgm));
            st.sfx_volume = uint8_t(cfg.sfx < 0 ? 0 : (cfg.sfx > 100 ? 100 : cfg.sfx));
            st.touch_speed = uint8_t(cfg.touch < 60 ? 60
                                     : (cfg.touch > 160 ? 160 : cfg.touch));
            st.show_fps = cfg.show_fps;
            dm_audio::set_volumes(st.bgm_volume, st.sfx_volume);
        }
        // Load persistent records (scores / spell captures / clears).
        if (deep_worker_call(load_save_worker, &s_save_io) && s_save_io.len > 0) {
            if (dm::save_decode(dm::game_save_data(), s_save_io.buf, s_save_io.len)) {
                ESP_LOGI(TAG, "save loaded from NVS");
            } else {
                ESP_LOGW(TAG, "save blob invalid, starting fresh");
            }
        }
        const bool audio_ok = dm_audio::start(pack.data, pack.size);
        display_draw_frame_raw(frames[0], 0, 0, kWidth, kHeight);
        ESP_LOGI(TAG,
                 "start: %dx%d pack=%s psram=%u internal=%u",
                 kWidth, kHeight, pack_memory,
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));

        int64_t next_logic = esp_timer_get_time();
        int64_t next_render = next_logic;
        int64_t fps_window = next_logic;
        int frames_since = 0;
        int fps = 0;
        int64_t render_us_sum = 0;
        int64_t wait_us_sum = 0;
        int stat_frames = 0;
        uint32_t total_steps = 0;
        const int64_t loop_start = next_logic;
        uint32_t sfx_seen[dm::SFX_COUNT] = {};
        uint32_t high_saved = dm::game().high_score;
        dm::Mode last_mode = dm::game().mode;

        while (!s_stop.load(std::memory_order_acquire)) {
            const int64_t now = esp_timer_get_time();
            poll_touch(touch_handle, touch);

            dm::Input input;
            input.touch_down = touch.down;
            input.pressed = touch.down && !prev_down;
            input.released = !touch.down && prev_down;
            input.x = touch.x;
            input.y = touch.y;
            input.pause_pressed = s_key_pause.exchange(false);
            input.bomb_pressed = s_key_bomb.exchange(false);
            if (s_key_quit.exchange(false)) s_stop.store(true);
            prev_down = touch.down;

            int steps = 0;
            while (now >= next_logic && steps < 3) {
                dm::game_update(input);
                input.pressed = false;
                input.released = false;
                input.touch_down = false;
                next_logic += kTickUs;
                steps++;
            }
            total_steps += uint32_t(steps);
            if (now - next_logic > 120000) next_logic = now;

            for (int i = 0; i < dm::SFX_COUNT; ++i) {
                const uint32_t seq = dm::game().sfx_seq[i];
                if (seq != sfx_seen[i]) {
                    sfx_seen[i] = seq;
                    dm_audio::trigger(i);
                }
            }
            {
                dm::SeEvent se_ev[32];
                const int n_se = dm::game_emit_se_consume(dm::game(), se_ev, 32);
                for (int i = 0; i < n_se; ++i) {
                    dm_audio::play_se_logical(se_ev[i].id, se_ev[i].pan);
                }
            }
            dm_audio::set_music(dm::game().mode != dm::Mode::Paused &&
                                dm::game().mode != dm::Mode::Settings &&
                                !dm::game().music_stopped);
            dm_audio::set_volumes(
                (dm::game().settings.bgm_volume * dm::game().music_fade_pct) / 100,
                dm::game().settings.sfx_volume);
            {
                static const char *last_track = nullptr;
                const char *want = dm::game_bgm_name();
                if (want != last_track) {
                    last_track = want;
                    dm_audio::set_track(want);
                }
            }

            uint16_t *back = frames[front ^ 1];
            const int64_t render_start = esp_timer_get_time();
            dm::game_render(back);
            const int64_t render_done = esp_timer_get_time();

            const int64_t wait_start = esp_timer_get_time();
            if (pending) {
                display_wait_frame_raw();
                pending = false;
            }
            const int64_t wait_done = esp_timer_get_time();

            const esp_err_t err =
                display_draw_frame_raw_async(back, 0, 0, kWidth, kHeight);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "draw failed: %s", esp_err_to_name(err));
            }
            pending = true;
            front ^= 1;

            render_us_sum += render_done - render_start;
            wait_us_sum += wait_done - wait_start;
            stat_frames++;
            frames_since++;

            const dm::Mode mode = dm::game().mode;
            if (mode != last_mode &&
                (mode == dm::Mode::Paused || mode == dm::Mode::GameOver ||
                 mode == dm::Mode::Clear || mode == dm::Mode::Title)) {
                if (dm::game().high_score > high_saved) {
                    high_saved = dm::game().high_score;
                    deep_worker_call(save_high_worker, &high_saved);
                }
                flush_save_to_nvs();
            }
            last_mode = mode;

            if (dm::game_exit_requested()) {
                ESP_LOGI(TAG, "quit requested");
                break;
            }

            const int64_t after = esp_timer_get_time();
            if (after - fps_window >= 1000000) {
                fps = frames_since;
                frames_since = 0;
                fps_window = after;
                dm::game().fps_display = fps;
                char summary[1024];
                dm::game_debug_summary(summary, sizeof(summary));
                ESP_LOGI(TAG,
                         "fps=%d render=%lldus wait=%lldus steps=%u %s",
                         fps,
                         static_cast<long long>(render_us_sum / (stat_frames ? stat_frames : 1)),
                         static_cast<long long>(wait_us_sum / (stat_frames ? stat_frames : 1)),
                         unsigned(total_steps), summary);
                render_us_sum = 0;
                wait_us_sum = 0;
                stat_frames = 0;
                total_steps = 0;

            }

            next_render += kTickUs;
            const int64_t sleep_us = next_render - esp_timer_get_time();
            if (sleep_us > 1200) {
                vTaskDelay(pdMS_TO_TICKS(int(sleep_us / 1000)));
            }
            if (esp_timer_get_time() - next_render > 60000) {
                next_render = esp_timer_get_time();
            }
            if (esp_timer_get_time() - loop_start < 0) break;
        }

        if (pending) {
            display_wait_frame_raw();
        }
        if (dm::game().high_score > high_saved) {
            high_saved = dm::game().high_score;
            deep_worker_call(save_high_worker, &high_saved);
        }
        flush_save_to_nvs();
        dm_audio::stop();
        (void)audio_ok;
        ESP_LOGI(TAG, "session end: frames=%d high=%u",
                 dm::game().frame, unsigned(dm::game().high_score));
        ok = true;
    } else if (frames[0] == nullptr || frames[1] == nullptr) {
        set_error("PSRAM 不足，无法创建 460x460 双缓冲");
    } else {
        set_error("资源包解析失败");
    }

    if (pending) display_wait_frame_raw();
    for (auto *&frame : frames) {
        if (frame != nullptr) {
            heap_caps_free(frame);
            frame = nullptr;
        }
    }
    // Engine sprites/streams reference pack.owned or SD reader; tear down first.
    dm::game_shutdown();
    close_sd_streamer();
    if (pack.owned != nullptr) {
        heap_caps_free(pack.owned);
        pack.owned = nullptr;
    }
    power_service_set_hold_awake(false);
    s_active.store(false, std::memory_order_release);
    return ok;
}
