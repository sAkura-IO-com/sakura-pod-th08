#include "dm_game.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <new>

#include "dm_ecl.h"
#include "dm_game_internal.h"
#include "dm_save.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

namespace dm {
namespace {

constexpr const char *TAG = "danmaku";
uint16_t *s_bg1_ram = nullptr;

struct BtnRect { float x, y, w, h; };
bool hit_rect(float px, float py, const BtnRect &b)
{
    return px >= b.x && px < b.x + b.w && py >= b.y && py < b.y + b.h;
}
constexpr BtnRect kTitleButtons[7] = {
    {80, 236, 300, 26},   // GAME START
    {80, 266, 300, 26},   // STAGE SELECT
    {80, 296, 300, 26},   // EXTRA
    {80, 326, 300, 26},   // SPELL PRACTICE
    {80, 356, 300, 26},   // HISTORY
    {80, 386, 300, 26},   // SETTINGS
    {165, 418, 130, 26},  // EXIT
};
constexpr BtnRect kHistTabSpells = {30, 50, 190, 28};
constexpr BtnRect kHistTabScores = {240, 50, 190, 28};
constexpr BtnRect kHistPrev = {20, 352, 105, 36};
constexpr BtnRect kHistNext = {335, 352, 105, 36};
constexpr BtnRect kHistLw = {175, 352, 110, 36};
constexpr BtnRect kHistBack = {130, 404, 200, 44};
constexpr int kHistoryPerPage = 12;
constexpr int kHistoryPages = (222 + kHistoryPerPage - 1) / kHistoryPerPage;

#define RGB565(r, g, b) \
    uint16_t((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))
#define SWAP565(v) uint16_t((((v) >> 8) | ((v) << 8)))
#define COL(r, g, b) SWAP565(RGB565(r, g, b))

constexpr uint16_t C_BLACK = 0x0000;
constexpr uint16_t C_WHITE = COL(255, 255, 255);
constexpr uint16_t C_GRAY = COL(150, 150, 155);
constexpr uint16_t C_DIM = COL(90, 90, 96);
constexpr uint16_t C_RED = COL(240, 70, 90);
constexpr uint16_t C_GREEN = COL(90, 230, 140);
constexpr uint16_t C_BLUE = COL(90, 170, 255);
constexpr uint16_t C_CYAN = COL(90, 240, 240);
constexpr uint16_t C_YELLOW = COL(255, 220, 80);
constexpr uint16_t C_ORANGE = COL(255, 160, 60);
constexpr uint16_t C_MAGENTA = COL(240, 110, 220);
constexpr uint16_t C_PURPLE = COL(170, 120, 255);

constexpr int kBossHp[4] = {600, 900, 900, 900};
constexpr int kBossTime[4] = {60 * 22, 60 * 22, 60 * 22, 60 * 22};
const char *const kBossSpell[4] = {
    "WRIGGLE NIGHTBUG",
    "FIREFLY SIGN \"COMET ON EARTH\"",
    "WRIGGLE SIGN \"NIGHTBUG TORNADO\"",
    "INSECT SIGN \"FLY OF THE NIGHT\"",
};

Game *s_game = nullptr;
float s_sin[1024];
static void *s_owned[64];
static int s_owned_count = 0;
static const uint8_t *s_loaded_pack = nullptr;
static size_t s_loaded_size = 0;

void owned_free_all()
{
    for (int i = 0; i < s_owned_count; ++i) {
        if (s_owned[i] != nullptr) heap_caps_free(s_owned[i]);
    }
    s_owned_count = 0;
}

struct PackEntryRaw {
    char name[16];
    uint16_t w, h;
    uint32_t pix, mask;
    uint32_t reserved;
};

inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

inline int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

inline float length2(float x, float y) { return x * x + y * y; }

bool load_sprite(const Game &g, const uint8_t *data, const PackEntryRaw *entries,
                 uint32_t count, const char *name, Sprite &out)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (strncmp(entries[i].name, name, 16) != 0) continue;
        out.pix = reinterpret_cast<const uint16_t *>(data + entries[i].pix);
        if ((entries[i].reserved & 1) != 0 && entries[i].mask != 0) {
            out.mask = nullptr;
            out.mbits = data + entries[i].mask;
        } else {
            out.mask = entries[i].mask ? data + entries[i].mask : nullptr;
        }
        out.w = entries[i].w;
        out.h = entries[i].h;
        return true;
    }
    ESP_LOGE(TAG, "sprite missing: %s", name);
    return false;
}

}  // namespace

/* ------------------------------------------------------------------------- */
/* Math                                                                      */
/* ------------------------------------------------------------------------- */

float fsin(float degrees)
{
    const int index = int(degrees * (1024.0f / 360.0f));
    return s_sin[index & 1023];
}

float fcos(float degrees) { return fsin(degrees + 90.0f); }
float rnd_unit()
{
    static uint32_t st = 0x9E3779B9u;
    st ^= st << 13; st ^= st >> 17; st ^= st << 5;
    return float(st & 0xFFFFFFu) / float(0x1000000u);
}

float aim_at(const Game &g, float x, float y)
{
    return atan2f(g.player.y - y, g.player.x - x) * (180.0f / 3.14159265f);
}

/* ------------------------------------------------------------------------- */
/* Init / pack                                                               */
/* ------------------------------------------------------------------------- */

// Allocate PSRAM tracked for game_shutdown() so pack switches cannot leak.
void *game_owned_alloc(size_t size)
{
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p != nullptr && s_owned_count < 64) s_owned[s_owned_count++] = p;
    return p;
}

static DmPackReader s_pack_reader = nullptr;
static bool s_faces_external = false;
static void *s_stream_bufs[16];
static int s_stream_used = 0;
static const uint8_t *s_pack_base = nullptr;
static const PackEntryRaw *s_pack_entries = nullptr;
static uint32_t s_pack_count = 0;

void game_set_pack_reader(DmPackReader cb) { s_pack_reader = cb; }
void game_set_faces_external(bool external) { s_faces_external = external; }
bool faces_external() { return s_faces_external; }

