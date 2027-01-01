/**
 * @file dm_game_internal.h
 * @brief Shared helpers between the engine core and the stage scripts.
 */
#pragma once

#include "dm_game.h"

namespace dm {

struct StageSegment {
    const char *banner_top;
    const char *banner_bottom;
    /** Called once per 60 Hz tick with the local segment time. */
    bool (*tick)(Game &g, int t);
};

extern const StageSegment kStage1Segments[];
extern const int kStage1SegmentCount;

/* Bullet helpers ---------------------------------------------------------- */
void add_bullet(Game &g, float x, float y, float angle, float speed,
                const Sprite *spr, uint8_t radius, uint8_t flags);
void add_bullet_ex(Game &g, float x, float y, float angle, float speed,
                   float curve, float accel, const Sprite *spr, uint8_t radius,
                   uint8_t flags, uint8_t life);
void ring_bullets(Game &g, float x, float y, int count, float speed, float offset,
                  const Sprite *spr, uint8_t radius);
void fan_bullets(Game &g, float x, float y, float aim, int count, float spread,
                 float speed, const Sprite *spr, uint8_t radius);
void clear_enemy_bullets(Game &g, bool into_items);

/* Entity helpers ---------------------------------------------------------- */
Enemy *spawn_enemy(Game &g, const Sprite *frames, int frame_count,
                   float x, float y, float vx, float vy, int hp, int pattern,
                   float stop_y, int score);
Enemy *spawn_boss(Game &g, float x, float y, int hp);
Enemy *find_boss(Game &g);
void spawn_item(Game &g, float x, float y, int kind);
Laser *laser_create(Game &g);
void laser_update(Game &g);
void warp_bullets(Game &g, int id);

/* Player shot system (.sht streams) --------------------------------------- */
void shots_load(Game &g);
void shots_reset(Game &g);
void shots_tick(Game &g);
bool shots_ready(const Game &g);
void shots_damage_enemy(Game &g, Enemy &e);
void shots_render(Game &g);

void *game_owned_alloc(size_t size);
int game_save_diff_index(const Game &g);

// Shared helpers used by ECL and gameplay code.
const Sprite *ecl_bullet_sprite(Game &g, int type, int color);
uint8_t ecl_bullet_radius(int type);
void game_emit_se(Game &g, int id, int pan);
int game_emit_se_consume(Game &g, SeEvent *out, int max);
void game_emit_se_at(Game &g, int id, float ecl_x);
void game_damage_player(Game &g);
void game_screen_effect(Game &g, int type, int duration, int a, int b, int c, uint32_t color);
void game_start_spell_bg(Game &g, int variant);
void game_end_spell_bg(Game &g);
void game_is_player_youkai_decl();

bool game_is_player_youkai(const Game &g);
int fx_owner_ring_count(const Game &g, int ecl_slot);
void game_spawn_effect(Game &g, int kind, int count, uint32_t color_argb,
                       float p3, float p4, float p5,
                       float ecl_x, float ecl_y, int owner_ecl_slot,
                       float target_radius);
bool ecl_fx_owner_pos(Game &g, int ecl_slot, float &sx, float &sy, uint32_t &flags);
void ecl_defeat_bosses(Game &g);
void ecl_spell_ring_pos(Game &g, float &sx, float &sy);
void bullet_extras_activate(Game &g, Bullet &b);

/* Dialogue (compiled msg*.dat programmes) -------------------------------- */
bool dlg_available(const Game &g);
bool dlg_active(const Game &g);
void dlg_read(Game &g, int entry);
void dlg_tick(Game &g);
void dlg_advance(Game &g);
void dlg_select(Game &g, int index);
void dlg_load_blob(Game &g, const uint8_t *blob);

/* Items / time / gauge ---------------------------------------------------- */
void item_tick(Game &g);
void game_add_time_orbs(Game &g, int value);
void gauge_tick(Game &g);
bool gauge_human_bonus(const Game &g);
bool gauge_youkai_bonus(const Game &g);
struct GaugeCfg { int minimum; int maximum; int human_bonus; int youkai_bonus; int human; int youkai; };
GaugeCfg gauge_config(int character);
void spawn_burst(Game &g, float x, float y, uint16_t color, int count,
                 float speed);
void set_banner(Game &g, const char *top, const char *bottom, int frames);

/* Math -------------------------------------------------------------------- */
float fsin(float degrees);
float fcos(float degrees);
float aim_at(const Game &g, float x, float y);

/* Enemy patterns ---------------------------------------------------------- */
enum PatternId : int {
    P_NONE = 0,
    P_AIM3,
    P_RING,
    P_RICE,
    P_SPIRAL,
    P_MIDBOSS,
    P_BOSS,
};

void enemy_fire(Game &g, Enemy &e);

void ecl_stream_faces_reset();
bool faces_external();

bool faces_external();
void ecl_stream_faces_reset();

bool ecl_parse_blob_to_anm(const uint8_t *blob, size_t size, AnmFile &out);
}  // namespace dm
