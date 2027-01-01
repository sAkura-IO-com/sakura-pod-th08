#include "dm_gfx.h"

#include <math.h>
#include <string.h>

namespace dm {
namespace {

uint16_t *s_fb = nullptr;

inline uint16_t blend565(uint16_t dst, uint16_t src, int alpha256)
{
    // Both words are big-endian RGB565. Work on the host value.
    const uint16_t d = uint16_t((dst >> 8) | (dst << 8));
    const uint16_t s = uint16_t((src >> 8) | (src << 8));
    const int ia = 256 - alpha256;
    const int r = (((d >> 11) & 31) * ia + ((s >> 11) & 31) * alpha256) >> 8;
    const int g = (((d >> 5) & 63) * ia + ((s >> 5) & 63) * alpha256) >> 8;
    const int b = ((d & 31) * ia + (s & 31) * alpha256) >> 8;
    const uint16_t v = uint16_t((r << 11) | (g << 5) | b);
    return uint16_t((v >> 8) | (v << 8));
}

inline uint16_t add565(uint16_t dst, uint16_t src)
{
    const uint16_t d = uint16_t((dst >> 8) | (dst << 8));
    const uint16_t s = uint16_t((src >> 8) | (src << 8));
    const int r = ((d >> 11) & 31) + ((s >> 11) & 31);
    const int g = ((d >> 5) & 63) + ((s >> 5) & 63);
    const int b = (d & 31) + (s & 31);
    return rgb(uint8_t((r > 31 ? 31 : r) << 3), uint8_t((g > 63 ? 63 : g) << 2),
               uint8_t((b > 31 ? 31 : b) << 3));
}

inline uint16_t mod565(uint16_t src, uint8_t cr, uint8_t cg, uint8_t cb)
{
    const uint16_t s = uint16_t((src >> 8) | (src << 8));
    const int r = ((s >> 11) & 31) * cr / 255;
    const int g = ((s >> 5) & 63) * cg / 255;
    const int b = (s & 31) * cb / 255;
    const uint16_t v = uint16_t((r << 11) | (g << 5) | b);
    return uint16_t((v >> 8) | (v << 8));
}

// Additive blend with a source alpha (0..256).
inline uint16_t add565_scaled(uint16_t dst, uint16_t src, int alpha256)
{
    const uint16_t d = uint16_t((dst >> 8) | (dst << 8));
    const uint16_t s = uint16_t((src >> 8) | (src << 8));
    const int r = ((d >> 11) & 31) + ((((s >> 11) & 31) * alpha256) >> 8);
    const int g = ((d >> 5) & 63) + ((((s >> 5) & 63) * alpha256) >> 8);
    const int b = (d & 31) + (((s & 31) * alpha256) >> 8);
    const uint16_t v = uint16_t(((r > 31 ? 31 : r) << 11) |
                                ((g > 63 ? 63 : g) << 5) | (b > 31 ? 31 : b));
    return uint16_t((v >> 8) | (v << 8));
}

// Copy a run of opaque pixels, using 32-bit stores only when BOTH src and dst
// are 4-byte aligned (unaligned 32-bit loads fault on Xtensa and RISC-V).
inline void copy_run(uint16_t *dst, const uint16_t *src, int n)
{
    int i = 0;
    if (((reinterpret_cast<uintptr_t>(dst) | reinterpret_cast<uintptr_t>(src)) & 3u) == 0) {
        for (; i + 1 < n; i += 2) {
            *reinterpret_cast<uint32_t *>(dst + i) =
                *reinterpret_cast<const uint32_t *>(src + i);
        }
    }
    for (; i < n; ++i) {
        dst[i] = src[i];
    }
}

struct Clip {
    int x, y, w, h;  // destination rect
    int sx, sy;      // source offset
};

inline bool clip_sprite(const Sprite &s, int x, int y, Clip &c)
{
    if (x >= kScreenW || y >= kScreenH || x + int(s.w) <= 0 || y + int(s.h) <= 0) {
        return false;
    }
    c.x = x;
    c.y = y;
    c.sx = 0;
    c.sy = 0;
    c.w = s.w;
    c.h = s.h;
    if (c.x < 0) {
        c.sx = -c.x;
        c.w += c.x;
        c.x = 0;
    }
    if (c.y < 0) {
        c.sy = -c.y;
        c.h += c.y;
        c.y = 0;
    }
    if (c.x + c.w > kScreenW) c.w = kScreenW - c.x;
    if (c.y + c.h > kScreenH) c.h = kScreenH - c.y;
    return c.w > 0 && c.h > 0;
}

}  // namespace

void gfx_bind(uint16_t *framebuffer) { s_fb = framebuffer; }
uint16_t *gfx_framebuffer(void) { return s_fb; }

void gfx_copy_rows(const uint16_t *src, int y0, int y1)
{
    if (s_fb == nullptr || src == nullptr) return;
    if (y0 < 0) y0 = 0;
    if (y1 > kScreenH) y1 = kScreenH;
    const uint16_t *s = src + size_t(y0) * kScreenW;
    for (int y = y0; y < y1; ++y, s += kScreenW) {
        copy_run(s_fb + size_t(y) * kScreenW, s, kScreenW);
    }
}

void gfx_copy_strip(const uint16_t *src, int src_stride, int y, int h)
{
    if (s_fb == nullptr || src == nullptr) return;
    if (y < 0) { src += size_t(-y) * src_stride; h += y; y = 0; }
    if (y + h > kScreenH) h = kScreenH - y;
    for (int row = 0; row < h; ++row) {
        copy_run(s_fb + size_t(y + row) * kScreenW,
                 src + size_t(row) * src_stride, kScreenW);
    }
}

void gfx_clear(uint16_t color)
{
    if (s_fb == nullptr) return;
    if (color == 0) {
        memset(s_fb, 0, size_t(kScreenW) * kScreenH * 2);
        return;
    }
    for (int i = 0; i < kScreenW * kScreenH; ++i) s_fb[i] = color;
}

void gfx_fill(int x, int y, int w, int h, uint16_t color)
{
    if (s_fb == nullptr) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > kScreenW) w = kScreenW - x;
    if (y + h > kScreenH) h = kScreenH - y;
    for (int row = 0; row < h; ++row) {
        uint16_t *dst = s_fb + (y + row) * kScreenW + x;
        for (int i = 0; i < w; ++i) dst[i] = color;
    }
}