uint8_t *game_stream_blob(const char *name, size_t &size_out)
{
    size_out = 0;
    if (name == nullptr) return nullptr;
    // Prefer resident PSRAM pack if present; fall back to stream reader.
    if (s_pack_base != nullptr && s_pack_entries != nullptr) {
        for (uint32_t i = 0; i < s_pack_count; ++i) {
            if (s_pack_entries[i].w == 0xFFFF &&
                strncmp(s_pack_entries[i].name, name, 16) == 0) {
                size_out = s_pack_entries[i].mask;
                return const_cast<uint8_t *>(s_pack_base + s_pack_entries[i].pix);
            }
        }
    }
    return nullptr;

    if (s_pack_reader != nullptr) {
        const long want = s_pack_reader(name, nullptr, 0);
        if (want > 0 && want <= (64L * 1024 * 1024) && s_stream_used < 16) {
            void *mem = heap_caps_malloc(size_t(want), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (mem != nullptr) {
                const long got = s_pack_reader(name, static_cast<uint8_t *>(mem),
                                               size_t(want));
                if (got >= want) {
                    s_stream_bufs[s_stream_used++] = mem;
                    size_out = size_t(want);
                    return static_cast<uint8_t *>(mem);
                }
                heap_caps_free(mem);
            }
        }
    }
    return nullptr;
}

static const uint8_t *s_end_blob = nullptr;
static size_t s_end_sz = 0;

void game_stream_reset()
{

    ecl_stream_faces_reset();
    for (int i = 0; i < s_stream_used; ++i) {
        if (s_stream_bufs[i] != nullptr) heap_caps_free(s_stream_bufs[i]);
        s_stream_bufs[i] = nullptr;
    }
    s_stream_used = 0;
    if (s_game != nullptr && s_bg1_ram != nullptr) {
        s_game->assets.bg_ram = s_bg1_ram;
        s_game->assets.bg_screen.pix = s_bg1_ram;
    }

    s_end_blob = nullptr;
    s_end_sz = 0;
    if (s_game != nullptr) {
        if (s_game->end.staff_anm.sprites != nullptr) {
            heap_caps_free(s_game->end.staff_anm.sprites);
        }
        s_game->end = EndState{};
    }
}

bool game_init(const uint8_t *pack, size_t pack_size)
{
    game_stream_reset();
    for (int i = 0; i < 1024; ++i) {
        s_sin[i] = sinf(float(i) * (2.0f * 3.14159265f / 1024.0f));
    }
    if (s_game != nullptr) {
        if (s_loaded_pack == pack && s_loaded_size == pack_size) return true;
        game_shutdown();
    }
    if (pack == nullptr || pack_size < 32 || memcmp(pack, "DMPK", 4) != 0) {
        ESP_LOGE(TAG, "invalid pack");
        return false;
    }
    const uint16_t version = uint16_t(pack[4] | (pack[5] << 8));
    const uint16_t count = uint16_t(pack[6] | (pack[7] << 8));
    const uint32_t total = uint32_t(pack[8]) | (uint32_t(pack[9]) << 8) |
                           (uint32_t(pack[10]) << 16) | (uint32_t(pack[11]) << 24);
    const uint32_t font_offset = uint32_t(pack[12]) | (uint32_t(pack[13]) << 8) |
                                 (uint32_t(pack[14]) << 16) |
                                 (uint32_t(pack[15]) << 24);
    if (version != 1 || count == 0 || total > pack_size ||
        font_offset + 7 > pack_size) {
        ESP_LOGE(TAG, "pack header invalid v%u n%u", version, count);
        return false;
    }
    const PackEntryRaw *entries =
        reinterpret_cast<const PackEntryRaw *>(pack + 24);
    if (24 + size_t(count) * sizeof(PackEntryRaw) > pack_size) return false;

    void *storage = game_owned_alloc(sizeof(Game));
    if (storage == nullptr) {
        ESP_LOGE(TAG, "out of PSRAM for game state");
        return false;
    }
    memset(storage, 0, sizeof(Game));
    s_game = new (storage) Game();
    Game &g = *s_game;
    Assets &a = g.assets;

    bool ok = true;
    for (int i = 0; i < 16; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "b8_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.b8[i]);
        snprintf(name, sizeof(name), "b16_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.b16[i]);
        snprintf(name, sizeof(name), "br_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.br[i]);
        snprintf(name, sizeof(name), "bo_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.bo[i]);
        snprintf(name, sizeof(name), "bd_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.bd[i]);
        snprintf(name, sizeof(name), "be_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.be[i]);
        snprintf(name, sizeof(name), "bf_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.bf[i]);
        snprintf(name, sizeof(name), "bs_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.bs[i]);
        if (i < 8) {
            snprintf(name, sizeof(name), "bg_%d", i);
            ok &= load_sprite(g, pack, entries, count, name, a.bg[i]);
            snprintf(name, sizeof(name), "bh_%d", i);
            ok &= load_sprite(g, pack, entries, count, name, a.bh[i]);
            snprintf(name, sizeof(name), "bi_%d", i);
            ok &= load_sprite(g, pack, entries, count, name, a.bi[i]);
        }
        if (i < 8) {
            snprintf(name, sizeof(name), "fairy_blue%d", i);
            ok &= load_sprite(g, pack, entries, count, name, a.fairy_blue[i]);
            snprintf(name, sizeof(name), "fairy_red%d", i);
            ok &= load_sprite(g, pack, entries, count, name, a.fairy_red[i]);
            snprintf(name, sizeof(name), "fairy_yel%d", i);
            ok &= load_sprite(g, pack, entries, count, name, a.fairy_yel[i]);
        }
    }
    for (int i = 0; i < 6; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "bk_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.bk[i]);
    }
    for (int i = 0; i < 9; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "boss%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.boss[i]);
    }
    bool boss2_ok = true;
    for (int i = 0; i < 12; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "boss2_%d", i);
        boss2_ok &= load_sprite(g, pack, entries, count, name, a.boss2[i]);
    }
    for (int i = 0; i < 4; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "eff_ring%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.eff_ring[i]);
    }
    for (int i = 0; i < 4; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "pl%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.pl[i]);
    }
    ok &= load_sprite(g, pack, entries, count, "item_point", a.item_point);
    ok &= load_sprite(g, pack, entries, count, "item_power", a.item_power);
    ok &= load_sprite(g, pack, entries, count, "item_big", a.item_big);
    ok &= load_sprite(g, pack, entries, count, "eff_magic", a.eff_magic);
    ok &= load_sprite(g, pack, entries, count, "logo", a.logo);
    ok &= load_sprite(g, pack, entries, count, "bg", a.bg_screen);

    // Named data blobs (raw ECL, spell table, CJK glyphs, ...).
    for (uint32_t i = 0; i < count; ++i) {
        const PackEntryRaw &e = entries[i];
        if (e.w != 0xFFFF) continue;
        const char *name = e.name;
        const uint8_t *payload = pack + e.pix;
        const uint32_t size = e.mask;
        if (strncmp(name, "spell_table", 16) == 0) {
            a.spell_table = payload;
            a.spell_table_size = size;
        } else if (strncmp(name, "cjk_font", 16) == 0) {
            a.cjk_blob = payload;
            a.cjk_size = size;
            if (size >= 6) {
                a.cjk_w = uint16_t(payload[0] | (payload[1] << 8));
                a.cjk_h = uint16_t(payload[2] | (payload[3] << 8));
                a.cjk_count = uint16_t(payload[4] | (payload[5] << 8));
            }
        } else if (strncmp(name, "sht_ply", 7) == 0) {
            static const char *const kShtNames[8] = {
                "sht_ply00a", "sht_ply00as", "sht_ply01a", "sht_ply01as",
                "sht_ply02a", "sht_ply02as", "sht_ply03a", "sht_ply03as",
            };
            for (int k = 0; k < 8; ++k) {
                if (strncmp(name, kShtNames[k], 16) == 0) {
                    a.sht[k] = payload;
                    break;
                }
            }
        } else if (strncmp(name, "dlg_", 4) == 0) {
            static const char *const kMsgTable[9][4] = {
                {"msg1a", "msg1b", "msg1c", "msg1d"},
                {"msg2a", "msg2b", "msg2c", "msg2d"},
                {"msg3a", "msg3b", "msg3c", "msg3d"},
                {"msg4dm", "msg4ab", "msg4ac", "msg4dm"},
                {"msg4ba", "msg4dm", "msg4dm", "msg4bd"},
                {"msg5a", "msg5b", "msg5c", "msg5d"},
                {"msg6a", "msg6b", "msg6c", "msg6d"},
                {"msg7a", "msg7b", "msg7c", "msg7d"},
                {"msg8a", "msg8b", "msg8c", "msg8d"},
            };
            for (int r = 0; r < 9; ++r) {
                for (int c = 0; c < 4; ++c) {
                    const size_t len = strlen(kMsgTable[r][c]);
                    if (strncmp(name + 4, kMsgTable[r][c], len) == 0 &&
                        name[4 + len] == '\0') {
                        a.dlg_stage[r][c] = payload;
                    }
                }
            }
        }
    }

    uint16_t glyph_count = uint16_t(pack[font_offset] | (pack[font_offset + 1] << 8));
    uint16_t glyph_w = uint16_t(pack[font_offset + 2] | (pack[font_offset + 3] << 8));
    uint16_t glyph_h = uint16_t(pack[font_offset + 4] | (pack[font_offset + 5] << 8));
    const uint8_t first = pack[font_offset + 6];
    if (glyph_count == 0 || glyph_w == 0 || glyph_h == 0 ||
        font_offset + 7 + size_t(glyph_count) * glyph_w * glyph_h > pack_size) {
        ok = false;
    } else {
        a.font.glyphs = pack + font_offset + 7;
        a.font.count = glyph_count;
        a.font.w = uint8_t(glyph_w);
        a.font.h = uint8_t(glyph_h);
        a.font.first = first;
    }
    a.valid = ok;
    if (!ok) {
        ESP_LOGE(TAG, "pack content incomplete");
        return false;
    }
    // The sprite pack is mapped from flash. Streaming the 423 KB background
    // out of XIP every frame costs more than the rest of the renderer put
    // together, so materialise it (and the semi-transparent HUD bands) in
    // PSRAM once at start-up.
    {
        const size_t bg_bytes = size_t(kScreenW) * kScreenH * 2;
        uint16_t *bg = static_cast<uint16_t *>(
            game_owned_alloc(bg_bytes));
        if (bg == nullptr) {
            ESP_LOGE(TAG, "no PSRAM for background");
            return false;
        }
        memcpy(bg, a.bg_screen.pix, bg_bytes);
        a.bg_ram = bg;
        a.bg_screen.pix = bg;
        s_bg1_ram = bg;
        g.bg_tinted_ram = nullptr;  // lazily allocated on first tinted frame
        s_pack_base = pack;
        s_pack_entries = entries;
        s_pack_count = count;

        const int top_rows = 42;
        const int bottom_rows = 30;
        uint16_t *top = static_cast<uint16_t *>(
            game_owned_alloc(size_t(kScreenW) * top_rows * 2));
        uint16_t *bottom = static_cast<uint16_t *>(
            game_owned_alloc(size_t(kScreenW) * bottom_rows * 2));
        if (top == nullptr || bottom == nullptr) {
            ESP_LOGE(TAG, "no PSRAM for HUD bands");
            return false;
        }
        // Solid bands so they are independent of the stage background.
        gfx_bind(top);
        gfx_fill(0, 0, kScreenW, top_rows, COL(10, 10, 14));
        gfx_bind(bottom);
        gfx_fill(0, 0, kScreenW, bottom_rows, COL(8, 8, 11));
        a.hud_top.pix = top;
        a.hud_top.w = kScreenW;
        a.hud_top.h = top_rows;
        a.hud_bottom.pix = bottom;
        a.hud_bottom.w = kScreenW;
        a.hud_bottom.h = bottom_rows;

        // Dimmed copy for the title/settings screens: a full-screen blend
        // costs ~22 ms per frame, a straight blit of this copy costs ~6 ms.
        uint16_t *dim = static_cast<uint16_t *>(
            game_owned_alloc(bg_bytes));
        if (dim != nullptr) {
            memcpy(dim, bg, bg_bytes);
            gfx_bind(dim);
            gfx_fill_blend(0, 0, kScreenW, kScreenH, C_BLACK, 132);
            a.bg_dim.pix = dim;
            a.bg_dim.w = kScreenW;
            a.bg_dim.h = kScreenH;
        }
        // bgr_<route> is streamed on stage start; keep only the bg2 sprite fallback.
        a.bg2_ram = nullptr;
        if (boss2_ok && load_sprite(g, pack, entries, count, "bg2", a.bg2_screen)) {
            a.has_stage2 = true;
        }
        // The logo is 65 KB in flash; materialise it in PSRAM as well.
        const Sprite &logo = a.logo;
        if (logo.pix != nullptr) {
            const size_t bytes = size_t(logo.w) * logo.h * 2;
            uint16_t *logo_ram = static_cast<uint16_t *>(
                game_owned_alloc(bytes));
            if (logo_ram != nullptr) {
                memcpy(logo_ram, logo.pix, bytes);
                a.logo.pix = logo_ram;
            }
        }
        gfx_bind(nullptr);
    }
    if (!ecl_pack_load(pack, pack_size)) {
        ESP_LOGW(TAG, "no compiled ECL stage in pack");
    }
    s_game->high_score = 0;
    game_reset_to_title();
    s_loaded_pack = pack;
    s_loaded_size = pack_size;
    ESP_LOGI(TAG, "pack ready: %u sprites, font %ux%u", unsigned(count),
             unsigned(glyph_w), unsigned(glyph_h));
    return true;
}

void game_shutdown()
{
    game_stream_reset();
    ecl_pack_shutdown();
    owned_free_all();
    s_game = nullptr;   // owned by s_owned[] (allocation freed above)
    s_loaded_pack = nullptr;
    s_loaded_size = 0;
    s_bg1_ram = nullptr;
    s_pack_base = nullptr;
    s_pack_entries = nullptr;
    s_pack_count = 0;
}

Game &game() { return *s_game; }

Settings &game_settings() { return s_game->settings; }

void game_settings_changed(bool mark_dirty)
{
    if (s_game != nullptr) s_game->settings_dirty = mark_dirty;
}

static const uint8_t *spell_record(int number)
{
    if (s_game == nullptr) return nullptr;
    const Assets &a = s_game->assets;
    if (a.spell_table == nullptr || a.spell_table_size < 4) return nullptr;
    uint32_t count = 0;
    memcpy(&count, a.spell_table, 4);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t off = 4 + i * 104;
        if (off + 104 > a.spell_table_size) break;
        uint16_t num = 0;
        memcpy(&num, a.spell_table + off, 2);
        if (int(num) == number) return a.spell_table + off;
    }
    return nullptr;
}

const char *spell_card_name(int number)
{
    const uint8_t *rec = spell_record(number);
    return rec != nullptr ? reinterpret_cast<const char *>(rec + 8) : nullptr;
}

const char *spell_card_owner(int number)
{
    const uint8_t *rec = spell_record(number);
    return rec != nullptr ? reinterpret_cast<const char *>(rec + 72) : nullptr;
}

void game_set_high_score(uint32_t value) { s_game->high_score = value; }

bool game_exit_requested()
{
    if (s_game == nullptr) return false;
    if (s_game->exit_requested) {
        s_game->exit_requested = false;
        return true;
    }
    return false;
}

void game_set_autoplay(bool on)
{
    if (s_game == nullptr) return;
    s_game->autoplay = on;
}

/* ------------------------------------------------------------------------- */
/* Spawning helpers                                                          */
/* ------------------------------------------------------------------------- */

void add_bullet_ex(Game &g, float x, float y, float angle, float speed,
                   float curve, float accel, const Sprite *spr, uint8_t radius,
                   uint8_t flags, uint8_t life)
{
    if (g.bullet_count >= kMaxBullets) return;
    Bullet &b = g.bullets[g.bullet_count++];
    b.x = x;
    b.y = y;
    b.angle = angle;
    b.speed = speed;
    b.vx = fcos(angle) * speed;
    b.vy = fsin(angle) * speed;
    b.curve = curve;
    b.accel = accel;
    b.spr = spr;
    b.r = radius;
    b.flags = flags;
    b.life = life;
    b.alive = 1;
    b.extra_mode = 0;
    b.extra_timer = 0;
    b.extra_speed = 0;
    b.extra_angle = 0;
    b.extra_delay = 0;
    b.extra_repeat = 0;
    b.reisen = 0;
    b.ex_flags = 0;
    b.ex_bflags = 0;
    b.ex_cur = 0;
    b.ex_chain = -1;
    b.ex_despawn_prot = 0;
    b.ex_despawn_cnt = 0;
    b.transform_sound = 25;
    b.ex_state = 1;
    b.dissolve_timer = 0;
    memset(b.ex_st, 0, sizeof(b.ex_st));
}

void add_bullet(Game &g, float x, float y, float angle, float speed,
                const Sprite *spr, uint8_t radius, uint8_t flags)
{
    add_bullet_ex(g, x, y, angle, speed, 0.0f, 0.0f, spr, radius, flags, 0);
}

void ring_bullets(Game &g, float x, float y, int count, float speed,
                  float offset, const Sprite *spr, uint8_t radius)
{
    if (count <= 0) return;
    const float step = 360.0f / float(count);
    for (int i = 0; i < count; ++i) {
        add_bullet(g, x, y, offset + step * float(i), speed, spr, radius,
                   BF_GRAZE);
    }
}

void fan_bullets(Game &g, float x, float y, float aim, int count, float spread,
                 float speed, const Sprite *spr, uint8_t radius)
{
    if (count <= 0) return;
    const float start = aim - spread * 0.5f * float(count - 1);
    for (int i = 0; i < count; ++i) {
        add_bullet(g, x, y, start + spread * float(i), speed, spr, radius,
                   BF_GRAZE);
    }
}

Enemy *spawn_enemy(Game &g, const Sprite *frames, int frame_count,
                   float x, float y, float vx, float vy, int hp, int pattern,
                   float stop_y, int score)
{
    for (int i = 0; i < kMaxEnemies; ++i) {
        Enemy &e = g.enemies[i];
        if (e.alive) continue;
        memset(&e, 0, sizeof(e));
        e.x = x;
        e.base_x = x;
        e.y = y;
        e.vx = vx;
        e.vy = vy;
        e.hp = hp;
        e.maxhp = hp;
        e.frames = frames;
        e.frame_count = frame_count;
        e.pattern = pattern;
        e.stop_y = stop_y;
        e.score = score;
        e.state = stop_y > y ? 0 : 1;
        e.alive = 1;
        e.hit_r = 15;
        e.ecl_slot = -1;
        return &e;
    }
    return nullptr;
}

Enemy *spawn_boss(Game &g, float x, float y, int hp)
{
    Enemy *e = spawn_enemy(g, g.assets.boss, 9, x, y, 0, 1.0f, hp, P_BOSS,
                           105.0f, 100000);
    if (e == nullptr) return nullptr;
    e->boss = 1;
    e->hit_r = 26;
    e->maxhp = hp;
    e->hp = kBossHp[0];
    e->phase = 0;
    e->phase_timer = 0;
    g.boss_alive = 1;
    return e;
}

Enemy *find_boss(Game &g)
{
    for (int i = 0; i < kMaxEnemies; ++i) {
        if (g.enemies[i].alive && g.enemies[i].boss) return &g.enemies[i];
    }
    return nullptr;
}

void spawn_item(Game &g, float x, float y, int kind)
{
    if (x < -64.0f || x > kScreenW + 64.0f) return;
    if ((kind == 0 || kind == 2) && g.player.power >= 128) kind = 8;
    if (kind < 0 || kind > 8) return;
    static uint32_t s_item_seq = 0;
    for (int i = 0; i < kMaxItems; ++i) {
        Item &it = g.items[i];
        if (it.alive) continue;
        memset(&it, 0, sizeof(it));
        it.x = x;
        it.y = y;
        it.kind = uint8_t(kind);
        it.spr = (kind == 0 || kind == 3 || kind == 6)
                     ? &g.assets.item_power
                     : (kind == 1 || kind == 8) ? &g.assets.item_point
                                                 : &g.assets.item_big;
        const float scale = float(kScreenW) / 448.0f;
        it.vy = -2.2f * scale;
        if (kind == 7) {
            it.state = 3;
            s_item_seq++;
            const float r = float((s_item_seq * 2654435761u) % 1000) / 1000.0f;
            it.vy = (-2.0f - r * 0.2f) * scale;
            it.vx = (r - 0.5f) * 1.2f * scale;
        } else {
            it.state = 0;
        }
        it.alive = 1;
        return;
    }
}

void spawn_burst(Game &g, float x, float y, uint16_t color, int count,
                 float speed)
{
    for (int i = 0; i < count; ++i) {
        for (int p = 0; p < kMaxParticles; ++p) {
            Particle &pt = g.particles[p];
            if (pt.life > 0) continue;
            const float angle = float((i * 47 + p * 13) % 360);
            const float s = speed * (0.4f + float((p * 29) % 100) / 160.0f);
            pt.x = x;
            pt.y = y;
            pt.vx = fcos(angle) * s;
            pt.vy = fsin(angle) * s;
            pt.max_life = 18 + int((p * 17) % 14);
            pt.life = pt.max_life;
            pt.color = color;
            pt.size = uint8_t(2 + (p % 3));
            pt.add = 1;
            break;
        }
    }
}

void set_banner(Game &g, const char *top, const char *bottom, int frames)
{
    g.banner_top = top;
    g.banner_bottom = bottom;
    g.banner_timer = frames;
}

void clear_enemy_bullets(Game &g, bool into_items)
{
    int converted = 0;
    for (int i = 0; i < g.bullet_count; ++i) {
        Bullet &b = g.bullets[i];
        if (into_items && (converted++ % 9) == 0) {
            spawn_item(g, b.x, b.y, 0);
        }
        if ((i & 3) == 0) {
            spawn_burst(g, b.x, b.y, C_YELLOW, 1, 1.5f);
        }
    }
    g.bullet_count = 0;
}

/* ------------------------------------------------------------------------- */
/* Reset                                                                     */
/* ------------------------------------------------------------------------- */


void game_reset_to_title();

namespace {

bool end_read_cmd(int script_idx, int cursor, uint32_t &type, int32_t &a, int32_t &b,
                  char out_text[128])
{
    if (s_end_blob == nullptr || s_end_sz < 120) return false;
    uint32_t count = 0;
    memcpy(&count, s_end_blob + 4, 4);
    if (count == 0 || count > 64) return false;
    const size_t cmd_base = 8 + size_t(count) * 8;
    uint32_t st = 0, cnt = 0;
    if (script_idx < 0 || int(script_idx) >= int(count)) return false;
    const size_t idx_off = 8 + size_t(script_idx) * 8;
    if (idx_off + 8 > s_end_sz) return false;
    memcpy(&st, s_end_blob + idx_off, 4);
    memcpy(&cnt, s_end_blob + idx_off + 4, 4);
    (void)st;
    if (cursor < 0 || cursor >= int(cnt)) return false;
    const size_t rec = cmd_base + size_t(st) * 132 + size_t(cursor) * 132;
    if (rec + 132 > s_end_sz) return false;
    memcpy(&type, s_end_blob + rec, 4);
    memcpy(&a, s_end_blob + rec + 4, 4);
    memcpy(&b, s_end_blob + rec + 8, 4);
    memcpy(out_text, s_end_blob + rec + 12, 120);
    out_text[120] = '\0';
    out_text[strnlen(out_text, 120)] = '\0';
    return true;
}

bool end_jump_to_index(EndState &es, int index)
{
    if (s_end_blob == nullptr || s_end_sz < 16 || index < 0 || index >= 64) return false;
    uint32_t count = 0;
    memcpy(&count, s_end_blob + 4, 4);
    if (index >= int(count)) return false;
    uint32_t st = 0, cnt = 0;
    const size_t idx_off = 8 + size_t(index) * 8;
    if (idx_off + 8 > s_end_sz) return false;
    memcpy(&st, s_end_blob + idx_off, 4);
    memcpy(&cnt, s_end_blob + idx_off + 4, 4);
    es.entry = index;
    es.start_cmd = int(st);
    es.cmd_count = int(cnt);
    es.cursor = 0;
    es.wait = 0;
    es.page_wait = 0;
    es.line_count = 0;
    memset(es.lines, 0, sizeof(es.lines));
    es.is_staff = (index >= 12);
    es.fade_timer = 0;
    es.fade_out = false;
    for (int i = 0; i < 15; ++i) anm_reset(es.staff_vms[i]);
    return true;
}

void end_append_line(EndState &es, const char *text)
{
    if (es.line_count >= 14) {
        es.line_count = 0;
        memset(es.lines, 0, sizeof(es.lines));
        es.page_wait = 30;
    }
    if (es.page_wait > 0) return;
    char *dst = es.lines[es.line_count++];
    size_t n = strnlen(text, sizeof(es.lines[0]) - 1);
    memcpy(dst, text, n);
    dst[n] = '\0';
}

void end_exec(Game &g, bool skip_waits)
{
    EndState &es = g.end;
    for (int budget = 0; budget < 4096; ++budget) {
        if (es.cursor >= es.cmd_count || es.cursor < 0) {
            game_reset_to_title();
            return;
        }
        uint32_t type = 0;
        int32_t a = 0, b = 0;
        char text[128] = {};
        if (!end_read_cmd(es.entry, es.cursor, type, a, b, text)) {
            game_reset_to_title();
            return;
        }
        es.cursor++;

        switch (type) {
            case 0:
                game_reset_to_title();
                return;
            case 1:
                end_append_line(es, text);
                if (es.page_wait <= 0) es.wait = skip_waits ? 10 : es.line_delay;
                return;
            case 2: {
                size_t bsz = 0;
                uint8_t *blob = game_stream_blob(text, bsz);
                if (blob != nullptr && bsz >= size_t(4 + 394 * 460 * 2)) {
                    es.cg_ptr = blob + 4;
                }
                break;
            }
            case 3:
                es.wait = skip_waits ? 12 : (a > 0 ? a : 30);
                return;
            case 4:
                es.page_wait = skip_waits ? 30 : (a > 0 ? a : 120);
                return;
            case 5: {
                size_t len = strnlen(text, sizeof(text));
                if (len > 0) {
                    const bool has_wav = len >= 4 && strcmp(text + len - 4, ".wav") == 0;
                    snprintf(es.music_track, sizeof(es.music_track), has_wav ? "%s" : "%s.wav", text);
                    g.music_fade_timer = 0;
                    g.music_fade_pct = 100;
                    g.music_stopped = false;
                }
                break;
            }
            case 6: {
                const int sec = a > 0 ? a : 1;
                g.music_fade_total = sec * 60;
                g.music_fade_timer = g.music_fade_total;
                break;
            }
            case 7:
                es.fade_total = b > 0 ? b : 60;
                es.fade_timer = es.fade_total;
                es.fade_out = (a != 1);
                break;
            case 8:
                es.scroll_y = a > 0 ? float(a) : 0.0f;
                break;
            case 9:
                es.scroll_speed = b != 0 ? float(a) / float(b) : 0.0f;
                break;
            case 10:
                es.line_count = 0;
                memset(es.lines, 0, sizeof(es.lines));
                for (int i = 0; i < 15; ++i) anm_reset(es.staff_vms[i]);
                break;
            case 11:
                if (!end_jump_to_index(es, a)) {
                    game_reset_to_title();
                    return;
                }
                break;
            case 12:
                end_append_line(es, text);
                break;
            case 14:
                if (a >= 2 && a <= 180) es.line_delay = a;
                break;
            case 15: {  // VM_A: staff01.anm VM slot (slot, script, sprite)
                const int slot = int((a >> 16) & 0xFF);
                const int sprite = int(a & 0xFFFF);
                const int script = int(b);
                if (!es.staff_anm_loaded) {
                    size_t ssz = 0;
                    uint8_t *sb = game_stream_blob("staff_anm", ssz);
                    if (sb != nullptr && ssz >= 8) {
                        memset(&es.staff_anm, 0, sizeof(AnmFile));
                        if (ecl_parse_blob_to_anm(sb, ssz, es.staff_anm)) {
                            es.staff_anm_loaded = true;
                        }
                    }
                }
                if (es.staff_anm_loaded && slot >= 0 && slot < 15) {
                    AnmVm &vm = es.staff_vms[slot];
                    anm_start(&es.staff_anm, vm, script);
                    anm_set_sprite(vm, sprite);
                    // Default anchor centre-ish in playfield coordinates until script moves it.
                    if (vm.pos_x == 0.0f && vm.pos_y == 0.0f) {
                        vm.pos_x = 192.0f;
                        vm.pos_y = 224.0f;
                    }
                }
                break;
            }
            default:
                break;
        }
    }
}

void tick_ending(Game &g, const Input &in)
{
    EndState &es = g.end;
    es.elapsed++;
    if (g.mode != Mode::Ending) return;
    if (in.bomb_pressed || (in.pressed && in.x >= 358.0f && in.y >= 416.0f)) {
        game_reset_to_title();
        return;
    }
    if (g.autoplay) {
        if (es.wait > 6) es.wait = 6;
        if (es.page_wait > 6) es.page_wait = 6;
    } else if (in.pressed) {
        if (es.page_wait > 0) es.page_wait = 0;
        else if (es.wait > 0) es.wait = 0;
    }

    if (es.page_wait > 0) {
        --es.page_wait;
        if (es.page_wait == 0) {
            es.line_count = 0;
            memset(es.lines, 0, sizeof(es.lines));
            for (int i = 0; i < 15; ++i) anm_reset(es.staff_vms[i]);
        }
    }
    if (es.wait > 0) --es.wait;
    if (es.fade_timer > 0) --es.fade_timer;
    if (es.scroll_y > 0.0f && es.scroll_speed != 0.0f) {
        es.scroll_y -= es.scroll_speed;
        if (es.scroll_y <= 0.0f) { es.scroll_y = 0.0f; es.scroll_speed = 0.0f; }
    }

    if (es.staff_anm_loaded) {
        for (int i = 0; i < 15; ++i) {
            AnmVm &vm = es.staff_vms[i];
            if (vm.file != nullptr && vm.pc != nullptr && !vm.stopped) {
                anm_step(vm);
            }
        }
    }

    if (es.wait <= 0 && es.page_wait <= 0 && g.mode == Mode::Ending) {
        end_exec(g, g.autoplay);
    }
}

}  // namespace

void game_start_ending(int route, int kind)
{
    if (s_game == nullptr) return;
    Game &g = *s_game;
    game_stream_reset();

    s_end_blob = game_stream_blob("end_data", s_end_sz);
    if (s_end_blob == nullptr || s_end_sz < 120) {
        game_reset_to_title();
        return;
    }
    uint32_t magic = 0, count = 0;
    memcpy(&magic, s_end_blob, 4);
    memcpy(&count, s_end_blob + 4, 4);
    if (magic != 0x31444E45u || count < 12 || count > 64 ||
        s_end_sz < 8 + size_t(count) * 8) {
        game_reset_to_title();
        return;
    }

    static const int kTeams[12] = {0, 1, 2, 3, 0, 0, 1, 1, 2, 2, 3, 3};
    const int ch = (g.character >= 0 && g.character < 12) ? g.character : 0;
    const int team = kTeams[ch];
    int use_kind = kind;
    if (use_kind < 0) {
        // TH08 ending selection (Ending::setup): Final B (route 7) yields 'c' (good,
        // kind 2 -> staff00) when cleared without continues, else 'b' (kind 1 ->
        // staff00b). Final A (route 6) yields 'b' without continues or 'a' (bad,
        // kind 0, no staff) with continues. Early dawn passes kind 0 explicitly.
        if (route == 7) {
            use_kind = (g.continue_count == 0 && (g.game_flags & 0x100u) == 0) ? 2 : 1;
        } else {
            use_kind = (g.continue_count == 0) ? 1 : 0;
        }
    }
    if (use_kind < 0) use_kind = 0;
    if (use_kind > 2) use_kind = 2;

    EndState es{};
    es.line_delay = 12;
    if (!end_jump_to_index(es, team * 3 + use_kind)) {
        game_reset_to_title();
        return;
    }

    g.end = es;
    g.dlg.active = 0;
    g.dlg.message = -1;
    g.dlg.results_timer = 0;
    g.bullet_count = 0;
    g.shot_count = 0;
    memset(g.enemies, 0, sizeof(g.enemies));
    memset(g.items, 0, sizeof(g.items));
    memset(g.lasers, 0, sizeof(g.lasers));
    memset(g.particles, 0, sizeof(g.particles));
    g.boss_alive = 0;
    g.boss_name = nullptr;
    g.spell_name = nullptr;
    g.spell_active = 0;
    g.spell_timer = 0;
    g.spell_bg_mode = 0;
    g.bg_tint = 0;
    g.clock_alpha = 0;
    g.blindness_radius = 0.0f;
    g.blindness_color = 0;
    g.shake_x = 0;
    g.shake_y = 0;
    g.music_stopped = false;
    g.music_fade_timer = 0;
    g.music_fade_pct = 100;
    g.mode = Mode::Ending;

    end_exec(g, false);
}


void game_reset_to_title()
{
    Game &g = *s_game;
    game_stream_reset();
    g.mode = Mode::Title;
    g.music_fade_timer = 0;
    g.music_fade_total = 0;
    g.music_fade_pct = 100;
    g.music_stopped = false;
    g.continue_count = 0;
    g.continue_count = 0;
    g.title_frame = 0;
    g.bullet_count = 0;
    g.shot_count = 0;
    memset(g.enemies, 0, sizeof(g.enemies));
    memset(g.items, 0, sizeof(g.items));
    memset(g.lasers, 0, sizeof(g.lasers));
    memset(g.particles, 0, sizeof(g.particles));
    g.boss_alive = 0;
    g.midboss_alive = 0;
    g.flash_timer = 0;
    g.stage_phase = 0;
    g.phase_frame = 0;
    g.frame = 0;
    g.banner_timer = 0;
    g.spell_timer = 0;
    g.spell_name = nullptr;
    g.dragging = false;
    g.player.focus = false;
    g.ex_chain_used = 0;
    g.ex_chain_next = 0;
    g.spell_flags = 0;
    g.game_flags = game_is_practice_variant(g.stage_variant) ? 0x4000u : 0u;
    g.world_paused = false;
    g.last_spell_timer = 0;
    g.blindness_color = 0;
    g.blindness_radius = 0.0f;
    g.clock_alpha = (variant_stage_route(g.stage_variant) >= 0 &&
                     variant_stage_route(g.stage_variant) < 8) ? 255 : 0;
    g.clock_ding_timer = 0;
    g.spell_bg_mode = 0;
    g.boss_lives_display = 0;
    g.announce_timer = 0;
    g.spell_banner_hidden = false;
    g.spell_time700 = 0;
    g.bg_tint = g.applied_bg_tint = 0;
    g.extra_reemit_count = 0;
    g.extra_template_swaps = 0;
    for (int i = 0; i < 2; ++i) g.screen_fx[i].type = -1;
    for (int i = 0; i < 96; ++i) g.fx[i].kind = 0;
    for (int i = 0; i < 8; ++i) {
        g.spell_segment_start[i] = 0;
        g.spell_segment_end[i] = 0;
    }
    if (g.assets.bg_ram != nullptr) {
        g.assets.bg_ram = s_bg1_ram;
        g.assets.bg_screen.pix = s_bg1_ram;
    }
}

static void apply_route_background(Game &g, int variant)
{
    if (s_bg1_ram == nullptr) return;
    g.assets.bg_ram = s_bg1_ram;
    g.assets.bg_screen.pix = s_bg1_ram;
    int route = variant_stage_route(variant);
    if (route < 0 || route > 8) route = 8;
    char name[16];
    snprintf(name, sizeof(name), "bgr_%d", route);
    size_t sz = 0;
    uint8_t *b = game_stream_blob(name, sz);
    if (b != nullptr && sz >= 4 + size_t(kScreenW) * size_t(kScreenH) * 2) {
        const uint16_t bw = uint16_t(b[0] | (b[1] << 8));
        const uint16_t bh = uint16_t(b[2] | (b[3] << 8));
        if (bw == kScreenW && bh == kScreenH) {
            memcpy(s_bg1_ram, b + 4, size_t(kScreenW) * size_t(kScreenH) * 2);
            g.bg_tint = 0;
            g.applied_bg_tint = 0;
            return;
        }
    }
    const char *fallback = (route == 1) ? "bg2" : "bg";
    Sprite sp;
    if (s_pack_base != nullptr && s_pack_entries != nullptr &&
        load_sprite(g, s_pack_base, s_pack_entries, s_pack_count, fallback, sp) &&
        sp.w == kScreenW && sp.h == kScreenH && sp.pix != nullptr) {
        memcpy(s_bg1_ram, sp.pix, size_t(kScreenW) * size_t(kScreenH) * 2);
        g.bg_tint = 0;
        g.applied_bg_tint = 0;
    }
}

void game_start_stage(int variant)
{
    game_stream_reset();  // releases prior stage/ending stream & staff buffers
    Game &g = *s_game;
    game_reset_to_title();
    g.mode = Mode::Playing;
    g.stage_variant = variant;
    g.game_flags = game_is_practice_variant(variant) ? 0x4000u : 0u;
    g.clock_alpha = (variant_stage_route(variant) >= 0 && variant_stage_route(variant) < 8) ? 255 : 0;
    g.music_slot = 0;
    g.music_fade_timer = 0;
    g.music_fade_total = 0;
    g.music_fade_pct = 100;
    g.music_stopped = false;
    g.stage_intro = 0;
    g.score = 0;
    g.frame = 0;
    g.stage_phase = 0;
    g.time_orbs = 0;
    g.total_time_orbs = 0;
    g.clock_time = 0;
    g.point_value = 10000;
    g.points = 0;
    g.points_stage = 0;
    g.point_extends = 0;
    g.next_point_extend = 100;
    g.gauge = 0;
    {
        constexpr int kQuotas[40] = {
            2000, 2500, 2700, 3000, 6500, 7200, 7200, 7200, 7500, 8500,
            8800, 8800, 9999, 9999, 9999, 9999, 7500, 8500, 8500, 8500,
            9999, 9999, 9999, 9999, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            10, 0, 0, 0,
        };
        const int route = variant_stage_route(variant);
        const int di = g.settings.difficulty & 3;
        const int slot = (route >= 0 ? route : 0) * 4 + di;
        g.last_spell_requirement = kQuotas[slot];
    }
    g.phase_frame = 0;
    g.player.x = 230.0f;
    g.player.y = 400.0f;
    g.player.lives = 3;
    g.player.bombs = 3;
    g.player.power = variant_is_practice(variant) ? 128 : 0;
    g.player.graze = 0;
    g.player.invuln = 120;
    g.player.shot_timer = 0;
    g.player.anim_timer = 0;
    g.player.death_timer = 0;
    g.player.shooting_timer = -1;
    g.player.bomb_active = 0;
    g.player.bomb_timer = 0;
    g.player.bomb_duration = 0;
    g.player.predead_timer = 0;
    shots_reset(g);
    // Character -> .sht pair (teams 0..3 use plyNN a/as, solos 4..11 one file).
    if (g.character < 4) {
        g.shot_data[0] = g.assets.sht[g.character * 2];
        g.shot_data[1] = g.assets.sht[g.character * 2 + 1];
    } else {
        const int k = g.character - 4;
        g.shot_data[0] = g.shot_data[1] = (k < 8) ? g.assets.sht[k] : nullptr;
    }
    shots_load(g);
    {
        // dlg_stage rows: 0=1,1=2,2=3,3=4A,4=4B,5=5,6=6A,7=6B,8=EX.
        // Last Word single-card scripts have no dialogue programme.
        const int route = variant_stage_route(variant);
        const int team = g.character < 4 ? g.character : (g.character - 4) / 2;
        dlg_load_blob(g, route >= 0 ? g.assets.dlg_stage[route][team & 3] : nullptr);
    }
    game_stream_reset();
    if (variant >= 1) {
        if (!ecl_stage_start(g)) {
            ESP_LOGE(TAG, "ECL stage %d unavailable", variant);
            g.stage_variant = 0;
        } else {
            apply_route_background(g, variant);
        }
    } else {
        apply_route_background(g, variant);
    }
    if (g.stage_variant == 0) {
        const StageSegment &seg = kStage1Segments[0];
        set_banner(g, seg.banner_top, seg.banner_bottom, 150);
    }
    g.high_score = save_best_score(g.character, game_save_diff_index(g));
    if (ecl_stage_intro_begin(g)) g.stage_intro = 560;
    ESP_LOGI(TAG, "stage start variant=%d", variant);
}

void game_start_stage_keep(int variant)
{
    Game &g = *s_game;
    const uint32_t score = g.score;
    const uint32_t hi = g.high_score;
    const int lives = g.player.lives > 0 ? g.player.lives : 1;
    const int bombs = g.player.bombs;
    const int power = g.player.power;
    const int graze = g.player.graze;
    const int orbs = g.time_orbs;
    const int total_orbs = g.total_time_orbs;
    const int clock_time = g.clock_time;
    const int point_value = g.point_value;
    const int points = g.points;
    const int point_extends = g.point_extends;
    const int next_extend = g.next_point_extend;
    const int conts = g.continue_count;
    game_start_stage(variant);
    g.continue_count = conts;
    g.high_score = hi > score ? hi : score;
    g.score = score;
    g.player.lives = lives;
    g.player.bombs = bombs > 3 ? bombs : 3;   // stage transition refills to 3
    g.player.power = power;
    g.player.graze = graze;
    g.time_orbs = orbs;
    g.total_time_orbs = total_orbs;
    g.clock_time = clock_time;
    g.point_value = point_value;
    g.points = points;
    g.point_extends = point_extends;
    g.next_point_extend = next_extend;
}

int game_save_diff_index(const Game &g)
{
    if (variant_is_last_word(g.stage_variant) ||
        variant_stage_route(g.stage_variant) == 8) return 4;   // Extra / LW
    return g.settings.difficulty & 3;
}

bool game_is_practice_variant(int variant)
{
    return variant_is_practice(variant);
}

void game_set_character(int character)
{
    if (s_game == nullptr) return;
    s_game->character = character < 0 ? 0 : (character > 11 ? 11 : character);
}

/* ------------------------------------------------------------------------- */
/* Player                                                                    */
/* ------------------------------------------------------------------------- */

namespace {

void fire_player_shots(Game &g)
{
    if (g.shot_count + 3 > kMaxShots) return;
    const int shots = g.player.power >= 64 ? 3 : 2;
    g.sfx_seq[SFX_SHOT]++;
    for (int i = 0; i < shots; ++i) {
        Shot &s = g.shots[g.shot_count++];
        s.x = g.player.x + (i - (shots - 1) * 0.5f) * 11.0f;
        s.y = g.player.y - 18.0f;
        s.vy = -15.0f;
        s.dmg = 2 + g.player.power / 48;
    }
}

struct BombProfile {
    int duration;
    int damage;
    int period;
    int clear_every;
};

BombProfile bomb_profile(int kind, bool last)
{
    static const BombProfile kBase[8] = {
        {180, 4, 4, 12},  // Reimu  : Fantasy Seal
        {150, 5, 6, 20},  // Yukari : boundary
        {220, 5, 4, 16},  // Marisa : Master Spark
        {180, 4, 5, 20},  // Alice  : dolls
        {200, 4, 5, 14},  // Sakuya : time stop knives
        {180, 5, 5, 16},  // Remilia: spear
        {170, 5, 4, 14},  // Youmu  : sword slash
        {200, 4, 5, 18},  // Yuyuko : butterflies
    };
    BombProfile p = kBase[kind & 7];
    if (last) {
        p.duration = p.duration * 4 / 3;
        p.damage += 1;
    }
    return p;
}

int bomb_kind_for(int character, int type)
{
    const int team = character < 4 ? character : ((character - 4) / 2);
    const int who = character < 4 ? (type & 1) : (character & 1);
    return (team * 2 + who) & 7;
}

void kill_player_force(Game &g);

void player_bomb(Game &g)
{
    Player &p = g.player;
    if (p.death_timer > 0 || p.bomb_active) return;
    if (g.last_spell_timer > 0) return;
    const bool deathbomb = p.predead_timer > 0;
    if (!deathbomb && (g.game_flags & 0x4180u) != 0) {
        game_emit_se(g, 41, 0);
        return;
    }
    if (p.bombs <= 0) return;
    if (deathbomb) {
        if (p.bombs < 2) {
            // Not enough bombs for a death bomb: fall through to normal bomb
            // spending the last one.
        }
        p.bombs -= 2;
        if (p.bombs < 0) p.bombs = 0;
        p.predead_timer = 0;
        p.death_timer = 0;
    } else {
        p.bombs--;
    }
    const int type = (p.focus ? 1 : 0) + (deathbomb ? 2 : 0);
    const int kind = bomb_kind_for(g.character, type);
    p.bomb_kind = kind;
    p.bomb_active = 1;
    p.bomb_timer = 0;
    p.bomb_duration = bomb_profile(kind, deathbomb).duration;
    p.invuln = p.invuln > p.bomb_duration + 80 ? p.invuln : p.bomb_duration + 80;
    g.flash_timer = deathbomb ? 16 : 10;
    g.sfx_seq[SFX_BOMB]++;
    clear_enemy_bullets(g, false);
    spawn_burst(g, p.x, p.y, deathbomb ? C_MAGENTA : C_CYAN, 24, 7.5f);
    ecl_subtract_rank(200);
    if (g.spell_active) {
        g.spell_captured = 0;
        g.spell_flags = ((g.spell_flags & ~4u) & ~128u) | ((g.spell_flags & 1u) << 7);
    }
}

void bomb_tick(Game &g)
{
    Player &p = g.player;
    if (p.predead_timer > 0) {
        p.predead_timer--;
        if (p.predead_timer <= 0) {
            kill_player_force(g);
            return;
        }
    }
    if (!p.bomb_active) return;
    const BombProfile prof = bomb_profile(p.bomb_kind, p.bomb_duration > bomb_profile(p.bomb_kind, false).duration);
    p.bomb_timer++;
    if (prof.clear_every > 0 && (p.bomb_timer % prof.clear_every) == 0) {
        clear_enemy_bullets(g, false);
    }
    if (prof.period > 0 && (p.bomb_timer % prof.period) == 0) {
        for (int i = 0; i < kMaxEnemies; ++i) {
            Enemy &e = g.enemies[i];
            if (!e.alive) continue;
            if (e.ecl_slot >= 0 && ((e.ecl_flags & 0x40u) == 0 || e.ecl_frozen ||
                                       (e.ecl_flags & 0x10u) != 0)) continue;
            if (e.ecl_slot < 0 || (e.ecl_flags & 0x8u) != 0) e.hp -= prof.damage;
            e.flash = 4;
        }
        g.sfx_seq[SFX_HIT]++;
    }
    if (p.bomb_timer >= p.bomb_duration) {
        p.bomb_active = 0;
    }
}

void update_player(Game &g)
{
    Player &p = g.player;
    if (p.invuln > 0) p.invuln--;
    if (p.death_timer > 0) p.death_timer--;
    if (p.power > 128) p.power = 128;

    if (g.autoplay) {
        g.autoplay_t++;
        const int t = g.autoplay_t;
        p.x = 230.0f + 120.0f * fsin(float(t) * 1.7f);
        p.y = 360.0f + 60.0f * fsin(float(t) * 2.3f + 40.0f);
        p.invuln = 2;
    } else {
        p.x = clampf(p.x, 14.0f, kScreenW - 14.0f);
        p.y = clampf(p.y, 56.0f, kScreenH - 14.0f);
    }

    p.shot_timer++;
    p.anim_timer++;
    (void)fire_player_shots;
}

}  // namespace

/* ------------------------------------------------------------------------- */
/* Enemy patterns                                                            */
/* ------------------------------------------------------------------------- */

void enemy_fire(Game &g, Enemy &e)
{
    const Sprite *spr16 = g.assets.b16;
    const Sprite *rice = g.assets.br;
    const Sprite *small = g.assets.b8;
    switch (e.pattern) {
        case P_AIM3:
            if (e.t % 70 == 30) {
                fan_bullets(g, e.x, e.y, aim_at(g, e.x, e.y), 3, 13.0f, 2.4f,
                            &spr16[2], 4);
            }
            break;
        case P_RING:
            if (e.t == 40 || e.t % 120 == 0) {
                ring_bullets(g, e.x, e.y, 12, 1.7f, float(e.t * 13), &spr16[4],
                             4);
            }
            break;
        case P_RICE:
            if (e.t % 55 == 10) {
                const float aim = aim_at(g, e.x, e.y);
                add_bullet(g, e.x, e.y, aim - 4.0f, 3.4f, &rice[1], 3,
                           BF_GRAZE);
                add_bullet(g, e.x, e.y, aim + 4.0f, 3.4f, &rice[1], 3,
                           BF_GRAZE);
            }
            break;
        case P_SPIRAL:
            if (e.t % 7 == 0) {
                add_bullet(g, e.x, e.y, float(e.t) * 16.0f + e.wave_phase, 2.0f,
                           &small[3], 3, BF_GRAZE);
            }
            break;
        case P_MIDBOSS:
            if (e.t % 90 == 20) {
                ring_bullets(g, e.x, e.y, 14, 1.8f, float(e.t * 7), &spr16[5],
                             4);
            }
            if (e.t % 45 == 0) {
                fan_bullets(g, e.x, e.y, aim_at(g, e.x, e.y), 3, 16.0f, 2.6f,
                            &rice[0], 3);
            }
            break;
        default:
            break;
    }
}

namespace {

void kill_player(Game &g);
void kill_player_force(Game &g);

void kill_player_force(Game &g)
{
    g.world_paused = false;
    if (g.player.death_timer > 0) return;
    spawn_burst(g, g.player.x, g.player.y, C_RED, 14, 5.0f);
    g.sfx_seq[SFX_PLAYER_DEATH]++;
    g.player.lives--;
    g.player.bombs = 3;
    g.player.power = g.player.power > 32 ? g.player.power - 32 : 0;
    g.player.invuln = 220;
    g.player.death_timer = 28;
    g.player.focus = false;
    clear_enemy_bullets(g, true);
    g.player.x = 230.0f;
    g.player.y = 400.0f;
    g.player.bomb_active = 0;
    g.player.predead_timer = 0;
    g.player.shooting_timer = -1;
    if (g.spell_active) g.spell_captured = 0;
    if (g.player.lives < 0) {
        g.mode = Mode::GameOver;
        g.dlg.active = 0; g.dlg.message = -1;
        g.gameover_frame = 0;
        save_record_score(g.character, game_save_diff_index(g), g.score);
        if (g.score > g.high_score) g.high_score = g.score;
    }
}

void kill_player(Game &g)
{
    if (g.player.invuln > 0 || g.player.death_timer > 0) return;
    if (g.player.bomb_active) return;
    if ((g.game_flags & 0x180u) != 0 && g.last_spell_timer <= 0) {
        const int dur = game_is_practice_variant(g.stage_variant) ? 40 : 120;
        g.last_spell_timer = dur;
        g.player.invuln = dur + 60;
        return;
    }
    if (g.spell_active) {
        g.spell_captured = 0;
        g.spell_flags &= ~4u;
    }
    // Death-bomb window: length comes from the character's .sht
    // (ShotProfile.deathbomb_limit: 18 for Reimu, 10 Marisa/Sakuya, 12 Youmu).
    if (g.player.bombs > 0) {
        if (g.player.predead_timer <= 0) {
            const ShotProfileLite &prof =
                g.player.profile[g.player.focus ? 1 : 0];
            g.player.predead_timer = prof.deathbomb_limit > 0 ? prof.deathbomb_limit : 8;
        }
        return;
    }
    kill_player_force(g);
}

void boss_fire(Game &g, Enemy &e)
{
    const int t = e.phase_timer;
    const Sprite *b16 = g.assets.b16;
    const Sprite *big = g.assets.bg;
    const Sprite *rice = g.assets.br;
    const Sprite *small = g.assets.b8;
    switch (e.phase) {
        case 0:
            if (t % 46 == 20) {
                fan_bullets(g, e.x, e.y, aim_at(g, e.x, e.y), 5, 9.0f, 2.3f,
                            &b16[5], 4);
            }
            if (t % 120 == 0) {
                ring_bullets(g, e.x, e.y, 24, 1.5f, float(t * 5), &b16[7], 4);
            }
            break;
        case 1:
            if (t % 72 == 0) {
                ring_bullets(g, e.x, e.y, 16, 1.35f, float(t * 11), &big[3], 6);
                ring_bullets(g, e.x, e.y, 16, 2.2f, float(t * 11) + 15.0f,
                             &b16[3], 4);
            }
            if (t % 26 == 8) {
                fan_bullets(g, e.x, e.y, aim_at(g, e.x, e.y), 3, 7.0f, 2.7f,
                            &rice[3], 3);
            }
            break;
        case 2:
            if (t % 6 == 0) {
                for (int k = 0; k < 3; ++k) {
                    add_bullet_ex(g, e.x, e.y, float(t) * 4.2f + float(k) * 120.0f,
                                  1.7f, (k == 1 ? 0.55f : -0.55f), 0.0f,
                                  &b16[6], 4, BF_GRAZE, 0);
                }
            }
            if (t % 120 == 60) {
                ring_bullets(g, e.x, e.y, 20, 1.9f, float(t * 3), &small[2], 3);
            }
            break;
        default:
            if (t % 95 == 0) {
                ring_bullets(g, e.x, e.y, 24, 1.45f, float(t * 9), &b16[2], 4);
                ring_bullets(g, e.x, e.y, 24, 2.05f, float(t * 9) + 9.0f,
                             &b16[6], 4);
            }
            if (t % 32 == 16) {
                fan_bullets(g, e.x, e.y, aim_at(g, e.x, e.y), 3, 11.0f, 3.1f,
                            &rice[2], 3);
            }
            break;
    }
}

void boss_advance(Game &g, Enemy &e)
{
    clear_enemy_bullets(g, true);
    e.phase++;
    e.phase_timer = 0;
    spawn_burst(g, e.x, e.y, C_MAGENTA, 20, 6.0f);
    if (e.phase >= 4) {
        spawn_burst(g, e.x, e.y, C_WHITE, 40, 9.0f);
        e.alive = 0;
        g.boss_alive = 0;
        g.score += 200000;
        for (int i = 0; i < 14; ++i) spawn_item(g, e.x, e.y, i % 3 == 0 ? 1 : 0);
        set_banner(g, "BOSS DOWN", nullptr, 120);
        return;
    }
    e.hp = kBossHp[e.phase];
    e.maxhp = e.hp;
    g.sfx_seq[SFX_SPELL]++;
    g.spell_name = kBossSpell[e.phase];
    g.spell_timer = 260;
    ESP_LOGI(TAG, "boss phase %u", unsigned(e.phase));
}

void update_boss(Game &g, Enemy &e)
{
    e.phase_timer++;
    const float t = float(e.phase_timer);
    e.x = 230.0f + 105.0f * fsin(t * 0.55f);
    e.y = 112.0f + 16.0f * fsin(t * 0.9f);
    boss_fire(g, e);
    if (e.hp <= 0 || e.phase_timer > kBossTime[e.phase]) {
        boss_advance(g, e);
    }
}

void update_enemies(Game &g)
{
    for (int i = 0; i < kMaxEnemies; ++i) {
        Enemy &e = g.enemies[i];
        if (!e.alive) continue;
        e.t++;
        e.frame_timer++;
        if (e.flash > 0) e.flash--;

        if (e.state == 0) {
            e.x += e.vx;
            e.y += e.vy;
            if (e.y >= e.stop_y) {
                e.y = e.stop_y;
                e.base_x = e.x;
                e.state = 1;
                e.vx = 0;
                e.vy = 0;
            }
        } else if (e.state == 1) {
            if (e.ecl_slot >= 0) {
                // Position and behaviour are driven by the ECL runtime.
            } else if (e.boss) {
                update_boss(g, e);
            } else {
                if (e.amp != 0.0f) {
                    e.x = e.base_x + e.amp * fsin(e.wave_phase + e.freq * float(e.t));
                } else {
                    e.x += e.vx;
                    e.y += e.vy;
                }
                enemy_fire(g, e);
                // Ordinary fairies eventually leave so waves do not pile up.
                if (e.t > 480) {
                    e.state = 2;
                    e.vy = 1.8f;
                }
            }
        } else {
            e.y += e.vy;
        }
        if (!e.alive) continue;
        if (!e.boss && (e.y > kScreenH + 60.0f || e.y < -140.0f ||
                        e.x < -80.0f || e.x > kScreenW + 80.0f)) {
            if (e.ecl_slot < 0 ||
                ((e.ecl_flags & 0x10000000u) == 0 && (e.ecl_flags & 0x1000000u) != 0)) {
                e.alive = 0;
            }
        }
        if (e.hp <= 0 && e.alive &&
            !(e.ecl_slot >= 0 && ((e.ecl_flags2 & 0x48u) != 0 || e.ecl_frozen))) {
            if (e.ecl_slot >= 0) {
                ecl_enemy_defeated(g, e);
            } else if (e.boss) {
                boss_advance(g, e);
            } else {
                spawn_burst(g, e.x, e.y, C_ORANGE, 6, 3.2f);
                g.sfx_seq[SFX_ENEMY_DEATH]++;
                g.score += uint32_t(e.score);
                for (int k = 0; k < 2; ++k) spawn_item(g, e.x, e.y, k == 0 ? 0 : 1);
                e.alive = 0;
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Bullets                                                                   */
/* ------------------------------------------------------------------------- */

// -------------------------------------------------------------------------
// Bullet extras (original BulletMotion semantics, per-bullet chain of up to 3)
// -------------------------------------------------------------------------

constexpr float kPi = 3.14159265358979f;
constexpr float kExScale = float(kScreenW) / 448.0f;
constexpr float kExOff = (float(kScreenW) - 384.0f * kExScale) * 0.5f;

namespace {

constexpr float kExPi = 3.1415927410125732f;
constexpr float kExTau = 6.2831854820251465f;
constexpr float kExRadToDeg = 180.0f / kExPi;

float wrap_deg(float a)
{
    int it = 0;
    while (a > 180.0f) { a -= 360.0f; if (it++ > 32) break; }
    while (a < -180.0f) { a += 360.0f; if (it++ > 32) break; }
    return a;
}

inline void set_vel(Bullet &b, float deg, float sp)
{
    b.vx = fcos(deg) * sp;
    b.vy = fsin(deg) * sp;
}

inline bool bullet_in_view_ex(const Bullet &b)
{
    const float hw = (b.spr != nullptr ? float(b.spr->w) : 16.0f) * 0.5f / kExScale;
    const float hh = (b.spr != nullptr ? float(b.spr->h) : 16.0f) * 0.5f / kExScale;
    const float ex = (b.x - kExOff) / kExScale;
    const float ey = b.y / kExScale;
    return ex >= -hw && ex <= 384.0f + hw && ey >= -hh && ey <= 448.0f + hh;
}

inline int bullet_pan(const Bullet &b)
{
    const float ex = (b.x - kExOff) / kExScale;
    return int((ex - 192.0f) * 1000.0f / 192.0f);
}

void extra_tsound(Game &g, const Bullet &b)
{
    if (b.transform_sound >= 0) game_emit_se(g, b.transform_sound, 0);
}

const ExtraChain *bullet_chain(const Game &g, const Bullet &b)
{
    if (b.ex_chain < 0 || b.ex_chain >= 256) return nullptr;
    return &g.ex_chain_pool[b.ex_chain];
}

// BulletPattern::pattern_calc (radians for angles, ECL px for speeds).
void pattern_calc(int pattern, int count, int layers, float angle, float spread,
                  float speed, float end_speed, int index, int layer, float aim,
                  float rnd01, float &out_a, float &out_s)
{
    out_s = layers < 2 ? speed : speed - (speed - end_speed) * float(layer) / float(layers);
    out_a = 0.0f;
    auto ring = [&]() { return float(layer) * spread + angle + (float(index) * kExTau / float(count)) + 0.0f; };
    // Note: `ring()` in original includes `index*TAU/count + out_a` where out_a was
    // just computed in the ring-expression for case 2/3/7; mirror exact formulas:
    auto ring_off = [&](float base_a) { return float(index) * kExTau / float(count) + base_a; };
    (void)ring;
    switch (pattern) {
        case 0:
        case 1: {
            float v = (count & 1) ? float((index + 1) / 2) * spread
                                  : (spread * 0.5f + float(index / 2) * spread);
            if (index & 1) v = -v;
            out_a = (pattern == 0 ? aim : 0.0f) + v + angle;
            break;
        }
        case 2:
            out_a = aim;
            [[fallthrough]];
        case 3:
            out_a = ring_off(out_a) + float(layer) * spread + angle;
            // In reference `ring()` = layer*spread + angle + (index*TAU/count + out_a)
            // and for case 3 out_a is 0; for case 2 fallthrough out_a == aim.
            break;
        case 4:
            out_a = aim;
            [[fallthrough]];
        case 5:
            out_a = (kExPi / float(count)) + out_a;
            out_a = (float(index) * kExTau / float(count)) + out_a + angle;
            break;
        case 6:
            out_a = rnd01 * (angle - spread) + spread;
            break;
        case 7:
            out_s = rnd01 * (speed - end_speed) + end_speed;
            out_a = ring_off(out_a) + float(layer) * spread + angle;
            break;
        case 8:
            out_a = rnd01 * (angle - spread) + spread;
            out_s = rnd01 * (speed - end_speed) + end_speed;
            break;
        default:
            break;
    }
}

void reemit_from_bullet(Game &g, Bullet &b, const BulletExtraDef &d)
{
    if (b.ex_cur >= 17) return;
    const ExtraChain *ch = bullet_chain(g, b);
    if (ch == nullptr) return;
    const uint32_t pk = uint32_t(d.ia);
    const int pattern = int((pk >> 24) & 127);
    const int sprite = int((pk >> 16) & 255);
    const int color = int((pk >> 8) & 255);
    const int extra_index = int(pk & 255);
    const int count = d.ib;
    const float speed = d.fa, end_speed = d.fb;
    const BulletExtraDef &nx = ch->slot[b.ex_cur + 1];
    const int layers = nx.ia;
    const uint32_t cflags = uint32_t(nx.ib);
    const float angle = nx.fa, spread = nx.fb;
    const int n_count = count < 1 ? 1 : (count > 128 ? 128 : count);
    const int n_layers = layers < 1 ? 1 : (layers > 8 ? 8 : layers);
    const float aim = atan2f(g.player.y - b.y, g.player.x - b.x);
    const int stype = sprite < 11 ? sprite : (sprite % 11);
    const Sprite *spr = ecl_bullet_sprite(g, stype, color);
    const uint8_t radius = ecl_bullet_radius(stype);

    for (int layer = 0; layer < n_layers; ++layer) {
        for (int idx = 0; idx < n_count; ++idx) {
            float out_a = 0, out_s = 0;
            // Match reference `ring()` which reads `out_a` after assignment:
            // in reference code out_a is computed by the ring() lambda capturing out_a.
            pattern_calc(pattern, n_count, n_layers, angle, spread, speed, end_speed,
                         idx, layer, aim, rnd_unit(), out_a, out_s);
            if (g.bullet_count >= kMaxBullets) continue;
            const int before = g.bullet_count;
            add_bullet_ex(g, b.x, b.y, out_a * kExRadToDeg, out_s * kExScale, 0, 0,
                          spr, radius, BF_GRAZE, 0);
            if (g.bullet_count <= before) continue;
            Bullet &cb = g.bullets[before];
            cb.ex_chain = b.ex_chain;
            cb.ex_bflags = cflags;
            cb.ex_cur = uint16_t(extra_index > 18 ? 18 : (extra_index < 0 ? 0 : extra_index));
            cb.transform_sound = -1;   // split bullets default transform_sound -1
            bullet_extras_activate(g, cb);
        }
    }
    g.extra_reemit_count++;
}

}  // namespace
}  // namespace

void bullet_extras_activate(Game &g, Bullet &b)
{
    const ExtraChain *ch = bullet_chain(g, b);
    if (ch == nullptr) return;
    while (b.ex_cur < 18) {
        const BulletExtraDef &d = ch->slot[b.ex_cur];
        const uint32_t flag = d.flags;
        if (flag == 0 || (d.mode == 0 && b.ex_flags != 0)) return;
        if ((b.ex_bflags & flag) == 0) {
            ++b.ex_cur;
            continue;
        }
        switch (flag) {
            case 1:
                b.ex_flags |= 1u;
                b.ex_st[0].cur = 0;
                break;
            case 0x10: {
                b.ex_flags |= flag;
                ExtraState &s = b.ex_st[1];
                s.fa = d.fa;
                s.fb = d.fb > -990.0f ? d.fb : (b.angle / kExRadToDeg);
                s.cur = 0;
                s.ia = d.ia;
                const float sp = s.fa * kExScale;
                const float ad = s.fb * kExRadToDeg;
                s.vx = fcos(ad) * sp;
                s.vy = fsin(ad) * sp;
                if (b.ex_cur != 0) extra_tsound(g, b);
                break;
            }
            case 0x20:
                b.ex_flags |= flag;
                b.ex_st[2].fa = d.fa;
                b.ex_st[2].fb = d.fb;
                b.ex_st[2].cur = 0;
                b.ex_st[2].ia = d.ia;
                if (b.ex_cur != 0) extra_tsound(g, b);
                break;
            case 0x40:
            case 0x80:
            case 0x100: {
                b.ex_flags |= flag;
                ExtraState &s = b.ex_st[3];
                s.fb = d.fa * kExRadToDeg;   // angle parameter (degrees)
                s.fa = d.fb > -999.0f ? d.fb * kExScale : b.speed;   // speed parameter
                s.cur = 0;
                s.ia = d.ia;
                s.ib = d.ib;
                s.ic = 0;
                break;
            }
            case 0x400:
            case 0x800: {
                ExtraState &s = b.ex_st[4];
                b.ex_flags |= flag;
                s.fa = d.fa >= 0.0f ? d.fa * kExScale : b.speed;
                s.ib = d.ia;
                s.ic = 0;
                break;
            }
            case 0x2000:
                b.ex_despawn_prot = d.ia;
                ++b.ex_cur;
                continue;
            case 0x4000: {
                // Switch bullet template (types[ia], main sprite offset ib).
                const int ia = d.ia;
                if (ia < 0 || ia >= 32) return;
                const int stype = ia < 11 ? ia : (ia % 11);
                b.spr = ecl_bullet_sprite(g, stype, d.ib);
                b.r = ecl_bullet_radius(stype);
                g.extra_template_swaps++;
                ++b.ex_cur;
                continue;
            }
            case 0x20000:
                b.ex_flags |= flag;
                b.ex_st[5].cur = d.ia;
                break;
            case 0x40000:
                b.ex_state = 5;
                b.dissolve_timer = 18;
                ++b.ex_cur;
                return;
            case 0x80000:
                game_emit_se(g, d.ia, bullet_pan(b));
                ++b.ex_cur;
                continue;
            case 0x400000:
            case 0x800000:
                b.ex_flags |= flag;
                b.ex_st[6].cur = d.ia;
                break;
            case 0x1000000: {
                const uint32_t pk = uint32_t(d.ia);
                reemit_from_bullet(g, b, d);
                b.ex_cur += 2;
                if (pk & 0x80000000u) {
                    b.ex_state = 5;
                    b.dissolve_timer = 18;
                    return;
                }
                continue;
            }
            default:
                break;
        }
        ++b.ex_cur;
        return;
    }
}

namespace {
namespace {

void extra_step_flag(Game &g, Bullet &b, uint32_t flag)
{
    switch (flag) {
        case 1: {
            ExtraState &s = b.ex_st[0];
            if (s.cur <= 16) {
                const float sp = ((5.0f - float(s.cur) * 5.0f / 16.0f) * kExScale) + b.speed;
                set_vel(b, b.angle, sp);
            } else {
                b.ex_flags ^= 1u;
            }
            s.cur++;
            break;
        }
        case 0x10: {
            ExtraState &s = b.ex_st[1];
            if (s.cur >= s.ia) b.ex_flags &= ~0x10u;
            else {
                b.vx += s.vx;
                b.vy += s.vy;
                if (fabsf(b.vx) > 0.0001f || fabsf(b.vy) > 0.0001f) {
                    b.angle = atan2f(b.vy, b.vx) * kExRadToDeg;
                }
            }
            s.cur++;
            break;
        }
        case 0x20: {
            ExtraState &s = b.ex_st[2];
            if (s.cur >= s.ia) b.ex_flags &= ~0x20u;
            else {
                b.angle = wrap_deg(b.angle + s.fb * kExRadToDeg);
                b.speed = s.fa * kExScale + b.speed;
                set_vel(b, b.angle, b.speed);
            }
            s.cur++;
            break;
        }
        case 0x40:
        case 0x80:
        case 0x100: {
            ExtraState &s = b.ex_st[3];
            float spd;
            if (s.cur >= s.ia) {
                extra_tsound(g, b);
                s.ic++;
                if (s.ic >= s.ib) b.ex_flags &= ~flag;
                if (flag == 0x40) b.angle = wrap_deg(b.angle + s.fb);
                else if (flag == 0x100) b.angle = wrap_deg(s.fb);
                else b.angle = wrap_deg(aim_at(g, b.x, b.y) + s.fb);
                spd = b.speed = s.fa;
                s.cur = 0;
            } else {
                const float div = s.ia != 0 ? float(s.ia) : 1.0f;
                spd = b.speed - float(s.cur) * b.speed / div;
            }
            set_vel(b, b.angle, spd);
            s.cur++;
            break;
        }
        case 0x400:
        case 0x800:
        case 0xc00: {
            if (!bullet_in_view_ex(b)) {
                extra_tsound(g, b);
                const float ex = (b.x - kExOff) / kExScale;
                const float ey = b.y / kExScale;
                if (ex < 0.0f || ex >= 384.0f) b.angle = wrap_deg(-b.angle - 180.0f);
                if (ey < 0.0f || (ey >= 448.0f && (b.ex_flags & 0x400u))) {
                    b.angle = wrap_deg(-b.angle);
                }
                b.speed = b.ex_st[4].fa;
                set_vel(b, b.angle, b.speed);
                b.ex_st[4].ic++;
                if (b.ex_st[4].ic >= b.ex_st[4].ib) b.ex_flags &= ~0xc00u;
            }
            break;
        }
        case 0x400000:
        case 0x800000: {
            ExtraState &s = b.ex_st[6];
            if (flag == 0x400000u) {
                float ex = (b.x - kExOff) / kExScale;
                if (ex < 0.0f) ex += 384.0f;
                else if (ex > 384.0f) ex -= 384.0f;
                b.x = kExOff + ex * kExScale;
            } else {
                float ey = b.y / kExScale;
                if (ey < 0.0f) ey += 448.0f;
                else if (ey > 448.0f) ey -= 448.0f;
                b.y = ey * kExScale;
            }
            if (s.cur <= 0) b.ex_flags ^= flag;
            else s.cur--;
            break;
        }
        case 0x20000: {
            ExtraState &s = b.ex_st[5];
            if (s.cur <= 0) b.ex_flags ^= 0x20000u;
            else s.cur--;
            break;
        }
        default:
            break;
    }
}

void bullet_extras_step(Game &g, Bullet &b)
{
    static const uint32_t order[] = {1, 0x10, 0x20, 0x40, 0x100, 0x80, 0xc00,
                                     0x400000, 0x800000, 0x20000};
    for (uint32_t f : order) {
        if (b.ex_flags & f) extra_step_flag(g, b, f);
    }
}

}  // namespace

void update_bullets(Game &g)
{
    Player &p = g.player;
    for (int i = 0; i < g.bullet_count;) {
        Bullet &b = g.bullets[i];
        bullet_extras_activate(g, b);
        if (b.ex_state == 5) {
            b.x += b.vx * 0.5f;
            b.y += b.vy * 0.5f;
            if (b.dissolve_timer > 0) b.dissolve_timer--;
            if (b.dissolve_timer == 0) {
                g.bullets[i] = g.bullets[--g.bullet_count];
                continue;
            }
            ++i;
            continue;
        }
        if (b.ex_flags != 0) bullet_extras_step(g, b);
        if (b.ex_flags == 0 && b.ex_chain < 0) {
            if (b.curve != 0.0f) {
                b.angle += b.curve;
                b.vx = fcos(b.angle) * b.speed;
                b.vy = fsin(b.angle) * b.speed;
            } else if (b.accel != 0.0f) {
                b.speed += b.accel;
                b.vx = fcos(b.angle) * b.speed;
                b.vy = fsin(b.angle) * b.speed;
            }
        }
        if (b.ex_despawn_prot > 0) b.ex_despawn_prot--;
        if (!g.world_paused) {
            b.x += b.vx;
            b.y += b.vy;
        }
        if (b.life > 0 && --b.life == 0) {
            g.bullets[i] = g.bullets[--g.bullet_count];
            continue;
        }
        // Culling: original grace window only for bullets with active timed
        // or bounce flags (0xdc0); protection 0x2000 suppresses culling.
        if (b.ex_despawn_prot == 0) {
            if (b.ex_chain >= 0) {
                if (bullet_in_view_ex(b)) {
                    b.ex_despawn_cnt = 0;
                } else if (b.ex_flags & 0xdc0u) {
                    b.ex_despawn_cnt++;
                    if (b.ex_despawn_cnt >= 128) {
                        g.bullets[i] = g.bullets[--g.bullet_count];
                        continue;
                    }
                } else {
                    if (b.ex_despawn_cnt != 0) b.ex_despawn_cnt--;
                    else {
                        g.bullets[i] = g.bullets[--g.bullet_count];
                        continue;
                    }
                }
            } else if (b.x < -40.0f || b.x > kScreenW + 40.0f || b.y < -60.0f ||
                       b.y > kScreenH + 40.0f) {
                g.bullets[i] = g.bullets[--g.bullet_count];
                continue;
            }
        }
        if (p.death_timer == 0) {
            const ShotProfileLite &prof = p.profile[p.focus ? 1 : 0];
            const float dx = b.x - p.x;
            const float dy = b.y - p.y;
            const float dist2 = length2(dx, dy);
            const float hit_r = prof.hit_size + float(b.r) * 0.6f;
            if (dist2 < hit_r * hit_r) {
                // Dying clears the whole field, so the dense array is no
                // longer valid here.
                kill_player(g);
                return;
            }
            if ((b.flags & BF_GRAZE) && !(b.flags & BF_GRAZED)) {
                const float graze_r = 20.0f + prof.graze_size * 2.5f;
                if (dist2 < graze_r * graze_r) {
                    b.flags |= BF_GRAZED;
                    p.graze++;
                    g.score += 120;
                    g.sfx_seq[SFX_GRAZE]++;
                }
            }
        }
        ++i;
    }
}

void update_shots(Game &g)
{
    if (!shots_ready(g)) return;
    for (int i = 0; i < kMaxEnemies; ++i) {
        Enemy &e = g.enemies[i];
        if (!e.alive) continue;
        shots_damage_enemy(g, e);
    }
}

}  // namespace

constexpr float kEclScale = float(kScreenW) / 448.0f;
constexpr float kEclOff = (float(kScreenW) - 384.0f * kEclScale) * 0.5f;
// Dialogue portrait sprites are packed at this scale (tools/th08_game_pack.py).
constexpr float kFaceScale = 0.45f;
// Title card sprites are packed at 0.8 scale (tools/th08_game_pack.py).
constexpr float kCardScale = 0.8f;

Laser *laser_create(Game &g)
{
    for (int i = 0; i < kMaxLasers; ++i) {
        Laser &l = g.lasers[i];
        if (l.used) continue;
        memset(&l, 0, sizeof(l));
        l.used = 1;
        return &l;
    }
    return nullptr;
}

void laser_update(Game &g)
{
    Player &p = g.player;
    const float px = (p.x - kEclOff) / kEclScale;
    const float py = p.y / kEclScale;
    for (int i = 0; i < kMaxLasers; ++i) {
        Laser &l = g.lasers[i];
        if (!l.used) continue;
        l.end_off += l.speed;
        if (l.length < l.end_off - l.start_off) l.start_off = l.end_off - l.length;
        if (l.start_off < 0) l.start_off = 0;
        const bool hit_active =
            (l.state == 1) || (l.state == 0 && l.timer >= l.hit_start) ||
            (l.state == 2 && l.timer < l.hit_stop);
        if (hit_active && p.death_timer == 0) {
            // Distance from the player point to the laser segment.
            const float d0 = l.start_off, d1 = l.end_off;
            const float dx = cosf(l.angle), dy = sinf(l.angle);
            const float rx = px - l.x, ry = py - l.y;
            float t = rx * dx + ry * dy;
            if (t < d0) t = d0;
            if (t > d1) t = d1;
            const float ex = l.x + dx * t, ey = l.y + dy * t;
            const float dist = sqrtf((px - ex) * (px - ex) + (py - ey) * (py - ey));
            const float half = l.width * 0.5f;
            if (dist < half + 3.0f && p.invuln == 0) {
                kill_player(g);
                if (g.mode != Mode::Playing) return;
                continue;
            }
            if (dist < half + 26.0f && (l.timer % 20) == 0) {
                p.graze++;
                g.score += 1000;
                g.sfx_seq[SFX_GRAZE]++;
            }
        }
        if (l.state == 0) {
            if (l.timer >= l.start) {
                l.timer = 0;
                l.state = 1;
                l.width2 = l.width;
            }
        } else if (l.state == 1) {
            if (l.timer >= l.duration) {
                l.timer = 0;
                if (l.stop == 0) {
                    l.used = 0;
                    continue;
                }
                l.state = 2;
            }
        } else if (l.state == 2) {
            if (l.stop > 0) {
                const float w = l.width - float(l.timer) * l.width / float(l.stop);
                if (w > 0.0f) l.width = w;
            }
            if (l.timer >= l.stop) {
                l.used = 0;
                continue;
            }
        }
        if (l.start_off >= 640.0f) {
            l.used = 0;
            continue;
        }
        l.timer++;
    }
}

GaugeCfg gauge_config(int character)
{
    GaugeCfg c{-10000, 10000, -8000, 8000, -2000, 2000};
    if (character == 3) {
        c.minimum = -5000;
        c.human_bonus = -3000;
    } else if (character == 10) {
        c.minimum = -5000;
        c.human_bonus = -3000;
        c.maximum = 5000;
        c.youkai_bonus = 3000;
    } else if (character >= 4) {
        if (character & 1) {
            c.minimum = -2000;
            c.human = -2001;
        } else {
            c.maximum = 2000;
            c.youkai = 2001;
            c.human_bonus = -99999;
            c.youkai_bonus = 99999;
        }
    }
    return c;
}

void warp_bullets(Game &g, int id)
{
    // Reisen's barrier warp (natives 4 / 7 / 21): inner <-> outer zone
    // reflection with a radial rescale between the two ring boxes.
    struct WarpPattern {
        float inner[4];
        float outer[4];
        float inner_r, outer_r, center_y, prev_left;
    };
    static const WarpPattern kPatterns[3] = {
        {{124.117744f, 259.88226f, 140.11774f, 275.88226f},
         {56.23549f, 327.76453f, 72.23549f, 343.76453f},
         67.882256f, 135.76451f, 208.0f, 56.23549f},
        {{56.23549f, 327.76453f, 88.23549f, 359.76453f},
         {-32.0f, 416.0f, 0.0f, 448.0f},
         135.76451f, 224.0f, 224.0f, -31.100006f},
        {{33.60807f, 350.39194f, 49.60807f, 366.39194f},
         {112.80403f, 271.19595f, 128.80403f, 287.19595f},
         79.19597f, 158.39194f, 208.0f, 33.60807f},
    };
    const WarpPattern &p = kPatterns[id == 4 ? 0 : (id == 7 ? 1 : 2)];
    float prev_outer[4];
    memcpy(prev_outer, p.outer, sizeof(prev_outer));
    prev_outer[0] = p.prev_left;
    const float pscale = float(kScreenW) / 448.0f;
    const float off = (float(kScreenW) - 384.0f * pscale) * 0.5f;
    auto inside = [](float x, float y, const float *box) {
        return x > box[0] && x < box[1] && y > box[2] && y < box[3];
    };
    for (int i = 0; i < kMaxBullets; ++i) {
        Bullet &b = g.bullets[i];
        if (!b.alive) continue;
        const float ex = (b.x - off) / pscale;
        const float ey = b.y / pscale;
        const float vx = b.vx / pscale, vy = b.vy / pscale;
        const float pex = ex - vx, pey = ey - vy;
        const int cur_zone = inside(ex, ey, p.inner) ? 0
                             : inside(ex, ey, p.outer) ? 1 : 2;
        const int prev_zone = inside(pex, pey, p.inner) ? 0
                              : inside(pex, pey, prev_outer) ? 1 : 2;
        if (cur_zone == prev_zone) continue;
        b.vx = -b.vx;
        b.vy = -b.vy;
        const bool expand = (cur_zone == 2) || (prev_zone == 2);
        const float num = expand ? p.outer_r : p.inner_r;
        const float den = expand ? p.inner_r : p.outer_r;
        const float nex = (ex - 192.0f) * num / den + 192.0f;
        const float ney = (ey - p.center_y) * num / den + p.center_y;
        b.x = off + nex * pscale;
        b.y = ney * pscale;
        b.angle += 180.0f;
        if (b.angle >= 360.0f) b.angle -= 360.0f;
    }
}

bool gauge_human_bonus(const Game &g)
{
    const GaugeCfg c = gauge_config(g.character);
    return g.gauge <= c.human_bonus;
}
bool gauge_youkai_bonus(const Game &g)
{
    const GaugeCfg c = gauge_config(g.character);
    return g.gauge >= c.youkai_bonus;
}

namespace {
void add_time_orbs_internal(Game &g, int value);
}
void game_add_time_orbs(Game &g, int value) { add_time_orbs_internal(g, value); }

namespace {

void add_time_orbs_internal(Game &g, int value)
{
    if (value < 0 && g.time_orbs < -value) {
        g.time_orbs = 0;
        return;
    }
    g.time_orbs += value;
    g.total_time_orbs += value;
    if (value > 0) {
        const int half = (value + (g.total_time_orbs & 1)) / 2;
        g.point_value += half * 10;
    }
}

void point_extend_threshold(Game &g)
{
    static const int normal[] = {100, 250, 500, 800, 1100, 9999};
    static const int extra[] = {200, 666, 9999};
    const uint32_t n = uint32_t(g.point_extends);
    if (g.settings.difficulty < 4) {
        g.next_point_extend = n < 6 ? normal[n] : int((n - 5) * 500) + 9999;
    } else {
        g.next_point_extend = n < 3 ? extra[n] : 99999;
    }
}

void item_extend(Game &g)
{
    if (g.player.lives < 8) {
        g.player.lives++;
        g.sfx_seq[SFX_ITEM]++;
    } else if (g.player.bombs < 8) {
        g.player.bombs++;
        g.sfx_seq[SFX_ITEM]++;
    }
    ecl_add_rank(200);
}

void item_power(Game &g, bool big)
{
    Player &p = g.player;
    if (p.power < 128) {
        const int before = p.power;
        p.power += big ? 8 : 1;
        if (p.power > 128) p.power = 128;
        if (p.power >= 128) {
            // Full power: convert remaining power items to small points and
            // cancel bullets into items.
            for (int i = 0; i < kMaxItems; ++i) {
                Item &other = g.items[i];
                if (other.alive && (other.kind == 0 || other.kind == 2)) {
                    other.kind = 8;
                    other.spr = &g.assets.item_point;
                }
            }
            clear_enemy_bullets(g, false);
        }
        g.score += 10;
        if (before < 128 && p.power >= 128) g.sfx_seq[SFX_POWER]++;
    }
    if (!big) ecl_add_rank(1);
}

void item_point(Game &g, Item &it, bool small)
{
    const ShotProfileLite &prof = g.player.profile[g.player.focus ? 1 : 0];
    const float kScaleY = float(kScreenW) / 448.0f;
    const float collect_line = prof.item_collect_line * kScaleY;
    const int maximum = g.point_value;
    int value = maximum;
    if (it.y >= collect_line && collect_line > 1.0f) {
        value = maximum / 2 -
                int((it.y - collect_line) * float(g.point_value / 1000) / kScaleY);
    }
    if (it.max_value == 1) value = maximum;
    if (small) {
        int v = maximum / 10;
        v -= v % 10;
        value = value / 10 - (value / 10) % 10;
        value = value < 0 ? 0 : value;
        (void)v;
    } else {
        value -= value % 10;
    }
    if (value < 0) value = 0;
    if (gauge_human_bonus(g)) value += value;
    g.score += uint32_t(value);
    if (small) {
        if (value >= maximum) it.max_value = 1;
        return;
    }
    g.points++;
    g.points_stage++;
    ecl_add_rank(value < maximum ? 3 : 10);
    for (;;) {
        point_extend_threshold(g);
        if (g.points < g.next_point_extend) break;
        item_extend(g);
        g.point_extends++;
    }
}

void item_time_orb(Game &g, Item *it)
{
    int value = 100;
    if (g.points_stage < 2000) {
        value = (g.points / 2) * 10;
        if (value < 100) value = 100;
    } else {
        value = 10000;
    }
    (void)it;
    g.score += uint32_t(value);
    add_time_orbs_internal(g, 1);
    // Gauge shifts while collecting a time orb: human (unfocused) moves the
    // gauge towards youkai and vice versa.
    if (g.player.death_timer == 0) {
        g.gauge += g.player.focus ? 111 : -111;
        const GaugeCfg cfg = gauge_config(g.character);
        if (g.gauge > cfg.maximum) g.gauge = cfg.maximum;
        if (g.gauge < cfg.minimum) g.gauge = cfg.minimum;
    }
}

void item_collect(Game &g, Item &it)
{
    switch (it.kind) {
        case 0: item_power(g, false); break;
        case 1: item_point(g, it, false); break;
        case 2: item_power(g, true); break;
        case 3:
            if (g.player.bombs < 8) g.player.bombs++;
            ecl_add_rank(5);
            break;
        case 4:
            if (g.player.power < 128) clear_enemy_bullets(g, false);
            g.player.power = 128;
            g.score += 1000;
            break;
        case 5: item_extend(g); break;
        case 6: {
            int value = g.player.death_timer > 0 ? 100
                                                 : (g.player.graze / 40) * 10 + 300;
            if (g.player.death_timer == 0 && value < 1) value = 10;
            g.score += uint32_t(value);
            break;
        }
        case 7: item_time_orb(g, &it); break;
        case 8: item_point(g, it, true); break;
        default: break;
    }
    g.sfx_seq[SFX_ITEM]++;
}

void gauge_tick_impl(Game &g)
{
    Player &p = g.player;
    if (p.death_timer > 0) return;
    // Shooting pushes the gauge towards youkai when unfocused and towards
    // human when focused; idling slowly returns it to the centre.
    if (p.shooting_timer >= 0) {
        g.gauge += p.focus ? -1 : 1;
    } else {
        if (g.gauge > 9) g.gauge -= 2;
        else if (g.gauge < -9) g.gauge += 2;
        else g.gauge = 0;
    }
    const GaugeCfg cfg = gauge_config(g.character);
    if (g.gauge > cfg.maximum) g.gauge = cfg.maximum;
    if (g.gauge < cfg.minimum) g.gauge = cfg.minimum;
}

void item_tick_impl(Game &g)
{
    Player &p = g.player;
    const ShotProfileLite &prof = p.profile[p.focus ? 1 : 0];
    const float kScaleY = float(kScreenW) / 448.0f;
    const float collect_y = prof.item_collect_line * kScaleY;
    const float magnet_r = prof.item_radius * kScaleY;
    const float homing_sp = prof.item_homing * kScaleY * 0.8f;
    const bool collect_line = p.y < collect_y;
    for (int i = 0; i < kMaxItems; ++i) {
        Item &it = g.items[i];
        if (!it.alive) continue;
        it.t++;
        bool common_motion = true;
        bool can_collect = true;
        const float pdx = p.x - it.x, pdy = p.y - it.y;
        const float pdist2 = pdx * pdx + pdy * pdy;
        if (it.state == 3) {
            it.vy += 0.05f;
            if (it.vy > 0 || false) {
                it.state = 1;
            } else {
                it.x += it.vx;
                it.y += it.vy;
                common_motion = false;
                can_collect = false;
            }
        } else if (it.state == 1 ||
                   (collect_line && (p.power >= 128 || p.focus || collect_line)) ||
                   (pdist2 < magnet_r * magnet_r && p.death_timer == 0)) {
            if (p.death_timer == 0) {
                const float dx = p.x - it.x, dy = p.y - it.y;
                const float dist = sqrtf(dx * dx + dy * dy) + 0.001f;
                it.vx = dx / dist * homing_sp;
                it.vy = dy / dist * homing_sp;
                it.state = 1;
                it.x += it.vx;
                it.y += it.vy;
                common_motion = false;
            } else {
                it.vy = -0.7f;
                it.state = 0;
            }
        }
        if (common_motion) {
            it.vx = 0;
            if (it.state == 0) {
                if (it.vy < -2.2f) it.vy = -2.2f;
                it.y += it.vy;
                if (it.vy < 3.0f) it.vy += 0.03f;
                if (it.y > float(kScreenH) + 16.0f) {
                    it.alive = 0;
                    ecl_subtract_rank(3);
                    continue;
                }
            }
        }
        const float dx = it.x - p.x, dy = it.y - p.y;
        if (can_collect && it.state != 3 && length2(dx, dy) < 22.0f * 22.0f) {
            it.alive = 0;
            item_collect(g, it);
            continue;
        }
    }
}

void update_particles(Game &g)
{
    for (int i = 0; i < kMaxParticles; ++i) {
        Particle &p = g.particles[i];
        if (p.life <= 0) continue;
        p.life--;
        p.x += p.vx;
        p.y += p.vy;
        p.vx *= 0.96f;
        p.vy *= 0.96f;
    }
}

/* ------------------------------------------------------------------------- */
/* Stage / mode handling                                                     */
/* ------------------------------------------------------------------------- */

void advance_stage(Game &g)
{
    if (g.stage_variant >= 1) {
        ecl_stage_tick(g);
        return;
    }
    if (g.stage_phase >= kStage1SegmentCount) {
        if (g.mode == Mode::Playing) {
            g.mode = Mode::Clear;
            g.dlg.active = 0; g.dlg.message = -1;
            g.clear_frame = 0;
            if (g.score > g.high_score) g.high_score = g.score;
        }
        return;
    }
    const StageSegment &seg = kStage1Segments[g.stage_phase];
    if (seg.tick(g, g.phase_frame)) {
        g.stage_phase++;
        g.phase_frame = 0;
        if (g.stage_phase < kStage1SegmentCount) {
            const StageSegment &next = kStage1Segments[g.stage_phase];
            if (next.banner_top != nullptr) {
                set_banner(g, next.banner_top, next.banner_bottom, 140);
            }
        }
    } else {
        g.phase_frame++;
    }
}

}  // namespace

void item_tick(Game &g) { item_tick_impl(g); }
void gauge_tick(Game &g) { gauge_tick_impl(g); }

/* ------------------------------------------------------------------------- */
/* Input                                                                     */
/* ------------------------------------------------------------------------- */

namespace {

constexpr float kBtnBombX = 58.0f;
constexpr float kBtnBombY = 392.0f;
constexpr float kBtnSlowX = 402.0f;
constexpr float kBtnSlowY = 392.0f;
constexpr float kBtnR = 42.0f;

inline bool on_button(float x, float y, float bx, float by)
{
    return length2(x - bx, y - by) < kBtnR * kBtnR;
}

constexpr int kRowDifficulty = 0;
constexpr int kRowBgm = 1;
constexpr int kRowSfx = 2;
constexpr int kRowTouch = 3;
constexpr int kRowFps = 4;

void handle_settings(Game &g, const Input &in)
{
    if (!in.pressed) return;
    const float y = in.y;
    const bool plus = in.x >= 230.0f;
    int row = -1;
    if (y >= 96.0f && y < 142.0f) row = kRowDifficulty;
    else if (y >= 152.0f && y < 198.0f) row = kRowBgm;
    else if (y >= 208.0f && y < 254.0f) row = kRowSfx;
    else if (y >= 264.0f && y < 310.0f) row = kRowTouch;
    else if (y >= 320.0f && y < 366.0f) row = kRowFps;
    if (y >= 388.0f) {
        g.mode = g.settings_from ? Mode::Paused : Mode::Title;
        return;
    }
    if (row < 0) return;
    Settings &st = g.settings;
    switch (row) {
        case kRowDifficulty:
            st.difficulty = uint8_t(plus ? (st.difficulty + 1) & 3
                                         : (st.difficulty + 3) & 3);
            break;
        case kRowBgm:
            st.bgm_volume = uint8_t(plus ? (st.bgm_volume >= 100 ? 100 : st.bgm_volume + 10)
                                         : (st.bgm_volume < 10 ? 0 : st.bgm_volume - 10));
            break;
        case kRowSfx:
            st.sfx_volume = uint8_t(plus ? (st.sfx_volume >= 100 ? 100 : st.sfx_volume + 10)
                                         : (st.sfx_volume < 10 ? 0 : st.sfx_volume - 10));
            break;
        case kRowTouch:
            st.touch_speed = uint8_t(plus ? (st.touch_speed >= 160 ? 160 : st.touch_speed + 10)
                                          : (st.touch_speed <= 60 ? 60 : st.touch_speed - 10));
            break;
        default:
            st.show_fps = plus ? !st.show_fps : !st.show_fps;
            break;
    }
    g.settings_dirty = true;
}

void handle_input(Game &g, const Input &in)
{
    if (g.mode == Mode::Ending) return;  // input handled by tick_ending
    if (g.mode == Mode::Title) {
        if (in.pressed) {
            if (hit_rect(in.x, in.y, kTitleButtons[0])) {
                g.mode = Mode::CharacterSelect;
            } else if (hit_rect(in.x, in.y, kTitleButtons[1])) {
                g.mode = Mode::StageSelect;
            } else if (hit_rect(in.x, in.y, kTitleButtons[2])) {
                g.mode = Mode::ExtraSelect;
            } else if (hit_rect(in.x, in.y, kTitleButtons[3])) {
                g.mode = Mode::PracticeSelect;
            } else if (hit_rect(in.x, in.y, kTitleButtons[4])) {
                g.history_page = 0;
                g.history_tab = 0;
                g.mode = Mode::History;
            } else if (hit_rect(in.x, in.y, kTitleButtons[5])) {
                g.settings_from = 0;
                g.mode = Mode::Settings;
            } else if (hit_rect(in.x, in.y, kTitleButtons[6])) {
                g.exit_requested = true;
            }
        }
        return;
    }
    if (g.mode == Mode::History) {
        if (!in.pressed) return;
        if (hit_rect(in.x, in.y, kHistBack)) { g.mode = Mode::Title; return; }
        if (hit_rect(in.x, in.y, kHistTabSpells)) { g.history_tab = 0; return; }
        if (hit_rect(in.x, in.y, kHistTabScores)) { g.history_tab = 1; return; }
        if (g.history_tab == 0) {
            if (hit_rect(in.x, in.y, kHistPrev) && g.history_page > 0) g.history_page--;
            if (hit_rect(in.x, in.y, kHistNext) && g.history_page < kHistoryPages - 1) g.history_page++;
            if (hit_rect(in.x, in.y, kHistLw)) g.history_page = 205 / kHistoryPerPage;
        }
        return;
    }
    if (g.mode == Mode::ExtraSelect) {
        if (in.pressed) {
            if (in.y >= 404.0f) { g.mode = Mode::Title; return; }
            if (in.y >= 120.0f && in.y < 176.0f && in.x >= 30.0f && in.x < 430.0f) {
                game_start_stage(8);   // EXTRA stage (Mokou, ecldata8)
                return;
            }
            const int row = int((in.y - 196.0f) / 66.0f);
            const int col = in.x < 230.0f ? 0 : 1;
            if (in.y >= 196.0f && in.y < 196.0f + 3 * 66.0f &&
                row >= 0 && row < 3 && in.x >= 20.0f && in.x < 440.0f) {
                // Last Word scripts in menu order: ALICE, REMILIA, SAKUYA, YOUMU, YUYUKO, YUKARI
                game_start_stage(21 + row * 2 + col);
            }
        }
        return;
    }
    if (g.mode == Mode::PracticeSelect) {
        if (in.pressed) {
            if (in.y >= 404.0f) { g.mode = Mode::Title; return; }
            // Same 3x3 layout as draw_practice_select; route = row*3+col.
            if (in.y < 156.0f || in.x < 20.0f || in.x >= 455.0f) return;
            const int row = int((in.y - 156.0f) / 70.0f);
            const int col = int((in.x - 20.0f) / 145.0f);
            const float lx = in.x - (20.0f + col * 145.0f);
            const float ly = in.y - (156.0f + row * 70.0f);
            if (row >= 0 && row < 3 && col >= 0 && col < 3 &&
                lx >= 0 && lx < 130.0f && ly >= 0 && ly < 54.0f) {
                game_start_stage(11 + row * 3 + col);
            }
        }
        return;
    }
    if (g.mode == Mode::CharacterSelect) {
        if (in.pressed) {
            if (in.y >= 404.0f) {
                g.mode = Mode::Title;
                return;
            }
            const int row = int((in.y - 150.0f) / 80.0f);
            const int col = int((in.x - 8.0f) / 112.0f);
            if (in.y >= 150.0f && row >= 0 && row < 3 && col >= 0 && col < 4) {
                g.character = row * 4 + col;
                g.mode = Mode::DifficultySelect;
            }
        }
        return;
    }
    if (g.mode == Mode::DifficultySelect) {
        if (in.pressed) {
            if (in.y >= 404.0f) {
                g.mode = Mode::CharacterSelect;
                return;
            }
            const int row = int((in.y - 140.0f) / 64.0f);
            if (in.y >= 140.0f && row >= 0 && row < 4) {
                g.settings.difficulty = uint8_t(row & 3);
                g.settings_dirty = true;
                game_start_stage(1);
            }
        }
        return;
    }
    if (g.mode == Mode::StageSelect) {
        if (in.pressed) {
            static const int kVariant[3][3] = {
                {1, 2, 3}, {4, 104, 5}, {6, 7, 8},
            };
            if (in.y >= 396.0f) {
                g.mode = Mode::Title;
                return;
            }
            const int row = int((in.y - 168.0f) / 74.0f);
            const int col = in.x < 166.0f ? 0 : (in.x < 310.0f ? 1 : 2);
            if (row >= 0 && row < 3 && in.y >= 168.0f) {
                const int variant = kVariant[row][col];
                if (variant > 0 && variant <= 8) game_start_stage(variant);
                else if (variant == 104) game_start_stage(104);
            }
        }
        return;
    }
    if (g.mode == Mode::GameOver) {
        g.gameover_frame++;
        if (in.pressed && g.gameover_frame > 40) {
            if (variant_is_last_word(g.stage_variant)) {
                game_reset_to_title();
                g.mode = Mode::ExtraSelect;
            } else {
                const int cc = g.continue_count + 1;
                game_start_stage_keep(g.stage_variant);
                g.continue_count = cc;
            }
        }
        return;
    }
    if (g.mode == Mode::Clear) {
        g.clear_frame++;
        if (variant_is_last_word(g.stage_variant)) {
            if (in.pressed && g.clear_frame > 30) {
                game_reset_to_title();
                g.mode = Mode::ExtraSelect;
            }
            return;
        }
        if (variant_is_practice(g.stage_variant)) {
            // Spell practice loops: retry automatically after a short beat
            // (or immediately on tap), keeping the same card script.
            if (g.clear_frame > 150 || (in.pressed && g.clear_frame > 30)) {
                game_start_stage(g.stage_variant);
            }
            return;
        }
        if (in.pressed && g.clear_frame > 60) {
            // Original GameplayControl::advance_stage + clock branch:
            // shot in {0,3,4,5,10,11} (teams 0 & 3) -> 4B (Marisa boss, variant 104),
            // others -> 4A (Reimu boss, variant 4).
            // Stage 5 -> 6A/6B chosen by dialogue branch bits (game_flags & 0x1800).
            // Reaching dawn (clock_time >= 12) before route 6 -> ending instead of next.
            const int cur = g.stage_variant;
            const int shot = g.character;
            const bool shot4b = (shot == 0 || shot == 3 || shot == 4 || shot == 5 ||
                                 shot == 10 || shot == 11);
            int next = 0;
            int rt = variant_stage_route(cur);
            if ((rt == 6 || rt == 7) && !variant_is_practice(cur) && !variant_is_last_word(cur)) {
                // Final A (6A) or Final B (6B) mainline clear -> Ending (not Extra).
                game_start_ending(rt, -1);
            } else if (g.clock_time >= 12 && rt < 6 && rt >= 0) {
                game_start_ending(rt, 0);
            } else if (cur == 1) next = 2;
            else if (cur == 2) next = 3;
            else if (cur == 3) next = shot4b ? 104 : 4;
            else if (cur == 4 || cur == 104) next = 5;
            else if (cur == 5) next = (g.game_flags & 0x1800u) ? 7 : 6;
            else if (cur == 8) next = 0;
            if (next > 0) {
                game_start_stage_keep(next);
            } else if (g.mode != Mode::Ending) {
                game_reset_to_title();
            }
        }
        return;
    }
    if (g.mode == Mode::Settings) {
        handle_settings(g, in);
        return;
    }
    if (g.mode == Mode::Paused) {
        if (in.pressed) {
            if (in.y >= 200.0f && in.y < 246.0f) {
                g.mode = Mode::Playing;
            } else if (in.y >= 250.0f && in.y < 296.0f) {
                game_start_stage(g.stage_variant);
            } else if (in.y >= 300.0f && in.y < 346.0f) {
                game_reset_to_title();
            } else if (in.y >= 350.0f && in.y < 396.0f) {
                g.settings_from = 1;
                g.mode = Mode::Settings;
            } else if (in.y >= 400.0f) {
                game_reset_to_title();
            }
        }
        return;
    }

    // Playing
    if (dlg_active(g)) {
        if (in.pressed) {
            if (g.dlg.selecting) {
                // Touch picks the option row under the finger, then confirms.
                const int row_h = int(g.assets.cjk_h) + 4;
                const int top = 318 + 8;
                dlg_select(g, in.y >= float(top + row_h) ? 1 : 0);
            }
            dlg_advance(g);
        }
        return;
    }
    if (in.bomb_pressed) player_bomb(g);
    if (in.pause_pressed || (in.pressed && in.y < 44.0f && in.x > 380.0f)) {
        g.mode = Mode::Paused;
        g.dragging = false;
        return;
    }
    if (in.pressed) {
        if (on_button(in.x, in.y, kBtnBombX, kBtnBombY)) {
            player_bomb(g);
            g.dragging = false;
            return;
        }
        if (on_button(in.x, in.y, kBtnSlowX, kBtnSlowY)) {
            g.player.focus = !g.player.focus;
            g.dragging = false;
            return;
        }
        g.dragging = true;
        g.touch_x = in.x;
        g.touch_y = in.y;
    }
    if (in.touch_down && g.dragging && !g.autoplay) {
        const float scale = (g.player.focus ? 0.45f : 1.0f) *
                            (float(g.settings.touch_speed) / 100.0f);
        g.player.x += (in.x - g.touch_x) * scale;
        g.player.y += (in.y - g.touch_y) * scale;
        g.touch_x = in.x;
        g.touch_y = in.y;
    }
    if (in.released) g.dragging = false;
}

}  // namespace

/* ------------------------------------------------------------------------- */
/* Update                                                                    */
/* ------------------------------------------------------------------------- */

/* ------------------------------------------------------------------------- */
/* Sound events, screen effects, magic circles, darkness, spell FX helpers   */
/* ------------------------------------------------------------------------- */

void game_emit_se(Game &g, int id, int pan)
{
    if (id < 0 || id >= 46) return;
    if (pan < -1000) pan = -1000;
    if (pan > 1000) pan = 1000;
    g.se_total_count++;
    for (int i = 0; i < g.se_event_count; ++i) {
        if (g.se_events[i].id == id) {
            g.se_events[i].pan = int16_t((int(g.se_events[i].pan) + pan) / 2);
            return;
        }
    }
    if (g.se_event_count < 32) {
        g.se_events[g.se_event_count].id = int16_t(id);
        g.se_events[g.se_event_count].pan = int16_t(pan);
        g.se_event_count++;
    }
}

void game_emit_se_at(Game &g, int id, float ecl_x)
{
    const int pan = int((ecl_x - 192.0f) * 1000.0f / 192.0f);
    game_emit_se(g, id, pan);
}

int game_emit_se_consume(Game &g, SeEvent *out, int max)
{
    if (out == nullptr || max <= 0) {
        g.se_event_count = 0;
        return 0;
    }
    int n = g.se_event_count < max ? g.se_event_count : max;
    for (int i = 0; i < n; ++i) out[i] = g.se_events[i];
    g.se_event_count = 0;
    return n;
}

void game_damage_player(Game &g)
{
    kill_player(g);
}

bool game_is_player_youkai(const Game &g)
{
    const GaugeCfg c = gauge_config(g.character);
    return g.gauge >= c.youkai_bonus;
}

void game_screen_effect(Game &g, int type, int duration, int a, int b, int c, uint32_t color)
{
    int slot = -1;
    for (int i = 0; i < 2; ++i) {
        if (g.screen_fx[i].type < 0) { slot = i; break; }
    }
    if (slot < 0) {
        slot = g.screen_fx[0].type == 7 ? 1 : 0;
    }
    ScreenFx &s = g.screen_fx[slot];
    s.type = type;
    s.duration = duration;
    s.a = a;
    s.b = b;
    s.c = c;
    s.timer = 0;
    s.alpha = 0;
    s.color = color;
}

void game_start_spell_bg(Game &g, int variant)
{
    g.spell_bg_mode = int8_t(variant + 1);
}

void game_end_spell_bg(Game &g)
{
    g.spell_bg_mode = 0;
}

namespace {

uint16_t argb565(uint32_t c)
{
    return rgb((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
}

void fill_dither(int x, int y, int w, int h, uint16_t col, int alpha)
{
    if (w <= 0 || h <= 0 || alpha <= 0) return;
    if (alpha > 220) {
        gfx_fill(x, y, w, h, col);
        return;
    }
    const int step = alpha > 140 ? 2 : (alpha > 70 ? 3 : 4);
    for (int r = 0; r < h; r += step) {
        gfx_fill(x, y + r, w, 1, col);
    }
}

static void update_screen_fx(Game &g)
{
    int16_t sx = 0, sy = 0;
    for (int i = 0; i < 2; ++i) {
        ScreenFx &s = g.screen_fx[i];
        if (s.type < 0) continue;
        if (s.type == 7) {
            s.timer++;
            const int hold_end = s.a + s.b;
            const int end = hold_end + s.c;
            float f;
            if (s.timer < s.a) f = s.a > 0 ? float(s.timer) / float(s.a) : 1.0f;
            else if (s.timer < hold_end) f = 1.0f;
            else if (s.timer < end) f = float(end - s.timer) / float(s.c > 0 ? s.c : 1);
            else { s.type = -1; continue; }
            const int amp = int(float(s.duration) * f);
            sx = int16_t(sx + (int(rnd_unit() * 3.0f) - 1) * amp);
            sy = int16_t(sy + (int(rnd_unit() * 3.0f) - 1) * amp);
        } else if (s.type == 1) {
            const int dur = s.duration > 0 ? s.duration : 1;
            const float f = float(s.timer) / float(dur);
            const int amp = int(float(s.a) + (float(s.b - s.a)) * f);
            s.timer++;
            if (s.timer >= s.duration) { s.type = -1; continue; }
            sx = int16_t(sx + (int(rnd_unit() * 3.0f) - 1) * amp);
            sy = int16_t(sy + (int(rnd_unit() * 3.0f) - 1) * amp);
        } else if (s.type == 3) {
            const int a0 = int((uint32_t(s.b) >> 24) & 0xFFu);
            const int dur = s.duration > 0 ? s.duration : 1;
            if (s.timer < dur) {
                int al = a0 - int(float(s.timer) * float(a0) / float(dur));
                s.alpha = al < 0 ? 0 : al;
            } else {
                s.alpha = 0;
                s.a--;
                if (s.a <= 0) { s.type = -1; continue; }
                s.timer = -1;
            }
            s.timer++;
        } else if (s.type == 0 || s.type == 4) {
            const int dur = s.duration > 0 ? s.duration : 1;
            if (s.timer >= dur) { s.type = -1; continue; }
            s.alpha = s.type == 0 ? (255 - 255 * s.timer / dur) : (255 * s.timer / dur);
            s.color = 0xFF000000u | (uint32_t(s.a) & 0xFFFFFFu);
            s.timer++;
        }
    }
    g.shake_x = sx;
    g.shake_y = sy;
}

static void render_screen_fx(Game &g)
{
    for (int i = 0; i < 2; ++i) {
        const ScreenFx &s = g.screen_fx[i];
        if (s.type < 0 || s.type == 7 || s.type == 1) continue;
        if (s.type == 3) {
            const uint16_t col = argb565(uint32_t(s.b) & 0x00FFFFFFu);
            fill_dither(int(kEclOff), 42, int(384.0f * kEclScale),
                        kScreenH - 72, col, s.alpha);
        } else {
            fill_dither(0, 0, kScreenW, kScreenH, argb565(s.color), s.alpha);
        }
    }
}

static void render_spell_bg(Game &g)
{
    if (g.spell_bg_mode <= 0) return;
    float cx, cy;
    ecl_spell_ring_pos(g, cx, cy);
    const float t = float(g.frame);
    uint16_t col_outer = COL(230, 150, 170), col_inner = COL(170, 140, 240);
    float r0 = 165.0f, r1 = 120.0f;
    if (g.spell_bg_mode == 2) { col_outer = COL(150, 190, 255); col_inner = COL(200, 160, 255); r0 = 175.0f; }
    if (g.spell_bg_mode == 3) { col_outer = COL(255, 200, 120); col_inner = COL(220, 120, 255); r1 = 110.0f; }
    for (int ring = 0; ring < 3; ++ring) {
        const float rad = ring == 0 ? r0 : (ring == 1 ? r1 : r0 * 0.72f);
        const float dir = (ring & 1) ? -1.0f : 1.0f;
        const float base_a = t * 0.013f * dir;
        const int segs = 64;
        uint16_t c = ring == 2 ? col_inner : col_outer;
        for (int k = 0; k < segs; ++k) {
            const float a = base_a + float(k) * (6.2831853f / float(segs));
            const int px = int(cx + cosf(a) * rad);
            const int py = int(cy + sinf(a) * rad);
            if (px >= 0 && px < kScreenW && py >= 42 && py < kScreenH - 30) {
                gfx_add_px(px, py, c);
                if (ring == 0) gfx_add_px(px + 1, py, c);
            }
        }
        if (ring == 0) {
            for (int sp = 0; sp < 8; ++sp) {
                const float sa = base_a + float(sp) * (6.2831853f / 8.0f);
                for (int step = 0; step < 10; ++step) {
                    const float rr = r1 + (r0 - r1) * float(step) / 10.0f;
                    const int px = int(cx + cosf(sa) * rr);
                    const int py = int(cy + sinf(sa) * rr);
                    if (px >= 0 && px < kScreenW && py >= 42 && py < kScreenH - 30) {
                        gfx_add_px(px, py, col_inner);
                    }
                }
            }
        }
    }
}

}  // namespace

int fx_alloc(Game &g)
{
    for (int i = 0; i < 96; ++i) {
        if (g.fx[i].kind == 0) return i;
    }
    for (int i = 0; i < 96; ++i) {
        if (g.fx[i].owner_ecl == 0xFFFF) return i;
    }
    return -1;
}

int fx_owner_ring_count(const Game &g, int ecl_slot)
{
    int n = 0;
    for (int i = 0; i < 96; ++i) {
        if (g.fx[i].kind == 13 && g.fx[i].owner_ecl == int(ecl_slot)) n++;
    }
    return n;
}

void game_spawn_effect(Game &g, int kind, int count, uint32_t color_argb,
                       float p3, float p4, float p5,
                       float ecl_x, float ecl_y, int owner_ecl_slot,
                       float target_radius)
{
    (void)p4; (void)p5;
    if (count < 1) count = 1;
    if (kind == 13) count = 1;
    for (int i = 0; i < count; ++i) {
        const int idx = fx_alloc(g);
        if (idx < 0) return;
        FxItem &f = g.fx[idx];
        f = FxItem{};
        f.kind = uint16_t(kind);
        f.owner_ecl = uint16_t(owner_ecl_slot >= 0 && kind == 13 ? owner_ecl_slot : 0xFFFF);
        f.cx = ecl_x;
        f.cy = ecl_y;
        f.age = 0;
        f.color = color_argb;
        f.radius = target_radius;
        f.target_radius = target_radius;
        if (kind == 13) {
            f.life = 1000000.0f;
            f.ax = p3;
            f.ay = p4;
            f.angle = float(i) * 0.6f;
            f.radius = 0.0f;
        } else if (kind == 26 || kind == 21) {
            float a = p3;
            if (a <= -990.0f) a = rnd_unit() * 6.2831853f - 3.14159265f;
            f.angle = a;
            f.speed = rnd_unit() * 1.5f + 1.0f;
            f.life = 90.0f;
        } else if (kind == 17 || kind == 27 || kind == 18) {
            f.angle = rnd_unit() * 6.2831853f;
            f.life = kind == 18 ? 260.0f : 140.0f;
            f.speed = kind == 18 ? 240.0f : 60.0f;
            f.target_radius = 256.0f;
        } else if (kind == 60 || kind == 61) {
            const float th = p3 + float(i) * (6.2831853f / float(count));
            f.cx = ecl_x + cosf(th) * 256.0f;
            f.cy = ecl_y + sinf(th) * 256.0f;
            f.angle = th + 1.5707963f;
            f.life = 120.0f;
        } else if (kind == 51 || kind == 63 || kind == 19) {
            f.cx = ecl_x + (rnd_unit() * 280.0f - 140.0f);
            f.cy = ecl_y + (rnd_unit() * 320.0f - 160.0f);
            f.ax = (rnd_unit() - 0.5f) * 0.8f;
            f.vy = (rnd_unit() - 0.5f) * 0.8f;
            f.life = 150.0f;
        } else if ((kind >= 35 && kind <= 59) || kind == 39) {
            f.life = kind == 50 ? 120.0f : 90.0f;
            f.radius = 20.0f;
            f.target_radius = 160.0f + rnd_unit() * 60.0f;
        } else {
            f.angle = rnd_unit() * 6.2831853f;
            f.speed = rnd_unit() * 3.5f + 1.0f;
            f.life = 36.0f + rnd_unit() * 24.0f;
        }
    }
}

namespace {

static void update_fx(Game &g)
{
    for (int i = 0; i < 96; ++i) {
        FxItem &f = g.fx[i];
        if (f.kind == 0) continue;
        f.age += 1.0f;
        if (f.age >= f.life) {
            f.kind = 0;
            continue;
        }
        if (f.owner_ecl != 0xFFFF) {
            float sx, sy;
            uint32_t fl;
            if (!ecl_fx_owner_pos(g, int(f.owner_ecl), sx, sy, fl)) {
                f.kind = 0;
                continue;
            }
            if (f.kind == 13) {
                if (f.radius < f.target_radius) f.radius += 0.3f;
                else f.radius = f.target_radius;
                f.angle += 0.031415928f;
            }
        } else if (f.kind == 51 || f.kind == 63 || f.kind == 19) {
            f.cx += f.ax;
            f.cy += f.vy;
        }
    }
}

static void draw_ring_points(float cx, float cy, float rx, float ry, float tilt,
                             uint16_t col, int segs, int dot)
{
    const float ct = cosf(tilt), st = sinf(tilt);
    for (int k = 0; k < segs; ++k) {
        const float a = float(k) * (6.2831853f / float(segs));
        const float lx = cosf(a) * rx, ly = sinf(a) * ry;
        const int px = int(cx + lx * ct - ly * st);
        const int py = int(cy + lx * st + ly * ct);
        if (px >= 0 && px < kScreenW && py >= 42 && py < kScreenH - 30) {
            gfx_fill(px - dot / 2, py - dot / 2, dot, dot, col);
        }
    }
}

static void render_fx(Game &g)
{
    for (int i = 0; i < 96; ++i) {
        const FxItem &f = g.fx[i];
        if (f.kind == 0) continue;
        const uint16_t col = argb565(f.color);
        if (f.kind == 13) {
            if (f.owner_ecl == 0xFFFF) continue;
            float sx, sy;
            uint32_t fl;
            if (!ecl_fx_owner_pos(g, int(f.owner_ecl), sx, sy, fl)) continue;
            if ((fl & 0x10u) != 0) continue;
            const float r = f.radius * kEclScale;
            const float tilt = atan2f(f.ay, f.ax) + 0.5f * sinf(f.angle);
            const float rx = r, ry = r * (0.42f + 0.35f * fabsf(f.ax));
            draw_ring_points(sx + cosf(f.angle) * r * 0.25f,
                             sy + sinf(f.angle) * r * 0.18f,
                             rx, ry, tilt, col, 36, 2);
        } else if (f.kind == 17 || f.kind == 27 || f.kind == 18) {
            const float t = f.age < f.speed ? f.age / f.speed : 1.0f;
            const float d = f.target_radius * (1.0f - t);
            const float px = kEclOff + (f.cx + cosf(f.angle) * d) * kEclScale;
            const float py = (f.cy + sinf(f.angle) * d) * kEclScale;
            if (py >= 42 && py < kScreenH - 30) gfx_fill(int(px) - 1, int(py) - 1, 3, 3, col);
        } else if (f.kind == 26 || f.kind == 21) {
            const float u = f.age / 90.0f;
            const float amount = 1.0f - (1.0f - u) * (1.0f - u);
            const float dist = 128.0f * f.speed * amount;
            const float px = kEclOff + (f.cx + cosf(f.angle) * dist) * kEclScale;
            const float py = (f.cy + sinf(f.angle) * dist) * kEclScale;
            if (px >= 0 && px < kScreenW && py >= 42 && py < kScreenH - 30) {
                gfx_fill(int(px) - 1, int(py) - 1, 3, 3, col);
            }
        } else if (f.kind == 60 || f.kind == 61) {
            const float px = kEclOff + f.cx * kEclScale;
            const float py = f.cy * kEclScale;
            const float dx = cosf(f.angle) * 5.0f, dy = sinf(f.angle) * 5.0f;
            for (int k = -2; k <= 2; ++k) {
                gfx_fill(int(px + dx * k * 0.5f), int(py + dy * k * 0.5f), 2, 2, col);
            }
        } else if (f.kind == 51 || f.kind == 63 || f.kind == 19) {
            const float px = kEclOff + f.cx * kEclScale;
            const float py = f.cy * kEclScale;
            if (px >= 0 && px < kScreenW && py >= 42 && py < kScreenH - 30) {
                gfx_add_px(int(px), int(py), col);
                gfx_add_px(int(px) + 1, int(py), col);
                gfx_add_px(int(px), int(py) + 1, col);
            }
        } else if ((f.kind >= 35 && f.kind <= 59) || f.kind == 39) {
            const float u = f.age / f.life;
            const float r = (20.0f + (f.target_radius - 20.0f) * u) * kEclScale;
            const float sx = kEclOff + f.cx * kEclScale, sy = f.cy * kEclScale;
            draw_ring_points(sx, sy, r, r * 0.8f, f.age * 0.02f, col, 32, 2);
        } else {
            const float d = f.speed * f.age * 0.6f;
            const float px = kEclOff + (f.cx + cosf(f.angle) * d) * kEclScale;
            const float py = (f.cy + sinf(f.angle) * d) * kEclScale;
            if (px >= 0 && px < kScreenW && py >= 42 && py < kScreenH - 30) {
                gfx_fill(int(px), int(py), 2, 2, col);
            }
        }
    }
}

static void render_darkness(Game &g)
{
    if (g.blindness_color == 0) return;
    int alpha = int(g.blindness_color & 0xFFu);
    if (alpha < 0) alpha = 0;
    const float r = g.blindness_radius > 4.0f ? g.blindness_radius * kEclScale : 4.0f;
    const int cx = int(g.player.x), cy = int(g.player.y);
    const int x0 = int(kEclOff), x1 = int(kEclOff + 384.0f * kEclScale);
    const int y0 = 42, y1 = kScreenH - 30;
    const int lx = cx - int(r), rx = cx + int(r);
    const int ty = cy - int(r), by = cy + int(r);
    if (alpha >= 240) {
        if (lx > x0) gfx_fill(x0, y0, lx - x0, y1 - y0, COL(0, 0, 0));
        if (x1 > rx) gfx_fill(rx, y0, x1 - rx, y1 - y0, COL(0, 0, 0));
        const int tx0 = lx < x0 ? x0 : lx;
        const int tx1 = rx > x1 ? x1 : rx;
        if (ty > y0 && tx1 > tx0) gfx_fill(tx0, y0, tx1 - tx0, ty - y0, COL(0, 0, 0));
        if (by < y1 && tx1 > tx0) gfx_fill(tx0, by, tx1 - tx0, y1 - by, COL(0, 0, 0));
    } else {
        fill_dither(x0, y0, x1 - x0, ty - y0, COL(0, 0, 0), alpha);
        fill_dither(x0, by, x1 - x0, y1 - by, COL(0, 0, 0), alpha);
        fill_dither(x0, ty, lx - x0, by - ty, COL(0, 0, 0), alpha);
        fill_dither(rx, ty, x1 - rx, by - ty, COL(0, 0, 0), alpha);
    }
    if (r > 2.0f) {
        const uint16_t ring_col = COL(220, 210, 255);
        for (int k = 0; k < 64; ++k) {
            const float a = float(k) * (6.2831853f / 64.0f);
            const int px = int(cx + cosf(a) * r);
            const int py = int(cy + sinf(a) * r);
            if (px >= x0 && px < x1 && py >= y0 && py < y1) gfx_add_px(px, py, ring_col);
        }
    }
}

static void render_clock(Game &g)
{
    if (g.clock_alpha <= 0 || g.mode != Mode::Playing) return;
    const int cx = int(kEclOff) + 24, cy = 76, r = 14;
    for (int k = 0; k < 32; ++k) {
        const float a = float(k) * (6.2831853f / 32.0f);
        gfx_fill(cx + int(cosf(a) * r), cy + int(sinf(a) * r), 2, 2, C_YELLOW);
    }
    const float a = float(g.clock_time) * (6.2831853f / 12.0f) - 1.5707963f;
    for (int s = 1; s <= 10; ++s) {
        gfx_fill(cx + int(cosf(a) * s), cy + int(sinf(a) * s), 2, 2, C_WHITE);
    }
    if (g.clock_ding_timer > 0) {
        for (int k = 0; k < 24; ++k) {
            const float b = float(k) * (6.2831853f / 24.0f);
            gfx_add_px(cx + int(cosf(b) * (r + 4)), cy + int(sinf(b) * (r + 4)), C_CYAN);
        }
    }
}

static void render_background_rows(Game &g)
{
    if (g.assets.bg_ram == nullptr) {
        gfx_clear(rgb(20, 16, 32));
        return;
    }
    if ((g.bg_tint >> 24) != 0) {
        if (g.bg_tinted_ram == nullptr) {
            g.bg_tinted_ram = static_cast<uint16_t *>(
                game_owned_alloc(size_t(kScreenW) * size_t(kScreenH) * 2));
        }
        if (g.bg_tinted_ram != nullptr && g.applied_bg_tint != g.bg_tint) {
            const int tr = (g.bg_tint >> 16) & 0xFF;
            const int tg = (g.bg_tint >> 8) & 0xFF;
            const int tb = g.bg_tint & 0xFF;
            for (int y = 0; y < kScreenW; ++y) {
                const uint16_t *src = g.assets.bg_ram + size_t(y) * kScreenW;
                uint16_t *dst = g.bg_tinted_ram + size_t(y) * kScreenW;
                for (int x = 0; x < kScreenW; ++x) {
                    const uint16_t c = src[x];
                    int r = ((c >> 11) & 0x1F) * 255 / 31;
                    int gg = ((c >> 5) & 0x3F) * 255 / 63;
                    int b = (c & 0x1F) * 255 / 31;
                    r = r * tr / 128; if (r > 255) r = 255;
                    gg = gg * tg / 128; if (gg > 255) gg = 255;
                    b = b * tb / 128; if (b > 255) b = 255;
                    dst[x] = uint16_t(((r * 31 / 255) << 11) | ((gg * 63 / 255) << 5) | (b * 31 / 255));
                }
            }
            g.applied_bg_tint = g.bg_tint;
        }
        if (g.bg_tinted_ram != nullptr) {
            gfx_copy_rows(g.bg_tinted_ram, 42, kScreenH - 30);
            return;
        }
        gfx_copy_rows(g.assets.bg_ram, 42, kScreenH - 30);
    } else {
        gfx_copy_rows(g.assets.bg_ram, 42, kScreenH - 30);
    }
}

}  // namespace

void game_update(const Input &input)
{
    if (s_game == nullptr) return;
    Game &g = *s_game;
    handle_input(g, input);
    if (g.music_fade_timer > 0) {
        g.music_fade_timer--;
        g.music_fade_pct = g.music_fade_total > 0
            ? (100 * g.music_fade_timer) / g.music_fade_total : 0;
        if (g.music_fade_timer == 0) g.music_fade_pct = 0;
    }

    switch (g.mode) {
        case Mode::Title:
            g.title_frame++;
            break;
        case Mode::Playing:
            if (g.stage_intro > 0) {
                ecl_stage_intro_tick(g);
                g.stage_intro--;
                if (input.pressed) g.stage_intro = 0;
                break;
            }
            save_add_play_frames(1);
            g.frame++;
            g.bg_tint = 0;
            if (g.announce_timer > 0) g.announce_timer--;
            if (g.clock_ding_timer > 0) g.clock_ding_timer--;
            if (g.last_spell_timer > 0) {
                g.last_spell_timer--;
                if (g.last_spell_timer == 0) {
                    g.game_flags &= ~0x180u;
                    ecl_defeat_bosses(g);
                }
            }
            if (!g.world_paused && g.last_spell_timer <= 0) {
                update_player(g);
            }
            bomb_tick(g);
            if (g.mode == Mode::Playing && !g.world_paused &&
                g.last_spell_timer <= 0) shots_tick(g);
            update_enemies(g);
            update_bullets(g);
            if (g.mode == Mode::Playing) laser_update(g);
            update_shots(g);
            item_tick(g);
            gauge_tick(g);
            update_particles(g);
            update_screen_fx(g);
            update_fx(g);
            if (dlg_active(g)) {
                if (g.autoplay) dlg_advance(g);
                dlg_tick(g);
            }
            if (g.mode == Mode::Playing) advance_stage(g);
            if (g.flash_timer > 0) g.flash_timer--;
            if (g.banner_timer > 0) g.banner_timer--;
            if (g.spell_timer > 0) g.spell_timer--;
            if (g.frame % 30 == 0 && g.score > g.high_score) {
                g.high_score = g.score;
            }
            if (g.frame % 60 == 0) {
                save_record_score(g.character, game_save_diff_index(g), g.score);
            }
            break;
        case Mode::Paused:
            break;
        case Mode::GameOver:
            update_particles(g);
            break;
        case Mode::Clear:
            update_particles(g);
            break;
        case Mode::Ending:
            tick_ending(g, input);
            break;
    }
}

/* ------------------------------------------------------------------------- */
/* Rendering                                                                 */
/* ------------------------------------------------------------------------- */

namespace {

// Decode one UTF-8 codepoint, advancing `p`.
int utf8_next(const char *&p)
{
    const unsigned char c = static_cast<unsigned char>(*p);
    if (c < 0x80) { ++p; return c; }
    int extra = 0, cp = 0;
    if ((c & 0xE0) == 0xC0) { extra = 1; cp = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { extra = 2; cp = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { extra = 3; cp = c & 0x07; }
    else { ++p; return '?'; }
    ++p;
    for (int i = 0; i < extra && (*p & 0xC0) == 0x80; ++i, ++p) {
        cp = (cp << 6) | (*p & 0x3F);
    }
    return cp;
}

const uint8_t *cjk_glyph(const Assets &a, int cp)
{
    if (a.cjk_blob == nullptr || a.cjk_count == 0) return nullptr;
    const size_t cell = (size_t(a.cjk_w) * a.cjk_h + 7) / 8;
    const uint8_t *p = a.cjk_blob + 6;
    for (uint16_t i = 0; i < a.cjk_count; ++i) {
        uint32_t code = 0;
        memcpy(&code, p, 4);
        if (int(code) == cp) return p + 4;
        p += 4 + cell;
    }
    return nullptr;
}

int utf8_width(const Assets &a, const char *text)
{
    int w = 0;
    const char *p = text;
    while (p != nullptr && *p != '\0') {
        const int cp = utf8_next(p);
        w += cp < 128 ? a.font.w : a.cjk_w;
    }
    return w;
}

void utf8_draw(const Assets &a, const char *text, int x, int y, uint16_t color)
{
    const char *p = text;
    while (p != nullptr && *p != '\0') {
        const int cp = utf8_next(p);
        if (cp < 128) {
            char one[2] = {char(cp), '\0'};
            gfx_text(a.font, one, x, y, color);
            x += a.font.w;
        } else {
            const uint8_t *glyph = cjk_glyph(a, cp);
            if (glyph != nullptr) {
                for (int gy = 0; gy < a.cjk_h; ++gy) {
                    for (int gx = 0; gx < a.cjk_w; ++gx) {
                        const int bit = gy * a.cjk_w + gx;
                        if (glyph[bit >> 3] & (0x80 >> (bit & 7))) {
                            gfx_px(x + gx, y + gy, color);
                        }
                    }
                }
            }
            x += a.cjk_w;
        }
    }
}

void utf8_center(const Assets &a, const char *text, int cx, int y, uint16_t color)
{
    utf8_draw(a, text, cx - utf8_width(a, text) / 2, y, color);
}

void draw_ending(Game &g)
{
    const EndState &es = g.end;
    const Assets &a = g.assets;
    gfx_clear(rgb(0, 0, 0));

    if (es.cg_ptr != nullptr) {
        uint16_t *fb = gfx_framebuffer();
        const int x0 = (kScreenW - 394) / 2;
        if (fb != nullptr) {
            for (int y = 0; y < 460 && y < kScreenH; ++y) {
                memcpy(fb + y * kScreenW + x0, es.cg_ptr + size_t(y) * 394 * 2, 394 * 2);
            }
        }
        gfx_fill_blend(0, 0, kScreenW, kScreenH, C_BLACK, 150);
    }

    if (es.staff_anm_loaded) {
        for (int i = 0; i < 15; ++i) {
            const AnmVm &vm = es.staff_vms[i];
            if (vm.spr == nullptr || !vm.visible) continue;
            AnmVm copy = vm;
            // ANM positions are in original 640x480 screen coordinates.
            const float ox = vm.pos_x + vm.pos2_x;
            const float oy = vm.pos_y + vm.pos2_y;
            // Main staff cards are authored around script x=176 (centre of 352-unit
            // space); map them to screen centre. Far-right captions map on 640-space.
            const float cx = (ox <= 352.0f) ? (float(kScreenW) * 0.5f)
                                            : (ox * (float(kScreenW) / 640.0f));
            const float cy = oy * (float(kScreenH) / 480.0f) * 0.92f + 6.0f;
            copy.scale_x = vm.scale_x * 1.08f;
            copy.scale_y = vm.scale_y * 1.08f;
            anm_draw(copy, cx, cy);
        }
    }

    for (int i = 0; i < es.line_count && i < 14; ++i) {
        const char *line = es.lines[i];
        if (line[0] == '\0') continue;
        const int y = 26 + i * 27;
        uint16_t col = es.is_staff ? ((i & 1) ? C_YELLOW : C_WHITE)
                                  : rgb(242, 238, 222);
        if (es.page_wait > 0) col = rgb(160, 156, 148);
        utf8_center(a, line, kScreenW / 2, y, col);
    }

    if (es.fade_timer > 0 && es.fade_total > 0) {
        int alpha = es.fade_out
            ? (255 * (es.fade_total - es.fade_timer)) / es.fade_total
            : (255 * es.fade_timer) / es.fade_total;
        if (alpha < 0) alpha = 0;
        if (alpha > 255) alpha = 255;
        if (alpha > 0) gfx_fill_blend(0, 0, kScreenW, kScreenH, C_BLACK, alpha);
    } else if (es.fade_out) {
        gfx_fill(0, 0, kScreenW, kScreenH, C_BLACK);
    }

    gfx_fill_blend(358, 416, 94, 34, C_BLACK, 190);
    gfx_fill(358, 416, 94, 1, C_GRAY);
    gfx_fill(358, 449, 94, 1, C_GRAY);
    gfx_text_center(a.font, "SKIP", 405, 426, C_CYAN, 1);
}

// -------------------------------------------------------------------------
// Dialogue (compiled msg*.dat programmes)
// -------------------------------------------------------------------------

}  // namespace

void dlg_load_blob(Game &g, const uint8_t *blob)
{
    DialogueState &d = g.dlg;
    memset(&d, 0, sizeof(d));
    d.message = -1;
    if (blob == nullptr || memcmp(blob, "DLG1", 4) != 0) return;
    uint32_t count = 0, total = 0;
    memcpy(&count, blob + 4, 4);
    memcpy(&total, blob + 8, 4);
    if (count == 0 || count > 4096) return;
    d.blob = blob;
    d.entry_count = count;
    d.blob_size = total;
    d.offsets = blob + 12;
    d.portrait = -1;
    ecl_dialogue_faces(g, d.faces);
    for (int i = 0; i < 4; ++i) anm_reset(d.portraits[i]);
}

bool dlg_available(const Game &g) { return g.dlg.blob != nullptr; }
bool dlg_active(const Game &g) { return g.dlg.active != 0; }

void dlg_advance(Game &g) { g.dlg.advance = 1; }

void dlg_select(Game &g, int index)
{
    DialogueState &d = g.dlg;
    if (!d.selecting || index < 0 || index > 1) return;
    if (d.selected == index) return;
    d.selected = int8_t(index);
    g.sfx_seq[SFX_SELECT]++;
}

static void dlg_copy_line(char *dst, size_t cap, const uint8_t *src, size_t len)
{
    const size_t n = len < cap - 1 ? len : cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

// Original erase_second(): writes a blank over line 1 when line 0 is rewritten.
static void dlg_erase_second(DialogueState &d, int color)
{
    if (d.lines[1][0] != '\0') {
        d.lines[1][0] = '\0';
        d.line_color[1] = uint8_t(color & 3);
    }
}

void dlg_read(Game &g, int entry)
{
    DialogueState &d = g.dlg;
    if (d.blob == nullptr) {
        d.active = 0;
        d.message = -1;
        return;
    }
    if (entry == 10 && variant_stage_route(g.stage_variant) == 5) {
        // Original Dialogue.cpp index==10 on Stage 5: picks entry 1/2/3 from
        // cleared route A/B records and sets game_flags bits 0x1800.
        const SaveData &sv = game_save_data();
        const bool cleared_a = sv.route_clear[3] != 0;
        const bool cleared_b = (sv.route_clear[4] != 0 || g.character > 3);
        entry = cleared_b ? 3 : (cleared_a ? 2 : 1);
        d.selected = (entry != 1) ? 1 : 0;
        g.game_flags = (g.game_flags & ~0x1800u) | (uint32_t(d.selected) << 11);
        g.dialogue_branch = d.selected;
    }
    else if (entry >= 6 && variant_stage_route(g.stage_variant) == 7 && g.clock_time >= 12) {
        // Original Dialogue.cpp: late dawn on 6B diverts entries >=6 to entry 5.
        entry = 5;
    }
    if (entry < 0 || uint32_t(entry) >= d.entry_count) {
        d.active = 0;
        d.message = -1;
        return;
    }
    d.portrait = -1;
    for (int i = 0; i < 4; ++i) anm_reset(d.portraits[i]);
    uint32_t off = 0, next = 0;
    memcpy(&off, d.offsets + entry * 4, 4);
    if (uint32_t(entry + 1) < d.entry_count) {
        memcpy(&next, d.offsets + (entry + 1) * 4, 4);
    } else {
        next = d.blob_size;
    }
    if (off >= d.blob_size || next > d.blob_size) {
        d.active = 0;
        return;
    }
    d.message = entry;
    d.pc = d.blob + off;
    d.end = d.blob + next;
    d.timer = 0;
    d.ignore_wait = 0;
    d.results_timer = 0;
    d.paused_frames = 0;
    d.advance = 0;
    d.next_line = 0;
    d.color = 0;
    d.reset_lines = 1;
    d.skippable = 1;
    d.textbox_visible = 1;
    d.minimum_wait = 6;
    d.selecting = 0;
    d.selected = 0;
    d.selection_wait = 0;
    d.active = 1;
    memset(d.lines, 0, sizeof(d.lines));
    memset(d.line_color, 0, sizeof(d.line_color));
    // Original dialogue start clears bullets (and enemies) before talking.
    clear_enemy_bullets(g, true);
}

void dlg_tick(Game &g)
{
    DialogueState &d = g.dlg;
    if (!d.active) return;
    if (d.ignore_wait > 0) --d.ignore_wait;
    if (d.intro_timer > 0) --d.intro_timer;
    if (d.intro_vm.pc != nullptr) anm_step(d.intro_vm);
    if (d.results_timer > 0) {
        --d.results_timer;
        return;
    }
    for (int i = 0; i < 4; ++i) {
        if (d.portraits[i].pc != nullptr) anm_step(d.portraits[i]);
    }
    d.timer++;
    int budget = 512;
    while (d.pc + 4 <= d.end && budget-- > 0) {
        uint16_t time = 0;
        memcpy(&time, d.pc, 2);
        const uint8_t op = d.pc[2];
        const uint8_t size = d.pc[3];
        if (d.timer < int(time)) return;
        if (d.pc + 4 + size > d.end) {
            d.pc = d.end;
            break;
        }
        const uint8_t *args = d.pc + 4;
        bool hold = false;
        switch (op) {
            case 6:  // ResumeEcl: let ECL timeline advance while dialogue stays up
                ++d.ignore_wait;
                break;
            case 0:
                d.active = 0;
                d.message = -1;
                d.pc = d.end;
                return;
            case 3: {
                if (size > 0) {
                    const int idx = args[0] & 3;
                    const int color = size >= 2 ? (args[1] & 3) : 0;
                    if (idx == 0) dlg_erase_second(d, color);
                    dlg_copy_line(d.lines[idx], sizeof(d.lines[idx]),
                                  size >= 2 ? args + 2 : args + 1,
                                  size >= 2 ? size - 2 : size - 1);
                    d.line_color[idx] = uint8_t(color);
                    if (idx >= d.next_line) d.next_line = idx + 1;
                    d.paused_frames = 0;
                }
                break;
            }
            case 16: {
                if (d.reset_lines) {
                    dlg_erase_second(d, d.color);
                    d.next_line = 0;
                }
                d.reset_lines = 0;
                if (d.next_line >= 4) {
                    d.active = 0;
                    d.message = -1;
                    d.pc = d.end;
                    return;
                }
                dlg_copy_line(d.lines[d.next_line],
                              sizeof(d.lines[d.next_line]), args, size);
                d.line_color[d.next_line] = uint8_t(d.color & 3);
                d.next_line++;
                d.paused_frames = 0;
                break;
            }
            case 19:
                dlg_copy_line(d.lines[0], sizeof(d.lines[0]), args, size);
                d.line_color[0] = 0;
                d.paused_frames = 0;
                break;
            case 20:
                dlg_copy_line(d.lines[1], sizeof(d.lines[1]), args, size);
                d.line_color[1] = 0;
                d.paused_frames = 0;
                break;
            case 4: {  // Wait (advance / timeout, with the original min-wait gate)
                int32_t max_wait = 0;
                if (size >= 4) memcpy(&max_wait, args, 4);
                if (max_wait < 0) max_wait = 0;
                if (d.advance == 0 || d.paused_frames < d.minimum_wait) {
                    if (d.paused_frames >= max_wait) {
                        d.reset_lines = 1;
                        d.minimum_wait = 30;
                    } else {
                        d.paused_frames++;
                        hold = true;
                    }
                } else {
                    d.advance = 0;
                    d.reset_lines = 1;
                    d.minimum_wait = 8;
                }
                break;
            }
            case 21: {  // Selection: pick one of the two option lines
                int32_t max_wait = 0;
                if (size >= 4) memcpy(&max_wait, args, 4);
                if (max_wait < 0) max_wait = 0;
                d.selection_wait = max_wait;
                if (!d.selecting) {
                    d.selecting = 1;
                    d.paused_frames = 0;
                }
                if (d.advance == 0 || d.paused_frames < 60) {
                    if (d.paused_frames >= max_wait) {
                        d.reset_lines = 1;
                        d.minimum_wait = 30;
                    } else {
                        d.paused_frames++;
                        hold = true;
                    }
                } else {
                    d.advance = 0;
                    d.selecting = 0;
                    d.reset_lines = 1;
                    d.minimum_wait = 8;
                    g.sfx_seq[SFX_OK]++;
                }
                break;
            }
            case 22: {  // ReadSelected: continue in entry selected+1
                g.dialogue_branch = uint8_t(d.selected & 1);
                g.game_flags = (g.game_flags & ~0x1800u) | ((uint32_t(d.selected) & 3u) << 11);
                const int target = int(d.selected) + 1;
                dlg_read(g, target);
                return;
            }
            case 13:  // Skippable
                if (size >= 1) d.skippable = args[0] != 0;
                break;
            case 18:  // TextboxVisible
                if (size >= 1) d.textbox_visible = args[0] != 0;
                break;
            case 7: {
                // Music slot switch (0 field, 1 boss, 2 last spell); negative stops music.
                int32_t slot = -1;
                if (size >= 4) memcpy(&slot, args, 4);
                if (slot < 0) {
                    g.music_stopped = true;
                } else if (slot <= 2) {
                    g.music_stopped = false;
                    g.music_slot = int8_t(slot);
                }
                g.music_fade_timer = 0;
                g.music_fade_pct = 100;
                break;
            }
            case 1: {  // PortraitScript: portrait i16, script i16
                int16_t p = 0, script = 0;
                if (size >= 4) {
                    memcpy(&p, args, 2);
                    memcpy(&script, args + 2, 2);
                }
                if (p >= 0 && p < 4 && d.faces[p] != nullptr) {
                    anm_start(d.faces[p], d.portraits[p], script);
                }
                break;
            }
            case 2: {  // PortraitSprite: portrait i16, sprite index i16
                int16_t p = 0, index = 0;
                if (size >= 4) {
                    memcpy(&p, args, 2);
                    memcpy(&index, args + 2, 2);
                }
                if (p >= 0 && p < 4) anm_set_sprite(d.portraits[p], index);
                break;
            }
            case 5: {  // PortraitInterrupt: portrait i16, interrupt i16
                int16_t p = 0, irq = 0;
                if (size >= 4) {
                    memcpy(&p, args, 2);
                    memcpy(&irq, args + 2, 2);
                }
                if (p >= 0 && p < 4) anm_set_interrupt(d.portraits[p], irq);
                break;
            }
            case 15: {  // ConfigureAll: i32 portrait, 4 x i32 sprite index
                int32_t p = 0, index[4] = {-1, -1, -1, -1};
                if (size >= 20) {
                    memcpy(&p, args, 4);
                    memcpy(index, args + 4, 16);
                }
                if (p >= 0 && p < 4) {
                    if (d.portrait != p) {
                        for (int i = 0; i < 4; ++i) {
                            const int irq = (d.portrait == i && (d.portrait / 2) != (p / 2)) ? 6 : 4;
                            anm_set_interrupt(d.portraits[i], int16_t(irq));
                        }
                    }
                    anm_set_interrupt(d.portraits[p], 3);
                    d.portrait = int8_t(p);
                }
                for (int i = 0; i < 4; ++i) {
                    if (index[i] >= 0) anm_set_sprite(d.portraits[i], index[i]);
                }
                break;
            }
            case 17: {  // ConfigurePortrait: i32 portrait, i32 sprite index
                int32_t p = 0, index = -1;
                if (size >= 8) {
                    memcpy(&p, args, 4);
                    memcpy(&index, args + 4, 4);
                }
                if (p >= 0 && p < 4) {
                    if (d.portrait != p) {
                        for (int i = 0; i < 4; ++i) {
                            const int irq = (d.portrait == i && (d.portrait / 2) != (p / 2)) ? 6 : 4;
                            anm_set_interrupt(d.portraits[i], int16_t(irq));
                        }
                    }
                    anm_set_interrupt(d.portraits[p], 3);
                    d.portrait = int8_t(p);
                    if (index >= 0) anm_set_sprite(d.portraits[p], index);
                }
                break;
            }
            case 8: {  // Intro: boss face card animation (original faces[2] script 1)
                d.intro_timer = 150;
                if (d.faces[2] != nullptr) anm_start(d.faces[2], d.intro_vm, 1);
                d.paused_frames = 0;
                break;
            }
            case 9: {  // StageResults: stage clear bonus + clock advance + results card
                static const int32_t kClearBonus[9] = {
                    1000000, 1500000, 2000000, 2500000, 2500000,
                    3000000, 4000000, 6000000, 6660000,
                };
                int route = variant_stage_route(g.stage_variant);
                if (route < 0 || route > 8) route = 0;
                d.results_bonus = kClearBonus[route];
                d.results_timer = 240;
                g.game_flags |= 512u;
                g.score += uint32_t(d.results_bonus);
                if (g.score > g.high_score) g.high_score = g.score;
                int inc = 0;
                if (route < 6) inc = (g.time_orbs >= g.last_spell_requirement) ? 1 : 2;
                else if (route >= 8) inc = 4;
                g.clock_time += inc;
                if ((g.character == 3 || g.character == 10 || g.character == 11) &&
                    g.player.bombs < 3) {
                    g.player.bombs++;
                    game_emit_se(g, 35, 0);
                }
                d.pc += 4 + size;
                return;
            }
            case 11: {  // StageEnd: sets final-stage clear bits for stages 6..8
                const int rt = variant_stage_route(g.stage_variant);
                if (rt >= 6 && rt <= 8) g.game_flags = (g.game_flags & ~0x60u) | 0x40u;
                d.pc += 4 + size;
                return;
            }
            case 12: {  // FadeMusic: 4-second music fade-out (original actions.fade_music(4))
                g.music_fade_total = 240;
                g.music_fade_timer = 240;
                break;
            }
            case 14:  // FadeScreen: fade to white over ~442 frames (original 442,0xffffff)
                game_screen_effect(g, 4, 442, 0xFFFFFF, 0, 0, 0xFFFFFF);
                break;
            case 10:  // Halt: wait for input
                if (d.advance != 0) {
                    d.advance = 0;
                } else {
                    hold = true;
                }
                break;
            default:
                break;
        }
        if (hold) return;
        d.pc += 4 + size;
    }
    if (d.pc + 4 > d.end) {
        d.active = 0;
        d.message = -1;
    }
}

// Original speaker palette (Dialogue::read colours[] = 0xe8f0ff, 0xf0e8ff,
// 0xffe8f0, 0xffe8f0 in RGB). Selection highlights the chosen line in white
// and dims the other with 0xe0606060.
static uint16_t dlg_line_color(const DialogueState &d, int line)
{
    static const uint16_t kColors[4] = {
        COL(0xe8, 0xf0, 0xff), COL(0xf0, 0xe8, 0xff),
        COL(0xff, 0xe8, 0xf0), COL(0xff, 0xe8, 0xf0),
    };
    if (d.selecting) {
        return d.selected == line ? C_WHITE : COL(0x60, 0x60, 0x60);
    }
    return kColors[d.line_color[line] & 3];
}

void draw_dialogue(Game &g)
{
    const DialogueState &d = g.dlg;
    if (!d.active) return;
    const Assets &a = g.assets;
    // Portraits sit behind the text box (original display coordinates 640x480
    // with the playfield at (32,16), mapped onto our 460x460 surface).
    for (int i = 0; i < 4; ++i) {
        const AnmVm &vm = d.portraits[i];
        if (vm.spr == nullptr || !vm.visible) continue;
        const float orig_hw = float(vm.spr->w) * (1.0f / kFaceScale) * vm.scale_x * 0.5f;
        const float orig_hh = float(vm.spr->h) * (1.0f / kFaceScale) * vm.scale_y * 0.5f;
        const float center_x = vm.pos_x + ((vm.anchor & 1) ? orig_hw : 0.0f);
        const float center_y = vm.pos_y + ((vm.anchor & 2) ? orig_hh : 0.0f);
        AnmVm copy = vm;
        copy.anchor = 0;
        copy.scale_x = vm.scale_x * (1.0f / kFaceScale) * kEclScale;
        copy.scale_y = vm.scale_y * (1.0f / kFaceScale) * kEclScale;
        const float cx = kEclOff + (center_x - 32.0f) * kEclScale;
        const float cy = (center_y - 16.0f) * kEclScale;
        anm_draw(copy, cx, cy);
    }
    const int x0 = 14, x1 = kScreenW - 14, y0 = 318, y1 = 426;
    if (d.textbox_visible) {
        gfx_fill_blend(x0, y0, x1 - x0, y1 - y0, C_BLACK, 185);
        gfx_fill(x0, y0, x1 - x0, 2, C_CYAN);
        gfx_fill(x0, y1 - 2, x1 - x0, 2, C_CYAN);
    }
    const int max_x = x1 - 8;
    int y = y0 + 8;
    const int line_h = int(a.cjk_h) + 4;
    for (int i = 0; i < 4; ++i) {
        const char *p = d.lines[i];
        if (p[0] == '\0') continue;
        const uint16_t color = dlg_line_color(d, i);
        int x = x0 + 10;
        while (*p != '\0') {
            const char *before = p;
            const int cp = utf8_next(p);
            const int cw = cp < 128 ? a.font.w : a.cjk_w;
            if (x + cw > max_x) {
                x = x0 + 10;
                y += line_h;
            }
            if (y + a.cjk_h > y1 - 12) break;
            if (cp < 128) {
                char one[2] = {char(cp), '\0'};
                gfx_text(a.font, one, x, y, color);
            } else {
                const uint8_t *glyph = cjk_glyph(a, cp);
                if (glyph != nullptr) {
                    for (int gy = 0; gy < a.cjk_h; ++gy) {
                        for (int gx = 0; gx < a.cjk_w; ++gx) {
                            const int bit = gy * a.cjk_w + gx;
                            if (glyph[bit >> 3] & (0x80 >> (bit & 7))) {
                                gfx_px(x + gx, y + gy, color);
                            }
                        }
                    }
                }
            }
            x += cw;
            (void)before;
        }
        y += line_h;
    }
    gfx_text(a.font, "...", x1 - 28, y1 - 14, C_GRAY);
    if (d.intro_timer > 0 && d.intro_vm.pc != nullptr) {
        anm_draw(d.intro_vm, float(kScreenW) * 0.5f, float(kScreenH) - 118.0f);
    }
}

namespace {

void draw_button(int x, int y, int w, int h, const char *label, uint16_t color,
                 int scale)
{
    gfx_fill(x, y, w, h, COL(32, 32, 38));
    gfx_fill(x, y, w, 2, COL(96, 96, 108));
    const int text_y = y + (h - 14 * scale) / 2;
    gfx_text_center(s_game->assets.font, label, x + w / 2, text_y, color, scale);
}

void draw_hud(Game &g)
{
    const Font &font = g.assets.font;
    char buffer[64];

    gfx_text(font, "SCORE", 8, 3, C_GRAY);
    snprintf(buffer, sizeof(buffer), "%08u", unsigned(g.score));
    gfx_text(font, buffer, 8, 18, C_WHITE);

    gfx_text(font, "HI", 250, 3, C_GRAY);
    snprintf(buffer, sizeof(buffer), "%08u", unsigned(g.high_score));
    gfx_text(font, buffer, 250, 18, C_WHITE);

    // right side status (two rows)
    snprintf(buffer, sizeof(buffer), "LIFE %d", g.player.lives);
    gfx_text(font, buffer, 356, 3, g.player.lives > 0 ? C_GREEN : C_RED);
    snprintf(buffer, sizeof(buffer), "BOMB %d", g.player.bombs);
    gfx_text(font, buffer, 356, 18, C_CYAN);

    // bottom status bar / touch buttons
    if (g.mode == Mode::Playing || g.mode == Mode::Paused) {
        snprintf(buffer, sizeof(buffer), "P %d%%", g.player.power * 100 / 128);
        gfx_text(font, buffer, 6, kScreenH - 22, C_YELLOW);
        snprintf(buffer, sizeof(buffer), "GRAZE %d", g.player.graze > 9999 ? 9999 : g.player.graze);
        gfx_text(font, buffer, 58, kScreenH - 22, C_PURPLE);
        snprintf(buffer, sizeof(buffer), "T %d", g.time_orbs);
        gfx_text(font, buffer, 158, kScreenH - 22,
                 g.time_orbs >= g.last_spell_requirement ? C_YELLOW : C_WHITE);
        snprintf(buffer, sizeof(buffer), "PT %d", g.point_value);
        const int pt_w = int(strlen(buffer)) * 8;
        gfx_text(font, buffer, kScreenW - 6 - pt_w, kScreenH - 22, C_GRAY);
        if (g.settings.show_fps) {
            snprintf(buffer, sizeof(buffer), "%d FPS", g.fps_display);
            gfx_text(font, buffer, kScreenW - 52, kScreenH - 36,
                     g.fps_display >= 30 ? C_GREEN : C_RED);
        }
    }

    if (g.mode == Mode::Playing && !dlg_active(g)) {
        // bomb button
        gfx_fill_blend(int(kBtnBombX) - 30, int(kBtnBombY) - 30, 60, 60, C_BLACK,
                       120);
        gfx_text_center(font, "BOMB", int(kBtnBombX), int(kBtnBombY) - 7, C_CYAN);
        // slow/focus button
        gfx_fill_blend(int(kBtnSlowX) - 30, int(kBtnSlowY) - 30, 60, 60, C_BLACK,
                       120);
        gfx_text_center(font, g.player.focus ? "FAST" : "SLOW", int(kBtnSlowX),
                        int(kBtnSlowY) - 7, g.player.focus ? C_YELLOW : C_WHITE);
    }

    // Human/youkai gauge: a thin bar above the bottom strip, filled from the
    // centre (right = youkai, left = human).
    if (g.mode == Mode::Playing && !dlg_active(g)) {
        const int gx = 160, gw = 140, gy = kScreenH - 38, gh = 5;
        gfx_fill(gx - 2, gy - 2, gw + 4, gh + 4, COL(20, 20, 26));
        gfx_fill(gx, gy, gw, gh, COL(60, 60, 70));
        const GaugeCfg cfg = gauge_config(g.character);
        const int mid = gx + gw / 2;
        if (g.gauge > 0) {
            const int span = cfg.maximum > 0 ? cfg.maximum : 10000;
            int w = gw / 2 * (g.gauge > span ? span : g.gauge) / span;
            if (w < 0) w = 0;
            gfx_fill(mid, gy, w, gh, gauge_youkai_bonus(g) ? C_YELLOW : C_MAGENTA);
        } else if (g.gauge < 0) {
            const int span = cfg.minimum < 0 ? -cfg.minimum : 10000;
            int w = gw / 2 * (-g.gauge > span ? span : -g.gauge) / span;
            if (w < 0) w = 0;
            gfx_fill(mid - w, gy, w, gh, gauge_human_bonus(g) ? C_YELLOW : C_CYAN);
        }
    }
    if (g.spell_active) {
        char bonus_text[32];
        snprintf(bonus_text, sizeof(bonus_text), "BONUS %u",
                 unsigned(g.spell_bonus_cur));
        gfx_text_center(font, bonus_text, kScreenW / 2, 440 + 0, C_YELLOW);
    } else if (g.spell_result_timer > 0) {
        if (g.spell_result_kind == 1) {
            gfx_text_center(font, "CAPTURE!", kScreenW / 2, 100, C_YELLOW, 2);
        } else {
            gfx_text_center(font, "BONUS FAILED", kScreenW / 2, 100, C_RED, 1);
        }
    }

    // Boss gauge
    Enemy *boss = find_boss(g);
    if (boss != nullptr && boss->alive) {
        const int x = 40, y = 48, w = kScreenW - 80, h = 8;
        gfx_fill(x - 2, y - 2, w + 4, h + 4, COL(40, 20, 30));
        int fill = int(float(w) * float(boss->hp) / float(boss->maxhp));
        fill = fill < 0 ? 0 : (fill > w ? w : fill);
        gfx_fill(x, y, fill, h, C_RED);
        for (int k = 0; k < 8; ++k) {
            const int32_t s0 = g.spell_segment_start[k];
            const int32_t s1 = g.spell_segment_end[k];
            if (s1 <= s0 || boss->maxhp <= 0) continue;
            if (s0 >= boss->hp) continue;
            const int32_t hi = (s1 < boss->hp) ? s1 : boss->hp;
            int xa = int(int64_t(s0) * w / boss->maxhp);
            int xb = int(int64_t(hi) * w / boss->maxhp);
            xa = xa < 0 ? 0 : (xa > w ? w : xa);
            xb = xb < 0 ? 0 : (xb > w ? w : xb);
            if (xb <= xa) continue;
            const uint32_t c = g.spell_segment_color[k];
            const uint16_t col = rgb((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
            gfx_fill(x + xa, y + 1, xb - xa, 3, col);
        }
        if (g.boss_lives_display > 0) {
            const int count = g.boss_lives_display > 32 ? 32 : g.boss_lives_display;
            for (int j = 0; j < count; ++j) {
                const int bx = x + 4 + j * (w - 8) / count;
                gfx_fill(bx, y + h + 2, count <= 5 ? 3 : 2, 4, C_WHITE);
            }
        }
        const char *name = g.boss_name != nullptr
                               ? g.boss_name
                               : kBossSpell[boss->phase < 4 ? boss->phase : 0];
        utf8_center(g.assets, name, kScreenW / 2, y + 16, C_WHITE);
        const bool show_banner = (g.announce_timer > 0 && g.spell_name != nullptr) ||
                                 (g.spell_name != nullptr &&
                                  (g.spell_active || g.spell_timer > 0));
        if (show_banner && !g.spell_banner_hidden) {
            utf8_center(g.assets, g.spell_name, kScreenW / 2, y + 32, C_MAGENTA);
        }
    }
}

void draw_banner(Game &g)
{
    if (g.banner_timer <= 0 || g.mode != Mode::Playing) return;
    if (g.banner_top != nullptr) {
        utf8_center(g.assets, g.banner_top, kScreenW / 2, 150, C_WHITE);
    }
    if (g.banner_bottom != nullptr) {
        utf8_center(g.assets, g.banner_bottom, kScreenW / 2, 180, C_GRAY);
    }
}

void draw_player(Game &g)
{
    const Player &p = g.player;
    // autoplay refreshes invuln to 2 every frame; don't blink-flicker the sprite
    // for such short invulnerability windows (real start/bomb/death windows are 80+).
    const bool blink = p.invuln > 4 && ((g.frame / 3) & 1) != 0;
    const int frame = (p.anim_timer / 6) & 3;
    const Sprite &spr = g.assets.pl[frame];
    if (!blink) {
        gfx_blit(spr, int(p.x) - spr.w / 2, int(p.y) - spr.h / 2 - 6);
    }
    // hitbox
    gfx_fill(int(p.x) - 2, int(p.y) - 2, 4, 4, C_WHITE);
    gfx_fill(int(p.x) - 1, int(p.y) - 1, 2, 2, C_RED);
    if (p.focus) {
        gfx_fill_blend(int(p.x) - 10, int(p.y) - 10, 20, 20, C_WHITE, 40);
    }
}

void draw_title(Game &g)
{
    gfx_blit(g.assets.bg_dim.pix != nullptr ? g.assets.bg_dim : g.assets.bg_screen,
             0, 0);
    const Sprite &logo = g.assets.logo;
    gfx_blit(logo, (kScreenW - logo.w) / 2, 8);
    char buffer[48];
    snprintf(buffer, sizeof(buffer), "HI SCORE  %08u", unsigned(g.high_score));
    gfx_text_center(g.assets.font, buffer, kScreenW / 2, 212, C_GRAY, 1);
    static const char *const kLabels[7] = {
        "GAME START", "STAGE SELECT", "EXTRA", "SPELL PRACTICE",
        "HISTORY", "SETTINGS", "EXIT",
    };
    const uint16_t colors[7] = {C_CYAN, C_WHITE, C_MAGENTA, C_YELLOW, C_GREEN, C_GRAY, C_DIM};
    for (int i = 0; i < 7; ++i) {
        draw_button(int(kTitleButtons[i].x), int(kTitleButtons[i].y),
                    int(kTitleButtons[i].w), int(kTitleButtons[i].h),
                    kLabels[i], colors[i], 1);
    }
}

void draw_history(Game &g)
{
    const Font &font = g.assets.font;
    gfx_blit(g.assets.bg_dim.pix != nullptr ? g.assets.bg_dim : g.assets.bg_screen,
             0, 0);
    gfx_text_center(font, "HISTORY", kScreenW / 2, 18, C_WHITE, 2);
    draw_button(int(kHistTabSpells.x), int(kHistTabSpells.y), int(kHistTabSpells.w),
                int(kHistTabSpells.h), "SPELLS", g.history_tab == 0 ? C_CYAN : C_GRAY, 1);
    draw_button(int(kHistTabScores.x), int(kHistTabScores.y), int(kHistTabScores.w),
                int(kHistTabScores.h), "SCORES", g.history_tab == 1 ? C_CYAN : C_GRAY, 1);

    const SaveData &sv = game_save_data();
    if (g.history_tab == 0) {
        int start = g.history_page * kHistoryPerPage;
        if (start < 0) start = 0;
        if (start > 221) start = 221;
        gfx_text(font, "NO.", 14, 86, C_GRAY);
        gfx_text(font, "SPELL NAME", 52, 86, C_GRAY);
        gfx_text(font, "CAP TRY", 380, 86, C_GRAY);
        for (int row = 0; row < kHistoryPerPage; ++row) {
            const int num = start + row;
            if (num >= 222) break;
            const int y = 104 + row * 19;
            char prefix[12];
            snprintf(prefix, sizeof(prefix), "%03d", num);
            const bool cap = sv.spell_capture[num] != 0;
            const uint16_t col = cap ? C_YELLOW : (sv.spell_attempt[num] > 0 ? C_WHITE : C_GRAY);
            gfx_text(font, prefix, 14, y, col);
            const char *name = spell_card_name(num);
            char shortname[48];
            // Copy up to 38 bytes without splitting a UTF-8 sequence.
            int len = 0;
            if (name != nullptr) {
                while (name[len] != '\0' && len < 38) {
                    const unsigned char c = (unsigned char)name[len];
                    int step = 1;
                    if ((c & 0xE0) == 0xC0) step = 2;
                    else if ((c & 0xF0) == 0xE0) step = 3;
                    else if ((c & 0xF8) == 0xF0) step = 4;
                    if (len + step > 38) break;
                    len += step;
                }
            }
            memcpy(shortname, name != nullptr ? name : "", size_t(len));
            shortname[len] = '\0';
            utf8_draw(g.assets, shortname, 52, y, col);
            char stat[24];
            snprintf(stat, sizeof(stat), "%s %3d", cap ? "OK" : "--",
                     int(sv.spell_attempt[num]));
            gfx_text(font, stat, 380, y, cap ? C_GREEN : C_GRAY);
        }
        char pg[32];
        snprintf(pg, sizeof(pg), "PAGE %d/%d", g.history_page + 1, kHistoryPages);
        gfx_text_center(font, pg, kScreenW / 2, 333, C_GRAY, 1);
        draw_button(int(kHistPrev.x), int(kHistPrev.y), int(kHistPrev.w), int(kHistPrev.h), "<", C_WHITE, 2);
        draw_button(int(kHistLw.x), int(kHistLw.y), int(kHistLw.w), int(kHistLw.h), "LW", C_MAGENTA, 2);
        draw_button(int(kHistNext.x), int(kHistNext.y), int(kHistNext.w), int(kHistNext.h), ">", C_WHITE, 2);
    } else {
        static const char *const kCh[12] = {
            "RM/YK", "MR/AL", "SK/RE", "YM/YY", "REIMU", "YUKARI",
            "MARISA", "ALICE", "SAKUYA", "REMILIA", "YOUMU", "YUYUKO",
        };
        gfx_text(font, "CH", 16, 102, C_GRAY);
        gfx_text(font, "E", 92, 102, C_GRAY);
        gfx_text(font, "N", 176, 102, C_GRAY);
        gfx_text(font, "H", 260, 102, C_GRAY);
        gfx_text(font, "L", 344, 102, C_GRAY);
        for (int c = 0; c < 12; ++c) {
            const int y = 122 + c * 19;
            gfx_text(font, kCh[c], 16, y, C_WHITE);
            for (int d = 0; d < 4; ++d) {
                char num[16];
                snprintf(num, sizeof(num), "%u", unsigned(sv.high_score[c][d] % 100000000u));
                gfx_text(font, num, 92 + d * 84, y, d == (g.settings.difficulty & 3) ? C_YELLOW : C_WHITE);
            }
        }
    }
    draw_button(int(kHistBack.x), int(kHistBack.y), int(kHistBack.w), int(kHistBack.h), "BACK", C_WHITE, 2);
}

void draw_character_select(Game &g)
{
    const Font &font = g.assets.font;
    gfx_blit(g.assets.bg_dim.pix != nullptr ? g.assets.bg_dim : g.assets.bg_screen,
             0, 0);
    gfx_text_center(font, "CHARACTER SELECT", kScreenW / 2, 90, C_WHITE, 2);
    static const char *const kLine1[12] = {
        "REIMU", "MARISA", "SAKUYA", "YOUMU",
        "REIMU", "YUKARI", "MARISA", "ALICE",
        "SAKUYA", "REMILIA", "YOUMU", "YUYUKO",
    };
    static const char *const kLine2[12] = {
        "YUKARI", "ALICE", "REMILIA", "YUYUKO",
        "", "", "", "", "", "", "", "",
    };
    for (int i = 0; i < 12; ++i) {
        const int row = i / 4, col = i % 4;
        const int x = 8 + col * 112, y = 150 + row * 80;
        const bool sel = i == g.character;
        gfx_fill(x, y, 108, 68, sel ? COL(52, 64, 96) : COL(30, 32, 40));
        gfx_fill(x, y, 108, 2, sel ? C_CYAN : COL(96, 96, 108));
        if (kLine2[i][0] != '\0') {
            gfx_text_center(font, kLine1[i], x + 54, y + 14, sel ? C_CYAN : C_WHITE, 1);
            gfx_text_center(font, kLine2[i], x + 54, y + 32, sel ? C_CYAN : C_WHITE, 1);
        } else {
            gfx_text_center(font, kLine1[i], x + 54, y + 24, sel ? C_CYAN : C_WHITE, 1);
        }
    }
    draw_button(130, 404, 200, 44, "BACK", C_WHITE, 2);
}

void draw_difficulty_select(Game &g)
{
    const Font &font = g.assets.font;
    gfx_blit(g.assets.bg_dim.pix != nullptr ? g.assets.bg_dim : g.assets.bg_screen,
             0, 0);
    gfx_text_center(font, "DIFFICULTY", kScreenW / 2, 90, C_WHITE, 2);
    static const char *const kNames[4] = {"EASY", "NORMAL", "HARD", "LUNATIC"};
    static const uint16_t kColors[4] = {C_GREEN, C_CYAN, C_YELLOW, C_MAGENTA};
    for (int i = 0; i < 4; ++i) {
        const int y = 140 + i * 64;
        const bool sel = int(g.settings.difficulty) == i;
        draw_button(110, y, 240, 54, kNames[i], sel ? kColors[i] : C_GRAY, 2);
    }
    draw_button(130, 404, 200, 44, "BACK", C_WHITE, 2);
}

void draw_extra_select(Game &g)
{
    const Font &font = g.assets.font;
    gfx_blit(g.assets.bg_dim.pix != nullptr ? g.assets.bg_dim : g.assets.bg_screen,
             0, 0);
    gfx_text_center(font, "EXTRA / LAST WORD", kScreenW / 2, 72, C_MAGENTA, 2);
    draw_button(30, 120, 400, 56, "EXTRA STAGE (MOKOU)", C_CYAN, 2);
    static const char *const kNames[6] = {
        "ALICE LW", "REMILIA LW", "SAKUYA LW", "YOUMU LW", "YUYUKO LW", "YUKARI LW",
    };
    for (int i = 0; i < 6; ++i) {
        const int row = i / 2, col = i % 2;
        draw_button(20 + col * 220, 196 + row * 66, 200, 56, kNames[i], C_MAGENTA, 2);
    }
    draw_button(130, 404, 200, 44, "BACK", C_WHITE, 2);
}

void draw_practice_select(Game &g)
{
    const Font &font = g.assets.font;
    gfx_blit(g.assets.bg_dim.pix != nullptr ? g.assets.bg_dim : g.assets.bg_screen,
             0, 0);
    gfx_text_center(font, "SPELL PRACTICE", kScreenW / 2, 92, C_YELLOW, 2);
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            const int route = row * 3 + col;
            draw_button(20 + col * 145, 156 + row * 70, 130, 54,
                        stage_route_label(route), C_YELLOW, 1);
        }
    }
    draw_button(130, 404, 200, 44, "BACK", C_WHITE, 2);
}

void draw_stage_select(Game &g)
{
    const Font &font = g.assets.font;
    gfx_blit(g.assets.bg_dim.pix != nullptr ? g.assets.bg_dim : g.assets.bg_screen,
             0, 0);
    gfx_text_center(font, "STAGE SELECT", kScreenW / 2, 100, C_WHITE, 2);
    static const char *const kLabels[9] = {
        "STAGE 1", "STAGE 2", "STAGE 3", "STAGE 4A", "STAGE 4B", "STAGE 5",
        "STAGE 6A", "STAGE 6B", "EXTRA",
    };
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            const int i = row * 3 + col;
            draw_button(20 + col * 145, 168 + row * 74, 130, 58, kLabels[i],
                        C_CYAN, 1);
        }
    }
    draw_button(130, 404, 200, 44, "BACK", C_WHITE, 2);
}

void draw_settings(Game &g)
{
    const Font &font = g.assets.font;
    gfx_blit(g.assets.bg_dim.pix != nullptr ? g.assets.bg_dim : g.assets.bg_screen,
             0, 0);
    gfx_text_center(font, "SETTINGS", kScreenW / 2, 34, C_WHITE, 2);

    static const char *const kDifficulty[] = {"EASY", "NORMAL", "HARD", "LUNATIC"};
    char value[32];
    const Settings &st = g.settings;
    struct Row { const char *label; const char *value; };
    Row rows[5];
    rows[0] = {"DIFFICULTY", kDifficulty[st.difficulty & 3]};
    snprintf(value, sizeof(value), "%d%%", st.bgm_volume);
    rows[1] = {"BGM VOLUME", value};
    char value2[32];
    snprintf(value2, sizeof(value2), "%d%%", st.sfx_volume);
    rows[2] = {"SFX VOLUME", value2};
    char value3[32];
    snprintf(value3, sizeof(value3), "%d%%", st.touch_speed);
    rows[3] = {"TOUCH SPEED", value3};
    rows[4] = {"SHOW FPS", st.show_fps ? "ON" : "OFF"};

    for (int i = 0; i < 5; ++i) {
        const int y = 96 + i * 56;
        gfx_fill(36, y, kScreenW - 72, 46, COL(30, 30, 36));
        gfx_text(font, "<", 46, y + 16, C_GRAY);
        gfx_text(font, rows[i].label, 66, y + 16, C_WHITE);
        gfx_text_center(font, rows[i].value, kScreenW - 138, y + 16, C_YELLOW);
        gfx_text(font, ">", kScreenW - 56, y + 16, C_GRAY);
    }
    draw_button(80, 396, 300, 44, "BACK", C_WHITE, 2);
}

void draw_overlay_text(Game &g, const char *title, const char *hint)
{
    gfx_fill_blend(0, 0, kScreenW, kScreenH, C_BLACK, 170);
    gfx_text_center(g.assets.font, title, kScreenW / 2, 180, C_WHITE, 3);
    if (hint != nullptr) {
        gfx_text_center(g.assets.font, hint, kScreenW / 2, 260, C_GRAY, 1);
    }
}

}  // namespace

void game_render(uint16_t *framebuffer)
{
    if (s_game == nullptr) return;
    Game &g = *s_game;
    gfx_bind(framebuffer);

    if (g.mode == Mode::Title) {
        draw_title(g);
        return;
    }
    if (g.mode == Mode::Settings) {
        draw_settings(g);
        return;
    }
    if (g.mode == Mode::StageSelect) {
        draw_stage_select(g);
        return;
    }
    if (g.mode == Mode::CharacterSelect) {
        draw_character_select(g);
        return;
    }
    if (g.mode == Mode::DifficultySelect) {
        draw_difficulty_select(g);
        return;
    }
    if (g.mode == Mode::ExtraSelect) {
        draw_extra_select(g);
        return;
    }
    if (g.mode == Mode::PracticeSelect) {
        draw_practice_select(g);
        return;
    }
    if (g.mode == Mode::History) {
        draw_history(g);
        return;
    }    if (g.mode == Mode::Ending) {
        draw_ending(g);
        return;
    }

    if (g.stage_intro > 0) {
        gfx_clear(rgb(0, 0, 0));
        ecl_stage_intro_draw(g);
        return;
    }

    render_background_rows(g);
    render_spell_bg(g);

    // items
    for (int i = 0; i < kMaxItems; ++i) {
        const Item &it = g.items[i];
        if (!it.alive) continue;
        gfx_blit(*it.spr, int(it.x) - 8, int(it.y) - 8);
    }

    // enemies
    for (int i = 0; i < kMaxEnemies; ++i) {
        Enemy &e = g.enemies[i];
        if (!e.alive) continue;
        if (e.boss) {
            gfx_blit_add(g.assets.eff_magic, int(e.x) - 32, int(e.y) - 32);
        }
        if (ecl_draw_enemy(g, e)) continue;
        int frame = 0;
        if (e.frame_count > 1) frame = (e.frame_timer / 5) % e.frame_count;
        const Sprite &spr = e.frames[frame];
        gfx_blit(spr, int(e.x) - spr.w / 2, int(e.y) - spr.h / 2);
    }

    shots_render(g);

    draw_player(g);

    // Enemy lasers: a bright ribbon along the laser segment.
    for (int i = 0; i < kMaxLasers; ++i) {
        const Laser &l = g.lasers[i];
        if (!l.used) continue;
        const float dx = cosf(l.angle), dy = sinf(l.angle);
        static const uint16_t kLaserColors[6] = {
            COL(255, 90, 90), COL(120, 170, 255), COL(120, 255, 160),
            COL(255, 220, 90), COL(240, 120, 255), COL(120, 240, 255),
        };
        uint16_t color = kLaserColors[(l.color < 0 ? 0 : l.color) % 6];
        const float d0 = l.start_off, d1 = l.end_off;
        int steps = int((d1 - d0) / 6.0f) + 1;
        if (steps > 220) steps = 220;
        const float half = l.width * 0.5f;
        for (int k = 0; k < steps; ++k) {
            const float d = d0 + (d1 - d0) * (float(k) / float(steps ? steps : 1));
            const float cx = kEclOff + (l.x + dx * d) * kEclScale;
            const float cy = (l.y + dy * d) * kEclScale;
            const float w = half * kEclScale;
            const int x0 = int(cx - w), y0 = int(cy - w);
            const int size = int(w * 2.0f) + 1;
            gfx_fill_blend(x0, y0, size, size, color, 150);
            gfx_fill_blend(x0 + size / 4, y0 + size / 4, size / 2 + 1,
                           size / 2 + 1, C_WHITE, 210);
        }
    }

    // Enemy bullets, drawn back-to-front in Y order. Sorting by the sprite
    // centre keeps the framebuffer cache lines hot: neighbouring bullets hit
    // the same rows instead of jumping around the 460x460 surface.
    if (g.bullet_count > 0) {
        static uint16_t order[kMaxBullets];
        static uint16_t buckets[kScreenH + 1];
        memset(buckets, 0, sizeof(buckets));
        for (int i = 0; i < g.bullet_count; ++i) {
            int y = int(g.bullets[i].y);
            if (y < 0) y = 0;
            else if (y > kScreenH - 1) y = kScreenH - 1;
            buckets[y]++;
        }
        int total = 0;
        for (int y = 0; y < kScreenH; ++y) {
            const int count = buckets[y];
            buckets[y] = uint16_t(total);
            total += count;
        }
        for (int i = 0; i < g.bullet_count; ++i) {
            int y = int(g.bullets[i].y);
            if (y < 0) y = 0;
            else if (y > kScreenH - 1) y = kScreenH - 1;
            order[buckets[y]++] = uint16_t(i);
        }
        for (int k = 0; k < g.bullet_count; ++k) {
            const Bullet &b = g.bullets[order[k]];
            const int x = int(b.x) - b.spr->w / 2;
            const int y = int(b.y) - b.spr->h / 2;
            if (b.flags & BF_ADD) {
                gfx_blit_add(*b.spr, x, y);
            } else {
                gfx_blit(*b.spr, x, y);
            }
        }
    }

    render_fx(g);

    // particles
    for (int i = 0; i < kMaxParticles; ++i) {
        const Particle &p = g.particles[i];
        if (p.life <= 0) continue;
        const int size = p.size;
        if (p.add) {
            for (int dy = 0; dy < size; ++dy) {
                for (int dx = 0; dx < size; ++dx) {
                    gfx_add_px(int(p.x) + dx, int(p.y) + dy, p.color);
                }
            }
        } else {
            gfx_fill(int(p.x), int(p.y), size, size, p.color);
        }
    }

    if (g.flash_timer > 0) {
        // Cheap bomb flash: bright frame instead of a full-screen blend.
        const int inset = g.flash_timer * 3;
        gfx_fill(0, 0, kScreenW, inset > 24 ? 24 : inset, C_CYAN);
        gfx_fill(0, kScreenH - (inset > 24 ? 24 : inset), kScreenW,
                 inset > 24 ? 24 : inset, C_CYAN);
    }

    render_darkness(g);
    render_clock(g);
    draw_dialogue(g);
    if (g.dlg.results_timer > 0) {
        const int bw = 340, bh = 116;
        const int bx = (kScreenW - bw) / 2, by = 140;
        gfx_fill_blend(bx, by, bw, bh, C_BLACK, 205);
        gfx_fill(bx, by, bw, 2, C_YELLOW);
        gfx_text_center(g.assets.font, "STAGE RESULTS", kScreenW / 2, by + 16, C_YELLOW, 1);
        char rb[64];
        snprintf(rb, sizeof(rb), "STAGE BONUS  %d", int(g.dlg.results_bonus));
        gfx_text_center(g.assets.font, rb, kScreenW / 2, by + 40, C_WHITE, 1);
        snprintf(rb, sizeof(rb), "TIME ORBS  %d / %d", g.time_orbs, g.last_spell_requirement);
        gfx_text_center(g.assets.font, rb, kScreenW / 2, by + 62, C_PURPLE, 1);
        snprintf(rb, sizeof(rb), "CAPTURED  %d", g.captured_spells);
        gfx_text_center(g.assets.font, rb, kScreenW / 2, by + 84, C_CYAN, 1);
    }

    // Apply screen shake (native 10/15) by shifting playfield rows in place.
    // Zero extra RAM; HUD bands drawn afterwards stay steady.
    if ((g.shake_x != 0 || g.shake_y != 0) && gfx_framebuffer() != nullptr) {
        uint16_t *fb = gfx_framebuffer();
        const int top = 42, bot = kScreenH - 30;
        const int rows = bot - top;
        int dy = int(g.shake_y);
        if (dy > rows / 3) dy = rows / 3;
        if (dy < -rows / 3) dy = -rows / 3;
        const size_t row_bytes = size_t(kScreenW) * sizeof(uint16_t);
        if (dy > 0) {
            for (int r = rows - 1; r >= dy; --r) {
                memmove(fb + (top + r) * kScreenW, fb + (top + r - dy) * kScreenW, row_bytes);
            }
            for (int r = 0; r < dy; ++r) memset(fb + (top + r) * kScreenW, 0, row_bytes);
        } else if (dy < 0) {
            const int up = -dy;
            for (int r = 0; r < rows - up; ++r) {
                memmove(fb + (top + r) * kScreenW, fb + (top + r + up) * kScreenW, row_bytes);
            }
            for (int r = rows - up; r < rows; ++r) memset(fb + (top + r) * kScreenW, 0, row_bytes);
        }
        int dx = int(g.shake_x);
        if (dx > 48) dx = 48;
        if (dx < -48) dx = -48;
        if (dx != 0) {
            for (int r = top; r < bot; ++r) {
                uint16_t *line = fb + r * kScreenW;
                if (dx > 0) {
                    memmove(line + dx, line, size_t(kScreenW - dx) * sizeof(uint16_t));
                    memset(line, 0, size_t(dx) * sizeof(uint16_t));
                } else {
                    const int l = -dx;
                    memmove(line, line + l, size_t(kScreenW - l) * sizeof(uint16_t));
                    memset(line + kScreenW - l, 0, size_t(l) * sizeof(uint16_t));
                }
            }
        }
    }

    gfx_copy_strip(g.assets.hud_top.pix, kScreenW, 0, 42);
    gfx_copy_strip(g.assets.hud_bottom.pix, kScreenW, kScreenH - 30, 30);
    draw_hud(g);
    draw_banner(g);
    render_screen_fx(g);

    if (g.mode == Mode::Paused) {
        draw_overlay_text(g, "PAUSED", nullptr);
        draw_button(130, 200, 200, 44, "RESUME", C_WHITE, 2);
        draw_button(130, 250, 200, 44, "RETRY", C_CYAN, 2);
        draw_button(130, 300, 200, 44, "TITLE", C_GRAY, 2);
        draw_button(130, 350, 200, 44, "SETTINGS", C_GRAY, 2);
        draw_button(130, 400, 200, 44, "QUIT", C_RED, 2);
    } else if (g.mode == Mode::GameOver) {
        draw_overlay_text(g, "GAME OVER", "TOUCH TO RETRY");
        char buffer[48];
        snprintf(buffer, sizeof(buffer), "SCORE %08u", unsigned(g.score));
        gfx_text_center(g.assets.font, buffer, kScreenW / 2, 340, C_WHITE, 1);
    } else if (g.mode == Mode::Clear) {
        draw_overlay_text(g, "STAGE CLEAR", nullptr);
        const Font &font = g.assets.font;
        char buffer[64];
        snprintf(buffer, sizeof(buffer), "SCORE %08u", unsigned(g.score));
        gfx_text_center(font, buffer, kScreenW / 2, 200, C_WHITE, 1);
        snprintf(buffer, sizeof(buffer), "HI    %08u", unsigned(g.high_score));
        gfx_text_center(font, buffer, kScreenW / 2, 222, C_GRAY, 1);
        snprintf(buffer, sizeof(buffer), "GRAZE %d", g.player.graze);
        gfx_text_center(font, buffer, kScreenW / 2, 250, C_PURPLE, 1);
        snprintf(buffer, sizeof(buffer), "TIME ORBS %d/%d", g.time_orbs,
                 g.last_spell_requirement);
        gfx_text_center(font, buffer, kScreenW / 2, 272, C_YELLOW, 1);
        snprintf(buffer, sizeof(buffer), "CAPTURED SPELLS %d", g.captured_spells);
        gfx_text_center(font, buffer, kScreenW / 2, 294, C_MAGENTA, 1);
        snprintf(buffer, sizeof(buffer), "POINT VALUE %d", g.point_value);
        gfx_text_center(font, buffer, kScreenW / 2, 316, C_WHITE, 1);
        const char *hint = variant_is_last_word(g.stage_variant)
                               ? "TOUCH FOR MENU"
                               : (variant_is_practice(g.stage_variant)
                                      ? "RETRYING..."
                                      : "TOUCH TO CONTINUE");
        gfx_text_center(font, hint, kScreenW / 2, 380, C_CYAN, 1);
    }
}

const char *game_debug_summary(char *buffer, size_t size)
{
    if (s_game == nullptr) return "";
    Game &g = *s_game;
    const Enemy *boss = nullptr;
    for (int i = 0; i < kMaxEnemies; ++i) {
        if (g.enemies[i].alive && g.enemies[i].boss) boss = &g.enemies[i];
    }
    snprintf(buffer, size,
             "mode=%d frame=%d bullets=%d enemies=%d items=%d score=%u "
             "lives=%d bombs=%d power=%d graze=%d boss=%d phase=%d pframe=%d "
             "bhp=%d bphase=%d bt=%d cap=%d/%d spell=%s dlg=%d.%d.%d.%d",
             int(g.mode), g.frame, g.bullet_count, [] {
                 int n = 0;
                 for (int i = 0; i < kMaxEnemies; ++i) n += s_game->enemies[i].alive;
                 return n;
             }(), [] {
                 int n = 0;
                 for (int i = 0; i < kMaxItems; ++i) n += s_game->items[i].alive;
                 return n;
             }(), unsigned(g.score), g.player.lives, g.player.bombs,
             g.player.power, g.player.graze, g.boss_alive, g.stage_phase,
             g.phase_frame, boss != nullptr ? boss->hp : 0,
             boss != nullptr ? int(boss->phase) : -1,
             boss != nullptr ? boss->phase_timer : 0,
             g.captured_spells, g.spell_attempts[0] + g.captured_spells * 0,
             g.spell_name != nullptr ? g.spell_name : "-", g.dlg.active,
             g.dlg.message, g.dlg.selecting, g.dlg.selected);
    {
        int ps = 0;
        for (int i = 0; i < kMaxPlayerShots; ++i) if (g.pshots[i].state != 0) ps++;
        const size_t used = strlen(buffer);
        snprintf(buffer + used, size > used ? size - used : 0,
                 " ps=%d o0=%.0f,%.0f o2=%.0f,%.0f o2st=%d", ps,
                 double(g.player.options[0][0]), double(g.player.options[0][1]),
                 double(g.player.options[2][0]), double(g.player.options[2][1]),
                 int(g.player.option_state[2]));
    }
    if (g.stage_variant >= 1) {
        const size_t used = strlen(buffer);
        if (used + 3 < size) {
            buffer[used] = ' ';
            buffer[used + 1] = '|';
            buffer[used + 2] = '\0';
            ecl_debug_summary(buffer + used + 2, size - used - 2);
        }
    }
    return buffer;
}

/* ------------------------------------------------------------------------- */
/* Music selection                                                           */
/* ------------------------------------------------------------------------- */

// Stage BGM sets taken from the original `stage*.std` song paths: field track,
// boss track and (stage 6/7 only) the Last Spell track.
const char *game_bgm_name()
{
    static const char *const kTitle = "th08_01.wav";
    if (s_game != nullptr && s_game->mode == Mode::Ending) {
        return s_game->end.music_track[0] != '\0' ? s_game->end.music_track : nullptr;
    }
    // Rows follow stage route 0..8: 1,2,3,4A,4B,5,6A,6B,EX (from stage*.std), 9 = Last Word.
    static const char *const kStage[][3] = {
        {"th08_00.wav", "th08_03.wav", nullptr},        // 1
        {"th08_04.wav", "th08_05.wav", nullptr},        // 2
        {"th08_06.wav", "th08_07.wav", nullptr},        // 3
        {"th08_08.wav", "th08_09.wav", nullptr},        // 4A
        {"th08_08.wav", "th08_10.wav", nullptr},        // 4B
        {"th08_11.wav", "th08_12.wav", nullptr},        // 5
        {"th08_13.wav", "th08_14.wav", "th08_13b.wav"}, // 6A (Eirin)
        {"th08_13.wav", "th08_15.wav", "th08_13b.wav"}, // 6B (Kaguya)
        {"th08_18.wav", "th08_19.wav", nullptr},        // EX (Mokou)
        {"th08_16.wav", "th08_20.wav", "th08_20.wav"},  // Last Word
    };
    const Game &g = *s_game;
    const Mode m = g.mode;
    if (m != Mode::Playing && m != Mode::Paused && m != Mode::GameOver &&
        m != Mode::Clear) {
        return kTitle;
    }
    const int route = variant_stage_route(g.stage_variant);
    const int row = route >= 0 ? route : 9;
    const int slot = g.music_slot < 0 ? 0 : (g.music_slot > 2 ? 2 : g.music_slot);
    const char *name = kStage[row][slot];
    if (name == nullptr) name = slot == 2 ? kStage[row][1] : kStage[row][0];
    return name;
}

}  // namespace dm
