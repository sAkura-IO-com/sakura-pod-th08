/**
 * @file dm_ecl.h
 * @brief Compiled TH08 ECL stage runtime (original stage scripts).
 */
#pragma once

#include "dm_game.h"

namespace dm {

enum { P_ECL = 100 };

struct AnmFile;

/** Locate the compiled stage blob inside the loaded resource pack. */
bool ecl_pack_load(const uint8_t *pack, size_t pack_size);

/** Release all runtime PSRAM allocations (ANM tables, Runtime itself). */
void ecl_pack_shutdown();

/** Reset the runtime and start the stage timeline. */
bool ecl_stage_start(Game &g);

/** Advance the timeline and every live enemy by one 60 Hz tick. */
void ecl_stage_tick(Game &g);

/** Called for enemies whose pattern is P_ECL. */
void ecl_enemy_tick(Game &g, Enemy &e);

/** Called when an ECL enemy's hp reached zero. */
void ecl_enemy_defeated(Game &g, Enemy &e);

/** Dialogue face sheets for the four portrait slots (nullptr when absent). */
void ecl_dialogue_faces(Game &g, const AnmFile *out[4]);

/** Stage intro title card: begin/tick/draw (no-op when the sheet is absent). */
bool ecl_stage_intro_begin(const Game &g);
void ecl_stage_intro_tick(Game &g);
void ecl_stage_intro_draw(Game &g);

/** Draw an ECL enemy with its ANM animation; false = use the fallback sprite. */
bool ecl_draw_enemy(Game &g, const Enemy &e);

/** True once the timeline finished and the field is clear. */
bool ecl_stage_complete(const Game &g);

/** Whether a compiled stage blob was found in the pack (1 or 2). */
bool ecl_stage_available(int variant);

/** Compact diagnostic dump of the first live scripts (host debugging). */
void ecl_debug_summary(char *out, size_t size);

/** Rank adjustments from graze/items (GameRank semantics). */
void ecl_add_rank(int amount);
void ecl_subtract_rank(int amount);

}  // namespace dm