void gfx_fill_blend(int x, int y, int w, int h, uint16_t color, int alpha256)
{
    if (s_fb == nullptr || alpha256 <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > kScreenW) w = kScreenW - x;
    if (y + h > kScreenH) h = kScreenH - y;
    if (alpha256 > 256) alpha256 = 256;
    for (int row = 0; row < h; ++row) {
        uint16_t *dst = s_fb + (y + row) * kScreenW + x;
        for (int i = 0; i < w; ++i) dst[i] = blend565(dst[i], color, alpha256);
    }
}

void gfx_px(int x, int y, uint16_t color)
{
    if (x < 0 || y < 0 || x >= kScreenW || y >= kScreenH) return;
    s_fb[y * kScreenW + x] = color;
}

void gfx_add_px(int x, int y, uint16_t color)
{
    if (x < 0 || y < 0 || x >= kScreenW || y >= kScreenH) return;
    uint16_t &dst = s_fb[y * kScreenW + x];
    dst = add565(dst, color);
}

void gfx_blit(const Sprite &s, int x, int y)
{
    if (s_fb == nullptr || s.pix == nullptr) return;
    Clip c;
    if (!clip_sprite(s, x, y, c)) return;
    const uint16_t *src = s.pix + c.sy * s.w + c.sx;
    uint16_t *dst = s_fb + c.y * kScreenW + c.x;
    if (s.mask == nullptr) {
        for (int row = 0; row < c.h; ++row) {
            memcpy(dst, src, size_t(c.w) * 2);
            src += s.w;
            dst += kScreenW;
        }
        return;
    }
    const uint8_t *mask = s.mask + c.sy * s.w + c.sx;
    for (int row = 0; row < c.h; ++row) {
        int i = 0;
        while (i < c.w) {
            while (i < c.w && !mask[i]) ++i;
            if (i >= c.w) break;
            const int start = i;
            while (i < c.w && mask[i]) ++i;
            copy_run(dst + start, src + start, i - start);
        }
        src += s.w;
        mask += s.w;
        dst += kScreenW;
    }
}

