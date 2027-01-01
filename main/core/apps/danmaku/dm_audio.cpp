#include "dm_audio.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "core/api/pod_audio.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace dm_audio {
namespace {

constexpr const char *TAG = "dm_audio";
constexpr int kLogicalCount = 46;
constexpr int kSampleCount = 36;
constexpr int kMaxVoices = 16;
constexpr int kQueueSize = 128;  // power of two
constexpr int kBlock = 512;
constexpr int kChannels = 2;
constexpr int kBgmBuffer = 16 * 1024;
constexpr float kSfxGain = 0.62f;
constexpr float kMusicGain = 0.32f;
constexpr float kSfxSourceRate = 22050.0f;
constexpr float kOutRate = 44100.0f;

struct Voice {
    const int16_t *pcm = nullptr;
    uint32_t samples = 0;
    float pos = 0.0f;
    float gain_l = 0.0f;
    float gain_r = 0.0f;
    bool playing = false;
};

struct BgmTrack {
    uint32_t start = 0;
    uint32_t total = 0;   // on-disk PCM byte count
    uint32_t intro = 0;   // loop start byte offset within PCM
    uint32_t rate = 44100;
    uint32_t bps = 176400;
    char name[17] = {};
};

struct TrackEntry {
    char name[17];
    uint32_t start, total, intro, rate, bps;
};

std::atomic<bool> s_running{false};
std::atomic<bool> s_task_done{true};
bool s_started = false;
std::atomic<bool> s_music{true};
std::atomic<int> s_bgm_volume{70};
std::atomic<int> s_sfx_volume{85};
std::atomic<int> s_pending_track{-1};

TrackEntry s_tracks[64];
int s_track_count = 0;
int s_current_track = -1;

// Logical sound index (0..45) -> sample pointer inside resident pack.
const uint8_t *s_logic_pcm[kLogicalCount] = {};
uint32_t s_logic_bytes[kLogicalCount] = {};

Voice s_voices[kMaxVoices];
uint32_t s_rr_cursor = 0;

// Lock-free SPSC queue of packed (id << 16 | (pan & 0xFFFF)).
std::atomic<uint32_t> s_q_head{0};
std::atomic<uint32_t> s_q_tail{0};
uint32_t s_queue[kQueueSize];

// Legacy semantic triggers (0..10) forwarded from dm_session.
std::atomic<uint32_t> s_triggers[11];
uint32_t s_seen[11] = {};

pod_audio_stream_t s_stream = 0;
FILE *s_bgm_file = nullptr;
BgmTrack s_track;
uint8_t *s_bgm_buffer = nullptr;
int s_bgm_offset = 0;
int s_bgm_fill = 0;
uint64_t s_bgm_cursor = 0;    // bytes into current segment
uint32_t s_seg_start = 0;     // byte offset of current segment in file PCM
uint32_t s_seg_len = 0;       // byte length of current segment

float s_mix[kBlock * kChannels];

struct PackBlob {
    const uint8_t *data;
    uint32_t size;
};

uint32_t le32(const uint8_t *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
           (uint32_t(p[3]) << 24);
}

bool find_blob(const uint8_t *pack, size_t pack_size, const char *name,
               PackBlob &out)
{
    const uint16_t count = uint16_t(pack[6] | (pack[7] << 8));
    const size_t table = 24;
    if (table + size_t(count) * 32 > pack_size) return false;
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t *entry = pack + table + size_t(i) * 32;
        if (std::strncmp(reinterpret_cast<const char *>(entry), name, 16) != 0) {
            continue;
        }
        const uint16_t w = uint16_t(entry[16] | (entry[17] << 8));
        if (w != 0xFFFF) return false;
        const uint32_t offset = le32(entry + 20);
        const uint32_t size = le32(entry + 24);
        if (size_t(offset) + size > pack_size) return false;
        out.data = pack + offset;
        out.size = size;
        return true;
    }
    return false;
}

