/**
 * @file dm_anm.h
 * @brief Minimal TH08 ANM script runtime (enemy / boss sprite animations).
 *
 * The original game stores sprite animations as bytecode programs (ANM)
 * alongside a texture atlas. The pack builder flattens each animation file
 * into individual sprites plus a raw script block; this runtime executes the
 * scripts and exposes a small state that `anm_draw()` blits.
 */
#pragma once

#include <stdint.h>

#include "dm_gfx.h"

namespace dm {

/** One animation file: sprite list + script table (offsets from `base`). */
struct AnmFile {
    uint16_t sprite_count = 0;
    uint16_t script_count = 0;
    Sprite *sprites = nullptr;   // heap array of the sheet's sprites
    const uint8_t *base = nullptr;
    const uint32_t *offsets = nullptr;  // script_count u32 offsets from base
};

/** One executing animation instance (VM state; POD, re-init with anm_reset). */
struct AnmVm {
    const AnmFile *file = nullptr;
    const uint8_t *begin = nullptr;
    const uint8_t *pc = nullptr;
    int16_t script_index = -1;
    int16_t time = 0;
    int16_t wait_timer = 0;
    int16_t sprite_index = -1;
    int16_t type = 0;
    uint8_t visible = 1;
    uint8_t stopped = 0;
    uint8_t use_pos_offset = 0;
    uint8_t flip = 0;
    uint8_t anchor = 0;
    uint8_t blend = 0;     // 0 alpha, 1 additive
    uint8_t flag17 = 0;    // use color2 instead of color1
    uint8_t update_flag = 1;
    const Sprite *spr = nullptr;
    int16_t pend_irq = 0;
    int16_t irq_return_time = 0;
    const uint8_t *irq_return_pc = nullptr;
    float pos_x = 0, pos_y = 0, pos2_x = 0, pos2_y = 0;
    float scale_x = 1, scale_y = 1;
    float rot_z = 0, angvel_z = 0;
    float scale_gr_x = 0, scale_gr_y = 0;
    // color1 (main) / color2 (hit flash tint)
    uint8_t a = 255, r = 255, g = 255, b = 255;
    uint8_t a2 = 255, r2 = 255, g2 = 255, b2 = 255;
    // interpolation channels: 0 pos, 1 rgb1, 2 alpha1, 3 rot, 4 scale, 5 rgb2, 6 alpha2
    int16_t it_cur[7] = {};
    int16_t it_end[7] = {};
    uint8_t it_mode[7] = {};
    float p0x = 0, p0y = 0, p1x = 0, p1y = 0;
    float sc0x = 1, sc0y = 1, sc1x = 1, sc1y = 1;
    float r0z = 0, r1z = 0;
    uint8_t a1_0 = 255, a1_1 = 255, a2_0 = 255, a2_1 = 255;
    uint8_t c1_0[3] = {255, 255, 255}, c1_1[3] = {255, 255, 255};
    uint8_t c2_0[3] = {255, 255, 255}, c2_1[3] = {255, 255, 255};
    // ANM script variables
    int32_t iv[4] = {};
    float fv[4] = {};
    int32_t ic[2] = {};
};

/** Reset a VM to its initial (empty) state. */
void anm_reset(AnmVm &vm);

/** Start `script` from `file` in `vm`. Returns false if out of range. */
bool anm_start(const AnmFile *file, AnmVm &vm, int script);

/** Execute due instructions, advance interpolation/timers by one frame.
 *  Returns true once the script reached its terminating opcode. */
bool anm_step(AnmVm &vm);

/** Select sprite `index` in `file` on `vm` without restarting the script. */
void anm_set_sprite(AnmVm &vm, int index);

/** Request the ANM interrupt label `irq` (op 21) on the next step. */
void anm_set_interrupt(AnmVm &vm, int16_t irq);

/** Blit the current frame with its sprite centred at (cx, cy). */
void anm_draw(const AnmVm &vm, float cx, float cy);

}  // namespace dm