void gfx_blit_dim(const Sprite &s, int x, int y, int alpha256)
{
    if (s_fb == nullptr || s.pix == nullptr) return;
    if (alpha256 >= 255) {
        gfx_blit(s, x, y);
        return;
    }
    if (alpha256 <= 0) return;
    Clip c;
    if (!clip_sprite(s, x, y, c)) return;
    const uint16_t *src = s.pix + c.sy * s.w + c.sx;
    uint16_t *dst = s_fb + c.y * kScreenW + c.x;
    const uint8_t *mask = s.mask ? s.mask + c.sy * s.w + c.sx : nullptr;
    for (int row = 0; row < c.h; ++row) {
        if (mask != nullptr) {
            for (int i = 0; i < c.w; ++i) {
                if (mask[i]) dst[i] = blend565(dst[i], src[i], alpha256);
            }
            mask += s.w;
        } else {
            for (int i = 0; i < c.w; ++i) dst[i] = blend565(dst[i], src[i], alpha256);
        }
        src += s.w;
        dst += kScreenW;
    }
}

void gfx_blit_add(const Sprite &s, int x, int y)
{
    if (s_fb == nullptr || s.pix == nullptr) return;
    Clip c;
    if (!clip_sprite(s, x, y, c)) return;
    const uint16_t *src = s.pix + c.sy * s.w + c.sx;
    uint16_t *dst = s_fb + c.y * kScreenW + c.x;
    const uint8_t *mask = s.mask ? s.mask + c.sy * s.w + c.sx : nullptr;
    for (int row = 0; row < c.h; ++row) {
        if (mask != nullptr) {
            for (int i = 0; i < c.w; ++i) {
                if (mask[i]) dst[i] = add565(dst[i], src[i]);
            }
            mask += s.w;
        } else {
            for (int i = 0; i < c.w; ++i) dst[i] = add565(dst[i], src[i]);
        }
        src += s.w;
        dst += kScreenW;
    }
}

void gfx_blit_anm(const Sprite &s, float cx, float cy, float sx, float sy,
                  float rotation, uint8_t cr, uint8_t cg, uint8_t cb,
                  int alpha, bool additive)
{
    if (s_fb == nullptr || s.pix == nullptr || alpha <= 0) return;
    if (sx == 0.0f || sy == 0.0f) return;
    if (alpha > 255) alpha = 255;
    const bool modulate = cr != 255 || cg != 255 || cb != 255;
    const int a256 = alpha == 255 ? 256 : alpha;
    const int w = s.w;
    const int h = s.h;
    const float hw = float(w) * sx * 0.5f;
    const float hh = float(h) * sy * 0.5f;
    float minx, maxx, miny, maxy;
    float cs = 1.0f, sn = 0.0f;
    const bool rotated = rotation != 0.0f;
    if (rotated) {
        cs = cosf(rotation);
        sn = sinf(rotation);
        const float ax = fabsf(cs * hw) + fabsf(sn * hh);
        const float ay = fabsf(sn * hw) + fabsf(cs * hh);
        minx = cx - ax; maxx = cx + ax;
        miny = cy - ay; maxy = cy + ay;
    } else {
        minx = cx - fabsf(hw); maxx = cx + fabsf(hw);
        miny = cy - fabsf(hh); maxy = cy + fabsf(hh);
    }
    int x0 = int(floorf(minx)), x1 = int(ceilf(maxx));
    int y0 = int(floorf(miny)), y1 = int(ceilf(maxy));
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > kScreenW) x1 = kScreenW;
    if (y1 > kScreenH) y1 = kScreenH;
    if (x0 >= x1 || y0 >= y1) return;
    const float invsx = 1.0f / sx, invsy = 1.0f / sy;

    const auto put = [&](uint16_t &dst, uint16_t src) {
        if (modulate) src = mod565(src, cr, cg, cb);
        if (additive) dst = add565_scaled(dst, src, a256);
        else if (a256 >= 256) dst = src;
        else dst = blend565(dst, src, a256);
    };

    if (!rotated) {
        // Fast axis-aligned path: source coordinates step by 1/scale per pixel.
        for (int py = y0; py < y1; ++py) {
            const float ty = (float(py) + 0.5f - cy) * invsy + float(h) * 0.5f;
            const int iy = int(floorf(ty));
            if (iy < 0 || iy >= h) continue;
            const uint16_t *srow = s.pix + iy * w;
            const uint8_t *mrow = s.mask != nullptr ? s.mask + iy * w : nullptr;
            const uint8_t *brow = s.mbits != nullptr ? s.mbits + iy * ((w + 7) >> 3) : nullptr;
            uint16_t *dst = s_fb + py * kScreenW;
            for (int px = x0; px < x1; ++px) {
                const float tx = (float(px) + 0.5f - cx) * invsx + float(w) * 0.5f;
                const int ix = int(floorf(tx));
                if (ix < 0 || ix >= w) continue;
                if (mrow != nullptr) { if (!mrow[ix]) continue; }
                else if (brow != nullptr && !(brow[ix >> 3] & (0x80 >> (ix & 7)))) continue;
                put(dst[px], srow[ix]);
            }
        }
        return;
    }
    const float ahw = fabsf(hw), ahh = fabsf(hh);
    for (int py = y0; py < y1; ++py) {
        const float dy = float(py) + 0.5f - cy;
        uint16_t *dst = s_fb + py * kScreenW;
        for (int px = x0; px < x1; ++px) {
            const float dx = float(px) + 0.5f - cx;
            const float lx = dx * cs + dy * sn;
            const float ly = -dx * sn + dy * cs;
            if (lx < -ahw || lx >= ahw || ly < -ahh || ly >= ahh) continue;
            const int ix = int(floorf(lx * invsx + float(w) * 0.5f));
            const int iy = int(floorf(ly * invsy + float(h) * 0.5f));
            if (ix < 0 || ix >= w || iy < 0 || iy >= h) continue;
            if (s.mask != nullptr) {
                if (!s.mask[iy * w + ix]) continue;
            } else if (s.mbits != nullptr) {
                const int stride = (w + 7) >> 3;
                if (!(s.mbits[iy * stride + (ix >> 3)] & (0x80 >> (ix & 7)))) continue;
            }
            put(dst[px], s.pix[iy * w + ix]);
        }
    }
}