// Original SoundEffects.cpp tables (verbatim).
const char *const kSampleBlobs[kSampleCount] = {
    "se_plst00", "se_enep00", "se_pldead00", "se_power0", "se_power1", "se_tan00",
    "se_tan01", "se_tan02", "se_ok00", "se_cancel00", "se_select00", "se_gun00",
    "se_cat00", "se_lazer00", "se_lazer01", "se_enep01", "se_nep00", "se_damage00",
    "se_item00", "se_kira00", "se_kira01", "se_kira02", "se_extend", "se_timeout",
    "se_graze", "se_powerup", "se_pause", "se_cardget", "se_option", "se_damage01",
    "se_timeout2", "se_opshow", "se_ophide", "se_invalid", "se_slash", "se_item01",
};
const int16_t kDefSample[kLogicalCount] = {
    0, 0, 1, 1, 2, 3, 4, 5, 6, 7, 8, 9,
    10, 11, 12, 5, 13, 14, 15, 16, 17, 18, 5, 6,
    7, 19, 20, 21, 22, 23, 24, 25, 24, 19, 26, 27,
    28, 29, 30, 31, 32, 33, 34, 34, 35, 8,
};
const int16_t kDefVolume[kLogicalCount] = {
    -1900, -2100, -1200, -1500, -1100, -700, -700, -1900, -2200, -2400, -1100, -1100,
    -1500, -1500, -1000, -1100, -1300, -1400, -900, -400, -880, -1500, -300, -1800,
    -1800, -1100, -1300, -1500, -500, -500, -1100, -800, -1200, -500, -800, -800,
    -800, -700, -300, -800, -800, -200, 0, -600, -800, -100,
};
// 11 semantic SFX_* slots mapped onto logical IDs.
const int16_t kSemanticToLogical[11] = {
    15,  // SFX_SHOT       -> se_tan00 (moderate vol)
    2,   // SFX_HIT        -> se_enep00
    18,  // SFX_ENEMY_DEATH-> se_enep01 (larger enemy explosion)
    19,  // SFX_ITEM       -> se_item00
    4,   // SFX_PDEATH     -> se_pldead00
    25,  // SFX_BOMB       -> se_kira00
    30,  // SFX_GRAZE      -> se_graze
    14,  // SFX_SPELL      -> se_cat00 (spell declaration, matches SpellPresentation)
    31,  // SFX_POWER      -> se_powerup
    12,  // SFX_SELECT     -> se_select00
    10,  // SFX_OK         -> se_ok00
};

bool load_bgm_table(const uint8_t *pack, size_t pack_size)
{
    if (pack_size < 24) return false;
    const uint32_t offset = le32(pack + 16);
    if (offset == 0 || size_t(offset) + 4 > pack_size) return false;
    const uint32_t count = le32(pack + offset);
    if (count > 64 || size_t(offset) + 4 + size_t(count) * 36 > pack_size) {
        return false;
    }
    s_track_count = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *entry = pack + offset + 4 + size_t(i) * 36;
        TrackEntry &t = s_tracks[i];
        memcpy(t.name, entry, 16);
        t.name[16] = 0;
        t.start = le32(entry + 16);
        t.total = le32(entry + 20);
        t.intro = le32(entry + 24);
        t.rate = le32(entry + 28);
        t.bps = le32(entry + 32);
    }
    s_track_count = int(count);
    return count > 0;
}

int find_track(const char *name)
{
    if (name == nullptr) return -1;
    for (int i = 0; i < s_track_count; ++i) {
        // Accept "th08_04", "th08_04.wav", or MIDI-style "th08_04" from endings.
        if (std::strncmp(s_tracks[i].name, name, 16) == 0) return i;
        const size_t n = std::strlen(name);
        if (n >= 7 && n <= 12 && std::strncmp(s_tracks[i].name, name, n) == 0) {
            const char *p = s_tracks[i].name + n;
            if (*p == 0 || (*p == '.' && p[1] == 'w')) return i;
        }
    }
    return -1;
}

void apply_track(int index)
{
    if (index < 0 || index >= s_track_count) return;
    const TrackEntry &t = s_tracks[index];
    s_track.start = t.start;
    s_track.total = t.total;
    s_track.intro = t.intro < t.total ? t.intro : 0;
    s_track.rate = t.rate;
    s_track.bps = t.bps;
    std::snprintf(s_track.name, sizeof(s_track.name), "%s", t.name);
    s_current_track = index;
    s_seg_start = 0;
    s_seg_len = s_track.total;
    s_bgm_cursor = 0;
    s_bgm_offset = 0;
    s_bgm_fill = 0;
    if (s_bgm_file != nullptr) {
        std::fseek(s_bgm_file, long(s_track.start), SEEK_SET);
    }
    ESP_LOGI(TAG, "bgm now %s (intro=%u total=%u)", s_track.name,
             unsigned(s_track.intro), unsigned(s_track.total));
}

void close_bgm()
{
    if (s_bgm_file != nullptr) {
        std::fclose(s_bgm_file);
        s_bgm_file = nullptr;
    }
}

