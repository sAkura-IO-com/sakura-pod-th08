/**
 * @file dm_game.h
 * @brief Core data model of the new SakuraPod danmaku engine.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "dm_gfx.h"
#include "../src/dm_anm.h"

namespace dm {

constexpr int kMaxBullets = 1600;
constexpr int kMaxEnemies = 64;
constexpr int kMaxShots = 96;
constexpr int kMaxItems = 128;
constexpr int kMaxParticles = 192;
constexpr int kMaxLasers = 96;

enum BulletFlags : uint8_t {
    BF_GRAZE = 1,
    BF_GRAZED = 2,
    BF_ADD = 4,
};

struct BulletExtraDef {
    uint32_t flags = 0;
    int32_t mode = 0;
    int32_t ia = 0, ib = 0;
    float fa = 0, fb = 0;
};

struct ExtraState {
    int32_t cur = 0, ia = 0, ib = 0, ic = 0;
    float fa = 0, fb = 0;
    float vx = 0, vy = 0;
};

struct ExtraChain {
    BulletExtraDef slot[18];
};

struct SeEvent {
    int16_t id = 0;
    int16_t pan = 0;   // -1000..1000 (original SoundEffects pan scale)
};

struct ScreenFx {
    int32_t type = -1;      // 3=Flash, 7=EnvelopeShake, 1=Shake, 0=FadeIn, 4=FadeOut
    int32_t duration = 0;
    int32_t a = 0, b = 0, c = 0;
    int32_t timer = 0;
    int32_t alpha = 0;
    uint32_t color = 0;
};

struct FxItem {
    uint16_t kind = 0;               // 0 = unused
    uint16_t owner_ecl = 0xFFFF;     // owner ECL slot for attached fx
    float cx = 0, cy = 0;            // ECL px position (or anchor)
    float age = 0, life = 60;
    float angle = 0, speed = 0;
    float radius = 0, target_radius = 0;
    float ax = 1, ay = 0, vy = 0;
    uint32_t color = 0xFFFFFFFFu;
};

struct Bullet {
    float x, y;
    float vx, vy;
    float speed;
    float angle;    // degrees
    float curve;    // degrees per frame
    float accel;    // px per frame^2 along the current angle
    const Sprite *spr;
    // ECL "extra" transform (speed/angle change after a delay).
    float extra_speed;
    float extra_angle;
    uint16_t extra_delay;
    uint16_t extra_repeat;
    uint16_t extra_timer;
    uint8_t extra_mode;  // 0 none, 1 angle+delta, 2 aim+delta
    uint8_t reisen;      // illusion state (natives 12 / 14)
    uint32_t ex_flags = 0;    // active bullet-extra transform flags
    uint32_t ex_bflags = 0;   // bullet flags word (shoot arg7)
    uint16_t ex_cur = 0;      // current_extra cursor (0..18)
    int16_t ex_chain = -1;    // shared chain in Game::ex_chain_pool
    int16_t transform_sound = 25;
    int32_t ex_despawn_prot = 0;
    uint16_t ex_despawn_cnt = 0;
    ExtraState ex_st[7];      // st[0]=1, st[1]=0x10, st[2]=0x20, st[3]=0x40/80/100, st[4]=bounce, st[5]=0x20000, st[6]=wrap
    uint8_t ex_state = 1;     // 1 = normal, 5 = dissolving (extra 0x40000)
    uint8_t dissolve_timer = 0;
    uint8_t r;      // collision radius
    uint8_t flags;
    uint8_t life;   // 0 = infinite
    uint8_t alive;
};

struct Enemy {
    float x, y, vx, vy;
    float base_x;
    float amp, freq, wave_phase;
    int hp, maxhp;
    int t;
    int fire_timer;
    float stop_y;
    const Sprite *frames;
    int frame_count;
    int frame_timer;
    int pattern;
    int8_t state;   // 0 entering, 1 active, 2 leaving
    uint8_t flash;
    uint8_t boss;
    uint8_t phase;
    int phase_timer;
    int score;
    uint8_t hit_r;
    uint8_t alive;
    int16_t ecl_slot;   // >= 0 when driven by a compiled ECL script
    uint32_t ecl_flags = 0x4d, ecl_flags2 = 0;  // original EclVm flags mirror
    uint8_t ecl_frozen = 0;
};

struct Shot {
    float x, y, vy;
    int dmg;
};

constexpr int kMaxPlayerShots = 128;

// One live player shot (bullet, option shot or laser) from the .sht streams.
struct PlayerShot {
    float x = 0, y = 0, vx = 0, vy = 0;
    float size_x = 0, size_y = 0;
    float angle = 0, speed = 0;
    int16_t damage = 0, kind = 0, state = 0, focused = 0;
    uint8_t update = 0, draw = 0, hit = 0, gauge_bonus = 0;
    uint8_t option = 0;   // .sht option slot 0..4 (1..4 index into Player::options)
    int16_t timer = 0, animation_index = 0, laser_slot = 0, interval = 0;
    const uint8_t *def = nullptr;   // raw 56-byte ShotDefinition
    float history[64] = {};         // option-laser trail (x,y pairs)
    float scale_y = 0;
};

struct PlayerShotLaserSlot {
    int16_t timer = 0;
    int16_t shot = -1;
    const uint8_t *def = nullptr;
};

struct ShotStreamRT {
    int32_t power_limit = 0;
    const uint8_t *defs = nullptr;
    int32_t count = 0;
};

struct Item {
    float x = 0, y = 0, vx = 0, vy = 0;
    const Sprite *spr = nullptr;
    uint8_t kind = 0;     // 0 power 1 point 2 big power 3 bomb piece 4 full power
                          // 5 extend 6 graze point 7 time orb 8 small point
    uint8_t alive = 0;
    uint8_t state = 0;    // 0 falling, 1 homing, 3 spawned (drifting)
    uint8_t max_value = 0;
    uint16_t t = 0;
};

struct Laser {
    float x = 0, y = 0;        // ECL-space origin
    float angle = 0;           // radians
    float speed = 0;           // end offset growth per frame
    float start_off = 0, end_off = 0, length = 0;
    float width = 0, width2 = 0;
    int32_t start = 0, duration = 0, stop = 0, hit_start = 0, hit_stop = 0;
    int32_t timer = 0;
    uint16_t flags = 0;
    int16_t color = 0;
    uint8_t used = 0, state = 0;
};

struct Particle {
    float x, y, vx, vy;
    int life, max_life;
    uint16_t color;
    uint8_t size;
    uint8_t add;
};

struct ShotProfileLite {
    float initial_bombs = 3;
    int deathbomb_limit = 12;
    float hit_size = 1.8f, graze_size = 3.0f, item_homing = 10.0f;
    float item_radius = 24.0f, item_collect_line = 128.0f;
    float normal_speed = 4.0f, focus_speed = 2.0f;
    float normal_diag = 2.83f, focus_diag = 1.41f, item_fall = 0.9f;
};

struct Player {
    float x, y;
    int invuln;
    int lives, bombs, power, graze;
    int shot_timer;
    int anim_timer;
    int death_timer;
    bool focus;
    int shooting_timer = -1;
    int bomb_active = 0;
    int bomb_timer = 0;
    int bomb_duration = 0;
    int bomb_kind = 0;
    int predead_timer = 0;
    PlayerShotLaserSlot lasers[3];
    float options[4][2] = {};
    float option_shot_angle[4] = {};
    float option_center[4][2] = {};
    float option_vel[4][2] = {};
    float option_orbit_a[4] = {};
    int16_t option_timer[4] = {};
    uint8_t option_state[4] = {};   // 0 off, 1 spawning, 2 active
    uint8_t option_kind[4] = {};    // 0 none, 1 Yukari, 2 Alice, 3 RemTeam, 4 RemSolo, 5 Yuyuko, 6 YoumuTeam, 7 YoumuSolo
    float option_angle = -1.57079637f, orbit_angle = 0;
    float pos_hist[16][2] = {};
    int prev_px = 0, prev_py = 0;
    ShotProfileLite profile[2] = {};   // [0] unfocused (human), [1] focused (.sht)
};

// Canonical "stage route" identity shared by all variant encodings.
//  0:1  1:2  2:3  3:4A  4:4B  5:5  6:6A  7:6B  8:EX
// Original ECL numbering (verified against op122 spell owners + stage*.std):
//   ecldata1..5 = stages 1,2,3,4A/4B,5; ecldata6 = 6A (Eirin);
//   ecldata7 = 6B (Kaguya); ecldata8 = EXTRA (Mokou, with Keine midboss).
// Variant numbers passed to game_start_stage():
//   main routes: 1,2,3,4(=4A),104(=4B),5,6(=6A),7(=6B),8(=EX)
//   spell practice: 11..19 -> stage route index 0..8 (11 = 1sp .. 19 = EX/8sp)
//   last words: 21..26 -> the six single-card scripts ecldata_al/rm/sk/ym/yy/yk
//     21 = ALICE (spell 218), 22 = REMILIA (219), 23 = SAKUYA (216),
//     24 = YOUMU (217), 25 = YUYUKO (220), 26 = YUKARI (221).
inline int variant_stage_route(int variant)
{
    if (variant == 104) return 4;
    if (variant >= 1 && variant <= 3) return variant - 1;
    if (variant == 4) return 3;
    if (variant == 5) return 5;
    if (variant == 6) return 6;
    if (variant == 7) return 7;
    if (variant == 8) return 8;
    if (variant >= 11 && variant <= 19) return variant - 11;
    return -1;   // non-stage scripts (Last Words)
}

inline bool variant_is_practice(int variant)
{
    return variant >= 11 && variant <= 19;
}

inline bool variant_is_last_word(int variant)
{
    return variant >= 21 && variant <= 26;
}

// Index into the 24-ECL pack blob table (kNames in dm_ecl.cpp), -1 if invalid.
// Blob layout: 0..8 = stages 1,2,3,4A,4B,5,6,7,8; 9..17 = 1sp..8sp (incl 4asp,
// 4bsp); 18..23 = ecldata_al/rm/sk/ym/yy/yk.
inline int variant_ecl_index(int variant)
{
    if (variant == 104) return 4;
    if (variant >= 1 && variant <= 8) {
        static const int8_t kMap[9] = {-1, 0, 1, 2, 3, 5, 6, 7, 8};
        return kMap[variant];
    }
    if (variant >= 11 && variant <= 19) return 9 + (variant - 11);
    if (variant >= 21 && variant <= 26) return 18 + (variant - 21);
    return -1;
}

// Human label for a stage route 0..8 (menu + banners + BGM row).
inline const char *stage_route_label(int route)
{
    static const char *const kLabels[9] = {
        "STAGE 1", "STAGE 2", "STAGE 3", "STAGE 4A", "STAGE 4B",
        "STAGE 5", "STAGE 6A", "STAGE 6B", "EXTRA STAGE",
    };
    return route >= 0 && route < 9 ? kLabels[route] : "";
}

enum class Mode : uint8_t { Title, StageSelect, CharacterSelect, DifficultySelect, Playing, Paused, GameOver, Clear, Settings, ExtraSelect, PracticeSelect, History, Ending };

struct EndState {
    int entry = 0;              // index into end_data table (0..13)
    int start_cmd = 0, cmd_count = 0, cursor = 0;
    int wait = 0, page_wait = 0, line_delay = 12;
    int line_count = 0;
    float scroll_y = 0.0f, scroll_speed = 0.0f;
    int fade_timer = 0, fade_total = 0;
    bool fade_out = false;
    char lines[14][128] = {};
    bool is_staff = false;
    const uint8_t *cg_ptr = nullptr;  // 394x460 big-endian RGB565 pixels
    char music_track[24] = {};
    int elapsed = 0;
    AnmVm staff_vms[15]{};
    AnmFile staff_anm{};
    bool staff_anm_loaded = false;
};

struct DialogueState {
    const uint8_t *blob = nullptr;
    uint32_t entry_count = 0;
    uint32_t blob_size = 0;
    const uint8_t *offsets = nullptr;  // u32 entry offsets (blob-relative)
    int active = 0;
    int message = -1;
    const uint8_t *pc = nullptr;
    const uint8_t *end = nullptr;
    int timer = 0;
    int paused_frames = 0;
    int advance = 0;
    int next_line = 0;
    char lines[4][160] = {};
    // Text colours: 0..3 match the original speaker palette (see draw_dialogue);
    // each line stores the colour slot it was written with.
    uint8_t line_color[4] = {0, 0, 0, 0};
    int8_t color = 0;          // current speaker colour slot (set by Configure*)
    int8_t reset_lines = 1;    // next SpeakerText starts a fresh line block
    int8_t skippable = 1;
    int8_t textbox_visible = 1;
    int minimum_wait = 6;
    int32_t ignore_wait = 0;      // original Dialogue::state.ignore_wait (ResumeEcl)
    int results_timer = 0;        // StageResults overlay countdown
    int32_t results_bonus = 0;
    int intro_timer = 0;          // Intro boss face card timer
    AnmVm intro_vm{};
    // Selection opcode state (two option lines; left/right or tap).
    int8_t selecting = 0;
    int8_t selected = 0;
    int selection_wait = 0;
    // Dialogue portraits (4 slots): ANM VMs driven by message ops 1/2/5/15/17.
    AnmVm portraits[4];
    const AnmFile *faces[4] = {nullptr, nullptr, nullptr, nullptr};
    int8_t portrait = -1;
};

struct Settings {
    uint8_t difficulty = 1;   // 0 easy, 1 normal, 2 hard, 3 lunatic
    uint8_t bgm_volume = 70;  // 0..100
    uint8_t sfx_volume = 85;  // 0..100
    uint8_t touch_speed = 100;  // percent
    bool show_fps = false;
};

enum SfxId : int {
    SFX_SHOT = 0,
    SFX_HIT,
    SFX_ENEMY_DEATH,
    SFX_ITEM,
    SFX_PLAYER_DEATH,
    SFX_BOMB,
    SFX_GRAZE,
    SFX_SPELL,
    SFX_POWER,
    SFX_SELECT,
    SFX_OK,
    SFX_COUNT,
};

struct Input {
    bool touch_down = false;
    bool pressed = false;
    bool released = false;
    float x = 0;
    float y = 0;
    bool pause_pressed = false;
    bool bomb_pressed = false;
};

struct Assets {
    Sprite b8[16], b16[16], br[16], bo[16], bd[16], be[16], bf[16], bs[16];
    Sprite bg[8], bh[8], bi[8], bk[6];
    Sprite pl[4];
    Sprite fairy_blue[8], fairy_red[8], fairy_yel[8];
    Sprite boss[9];
    Sprite boss2[12];
    Sprite item_point, item_power, item_big;
    Sprite eff_magic, eff_ring[4];
    Sprite logo, bg_screen, bg_dim, bg2_screen;
    Sprite hud_top, hud_bottom;
    Font font;
    const uint8_t *spell_table = nullptr;
    uint32_t spell_table_size = 0;
    const uint8_t *cjk_blob = nullptr;
    uint32_t cjk_size = 0;
    uint16_t cjk_w = 0, cjk_h = 0, cjk_count = 0;
    uint16_t *bg_ram = nullptr;
    uint16_t *bg2_ram = nullptr;
    bool has_stage2 = false;
    const uint8_t *sht[8] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    const uint8_t *dlg_stage[9][4] = {};
    bool valid = false;
};

struct Game {
    Mode mode = Mode::Title;
    Assets assets;

    Player player;
    Bullet bullets[kMaxBullets];
    int bullet_count = 0;
    Enemy enemies[kMaxEnemies];
    Shot shots[kMaxShots];
    int shot_count = 0;
    PlayerShot pshots[kMaxPlayerShots];
    const uint8_t *shot_data[2] = {nullptr, nullptr};  // unfocused / focused .sht
    int character = 0;                                 // 0..11
    ShotStreamRT shot_streams[2][16];
    int shot_stream_count[2] = {0, 0};
    bool shots_ready = false;
    Item items[kMaxItems];
    Laser lasers[kMaxLasers];
    Particle particles[kMaxParticles];

    uint32_t score = 0;
    uint32_t high_score = 0;
    int frame = 0;
    int stage_phase = 0;
    int phase_frame = 0;
    int banner_timer = 0;
    int spell_timer = 0;
    int flash_timer = 0;
    const char *banner_top = nullptr;
    const char *banner_bottom = nullptr;
    const char *spell_name = nullptr;

    int boss_alive = 0;
    int midboss_alive = 0;

    bool exit_requested = false;
    bool autoplay = false;
    bool demo = false;
    int stage_variant = 0;   // 0 = authored stage, 1 = original ECL stage
    int8_t music_slot = 0;   // 0 = stage field, 1 = boss, 2 = last spell (dlg Music op)
    int music_fade_timer = 0, music_fade_total = 0, music_fade_pct = 100;
    bool music_stopped = false;
    int stage_intro = 0;     // frames left on the stage title card
    uint8_t dialogue_branch = 0;  // dialogue selection branch (FinalA=0/FinalB=1)
    int autoplay_t = 0;

    float touch_x = 0, touch_y = 0;
    bool dragging = false;

    // Monotonic per-effect counters, polled by the session audio mixer.
    volatile uint32_t sfx_seq[SFX_COUNT] = {};

    int title_frame = 0;
    int gameover_frame = 0;
    int clear_frame = 0;
    int fps_display = 0;
    Settings settings;
    bool settings_dirty = false;
    int settings_from = 0;   // 0 = title, 1 = pause
    int history_page = 0;    // History page (spells tab)
    int history_tab = 0;     // 0 = spell records, 1 = high scores
    const char *boss_name = nullptr;
    int spell_index = 0;
    int spell_number = -1;
    int spell_portrait = 0;
    uint32_t spell_bonus = 0;
    const uint8_t *spell_name_sjis = nullptr;
    DialogueState dlg;
    EndState end{};
    int continue_count = 0;
    int32_t spell_segment_start[8] = {};
    int32_t spell_segment_end[8] = {};
    int spell_active = 0;
    int spell_captured = 0;
    int spell_timeout = 0;
    int spell_initial_timeout = 0;
    uint32_t spell_bonus_cur = 0;
    uint32_t spell_bonus_initial = 0;
    uint32_t spell_bonus_decay = 0;
    int captured_spells = 0;
    uint16_t spell_attempts[222] = {};
    uint8_t spell_captures[222] = {};

    // Bullet extra shared chains (18 slots per emitter chain, deduplicated).
    ExtraChain ex_chain_pool[256];
    uint16_t ex_chain_used = 0, ex_chain_next = 0;

    // Logical sound events (original SoundEffects 0..45), drained by session.
    SeEvent se_events[32];
    uint8_t se_event_count = 0;
    uint32_t se_total_count = 0;

    // Screen effects, world pause, darkness and spell background (natives/ECL).
    ScreenFx screen_fx[2];
    int16_t shake_x = 0, shake_y = 0;
    uint32_t bg_tint = 0, applied_bg_tint = 0;
    uint16_t *bg_tinted_ram = nullptr;
    int8_t spell_bg_mode = 0;          // 0=off, 1..3 = variants 0..2
    bool spell_banner_hidden = false;
    int announce_timer = 0;            // >0 shows native-22 announcement banner
    uint32_t blindness_color = 0;
    float blindness_radius = 0;
    int boss_lives_display = 0;
    uint32_t game_flags = 0;           // original globals.game_flags (0x80, 0x100, 0x2000, 0x4000)
    bool world_paused = false;         // original globals.paused (native 26)
    uint32_t spell_flags = 0;          // original globals.spell_flags bits
    uint16_t extra_reemit_count = 0;   // diagnostics
    uint16_t extra_template_swaps = 0;
    FxItem fx[96];
    int clock_alpha = 0, clock_ding_timer = 0;
    int last_spell_timer = 0;
    uint8_t spell_time700 = 0;
    uint32_t spell_segment_color[8] = {};
    int spell_result_timer = 0;
    int spell_result_kind = 0;  // 1 = capture, 2 = failed
    int time_orbs = 0;
    int total_time_orbs = 0;
    int last_spell_requirement = 0;
    int clock_time = 0;
    int point_value = 10000;
    int points = 0;
    int points_stage = 0;
    int point_extends = 0;
    int next_point_extend = 100;
    int gauge = 0;
    int power_items = 0;
    int point_items = 0;
};

bool game_init(const uint8_t *pack, size_t pack_size);
Game &game();
void game_set_high_score(uint32_t value);
void game_reset_to_title();
void game_start_stage(int variant = 0);
void game_start_ending(int route, int kind = -1);
/** Start the next stage of a run, carrying score/lives/bombs/power/graze/time. */
void game_start_stage_keep(int variant);
/** Release engine memory and state so a different pack can be loaded. */
void game_shutdown();

/** Optional file-backed reader for streaming large blobs (faces, backgrounds,
 * ending CGs) that are intentionally left out of the resident PSRAM pack.
 * Called with out==nullptr it returns the blob byte size (>0); with a buffer
 * of `cap` bytes it copies the blob and returns bytes copied (or 0 on error).
 */
typedef long (*DmPackReader)(const char *name, uint8_t *out, size_t cap);
void game_set_pack_reader(DmPackReader cb);
int game_emit_se_consume(Game &g, SeEvent *out, int max);
void game_stream_reset();
uint8_t *game_stream_blob(const char *name, size_t &size_out);
/** When true, ecl_pack_init leaves face ANM blobs to lazy streaming. */
void game_set_faces_external(bool external);
void game_set_character(int character);
/** True for spell-practice / single-card variants (retry instead of advance). */
bool game_is_practice_variant(int variant);
void game_update(const Input &input);
void game_render(uint16_t *framebuffer);
void game_set_autoplay(bool on);
Settings &game_settings();
const char *spell_card_name(int number);
const char *spell_card_owner(int number);
void game_settings_changed(bool mark_dirty);
const char *game_debug_summary(char *buffer, size_t size);
const char *game_bgm_name();
bool game_exit_requested();

}  // namespace dm
