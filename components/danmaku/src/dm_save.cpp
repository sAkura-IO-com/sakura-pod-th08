/**
 * @file dm_save.cpp
 * @brief Implementation of TH08 persistent records.
 */
#include "dm_save.h"

#include <string.h>

namespace dm {
namespace {

SaveData s_save = {};
bool s_dirty = false;

constexpr uint32_t kSaveMagic = 0x53384854u;  // 'TH8S'
constexpr uint16_t kSaveVersion = 1;
// Packed body byte count (explicit little-endian fields, no struct padding).
constexpr size_t kBodyBytes = size_t(12 * 5 * 4) + size_t(222 * 2) + size_t(222 * 2) +
                              size_t(9 + 17 + 4 + 4);

uint32_t crc32_bytes(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & uint32_t(-int32_t(c & 1)));
    }
    return ~c;
}

void put_u16(uint8_t *p, uint16_t v) { p[0] = uint8_t(v & 0xFF); p[1] = uint8_t(v >> 8); }
void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = uint8_t(v & 0xFF); p[1] = uint8_t((v >> 8) & 0xFF);
    p[2] = uint8_t((v >> 16) & 0xFF); p[3] = uint8_t((v >> 24) & 0xFF);
}
uint16_t get_u16(const uint8_t *p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t get_u32(const uint8_t *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

}  // namespace

SaveData &game_save_data() { return s_save; }

bool save_dirty() { return s_dirty; }
void save_clear_dirty() { s_dirty = false; }
void save_mark_dirty() { s_dirty = true; }

size_t save_encode(const SaveData &s, uint8_t *out, size_t cap)
{
    const size_t needed = 12 + kBodyBytes + 4;
    if (out == nullptr || cap < needed || needed > kSaveBlobBytes) return 0;
    memset(out, 0, needed);
    put_u32(out + 0, kSaveMagic);
    put_u16(out + 4, kSaveVersion);
    put_u16(out + 6, uint16_t(kBodyBytes));

    uint8_t *body = out + 12;
    size_t o = 0;
    for (int c = 0; c < kSaveChars; ++c) {
        for (int d = 0; d < kSaveDiffs; ++d) {
            put_u32(body + o, s.high_score[c][d]);
            o += 4;
        }
    }
    memcpy(body + o, s.spell_capture, kSaveSpells); o += kSaveSpells;
    memcpy(body + o, s.spell_attempt, kSaveSpells); o += kSaveSpells;
    for (int i = 0; i < kSaveSpells; ++i) {
        put_u16(body + o, s.spell_best_left[i]);
        o += 2;
    }
    memcpy(body + o, s.route_clear, 9); o += 9;
    memcpy(body + o, s.lw_clear, kSaveSpells - 205); o += kSaveSpells - 205;
    put_u32(body + o, s.play_frames); o += 4;
    put_u32(body + o, s.extra_captures); o += 4;
    if (o != kBodyBytes) return 0;

    put_u32(out + 12 + kBodyBytes, crc32_bytes(out, 12 + kBodyBytes));
    return needed;
}

bool save_decode(SaveData &s, const uint8_t *data, size_t size)
{
    const size_t need = 12 + kBodyBytes + 4;
    if (data == nullptr || size < need) return false;
    if (get_u32(data + 0) != kSaveMagic) return false;
    if (get_u16(data + 4) != kSaveVersion) return false;
    if (get_u16(data + 6) != kBodyBytes) return false;
    if (get_u32(data + 12 + kBodyBytes) != crc32_bytes(data, 12 + kBodyBytes)) {
        return false;
    }
    SaveData tmp = {};
    const uint8_t *body = data + 12;
    size_t o = 0;
    for (int c = 0; c < kSaveChars; ++c) {
        for (int d = 0; d < kSaveDiffs; ++d) {
            tmp.high_score[c][d] = get_u32(body + o);
            o += 4;
        }
    }
    memcpy(tmp.spell_capture, body + o, kSaveSpells); o += kSaveSpells;
    memcpy(tmp.spell_attempt, body + o, kSaveSpells); o += kSaveSpells;
    for (int i = 0; i < kSaveSpells; ++i) {
        tmp.spell_best_left[i] = get_u16(body + o);
        o += 2;
    }
    memcpy(tmp.route_clear, body + o, 9); o += 9;
    memcpy(tmp.lw_clear, body + o, kSaveSpells - 205); o += kSaveSpells - 205;
    tmp.play_frames = get_u32(body + o); o += 4;
    tmp.extra_captures = get_u32(body + o); o += 4;
    if (o != kBodyBytes) return false;
    s = tmp;
    s_dirty = false;
    return true;
}

void save_record_score(int character, int diff, uint32_t score)
{
    if (character < 0 || character >= kSaveChars || diff < 0 || diff >= kSaveDiffs) return;
    if (score > s_save.high_score[character][diff]) {
        s_save.high_score[character][diff] = score;
        s_dirty = true;
    }
}

uint32_t save_best_score(int character, int diff)
{
    if (character < 0 || character >= kSaveChars || diff < 0 || diff >= kSaveDiffs) return 0;
    return s_save.high_score[character][diff];
}

void save_note_spell_attempt(int number)
{
    if (number < 0 || number >= kSaveSpells) return;
    if (s_save.spell_attempt[number] < 255) s_save.spell_attempt[number]++;
    s_dirty = true;
}

void save_note_spell_capture(int number, int remaining_time)
{
    if (number < 0 || number >= kSaveSpells) return;
    s_save.spell_capture[number] = 1;
    const uint16_t left = uint16_t(remaining_time > 0 ? remaining_time : 0);
    if (s_save.spell_best_left[number] == 0 || left > s_save.spell_best_left[number]) {
        s_save.spell_best_left[number] = left;
    }
    if (number >= 205) s_save.extra_captures++;
    s_dirty = true;
}

void save_note_route_clear(int route, int diff)
{
    if (route < 0 || route >= 9 || diff < 0 || diff > 4) return;
    s_save.route_clear[route] |= uint8_t(1u << (diff & 7));
    s_dirty = true;
}

void save_note_lw_clear(int spell_number, int diff)
{
    if (spell_number < 205 || spell_number >= kSaveSpells || diff < 0 || diff > 4) return;
    s_save.lw_clear[spell_number - 205] |= uint8_t(1u << (diff & 7));
    s_dirty = true;
}

void save_add_play_frames(int frames)
{
    if (frames > 0) s_save.play_frames += uint32_t(frames);
}

}  // namespace dm