void open_bgm()
{
    close_bgm();
    const char *paths[] = {"/sdcard/th08/thbgm.dat", "/sdcard/thbgm.dat"};
    for (const char *path : paths) {
        s_bgm_file = std::fopen(path, "rb");
        if (s_bgm_file != nullptr) {
            ESP_LOGI(TAG, "bgm source: %s", path);
            break;
        }
    }
    if (s_bgm_file == nullptr) {
        ESP_LOGW(TAG, "thbgm.dat not found, music disabled");
        s_track.total = 0;
        s_current_track = -1;
        return;
    }
    if (s_current_track >= 0) {
        const int idx = s_current_track;
        s_current_track = -1;
        apply_track(idx);
    }
}

void advance_bgm_segment()
{
    // At end of first pass switch to loop segment [intro, total), then repeat it.
    const uint32_t next_start = s_track.intro;
    s_seg_start = next_start;
    s_seg_len = s_track.total - next_start;
    s_bgm_cursor = 0;
    if (s_bgm_file != nullptr) {
        std::fseek(s_bgm_file, long(s_track.start + next_start), SEEK_SET);
    }
}

void refill_bgm()
{
    if (s_bgm_file == nullptr || s_bgm_buffer == nullptr || s_seg_len == 0) return;
    const int bpf = s_track.bps >= s_track.rate * 4 ? 4 : 2;
    const int leftover = (s_bgm_fill > s_bgm_offset) ? (s_bgm_fill - s_bgm_offset) : 0;
    const int usable_leftover = leftover - (leftover % bpf);

    uint32_t remaining = s_bgm_cursor < s_seg_len ? s_seg_len - uint32_t(s_bgm_cursor) : 0;
    if (remaining == 0) {
        advance_bgm_segment();
        remaining = s_seg_len;
    }
    size_t want = kBgmBuffer - size_t(usable_leftover);
    if (want > remaining) want = size_t(remaining);
    if (want == 0) {
        s_bgm_offset = 0;
        s_bgm_fill = 0;
        return;
    }
    if (usable_leftover > 0) {
        memmove(s_bgm_buffer, s_bgm_buffer + s_bgm_offset, size_t(usable_leftover));
    }
    const size_t read = std::fread(s_bgm_buffer + usable_leftover, 1, want, s_bgm_file);
    s_bgm_offset = 0;
    s_bgm_fill = usable_leftover + int(read);
    s_bgm_cursor += read;
    if (read < want) {
        // Unexpected short read: rewind to loop point and reset cleanly.
        advance_bgm_segment();
        s_bgm_offset = 0;
        s_bgm_fill = 0;
    }
}

inline void push_queue(uint32_t value)
{
    const uint32_t tail = s_q_tail.load(std::memory_order_relaxed);
    const uint32_t next = (tail + 1) & (kQueueSize - 1);
    if (next == s_q_head.load(std::memory_order_acquire)) return;  // full: drop
    s_queue[tail] = value;
    s_q_tail.store(next, std::memory_order_release);
}

void start_voice(int id, int pan)
{
    if (id < 0 || id >= kLogicalCount) return;
    if (s_logic_pcm[id] == nullptr || s_logic_bytes[id] < 4) return;
    if (pan < -1000) pan = -1000;
    if (pan > 1000) pan = 1000;

    // Find a free voice; steal round-robin if all 16 are active.
    int slot = -1;
    for (int i = 0; i < kMaxVoices; ++i) {
        const int cand = int((s_rr_cursor + uint32_t(i)) % kMaxVoices);
        if (!s_voices[cand].playing) { slot = cand; break; }
    }
    if (slot < 0) {
        slot = int(s_rr_cursor % kMaxVoices);
    }
    s_rr_cursor = (uint32_t(slot) + 1u);

    float linear = float(int(kDefVolume[id]) + 5000) / 5000.0f;
    if (linear < 0.0f) linear = 0.0f;
    const float gain = linear * kSfxGain * float(s_sfx_volume.load()) / 100.0f;
    const float pf = float(pan) / 1000.0f;
    const float pl = pf < 0.0f ? 1.0f : (1.0f - pf);
    const float pr = pf > 0.0f ? 1.0f : (1.0f + pf);

    Voice &v = s_voices[slot];
    v.pcm = reinterpret_cast<const int16_t *>(s_logic_pcm[id]);
    v.samples = s_logic_bytes[id] / 2;
    v.pos = 0.0f;
    v.gain_l = gain * pl;
    v.gain_r = gain * pr;
    v.playing = true;
}