void gfx_blit_rot90(const Sprite &s, int x, int y)
{
    // Draws the sprite rotated 90 degrees clockwise. Used for side-swapped
    // boss sprites; only opaque pixels are copied.
    if (s_fb == nullptr || s.pix == nullptr) return;
    for (int sy = 0; sy < s.h; ++sy) {
        for (int sx = 0; sx < s.w; ++sx) {
            if (s.mask != nullptr && !s.mask[sy * s.w + sx]) continue;
            gfx_px(x + (s.h - 1 - sy), y + sx, s.pix[sy * s.w + sx]);
        }
    }
}

void gfx_text(const Font &font, const char *text, int x, int y, uint16_t color,
              int scale)
{
    if (font.glyphs == nullptr || text == nullptr) return;
    if (scale < 1) scale = 1;
    int cx = x;
    const int cell = int(font.w) * int(font.h);
    for (const char *p = text; *p != '\0'; ++p) {
        const unsigned char ch = static_cast<unsigned char>(*p);
        if (ch == '\n') {
            cx = x;
            y += font.h * scale;
            continue;
        }
        if (ch < font.first || ch >= font.first + font.count) {
            cx += font.w * scale;
            continue;
        }
        const uint8_t *glyph = font.glyphs + size_t(ch - font.first) * cell;
        if (scale == 1 && cx >= 0 && cx + font.w <= kScreenW && y >= 0 &&
            y + font.h <= kScreenH) {
            for (int gy = 0; gy < font.h; ++gy) {
                uint16_t *dst = s_fb + (y + gy) * kScreenW + cx;
                const uint8_t *row = glyph + gy * font.w;
                for (int gx = 0; gx < font.w; ++gx) {
                    if (row[gx]) dst[gx] = color;
                }
            }
        } else {
            for (int gy = 0; gy < font.h; ++gy) {
                for (int gx = 0; gx < font.w; ++gx) {
                    if (!glyph[gy * font.w + gx]) continue;
                    if (scale == 1) {
                        gfx_px(cx + gx, y + gy, color);
                    } else {
                        gfx_fill(cx + gx * scale, y + gy * scale, scale, scale, color);
                    }
                }
            }
        }
        cx += font.w * scale;
    }
}

void gfx_text_center(const Font &font, const char *text, int cx, int y,
                     uint16_t color, int scale)
{
    const int width = gfx_text_width(font, text, scale);
    gfx_text(font, text, cx - width / 2, y, color, scale);
}

void gfx_text_shadow(const Font &font, const char *text, int x, int y,
                     uint16_t color, int scale)
{
    gfx_text(font, text, x + scale, y + scale, rgb(0, 0, 0), scale);
    gfx_text(font, text, x, y, color, scale);
}

int gfx_text_width(const Font &font, const char *text, int scale)
{
    if (font.glyphs == nullptr || text == nullptr) return 0;
    int best = 0;
    int width = 0;
    for (const char *p = text; *p != '\0'; ++p) {
        if (*p == '\n') {
            if (width > best) best = width;
            width = 0;
            continue;
        }
        width += font.w * scale;
    }
    return width > best ? width : best;
}

}  // namespace dm
