/**
 * @file dm_gfx.h
 * @brief Fast RGB565 software renderer for the danmaku engine.
 *
 * The framebuffer handed to the QSPI panel must be big-endian RGB565. Sprite
 * data in the pack is stored pre-swapped, so blits are pure 16-bit copies.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

namespace dm {

constexpr int kScreenW = 460;
constexpr int kScreenH = 460;

struct Sprite {
    const uint16_t *pix = nullptr;  // w*h colours, panel byte order
    const uint8_t *mask = nullptr;  // w*h alpha test, null = fully opaque
    const uint8_t *mbits = nullptr; // row-padded 1-bit alpha (MSB first), alternative to mask
    uint16_t w = 0;
    uint16_t h = 0;
};

struct Font {
    const uint8_t *glyphs = nullptr;
    uint16_t count = 0;
    uint8_t w = 0;
    uint8_t h = 0;
    uint8_t first = 32;
};

/** Convert 8-bit RGB into the panel's big-endian RGB565 word. */
static inline uint16_t rgb(uint8_t r, uint8_t g, uint8_t b)
{
    const uint16_t v = uint16_t(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    return uint16_t((v >> 8) | (v << 8));
}

void gfx_bind(uint16_t *framebuffer);
uint16_t *gfx_framebuffer(void);

void gfx_clear(uint16_t color);
/** Copy background rows [y0, y1) from a full-screen RGB565 surface. */
void gfx_copy_rows(const uint16_t *src, int y0, int y1);
void gfx_copy_strip(const uint16_t *src, int src_stride, int y, int h);
void gfx_fill(int x, int y, int w, int h, uint16_t color);
void gfx_fill_blend(int x, int y, int w, int h, uint16_t color, int alpha256);
void gfx_px(int x, int y, uint16_t color);
void gfx_add_px(int x, int y, uint16_t color);

void gfx_blit(const Sprite &sprite, int x, int y);
void gfx_blit_add(const Sprite &sprite, int x, int y);
/**
 * Affine blit used by ANM animation frames: sprite centred at (cx, cy),
 * scaled by (sx, sy) (negative = flip), optionally rotated around z
 * (radians), colour modulated by (cr, cg, cb), composited with alpha
 * (0..255) either normal (blend) or additive.
 */
void gfx_blit_anm(const Sprite &sprite, float cx, float cy, float sx, float sy,
                  float rotation, uint8_t cr, uint8_t cg, uint8_t cb,
                  int alpha, bool additive);
/** Optional per-sprite global dim: 0 = invisible, 255 = normal. */
void gfx_blit_dim(const Sprite &sprite, int x, int y, int alpha256);
void gfx_blit_rot90(const Sprite &sprite, int x, int y);

void gfx_text(const Font &font, const char *text, int x, int y, uint16_t color,
              int scale = 1);
void gfx_text_center(const Font &font, const char *text, int cx, int y,
                     uint16_t color, int scale = 1);
void gfx_text_shadow(const Font &font, const char *text, int x, int y,
                     uint16_t color, int scale = 1);
int gfx_text_width(const Font &font, const char *text, int scale = 1);

}  // namespace dm