void process_triggers()
{
    // Legacy semantic triggers map onto logical IDs.
    for (int i = 0; i < 11; ++i) {
        const uint32_t seq = s_triggers[i].load(std::memory_order_relaxed);
        if (seq == s_seen[i]) continue;
        const uint32_t n = seq - s_seen[i];
        s_seen[i] = seq;
        for (uint32_t k = 0; k < (n > 4 ? 4 : n); ++k) {
            push_queue(uint32_t(kSemanticToLogical[i]) << 16);
        }
    }

    // Pop queued logical events and merge by ID (original SoundEffects::process
    // averages pan across repeated same-frame triggers and plays one voice per ID).
    int ids[12];
    int pan_sum[12];
    int counts[12];
    int n_ids = 0;
    uint32_t head = s_q_head.load(std::memory_order_relaxed);
    const uint32_t tail = s_q_tail.load(std::memory_order_acquire);
    while (head != tail) {
        const uint32_t val = s_queue[head];
        head = (head + 1) & (kQueueSize - 1);
        const int id = int(val >> 16);
        const int pan = int(int16_t(val & 0xFFFF));
        int found = -1;
        for (int i = 0; i < n_ids; ++i) {
            if (ids[i] == id) { found = i; break; }
        }
        if (found >= 0) {
            pan_sum[found] += pan;
            counts[found]++;
        } else if (n_ids < 12) {
            ids[n_ids] = id;
            pan_sum[n_ids] = pan;
            counts[n_ids] = 1;
            n_ids++;
        }
    }
    s_q_head.store(head, std::memory_order_release);
    for (int i = 0; i < n_ids; ++i) {
        start_voice(ids[i], counts[i] > 0 ? pan_sum[i] / counts[i] : 0);
    }
}

void mix_sfx(float *mix, int frames)
{
    const float step = kSfxSourceRate / kOutRate;  // 0.5 for 22050 -> 44100
    for (int i = 0; i < kMaxVoices; ++i) {
        Voice &v = s_voices[i];
        if (!v.playing) continue;
        for (int f = 0; f < frames; ++f) {
            const uint32_t p0 = uint32_t(v.pos);
            if (p0 >= v.samples) {
                v.playing = false;
                break;
            }
            const uint32_t p1 = p0 + 1 < v.samples ? p0 + 1 : p0;
            const float frac = v.pos - float(p0);
            const float s0 = float(v.pcm[p0]);
            const float s1 = float(v.pcm[p1]);
            const float val = (s0 + (s1 - s0) * frac) * (1.0f / 32768.0f);
            mix[f * 2 + 0] += val * v.gain_l;
            mix[f * 2 + 1] += val * v.gain_r;
            v.pos += step;
        }
    }
}

void mix_music(float *mix, int frames)
{
    if (s_bgm_file == nullptr || s_track.total == 0 || !s_music.load()) return;
    const bool stereo = s_track.bps >= s_track.rate * 4;
    const int bytes_per_frame = stereo ? 4 : 2;
    for (int f = 0; f < frames; ++f) {
        if (s_bgm_offset + bytes_per_frame > s_bgm_fill) {
            refill_bgm();
            if (s_bgm_fill <= 0) break;
        }
        const uint8_t *p = s_bgm_buffer + s_bgm_offset;
        const int16_t left = int16_t(uint16_t(p[0] | (p[1] << 8)));
        const int16_t right = stereo ? int16_t(uint16_t(p[2] | (p[3] << 8))) : left;
        const float gain = kMusicGain * float(s_bgm_volume.load()) / 100.0f;
        mix[f * 2 + 0] += float(left) * (gain / 32768.0f);
        mix[f * 2 + 1] += float(right) * (gain / 32768.0f);
        s_bgm_offset += bytes_per_frame;
    }
}

