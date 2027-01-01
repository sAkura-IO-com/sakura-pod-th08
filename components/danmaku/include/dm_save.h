/**
 * @file dm_save.h
 * @brief Persistent save data for the TH08 engine (NVS blob on device).
 *
 * Pure fixed-width C struct + explicit little-endian encode/decode with CRC32
 * so the same code is testable on the host simulator (file) and on the ESP32
 * (NVS `pod_config_set_blob` via deep_worker).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace dm {

constexpr int kSaveChars = 12;
constexpr int kSaveDiffs = 5;    // 0..3 = E/N/H/L, 4 = Extra / Last Word
constexpr int kSaveSpells = 222; // spell numbers 0..221 (205..221 are Last Words)
constexpr size_t kSaveBlobBytes = 1280;

struct SaveData {
    uint32_t high_score[kSaveChars][kSaveDiffs];
    uint8_t spell_capture[kSaveSpells];    // 0 = never captured, else 1
    uint8_t spell_attempt[kSaveSpells];    // attempts (saturating at 255)
    uint16_t spell_best_left[kSaveSpells]; // best remaining spell time (frames) on capture
    uint8_t route_clear[9];                // cleared difficulty mask per route (bit per diff)
    uint8_t lw_clear[kSaveSpells - 205];   // cleared mask per Last Word (spell 205..221)
    uint32_t play_frames;
    uint32_t extra_captures;               // count of Last Word captures
};

/** Global in-memory save (loaded/saved by the host session). */
SaveData &game_save_data();

/** Dirty flag: set when records change; session writes to NVS and clears it. */
bool save_dirty();
void save_clear_dirty();
void save_mark_dirty();

/** Serialize into out (<= kSaveBlobBytes). Returns byte count or 0 on error. */
size_t save_encode(const SaveData &s, uint8_t *out, size_t cap);
/** Parse blob; returns false if magic/version/size/CRC invalid. */
bool save_decode(SaveData &s, const uint8_t *data, size_t size);

/** Record helpers called by the engine. diff 0..3 normal, 4 = Extra/Last Word. */
void save_record_score(int character, int diff, uint32_t score);
uint32_t save_best_score(int character, int diff);
void save_note_spell_attempt(int number);
void save_note_spell_capture(int number, int remaining_time);
void save_note_route_clear(int route, int diff);
void save_note_lw_clear(int spell_number, int diff);
void save_add_play_frames(int frames);

}  // namespace dm