void audio_task(void *arg)
{
    (void)arg;
    while (s_running.load()) {
        const int pending_track = s_pending_track.exchange(-1);
        if (pending_track >= 0) apply_track(pending_track);
        process_triggers();

        std::memset(s_mix, 0, sizeof(float) * kBlock * kChannels);
        mix_music(s_mix, kBlock);
        mix_sfx(s_mix, kBlock);
        for (int i = 0; i < kBlock * kChannels; ++i) {
            if (s_mix[i] > 1.0f) s_mix[i] = 1.0f;
            if (s_mix[i] < -1.0f) s_mix[i] = -1.0f;
        }
        size_t written = 0;
        const esp_err_t err = pod_audio_stream_write(s_stream, s_mix, kBlock,
                                                     200, &written);
        if (err != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    s_running.store(false);
    s_task_done.store(true);
    vTaskDelete(nullptr);
}

}  // namespace

bool start(const uint8_t *pack, size_t pack_size)
{
    if (s_started) return true;
    if (pack == nullptr || pack_size < 32) return false;

    audio_stream_config_t config = {};
    config.sample_rate = 44100;
    config.channels = 2;
    config.usage = AUDIO_USAGE_SYSTEM;
    config.session = 0;
    config.paused = false;
    if (pod_audio_stream_open(&config, &s_stream) != ESP_OK) {
        ESP_LOGW(TAG, "audio stream open failed");
        return false;
    }
    pod_audio_stream_set_gain(s_stream, 32768);

    // Reset per-session logical sample table; multiple logical IDs share one
    // decoded 22050 Hz mono s16le sample blob stored once in the pack.
    memset(s_logic_pcm, 0, sizeof(s_logic_pcm));
    memset(s_logic_bytes, 0, sizeof(s_logic_bytes));
    const uint8_t *sample_pcm[kSampleCount] = {};
    uint32_t sample_sz[kSampleCount] = {};
    int found_samples = 0;
    for (int s = 0; s < kSampleCount; ++s) {
        PackBlob view{};
        if (find_blob(pack, pack_size, kSampleBlobs[s], view)) {
            sample_pcm[s] = view.data;
            sample_sz[s] = view.size;
            found_samples++;
        }
    }
    for (int id = 0; id < kLogicalCount; ++id) {
        const int s = kDefSample[id];
        if (sample_pcm[s] != nullptr) {
            s_logic_pcm[id] = sample_pcm[s];
            s_logic_bytes[id] = sample_sz[s];
        }
    }
    for (int i = 0; i < kMaxVoices; ++i) s_voices[i] = Voice{};
    s_q_head.store(0);
    s_q_tail.store(0);
    for (int i = 0; i < 11; ++i) { s_triggers[i].store(0); s_seen[i] = 0; }

    s_bgm_buffer = static_cast<uint8_t *>(
        heap_caps_malloc(kBgmBuffer, MALLOC_CAP_SPIRAM));
    if (s_bgm_buffer == nullptr) {
        ESP_LOGW(TAG, "no PSRAM for bgm buffer");
    }
    load_bgm_table(pack, pack_size);
    s_current_track = find_track("th08_00.wav");
    open_bgm();

    s_running.store(true);
    s_task_done.store(false);
    if (xTaskCreatePinnedToCore(audio_task, "dm_audio", 8192, nullptr, 5, nullptr,
                                1) != pdPASS) {
        s_running.store(false);
        pod_audio_stream_close(s_stream);
        return false;
    }
    s_started = true;
    ESP_LOGI(TAG, "audio ready (%d/%d SFX samples, %d BGM tracks, 46 logical IDs)",
             found_samples, kSampleCount, s_track_count);
    return true;
}

void stop()
{
    if (s_running.load()) {
        s_running.store(false);
        for (int i = 0; i < 60 && !s_task_done.load(); ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    close_bgm();
    pod_audio_stream_close(s_stream);
    s_stream = 0;
    if (s_bgm_buffer != nullptr) {
        heap_caps_free(s_bgm_buffer);
        s_bgm_buffer = nullptr;
    }
    s_started = false;
}

void trigger(int effect)
{
    if (effect < 0 || effect >= 11) return;
    s_triggers[effect].fetch_add(1, std::memory_order_relaxed);
}

void play_se_logical(int id, int pan)
{
    if (id < 0 || id >= kLogicalCount) return;
    if (pan < -1000) pan = -1000;
    if (pan > 1000) pan = 1000;
    push_queue(uint32_t(id) << 16 | uint32_t(pan & 0xFFFF));
}

void set_music(bool on) { s_music.store(on); }

void set_track(const char *name)
{
    if (name == nullptr) return;
    const int idx = find_track(name);
    if (idx < 0 || idx == s_current_track) return;
    s_pending_track.store(idx);
    ESP_LOGI(TAG, "bgm request %s", name);
}

void set_volumes(int bgm_percent, int sfx_percent)
{
    if (bgm_percent < 0) bgm_percent = 0;
    if (bgm_percent > 100) bgm_percent = 100;
    if (sfx_percent < 0) sfx_percent = 0;
    if (sfx_percent > 100) sfx_percent = 100;
    s_bgm_volume.store(bgm_percent);
    s_sfx_volume.store(sfx_percent);
}

}  // namespace dm_audio
