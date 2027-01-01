/**
 * @file dm_ecl.cpp
 * @brief Runtime for the compiled TH08 stage scripts.
 *
 * The original ECL bytecode is compiled offline (tools/th08_ecl.py compile)
 * into fixed 44-byte records with resolved jump targets. This file implements
 * the subset of the ECL virtual machine that stage 1 uses: locals/arithmetic,
 * jumps/calls/waits, interpolation, movement natives, the bullet emitter and
 * the timeline spawner.
 */
#include "dm_ecl.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "dm_game_internal.h"
#include "dm_save.h"

#include "dm_anm.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

namespace dm {
namespace {

constexpr const char *TAG = "dm_ecl";
constexpr int kMaxEcl = kMaxEnemies;
constexpr int kMaxExtras = 18;
constexpr float kPi = 3.14159265358979f;
constexpr float kEclW = 384.0f;
constexpr float kEclH = 448.0f;
constexpr float kScale = float(kScreenW) / kEclH;
constexpr float kOffX = (float(kScreenW) - kEclW * kScale) * 0.5f;
constexpr float kRadToDeg = 180.0f / kPi;

// Decoded view of one raw TH08 ECL instruction (12-byte header + args).
struct EInsn {
    int32_t time;
    uint16_t op;
    uint16_t size;
    uint8_t diff;
    uint8_t argc;
    uint16_t mask;
    int32_t offset;
    const uint32_t *args;
};
struct ETL {
    int32_t time;
    uint16_t op;
    uint8_t diff;
    uint8_t argc;
    uint32_t size;
    const uint32_t *args;
};

// Raw ECL image (original file layout, offsets are byte offsets in the blob).
struct Stage {
    const uint8_t *blob = nullptr;
    uint32_t size = 0;
    const uint32_t *sub_off = nullptr;
    int sub_count = 0;
    const uint32_t *tl_off = nullptr;
    int timeline_count = 0;
    bool valid = false;
};

inline EInsn insn_at(const Stage &s, int32_t offset)
{
    EInsn r{};
    const uint8_t *p = s.blob + offset;
    memcpy(&r.time, p, 4);
    memcpy(&r.op, p + 4, 2);
    memcpy(&r.size, p + 6, 2);
    r.diff = p[9];
    r.argc = r.size >= 16 ? uint8_t((r.size - 12) / 4) : 0;
    memcpy(&r.mask, p + 10, 2);
    r.offset = offset;
    r.args = reinterpret_cast<const uint32_t *>(p + 12);
    return r;
}

inline ETL tl_at(const Stage &s, int32_t offset)
{
    ETL r{};
    const uint8_t *p = s.blob + offset;
    memcpy(&r.time, p, 4);
    memcpy(&r.op, p + 4, 2);
    r.size = p[6];
    r.diff = p[7];
    r.argc = r.size >= 12 ? uint8_t((r.size - 8) / 4) : 0;
    r.args = reinterpret_cast<const uint32_t *>(p + 8);
    return r;
}

struct Interp {
    uint8_t active = 0;
    int32_t time = 0;
    int32_t duration = 1;
    int32_t curve = 0;
    int32_t easing = 0;
    float values[4] = {};
    float target = 0;
};

struct SavedCtx {
    int32_t pc, sub, timer, wait;
    int32_t vi[8];
    int32_t vc[4];
    int32_t via[4];
    float vf[8];
    float vfa[4];
    float ve[2];
    Interp interp[8];
};

struct Ctx {
    int32_t pc = -1;
    int32_t sub = -1;
    int32_t timer = 0;
    int32_t wait = 0;
    int32_t depth = 0;
    int32_t vi[8] = {};
    int32_t vc[4] = {};
    int32_t via[4] = {};
    float vf[8] = {};
    float vfa[4] = {};
    float ve[2] = {};
    Interp interp[8] = {};
    SavedCtx stack[8] = {};
    int16_t pending_interrupt = -1;
    bool finished = false;
    int16_t interrupt_subs[32] = {};
    int16_t native_id = -1;
    uint32_t native_args[4] = {};
};

struct Extra {
    uint32_t flags = 0;
    int32_t mode = 0;
    int32_t ia = 0;
    int32_t ib = 0;
    float fa = 0;
    float fb = 0;
};

struct EState {
    bool used = false;
    int16_t enemy_slot = -1;
    int16_t parent = -1;
    Ctx ctx;
    float x = 0, y = 0;
    float vx = 0, vy = 0;
    float dir = 0;  // radians
    float speed = 0, accel = 0, av = 0;
    int move_mode = 0, move_time = 0, move_dur = 0;
    uint32_t move_ease = 0;
    float ox = 0, oy = 0, tx = 0, ty = 0;
    float orbit_a = 0, orbit_v = 0, orbit_r = 0, orbit_g = 0, orbit_ox = 0, orbit_oy = 0;
    uint32_t flags = 0;
    int flags2 = 0;
    int32_t life = 0, initial_life = 1;
    int32_t lifetime = 0;
    int timeout = 0, timeout_sub = -1, timeout_timer = 0;
    int32_t thresholds[4] = {-1, -1, -1, -1};
    uint32_t spawn_seq = 0;
    uint8_t draw_layer = 2;
    uint8_t base_fx = 0;
    float effect_radius = 0;
    int threshold_subs[4] = {-1, -1, -1, -1};
    int32_t score = 0, item = 0, point_items = 0, power_items = 0;
    int32_t death_sub = -1;
    int32_t boss_id = -1;
    uint8_t boss = 0;
    float hitbox_x = 24, hitbox_y = 24;
    int anim_timer = 0;
    int emitter_period = 0, emitter_time = 0;
    bool repeat_valid = false;
    EInsn repeat{};
    int sprite = 0, color = 0, count = 1, layers = 1, pattern = 0;
    float em_angle = 0, em_speed = 0, em_end = 0, em_spread = 0;
    uint32_t em_flags = 0;
    float em_ox = 0, em_oy = 0;
    Extra extras[kMaxExtras] = {};
    int32_t em_sound = 7, transform_sound = 25;
    bool chain_dirty = true;
    int16_t chain_id = -1;
    float protect = 0;   // player_protect_squared (squared ECL pixels, op82)
    float bounds[4] = {0, 0, 384, 448};
    int last_damage = 0;
    float last_dx = 0, last_dy = 0;
    int phase_timer = 0;
    bool pending_phase = false;
    Laser *laser_slots[32] = {};
    Laser *big_laser = nullptr;
    int32_t laser_slot = 0;
    int16_t async_slot[4] = {-1, -1, -1, -1};
    float rank_speed_low = 0, rank_speed_high = 0;
    int16_t rank_count_low = 0, rank_count_high = 0;
    int16_t rank_layers_low = 0, rank_layers_high = 0;
    // ANM animation state: slot 0 = main sprite, 1/2 = satellites; pose set
    // selected by ECL ops 55/56/59/60.
    AnmVm anim[3];
    int16_t poses[6] = {-1, -1, -1, -1, -1, -1};
    int8_t pose_direction = -1;
};

constexpr int kMaxAsync = 24;

struct AsyncCtx {
    bool used = false;
    int16_t owner = -1;
    Ctx ctx;
};

struct Runtime {
    Stage stage;
    EState ents[kMaxEcl];
    AsyncCtx async_pool[kMaxAsync];
    EState *boss_slots[8] = {};
    int tl_pc = 0;
    int tl_timer = 0;
    bool tl_done = false;
    int done_timer = 0;
    bool started = false;
    uint32_t unsupported = 0;
    int item_power = 0;
    int32_t rank = 0;
    int32_t rank_fraction = 0;
    int32_t drop_enemies = 0;
    int32_t drop_item_index = 0;
    int32_t current_spell = -1;
    int32_t captured_spells = 0;
    float enemy_rate = 1.0f;
    float player_x = 0, player_y = 0;  // ECL coordinates
    bool waiting = false;
    uint32_t diff_mask = 2;
    const uint8_t *blobs[24] = {};
    size_t blob_sizes[24] = {};
    int stage_id = 1;
    int stage_route = 0;
    int signals[4] = {-1, -1, -1, -1};
    bool boss_seen = false;
    // ANM animation files: 0 enemy.anm, 1..9 stage enemy sheets, 10..15 extra,
    // 16..24 stage title cards, 25..43 dialogue faces.
    AnmFile anm[44];
    const AnmFile *stage_anm = nullptr;
    const AnmFile *card_file = nullptr;
    AnmVm card[4];
    bool card_active = false;
    int32_t shared_int[8] = {};
    float shared_float[8] = {};
    int32_t int_args[4] = {};
    float flt_args[4] = {};
    int32_t difficulty = 2;
    int32_t shot = 0;
    int32_t youkai = 0;
    int32_t time_orbs = 0;
    int32_t last_spell_quota = 0;
    int32_t spell_flags_mirror = 0;
    int32_t spell_remaining = 0;
    int32_t stage_interrupt = 0;
    int32_t timeline_parameter = 0;
    uint32_t spawn_seq_counter = 1;
    uint32_t bg_interrupt_count = 0;
    bool spell_ring_fixed = false;
    float spell_ring_x = 192.0f, spell_ring_y = 224.0f;
};

Runtime *s_rt = nullptr;
uint32_t s_rng = 0x12345678u;

inline uint32_t rnd()
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

inline float rnd_unit() { return float(rnd() & 0xFFFFFF) / float(0xFFFFFF); }
inline float rnd_range(float limit) { return rnd_unit() * limit; }
inline float rnd_signed(float limit) { return rnd_unit() * limit * 2.0f - limit; }

inline float read_f32(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, 4);
    return value;
}
inline uint32_t f32_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, 4);
    return bits;
}

inline float screen_x(float ecl_x) { return kOffX + ecl_x * kScale; }
inline float screen_y(float ecl_y) { return ecl_y * kScale; }

/* ------------------------------------------------------------------ */
/* Variable access                                                    */
/* ------------------------------------------------------------------ */

struct Access {
    Ctx &ctx;
    EState &st;
};

bool int_field(Access a, int32_t id, int32_t **out)
{
    if (id >= 10000 && id <= 10007) { *out = &a.ctx.vi[id - 10000]; return true; }
    if (id >= 10008 && id <= 10015) { *out = &s_rt->shared_int[id - 10008]; return true; }
    if (id >= 10061 && id <= 10064) { *out = &s_rt->int_args[id - 10061]; return true; }
    if (id >= 10088 && id <= 10091) { *out = &a.st.thresholds[id - 10088]; return true; }
    if (id >= 10036 && id <= 10039) { *out = &a.ctx.vc[id - 10036]; return true; }
    if (id >= 10053 && id <= 10056) { *out = &a.ctx.via[id - 10053]; return true; }
    switch (id) {
        case 10049: *out = &a.st.lifetime; return true;
        case 10051: *out = &a.st.life; return true;
        case 10092: *out = &a.st.item; return true;
        case 10093: *out = &a.st.score; return true;
        case 10084: *out = &a.st.boss_id; return true;
        case 10040: *out = &s_rt->difficulty; return true;
        case 10041: *out = &s_rt->rank; return true;
        default: return false;
    }
}

bool float_field(Access a, int32_t id, float **out)
{
    if (id >= 10016 && id <= 10023) { *out = &a.ctx.vf[id - 10016]; return true; }
    if (id >= 10057 && id <= 10060) { *out = &a.ctx.vfa[id - 10057]; return true; }
    if (id >= 10024 && id <= 10031) { *out = &s_rt->shared_float[id - 10024]; return true; }
    if (id >= 10065 && id <= 10068) { *out = &s_rt->flt_args[id - 10065]; return true; }
    if (id >= 10094 && id <= 10095) { *out = &a.ctx.ve[id - 10094]; return true; }
    switch (id) {
        case 10042: *out = &a.st.x; return true;
        case 10043: *out = &a.st.y; return true;
        case 10044: { static float z; z = 0; *out = &z; return true; }
        case 10045: *out = &s_rt->player_x; return true;
        case 10046: *out = &s_rt->player_y; return true;
        case 10047: { static float z; z = 0; *out = &z; return true; }
        case 10069: *out = &a.st.dir; return true;
        case 10070: *out = &a.st.av; return true;
        case 10071: *out = &a.st.speed; return true;
        case 10072: *out = &a.st.accel; return true;
        case 10073: *out = &a.st.orbit_r; return true;
        case 10074: *out = &a.st.ox; return true;
        case 10075: *out = &a.st.oy; return true;
        case 10076: { static float z; z = 0; *out = &z; return true; }
        case 10077: *out = &a.st.orbit_a; return true;
        case 10078: *out = &a.st.orbit_v; return true;
        case 10079: *out = &a.st.tx; return true;
        case 10080: *out = &a.st.ty; return true;
        case 10081: { static float z; z = 0; *out = &z; return true; }
        default: return false;
    }
}

int familiar_count_of(const EState &st)
{
    if (st.parent >= 0 && st.parent < kMaxEcl) return 0;
    const int self_idx = int(&st - &s_rt->ents[0]);
    int n = 0;
    for (int i = 0; i < kMaxEcl; ++i) {
        if (s_rt->ents[i].used && s_rt->ents[i].parent == self_idx) ++n;
    }
    return n;
}

float wrap_pi(float a)
{
    int it = 0;
    while (a > kPi) { a -= 2.0f * kPi; if (it++ > 32) break; }
    while (a < -kPi) { a += 2.0f * kPi; if (it++ > 32) break; }
    return a;
}

int32_t read_int(Access a, int32_t id)
{
    if (int32_t *p = nullptr; int_field(a, id, &p)) return *p;
    if (float *f = nullptr; float_field(a, id, &f)) return int32_t(*f);
    switch (id) {
        case 10032: return int32_t(rnd() & 0x7FFFFFFF);
        case 10033: return int32_t(rnd_unit());
        case 10034: return int32_t(rnd());
        case 10035: return int32_t(rnd_signed(1.0f));
        case 10048: return int32_t(atan2f(s_rt->player_y - a.st.y,
                                         s_rt->player_x - a.st.x));
        case 10050: {
            const float dx = s_rt->player_x - a.st.x;
            const float dy = s_rt->player_y - a.st.y;
            return int32_t(sqrtf(dx * dx + dy * dy));
        }
        case 10052: return s_rt->shot;
        case 10083: return a.st.last_damage;
        case 10085: return int32_t(a.st.last_dx);
        case 10086: return int32_t(a.st.last_dy);
        case 10087: return 0;
        case 10096: return familiar_count_of(a.st);
        case 10097: return s_rt->youkai;
        case 10098: return s_rt->time_orbs >= s_rt->last_spell_quota ? 2 : 0;
        case 10099: return (s_rt->spell_flags_mirror &
                            (s_rt->spell_flags_mirror & 1 ? 4u : 512u)) != 0 ? 1 : 0;
        case 10100: return s_rt->spell_remaining;
        default: return id;
    }
}

float read_float(Access a, int32_t id)
{
    if (float *f = nullptr; float_field(a, id, &f)) return *f;
    if (int32_t *p = nullptr; int_field(a, id, &p)) return float(*p);
    switch (id) {
        case 10032: return float(int32_t(rnd() & 0x7FFFFFFF));
        case 10033: return rnd_unit();
        case 10034: return float(int32_t(rnd()));
        case 10035: return rnd_signed(1.0f);
        case 10048: return atan2f(s_rt->player_y - a.st.y, s_rt->player_x - a.st.x);
        case 10050: {
            const float dx = s_rt->player_x - a.st.x;
            const float dy = s_rt->player_y - a.st.y;
            return sqrtf(dx * dx + dy * dy);
        }
        case 10082: return rnd_signed(kPi);
        case 10083: return float(a.st.last_damage);
        case 10084: return float(a.st.boss_id);
        case 10085: return a.st.last_dx;
        case 10086: return a.st.last_dy;
        case 10052: return float(s_rt->shot);
        case 10096: case 10097: case 10098: case 10099: case 10100:
            return float(read_int(a, id));
        case 10087: return 0.0f;
        default: return float(id);
    }
}

void write_int(Access a, int32_t id, int32_t value)
{
    if (int32_t *p = nullptr; int_field(a, id, &p)) { *p = value; return; }
    if (float *f = nullptr; float_field(a, id, &f)) { *f = float(value); }
}

void write_float(Access a, int32_t id, float value)
{
    if (float *f = nullptr; float_field(a, id, &f)) {
        *f = value;
        if (id == 10042 && a.st.used) {
            // Keep the linked game enemy in sync (position lives in ECL units).
        }
        return;
    }
    if (int32_t *p = nullptr; int_field(a, id, &p)) { *p = int32_t(value); }
}

/* Instruction operand helpers ---------------------------------------- */

uint32_t raw_arg(const EInsn &i, uint32_t n) { return n < i.argc ? i.args[n] : 0; }
bool is_var(const EInsn &i, uint32_t n) { return n < 16 && (i.mask & (uint16_t(1) << n)); }
int32_t int_operand(Access a, const EInsn &i, uint32_t n)
{
    const int32_t raw = int32_t(raw_arg(i, n));
    return is_var(i, n) ? read_int(a, raw) : raw;
}
float float_operand(Access a, const EInsn &i, uint32_t n)
{
    const float raw = read_f32(raw_arg(i, n));
    return is_var(i, n) ? read_float(a, int32_t(raw)) : raw;
}
int32_t *int_target(Access a, const EInsn &i, uint32_t n)
{
    if (n >= i.argc || !is_var(i, n)) return nullptr;
    int32_t *p = nullptr;
    if (int_field(a, int32_t(raw_arg(i, n)), &p)) return p;
    return nullptr;
}
float *float_target(Access a, const EInsn &i, uint32_t n)
{
    if (n >= i.argc || !is_var(i, n)) return nullptr;
    const int32_t id = int32_t(read_f32(raw_arg(i, n)));
    float *p = nullptr;
    if (float_field(a, id, &p)) return p;
    return nullptr;
}

/* ------------------------------------------------------------------ */
/* Motion                                                             */
/* ------------------------------------------------------------------ */

float ease(float t, uint32_t mode)
{
    if (mode >= 1 && mode <= 3) {
        float v = t * t;
        for (uint32_t n = 1; n < mode; ++n) v *= t;
        return v;
    }
    if (mode >= 4 && mode <= 6) {
        const float inv = 1.0f - t;
        float v = inv * inv;
        for (uint32_t n = 4; n < mode; ++n) v *= inv;
        return 1.0f - v;
    }
    return t;
}

void update_motion(EState &e)
{
    const uint32_t mode = (e.flags >> 12) & 3;
    if (mode == 1) {
        e.dir += e.av;
        e.speed += e.accel;
        e.vx = cosf(e.dir) * e.speed;
        e.vy = sinf(e.dir) * e.speed;
    } else if (mode == 2) {
        if (e.move_time > 0) e.move_time--;
        float fraction = 1.0f - float(e.move_time) / float(e.move_dur > 0 ? e.move_dur : 1);
        if (fraction < 0) fraction = 0;
        fraction = ease(fraction, (e.flags >> 14) & 7);
        const float nx = e.ox + e.tx * fraction;
        const float ny = e.oy + e.ty * fraction;
        e.vx = nx - e.x;
        e.vy = ny - e.y;
        if ((e.flags & 0x40000) != 0) e.vx = -e.vx;
        e.dir = atan2f(e.vy, e.vx);
        if (e.move_time <= 0) {
            e.flags &= ~0x3000u;
            e.x = e.ox + e.tx;
            e.y = e.oy + e.ty;
            e.vx = e.vy = 0;
        }
    } else if (mode == 3) {
        e.orbit_a = wrap_pi(e.orbit_a + e.orbit_v);
        e.orbit_r += e.orbit_g;
        e.orbit_ox = e.ox;
        e.orbit_oy = e.oy;
        e.vx = e.ox + cosf(e.orbit_a) * e.orbit_r - e.x;
        e.vy = e.oy + sinf(e.orbit_a) * e.orbit_r - e.y;
        e.dir = atan2f(e.vy, e.vx);
    }
    if ((mode == 1 || mode == 3) && e.move_dur > 0) {
        if (e.move_time > 0) e.move_time--;
        if (e.move_time <= 0) e.flags &= ~0x3000u;
    }
    e.x += e.vx;
    e.y += e.vy;
}

/* ------------------------------------------------------------------ */
/* Emitter                                                            */
/* ------------------------------------------------------------------ */

const Sprite *bullet_sprite(Game &g, int type, int color)
{
    const Sprite *arr = nullptr;
    int count = 16;
    switch (type) {
        case 0: arr = g.assets.b8; break;
        case 1: arr = g.assets.b16; break;
        case 2: arr = g.assets.br; break;
        case 3: arr = g.assets.bo; break;
        case 4: arr = g.assets.bd; break;
        case 5: arr = g.assets.be; break;
        case 6: arr = g.assets.bf; break;
        case 7: arr = g.assets.bg; count = 8; break;
        case 8: arr = g.assets.bh; count = 8; break;
        case 9: arr = g.assets.bi; count = 8; break;
        case 10: arr = g.assets.bk; count = 6; break;
        default: arr = g.assets.bg; count = 8; break;
    }
    if (color < 0) color = 0;
    return &arr[color % count];
}

uint8_t bullet_radius(int type)
{
    if (type >= 7) return 8;
    return 4;
}

void apply_extras(Game &g, EState &e, Bullet &b, uint32_t bullet_flags)
{
    b.ex_flags = 0;
    b.ex_bflags = bullet_flags;
    b.ex_cur = 0;
    b.ex_despawn_prot = 0;
    b.ex_despawn_cnt = 0;
    b.ex_state = 1;
    b.dissolve_timer = 0;
    b.transform_sound = int16_t(e.transform_sound);
    b.curve = 0;
    b.accel = 0;
    memset(b.ex_st, 0, sizeof(b.ex_st));

    // Deduplicate emitter extra chains into the shared pool (18 slots each).
    ExtraChain *pool = g.ex_chain_pool;
    const ExtraChain *hint = (e.chain_id >= 0 && e.chain_id < 256) ? &pool[e.chain_id] : nullptr;
    int found = -1;
    if (hint != nullptr && !e.chain_dirty &&
        memcmp(hint->slot, e.extras, sizeof(BulletExtraDef) * 18) == 0) {
        found = e.chain_id;
    } else {
        const uint16_t used = g.ex_chain_used > 256 ? 256 : g.ex_chain_used;
        for (uint16_t i = 0; i < used; ++i) {
            if (memcmp(pool[i].slot, e.extras, sizeof(BulletExtraDef) * 18) == 0) {
                found = i;
                break;
            }
        }
        if (found < 0) {
            const uint16_t slot = g.ex_chain_next;
            g.ex_chain_next = uint16_t((g.ex_chain_next + 1) % 256);
            if (g.ex_chain_used < 256) g.ex_chain_used++;
            memcpy(pool[slot].slot, e.extras, sizeof(BulletExtraDef) * 18);
            found = slot;
        }
        e.chain_id = int16_t(found);
        e.chain_dirty = false;
    }
    b.ex_chain = int16_t(found);
    bullet_extras_activate(g, b);   // original runs initialize_extra at birth
}

void emit_bullets(Game &g, EState &e, const EInsn &ins)
{
    Access a{e.ctx, e};
    const uint32_t packed = raw_arg(ins, 0);
    const int type = int16_t(packed & 0xFFFF);
    const int color = int16_t((packed >> 16) & 0xFFFF);
    const int count = int_operand(a, ins, 1);
    const int layers = int_operand(a, ins, 2);
    const float speed = float_operand(a, ins, 3);
    const float end_speed = float_operand(a, ins, 4);
    const float angle = float_operand(a, ins, 5);
    const float spread = float_operand(a, ins, 6);
    const uint32_t flags = raw_arg(ins, 7);
    if (count <= 0 || count > 256) return;
    if ((flags & 0x8000u) != 0 && !(e.flags & 0x800u)) return;
    if ((flags & 0x10000u) != 0 && (e.flags & 0x800u) != 0) return;
    const bool is_emit109 = (ins.op == 109);
    // Emitter flags: shoot ops overwrite emitter.flags with arg7; op109 emit keeps
    // the emitter's own flags (modified by op113).
    if (!is_emit109) e.em_flags = flags;
    if ((e.em_flags & 0x200u) != 0) {
        game_emit_se_at(g, e.em_sound, e.x);
    }
    // Player-protection range (op 82): shoot suppressed inside radius (strict <).
    if (!is_emit109 && e.protect > 0.0f) {
        const float pdx = s_rt->player_x - e.x, pdy = s_rt->player_y - e.y;
        if (pdx * pdx + pdy * pdy < e.protect) return;
    }
    int adj_count = count;
    int adj_layers = layers;
    float adj_speed = speed;
    float adj_end = end_speed;
    if ((e.rank_count_low || e.rank_count_high) && s_rt->rank != 0) {
        adj_count = int(int16_t(uint16_t(adj_count) +
            uint16_t(int32_t(uint32_t(int32_t(e.rank_count_high - e.rank_count_low) * s_rt->rank) / 32) + e.rank_count_low)));
    }
    if ((e.rank_layers_low || e.rank_layers_high) && s_rt->rank != 0) {
        adj_layers = int(int16_t(uint16_t(adj_layers) +
            uint16_t(int32_t(uint32_t(int32_t(e.rank_layers_high - e.rank_layers_low) * s_rt->rank) / 32) + e.rank_layers_low)));
    }
    if (s_rt->rank != 0 && (e.rank_speed_low != 0 || e.rank_speed_high != 0)) {
        const float delta = (e.rank_speed_high - e.rank_speed_low) * float(s_rt->rank) / 32.0f + e.rank_speed_low;
        if (adj_speed != 0) { adj_speed += delta; if (adj_speed < 0.3f) adj_speed = 0.3f; }
        adj_end += delta * 0.5f; if (adj_end < 0.3f) adj_end = 0.3f;
    }
    if (adj_count < 1) adj_count = 1;
    if (adj_layers < 1) adj_layers = 1;
    if (adj_count > 256) adj_count = 256;
    if (adj_layers > 8) adj_layers = 8;
    const int use_layers = adj_layers;
    const float aim = atan2f(s_rt->player_y - e.y, s_rt->player_x - e.x);
    const float ex = e.x + e.em_ox;
    const float ey = e.y + e.em_oy;
    const Sprite *spr = bullet_sprite(g, type, color);
    const uint8_t radius = bullet_radius(type);
    for (int layer = 0; layer < use_layers; ++layer) {
        float layer_speed = adj_speed;
        if (use_layers >= 2 && layers > 0) {
            layer_speed = adj_speed - (adj_speed - adj_end) * float(layer) / float(use_layers);
        }
        for (int index = 0; index < adj_count; ++index) {
            float a_deg = 0;
            float out_speed = layer_speed;
            const float ring = float(index) * 2.0f * kPi / float(adj_count);
            switch (int(ins.op) - 96) {
                case 0:
                case 1: {
                    float v = (count & 1)
                                  ? float((index + 1) / 2) * spread
                                  : spread * 0.5f + float(index / 2) * spread;
                    if (index & 1) v = -v;
                    if (int(ins.op) - 96 == 0) v += aim;
                    a_deg = v + angle;
                    break;
                }
                case 2:
                case 3: {
                    const float base = (int(ins.op) - 96 == 2) ? aim : 0.0f;
                    a_deg = base + float(layer) * spread + angle +
                            float(index) * 2.0f * kPi / float(adj_count);
                    break;
                }
                case 4:
                case 5: {
                    const float base = (int(ins.op) - 96 == 4) ? aim : 0.0f;
                    a_deg = base + kPi / float(count) +
                            float(index) * 2.0f * kPi / float(adj_count) + angle;
                    break;
                }
                case 6:
                    a_deg = rnd_range(angle - spread) + spread;
                    break;
                case 7:
                    out_speed = rnd_range(adj_speed - adj_end) + adj_end;
                    a_deg = float(layer) * spread + angle + ring;
                    break;
                default:
                    a_deg = rnd_range(angle - spread) + spread;
                    out_speed = rnd_range(adj_speed - adj_end) + adj_end;
                    break;
            }
            const float rad = a_deg;
            const float sx = screen_x(ex);
            const float sy = screen_y(ey);
            Bullet *b = nullptr;
            const int before = g.bullet_count;
            add_bullet_ex(g, sx, sy, rad * kRadToDeg, out_speed * kScale, 0, 0,
                          spr, radius, BF_GRAZE, 0);
            if (g.bullet_count > before) {
                b = &g.bullets[before];
                apply_extras(g, e, *b, flags);
                if (flags & 0x100) {
                    // bullet is cancelled on bomb / off-field: keep default.
                }
            }
        }
    }
}

void repeat_shot(Game &g, EState &e)
{
    if (e.emitter_period > 0) {
        e.emitter_time++;
        if (e.emitter_time >= e.emitter_period) {
            e.emitter_time = 0;
            if (e.repeat_valid) emit_bullets(g, e, e.repeat);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Entity helpers                                                     */
/* ------------------------------------------------------------------ */

EState *alloc_state()
{
    for (int i = 0; i < kMaxEcl; ++i) {
        if (!s_rt->ents[i].used) {
            EState &e = s_rt->ents[i];
            e = EState{};
            e.used = true;
            e.flags = 0x4du;
            e.protect = 1024.0f;
            e.spawn_seq = s_rt->spawn_seq_counter++;
            return &e;
        }
    }
    return nullptr;
}

const Sprite *boss_frames(const Game &g, int *count)
{
    if (s_rt->stage_id == 2 && g.assets.has_stage2) {
        *count = 12;
        return g.assets.boss2;
    }
    *count = 9;
    return g.assets.boss;
}

const char *boss_display_name()
{
    switch (s_rt->stage_route) {
        case 0: return "WRIGGLE NIGHTBUG";
        case 1: return "MYSTIA LORELEI";
        case 2: return "KEINE KAMISHIRASAWA";
        case 3: return "REIMU HAKUREI";
        case 4: return "MARISA KIRISAME";
        case 5: return "REISEN UDONGEIN";
        case 6: return "EIRIN YAGOKORO";
        case 7: return "KAGUYA HOURAISAN";
        case 8: return "FUJIWARA NO MOKOU";
        default: return "BOSS";
    }
}

void step_ctx(Game &g, EState &st, Ctx &ctx);
void sync_enemy(Game &g, EState &st);

void clear_ctx(Ctx &ctx)
{
    ctx = Ctx{};
}

void start_sub(Ctx &ctx, int sub)
{
    if (sub < 0 || sub >= s_rt->stage.sub_count) return;
    ctx.sub = sub;
    ctx.pc = int32_t(s_rt->stage.sub_off[sub]);
    ctx.timer = 0;
    ctx.wait = 0;
}

Enemy *spawn_ecl_enemy(Game &g, EState &st, int sub, float x, float y, int life,
                       int item, int score)
{
    (void)item;
    (void)score;
    const Sprite *frames = g.assets.fairy_blue;
    int frame_count = 8;
    if (sub == 0x0b && s_rt->stage_id == 1) {
        // Stage 1 midboss uses the boss sheet with a smaller hitbox.
        frames = g.assets.boss;
        frame_count = 9;
    } else {
        int variant = (sub * 7 + int(x)) % 3;
        if (variant == 1) frames = g.assets.fairy_red;
        else if (variant == 2) frames = g.assets.fairy_yel;
    }
    Enemy *e = spawn_enemy(g, frames, frame_count, screen_x(x), screen_y(y),
                           0, 0, life < 1 ? 1 : life, P_ECL, screen_y(y),
                           score < 0 ? 0 : score);
    if (e == nullptr) {
        st.used = false;
        return nullptr;
    }
    e->state = 1;
    e->hit_r = sub == 0x0b ? 20 : 14;
    e->ecl_slot = int16_t(&st - &s_rt->ents[0]);
    st.enemy_slot = int16_t(e - &g.enemies[0]);
    e->boss = 0;
    start_sub(st.ctx, sub);
    st.x = x;
    st.y = y;
    st.life = life < 1 ? 1 : life;
    st.initial_life = st.life;
    st.score = score < 0 ? 0 : score;
    st.item = item;
    st.death_sub = -1;
    return e;
}

void despawn(Game &g, EState &st)
{
    const int16_t index = int16_t(&st - &s_rt->ents[0]);
    for (int i = 0; i < kMaxEcl; ++i) {
        EState &child = s_rt->ents[i];
        if (child.used && child.parent == index) {
            child.parent = -1;
            despawn(g, child);
        }
    }
    if (st.enemy_slot >= 0) {
        Enemy &e = g.enemies[st.enemy_slot];
        e.alive = 0;
        e.ecl_slot = -1;
    }
    if (st.boss) {
        st.boss = 0;
        st.boss_id = -1;
    }
    for (int i = 0; i < 8; ++i) {
        if (s_rt->boss_slots[i] == &st) s_rt->boss_slots[i] = nullptr;
    }
    bool any_boss_left = false;
    for (int i = 0; i < 8; ++i) {
        if (s_rt->boss_slots[i] != nullptr) any_boss_left = true;
    }
    if (!any_boss_left) {
        g.boss_alive = 0;
        g.boss_name = nullptr;
    }
    st.used = false;
}

float resolved_x(const EState &st)
{
    if ((st.flags & 0x200u) != 0 && st.parent >= 0 && st.parent < kMaxEcl &&
        s_rt->ents[st.parent].used) {
        return st.x + s_rt->ents[st.parent].x;
    }
    return st.x;
}

float resolved_y(const EState &st)
{
    if ((st.flags & 0x200u) != 0 && st.parent >= 0 && st.parent < kMaxEcl &&
        s_rt->ents[st.parent].used) {
        return st.y + s_rt->ents[st.parent].y;
    }
    return st.y;
}

bool ecl_is_frozen_now(const Game &g, const EState &st)
{
    if ((g.game_flags & 0x400u) != 0) return true;
    if ((st.flags2 & 0x80u) != 0) return true;
    if ((st.flags & 0x40000000u) != 0 &&
        (g.player.bomb_active != 0 || g.player.death_timer > 0)) return true;
    return false;
}

void sync_enemy(Game &g, EState &st)
{
    if (st.enemy_slot < 0) return;
    Enemy &e = g.enemies[st.enemy_slot];
    if (!e.alive) return;
    e.x = screen_x(resolved_x(st));
    e.y = screen_y(resolved_y(st));
    e.hp = st.life;
    e.maxhp = st.initial_life;
    e.ecl_flags = st.flags;
    e.ecl_flags2 = st.flags2;
    e.ecl_frozen = ecl_is_frozen_now(g, st) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Timeline                                                           */
/* ------------------------------------------------------------------ */

void timeline_spawn(Game &g, const ETL &ins)
{
    const bool familiar = ins.op == 0 || ins.op == 1 || ins.op == 2 ||
                          ins.op == 3 || ins.op == 4 || ins.op == 5 ||
                          ins.op == 11 || ins.op == 12;
    const int sub = int16_t(ins.args[0]);
    float x = 0, y = 0;
    int life = 10, item = 0, score = 0;
    if (ins.op == 2 || ins.op == 4) {
        const float low = read_f32(ins.args[1]);
        const float high = read_f32(ins.args[2]);
        x = rnd_range(high - low) + low;
        y = read_f32(ins.args[3]);
        life = int32_t(ins.args[4]);
        item = int8_t(ins.args[5]);
        score = int32_t(ins.args[6]);
    } else if (ins.op == 3 || ins.op == 5) {
        x = rnd_range(384.0f);
        y = read_f32(ins.args[1]);
        life = int32_t(ins.args[2]);
        item = int8_t(ins.args[3]);
        score = int32_t(ins.args[4]);
    } else {
        x = read_f32(ins.args[1]);
        y = read_f32(ins.args[2]);
        life = int32_t(ins.args[3]);
        item = int8_t(ins.args[4]);
        score = int32_t(ins.args[5]);
        if (ins.op == 11 || ins.op == 12) {
            item = -1;
        }
    }
    if (ins.op == 1 || ins.op == 4 || ins.op == 5 || ins.op == 12) {
        x = kEclW - x;
    }
    EState *st = alloc_state();
    if (st == nullptr) return;
    spawn_ecl_enemy(g, *st, sub, x, y, life, item, score);
    // Run the spawn tick right away so that a boss-registration instruction
    // (op 127) is visible to the following timeline wait (op 10).
    step_ctx(g, *st, st->ctx);
    sync_enemy(g, *st);
    if (s_rt->boss_slots[0] != nullptr) s_rt->boss_seen = true;
    (void)familiar;
}

void step_timeline(Game &g)
{
    Runtime &rt = *s_rt;
    if (rt.tl_done) return;
    const Stage &stg = rt.stage;
    int budget = 512;
    while (rt.tl_pc >= 0 && uint32_t(rt.tl_pc) + 8 <= stg.size && budget-- > 0) {
        const ETL ins = tl_at(stg, rt.tl_pc);
        if (ins.time < 0) {
            rt.tl_done = true;
            break;
        }
        if (ins.time > rt.tl_timer) break;
        bool wait = false;
        if (ins.time == rt.tl_timer && (ins.diff & rt.diff_mask)) {
            switch (ins.op) {
                case 0: case 1: case 2: case 3: case 4: case 5:
                case 11: case 12: case 15:
                    timeline_spawn(g, ins);
                    break;
                case 6: {
                    const int entry = ins.argc >= 1 ? int32_t(ins.args[0]) : 0;
                    if (dlg_available(g)) {
                        dlg_read(g, entry);
                        break;
                    }
                    // No message programme packed for this script: skip the
                    // dialogue instead of killing the timeline (previously
                    // `boss_seen` set tl_done and ended the stage early).
                    if (!rt.boss_seen) {
                        set_banner(g, boss_display_name(),
                                   stage_route_label(s_rt->stage_route), 120);
                    }
                    break;
                }
                case 7:
                    // Original EclTimeline: wait = (message >= 0 && !ignore_wait).
                    wait = dlg_active(g) && g.dlg.ignore_wait == 0;
                    break;
                case 8:
                    if (ins.argc >= 2 && ins.args[0] < 8) {
                        EState *boss = rt.boss_slots[ins.args[0]];
                        if (boss != nullptr) {
                            boss->ctx.pending_interrupt = int16_t(ins.args[1]);
                        }
                    }
                    break;
                case 9:
                    rt.item_power = int32_t(ins.args[0]);
                    break;
                case 10: {
                    const int slot = int32_t(ins.args[0]);
                    EState *boss = (slot >= 0 && slot < 8) ? rt.boss_slots[slot] : nullptr;
                    // Original EclTimeline case 10: wait = target && (target->flags & 1).
                    wait = boss != nullptr && boss->used && (boss->flags & 1u) != 0;
                    break;
                }
                case 13: {
                    const int sig = int32_t(ins.args[0]);
                    wait = true;
                    for (int i = 0; i < 4; ++i) {
                        if (rt.signals[i] == sig) {
                            rt.signals[i] = -1;
                            wait = false;
                        }
                    }
                    break;
                }
                case 14: {
                    const int sig = int32_t(ins.args[0]);
                    for (int i = 0; i < 4; ++i) {
                        if (rt.signals[i] < 0) {
                            rt.signals[i] = sig;
                            break;
                        }
                    }
                    break;
                }
                case 16:
                    rt.tl_done = true;
                    break;
                default:
                    break;
            }
        }
        if (wait) return;
        rt.tl_pc += ins.size;
    }
    rt.tl_timer++;
}

/* ------------------------------------------------------------------ */
/* Interpolation                                                      */
/* ------------------------------------------------------------------ */

void update_interpolation(Ctx &ctx, EState &st)
{
    Access a{ctx, st};
    for (Interp &slot : ctx.interp) {
        if (!slot.active) continue;
        slot.time++;
        if (slot.time >= slot.duration) slot.time = slot.duration;
        float fraction = slot.duration > 0 ? float(slot.time) / float(slot.duration) : 1.0f;
        fraction = ease(fraction, uint32_t(slot.easing));
        float result;
        if (slot.curve != 7) {
            const float from = read_float(a, int32_t(slot.values[0]));
            const float to = read_float(a, int32_t(slot.values[1]));
            result = (to - from) * fraction + from;
        } else {
            float v[4];
            for (int i = 0; i < 4; ++i) v[i] = read_float(a, int32_t(slot.values[i]));
            const float t = fraction, one = 1.0f;
            const float wa = (t - one) * (t - one) * (2 * t + one);
            const float wb = t * t * (3 - 2 * t);
            const float wc = (one - t) * (one - t) * t;
            const float wd = (t - one) * t * t;
            result = wa * v[0] + wb * v[1] + wc * v[2] + wd * v[3];
        }
        write_float(a, int32_t(slot.target), result);
        if (slot.time >= slot.duration) slot.active = 0;
    }
}

/* ------------------------------------------------------------------ */
/* Instruction execution                                              */
/* ------------------------------------------------------------------ */

void unsupported(uint16_t op)
{
    if (op < 32) {
        const uint32_t bit = 1u << op;
        if ((s_rt->unsupported & bit) == 0) {
            s_rt->unsupported |= bit;
            ESP_LOGW(TAG, "unsupported ECL op %u", unsigned(op));
        }
    } else {
        ESP_LOGW(TAG, "unsupported ECL op %u (first hit)", unsigned(op));
        s_rt->unsupported |= 0x80000000u;
    }
}

bool jump_to(Ctx &ctx, int32_t target, int32_t time)
{
    if (target < 0 || uint32_t(target) + 12 > s_rt->stage.size ||
        (target & 3) != 0) {
        return false;
    }
    ctx.pc = target;
    ctx.timer = time;
    return true;
}

void exec_motion(Access a, EState &st, const EInsn &ins)
{
    Ctx &ctx = a.ctx;
    const auto f = [&](uint32_t n) { return float_operand(a, ins, n); };
    const auto n = [&](uint32_t x) { return int_operand(a, ins, x); };
    const auto set_duration = [&](int32_t duration) {
        st.move_dur = duration;
        st.move_time = duration;
    };
    const auto set_mode = [&](uint32_t mode) {
        st.flags = (st.flags & ~0x3000u) | (mode << 12);
    };
    const auto aim = [&]() {
        const float dx = s_rt->player_x - st.x;
        const float dy = s_rt->player_y - st.y;
        return (dx == 0 && dy == 0) ? kPi * 0.5f : atan2f(dy, dx);
    };
    const auto setup_velocity = [&](float direction, uint32_t speed_arg, bool mirror) {
        const float s = f(speed_arg);
        const int32_t tx = n(0);
        st.tx = cosf(direction) * s * float(tx);
        st.ty = sinf(direction) * s * float(tx);
        st.ox = st.x;
        st.oy = st.y;
        set_duration(n(0));
        st.flags = (st.flags & ~0x1C000u) | (uint32_t(n(1)) & 7) << 14;
        set_mode(2);
        if (mirror && (st.flags & 0x40000)) st.tx = -st.tx;
    };
    switch (ins.op) {
        case 63:
            st.x = f(0);
            st.y = f(1);
            break;
        case 64: {
            const float dx = f(2) - st.x;
            const float dy = f(3) - st.y;
            st.tx = dx;
            st.ty = dy;
            st.ox = st.x;
            st.oy = st.y;
            set_duration(n(0));
            st.flags = (st.flags & ~0x1C000u) | (uint32_t(n(1)) & 7) << 14;
            set_mode(2);
            st.vx = st.vy = 0;
            if (st.flags & 0x40000) st.tx = -st.tx;
            break;
        }
        case 65:
            st.dir = f(0);
            st.speed = f(1);
            set_mode(1);
            set_duration(0);
            break;
        case 66:
        case 69:
            if (n(0) < 1) {
                const float offset = f(2);
                st.dir = offset + (ins.op == 69 ? aim() : 0.0f);
                st.speed = f(3);
                set_mode(1);
                set_duration(ins.op == 69 ? n(0) : 0);
            } else {
                setup_velocity(f(2), 3, true);
            }
            break;
        case 68:
            st.dir = f(0) + aim();
            st.speed = f(1);
            break;
        case 70:
            st.av = f(0);
            set_mode(1);
            break;
        case 71:
            st.accel = f(0);
            set_mode(1);
            break;
        case 72:
            set_duration(n(0));
            st.ox = f(1);
            st.oy = f(2);
            st.orbit_a = f(3);
            st.orbit_v = f(4);
            st.orbit_r = f(5);
            st.orbit_g = f(6);
            st.orbit_ox = st.ox;
            st.orbit_oy = st.oy;
            set_mode(3);
            break;
        case 73:
            set_duration(n(0));
            st.ox = st.x;
            st.oy = st.y;
            st.orbit_ox = st.ox;
            st.orbit_oy = st.oy;
            st.orbit_a = f(1);
            st.orbit_v = f(2);
            st.orbit_r = 0;
            st.orbit_g = f(3);
            set_mode(3);
            break;
        case 74:
            set_duration(n(0));
            st.orbit_v = f(1);
            st.orbit_g = f(2);
            set_mode(3);
            break;
        case 75:
            for (int i = 0; i < 4; ++i) st.bounds[i] = f(i);
            st.flags |= 0x80000;
            break;
        case 76:
            st.flags &= ~0x80000u;
            break;
        case 67:
        case 178: {
            const float px = s_rt->player_x;
            float direction;
            if (ins.op == 178) {
                if ((rnd() & 3) == 0) {
                    direction = rnd_signed(kPi);
                } else if (st.x <= px) {
                    direction = rnd_range(kPi * 0.5f) - 0.785398f;
                } else {
                    direction = rnd_range(kPi * 0.5f) + 2.356194f;
                }
            } else {
                direction = st.x <= px ? rnd_range(kPi * 0.5f) - 0.785398f
                                       : rnd_range(kPi * 0.5f) + 2.356194f;
                if (st.x < st.bounds[0] + 96.0f) {
                    if (direction > kPi * 0.5f) direction = kPi - direction;
                    else if (direction < -kPi * 0.5f) direction = -kPi - direction;
                }
                if (st.bounds[2] - 96.0f < st.x) {
                    if (direction >= kPi * 0.5f || direction < 0) {
                        if (direction > -kPi * 0.5f && direction <= 0)
                            direction = -kPi - direction;
                    } else {
                        direction = kPi - st.dir;
                    }
                }
            }
            if (st.y < st.bounds[1] + 48.0f && direction < 0) direction = -direction;
            if (st.bounds[3] - 48.0f < st.y && direction > 0) direction = -direction;
            if (n(0) < 1) {
                st.dir = direction;
                st.speed = f(2);
                set_mode(1);
                set_duration(0);
            } else {
                setup_velocity(direction, 2, false);
            }
            break;
        }
        default:
            unsupported(ins.op);
            break;
    }
    (void)ctx;
}

void exec_lifecycle(Access a, EState &st, const EInsn &ins, Game &g)
{
    const auto n = [&](uint32_t x) { return int_operand(a, ins, x); };
    switch (ins.op) {
        case 127: {
            // Original EclLifecycle.cpp case 127: only manages boss_slots and
            // flags bit 0x2; never despawns unrelated non-boss enemies.
            const int32_t slot = n(0);
            if (slot < 0) {
                const int idx = st.boss_id >= 0 ? (st.boss_id & 0xFF) : 0;
                if (idx >= 0 && idx < 8) s_rt->boss_slots[idx] = nullptr;
                for (int k = 0; k < 8; ++k) {
                    if (s_rt->boss_slots[k] == &st) s_rt->boss_slots[k] = nullptr;
                }
                st.boss = 0;
                st.flags &= ~2u;
                g.boss_alive = 0;
            } else if (slot < 8) {
                s_rt->boss_slots[slot] = &st;
                st.boss = 1;
                st.boss_id = int8_t(slot);
                st.flags |= 2;
                st.protect = 0.0f;
                for (int k = 0; k < 8; ++k) {
                    g.spell_segment_start[k] = 0;
                    g.spell_segment_end[k] = 0;
                }
                if (st.enemy_slot >= 0) {
                    Enemy &en = g.enemies[st.enemy_slot];
                    en.boss = 1;
                    int boss_count = 9;
                    en.frames = boss_frames(g, &boss_count);
                    en.frame_count = boss_count;
                    en.hit_r = 26;
                    en.score = 100000;
                }
                g.boss_alive = 1;
                g.boss_name = boss_display_name();
            }
            break;
        }
        case 129:
            st.flags = (st.flags & ~0x700000u) | ((uint32_t(raw_arg(ins, 0)) & 7u) << 20);
            break;
        case 130:
            st.death_sub = int16_t(raw_arg(ins, 0));
            break;
        case 131:
            st.life = n(0);
            st.initial_life = st.life > 0 ? st.life : 1;
            for (int k = 0; k < 8; ++k) {
                g.spell_segment_start[k] = 0;
                g.spell_segment_end[k] = 0;
            }
            break;
        case 132:
            st.lifetime = n(0);
            break;
        case 133: {
            const int idx = n(0);
            if (idx >= 0 && idx < 4) {
                st.thresholds[idx] = n(1);
                st.threshold_subs[idx] = int16_t(n(2));
            }
            break;
        }
        case 134:
            st.lifetime = 0;
            st.timeout = n(0);
            st.timeout_sub = int16_t(n(1));
            st.timeout_timer = 0;
            break;
        case 138:
            break;
        case 160:
            break;
        case 175:
            break;
        case 177:
            break;
        case 182:
            // Satellite rendering: attach to the main animation's position
            // offset (bit 8 of flags2) when the argument is non-zero.
            st.flags2 = (st.flags2 & ~0x100) | ((n(0) & 1) << 8);
            break;
        case 183:
            st.flags = (st.flags & ~0x80000000u) | (uint32_t(n(0)) << 31);
            break;
        default:
            unsupported(ins.op);
            break;
    }
}

void exec_laser(Access a, EState &st, const EInsn &ins, Game &g)
{
    const auto n = [&](uint32_t x) { return int_operand(a, ins, x); };
    const auto f = [&](uint32_t x) { return float_operand(a, ins, x); };
    if (ins.op == 114 || ins.op == 115) {
        if (ins.size < 64) return;
        Laser *l = laser_create(g);
        if (l == nullptr) return;
        l->x = st.x + st.em_ox;
        l->y = st.y + st.em_oy;
        const uint32_t packed = raw_arg(ins, 0);
        l->color = int16_t((packed >> 16) & 0xFFFF);
        l->angle = f(1);
        l->speed = f(2);
        l->start_off = f(3);
        l->end_off = f(4);
        l->length = f(5);
        l->width = f(6);
        l->width2 = l->width;
        l->start = n(7);
        l->duration = n(8);
        l->stop = n(9);
        l->hit_start = n(10);
        l->hit_stop = n(11);
        l->flags = uint16_t(raw_arg(ins, 12));
        if (ins.op == 115) {
            l->angle += atan2f(s_rt->player_y - l->y, s_rt->player_x - l->x);
        }
        l->state = l->start == 0 ? 1 : 0;
        l->timer = 0;
        st.laser_slots[st.laser_slot & 31] = l;
        return;
    }
    if (ins.op == 116) {
        const int32_t slot = n(0);
        if (slot >= 0 && slot < 32) st.laser_slot = slot;
        return;
    }
    if (ins.op == 154) {
        memset(st.laser_slots, 0, sizeof(st.laser_slots));
        return;
    }
    const int32_t slot = n(0);
    if (ins.op == 120) {
        Laser *l = (slot >= 0 && slot < 32) ? st.laser_slots[slot] : nullptr;
        a.ctx.vc[2] = (l != nullptr && l->used) ? 1 : 0;
        return;
    }
    if (slot < 0 || slot >= 32) return;
    Laser *l = st.laser_slots[slot];
    if (l == nullptr || !l->used) return;
    switch (ins.op) {
        case 117: l->angle += f(1); break;
        case 118:
            l->angle = atan2f(s_rt->player_y - l->y, s_rt->player_x - l->x) + f(1);
            break;
        case 119:
            l->x = st.x + f(1);
            l->y = st.y + f(2);
            break;
        case 121:
            if (l->state < 2) {
                l->state = 2;
                l->timer = 0;
                l->width = l->width2;
            }
            break;
        case 167: l->angle = f(1); break;
        case 170: break;
        case 171: l->length = f(1); break;
        case 172:
            l->start_off = f(1);
            l->end_off = f(2);
            break;
        default: break;
    }
}

void exec_control(Access a, EState &st, const EInsn &ins)
{
    const auto n = [&](uint32_t x) { return int_operand(a, ins, x); };
    const auto f = [&](uint32_t x) { return float_operand(a, ins, x); };
    switch (ins.op) {
        case 143: st.item = n(0); break;
        case 144:
            st.point_items = n(0);
            st.power_items = n(1);
            break;
        case 145:
            st.flags = (st.flags & ~0x2000000u) | ((raw_arg(ins, 0) & 1u) << 25);
            break;
        case 149: case 150: break;
        case 151: break;
        case 152:
            st.rank_speed_low = f(0);
            st.rank_speed_high = f(1);
            st.rank_count_low = int16_t(n(2));
            st.rank_count_high = int16_t(n(3));
            st.rank_layers_low = int16_t(n(4));
            st.rank_layers_high = int16_t(n(5));
            break;
        case 153:
            st.timeout_sub = st.death_sub;
            st.lifetime = 0;
            break;
        case 155:
            st.flags = (st.flags & ~0x8000000u) | ((raw_arg(ins, 0) & 1u) << 27);
            break;
        case 156: break;
        case 159: {
            const int layer = n(0) & 0xFF;
            st.draw_layer = uint8_t(layer < 4 ? layer : 0);
            break;
        }
        case 165:
            st.anim[0].rot_z = f(0);
            break;
        case 166: {
            const float angle = f(2);
            const float scale = f(3);
            if (float *py = float_target(a, ins, 1)) *py = sinf(angle) * scale;
            if (float *px = float_target(a, ins, 0)) *px = cosf(angle) * scale;
            break;
        }
        case 169: {
            const bool left = (s_rt->player_x < st.x && 96.0f < st.x) || 288.0f < st.x;
            const float r = rnd_range(kPi * 0.5f);
            const float angle = left ? r + 2.356194f : r - 0.785398f;
            if (float *target = float_target(a, ins, 0)) *target = angle;
            break;
        }
        case 173:
            st.flags = (st.flags & ~0x40000000u) | ((uint32_t(n(0)) & 1u) << 30);
            break;
        default: unsupported(ins.op); break;
    }
}

const char *const kSpellsStage1[] = {
    "FIREFLY SIGN \"COMET ON EARTH\"",
    "WRIGGLE SIGN \"NIGHTBUG TORNADO\"",
    "INSECT SIGN \"FLY OF THE NIGHT\"",
    "LAST SPELL",
};
const char *const kSpellsStage2[] = {
    "NIGHT SIGN \"NIGHT SPARROW\"",
    "SONG SIGN \"LULLABY OF THE BIRDS\"",
    "ILLUSION SIGN \"BLACK FEATHER\"",
    "LAST SPELL",
};

void exec_scene(Access a, EState &st, const EInsn &ins, Game &g)
{
    const auto n = [&](uint32_t x) { return int_operand(a, ins, x); };
    const auto f = [&](uint32_t x) { return float_operand(a, ins, x); };
    switch (ins.op) {
        case 157:
            break;
        case 95: {
            // Clear all enemies (with cancel score) except the caller.
            for (int i = 0; i < kMaxEcl; ++i) {
                EState &other = s_rt->ents[i];
                if (other.used && &other != &st && !(other.flags2 & 0x40u)) {
                    if (other.enemy_slot >= 0) {
                        Enemy &e = g.enemies[other.enemy_slot];
                        if (e.alive) {
                            g.score += 8000;
                            spawn_burst(g, e.x, e.y, rgb(255, 160, 60), 6, 3.0f);
                        }
                    }
                    despawn(g, other);
                }
            }
            break;
        }
        case 124:
            game_emit_se_at(g, n(0), st.x);
            break;
        case 128: {
            const int slot_id = int(&st - &s_rt->ents[0]);
            if (fx_owner_ring_count(g, slot_id) < 24) {
                const float ax = read_f32(raw_arg(ins, 1));
                const float ay = read_f32(raw_arg(ins, 2));
                float px = ax, py = ay;
                const float len = sqrtf(px * px + py * py);
                if (len > 0.001f) { px /= len; py /= len; } else { px = 1.0f; py = 0.0f; }
                const float r_target = read_f32(raw_arg(ins, 4));
                game_spawn_effect(g, 13, 1, 0xff6060d0u, px, py, 0.0f,
                                  st.x, st.y, slot_id, r_target);
            }
            break;
        }
        case 139:
        case 140: {
            const int kind = n(0);
            int count = n(1);
            if (count < 1) count = 1;
            if (count > 32) count = 32;
            if (kind < 0 || kind >= 66) break;
            const int32_t *ct = int_target(a, ins, 2);
            const uint32_t color = uint32_t(ct != nullptr ? *ct : int32_t(raw_arg(ins, 2)));
            const float p3 = ins.op == 140 ? f(3) : 0.0f;
            const float p4 = ins.op == 140 ? f(4) : 0.0f;
            const float p5 = ins.op == 140 ? f(5) : 0.0f;
            game_spawn_effect(g, kind, count, color, p3, p4, p5, st.x, st.y, -1, 0.0f);
            break;
        }
        case 141: {
            const int type = n(0);
            if (type >= 0 && type <= 8) {
                spawn_item(g, screen_x(st.x), screen_y(st.y), type);
            }
            break;
        }
        case 142:
        case 168: {
            const int count = n(0);
            for (int i = 0; i < count; ++i) {
                const float px = st.x + rnd_unit() * 128.0f - 64.0f;
                const float py = st.y + rnd_unit() * 128.0f - 64.0f;
                const int type = (ins.op == 168 || g.player.power >= 128)
                                     ? 1 : (i ? 0 : 2);
                spawn_item(g, screen_x(px), screen_y(py), type);
            }
            break;
        }
        case 146:
            st.lifetime += n(0);
            break;
        case 147:
            s_rt->stage_interrupt = n(0);
            s_rt->bg_interrupt_count++;
            break;
        case 148:
            g.boss_lives_display = n(0) > 0 ? n(0) : 0;
            st.lifetime += 1800;
            break;
        case 158: {
            const int idx = n(0);
            if (idx >= 0 && idx < 8) {
                g.spell_segment_start[idx] = n(1);
                g.spell_segment_end[idx] = n(2);
                g.spell_segment_color[idx] = uint32_t(n(3));
            }
            break;
        }
        case 161:
            if (f(0) > 0) clear_enemy_bullets(g, true);
            break;
        case 162:
            clear_enemy_bullets(g, true);
            break;
        case 163:
            s_rt->timeline_parameter = n(0);
            break;
        case 164: {
            const int mode = n(0);
            g.spell_flags = (g.spell_flags & ~64u) | ((uint32_t(mode) & 1u) << 6);
            if (mode == 0) {
                s_rt->spell_ring_x = f(1);
                s_rt->spell_ring_y = f(2);
                s_rt->spell_ring_fixed = true;
            }
            break;
        }
        case 174:
            st.base_fx = (st.flags & 0x800u) ? 2 : 1;
            break;
        case 176: {
            g.game_flags = (g.game_flags & ~0x2180u) | 0x80u;
            bool special = false;
            if ((g.game_flags & 0x4000u) != 0) {
                const int cs = s_rt->current_spell;
                special = (cs >= 143 && cs <= 146) || (cs >= 171 && cs <= 190);
            } else {
                special = (variant_stage_route(g.stage_variant) == 6 ||
                           variant_stage_route(g.stage_variant) == 7);
            }
            if (special) g.game_flags |= 0x2000u;
            st.flags |= 0x40000000u;
            break;
        }
        case 179:
            g.clock_alpha = 255;
            break;
        case 180:
            g.clock_alpha = 0;
            break;
        case 181:
            if (g.clock_time < 12) {
                game_emit_se(g, 45, 0);
                g.clock_time++;
                g.clock_ding_timer = 24;
                g.clock_alpha = 255;
            }
            break;
        case 184:
            g.spell_flags = (g.spell_flags & ~2048u) | ((uint32_t(n(0)) & 1u) << 11);
            break;
        default:
            unsupported(ins.op);
            break;
    }
}

void exec_emitter(Access a, EState &st, const EInsn &ins, Game &g)
{
    const auto n = [&](uint32_t x) { return int_operand(a, ins, x); };
    const auto f = [&](uint32_t x) { return float_operand(a, ins, x); };
    if (ins.op >= 96 && ins.op <= 104) {
        st.repeat = ins;
        st.repeat_valid = true;
        emit_bullets(g, st, ins);
        return;
    }
    switch (ins.op) {
        case 105:
        case 106:
            st.emitter_period = n(0);
            st.emitter_time = 0;
            break;
        case 107:
            st.flags |= 0x20000;
            break;
        case 108:
            st.flags &= ~0x20000u;
            break;
        case 109:
            emit_bullets(g, st, ins);
            break;
        case 110:
            st.em_ox = f(0);
            st.em_oy = f(1);
            break;
        case 111: {
            const int slot = n(0);
            if (slot >= 0 && slot < kMaxExtras) {
                Extra &ex = st.extras[slot];
                ex.flags = uint32_t(n(1));
                ex.mode = n(2);
                ex.ia = n(3);
                ex.ib = n(4);
                ex.fa = f(5);
                ex.fb = f(6);
                st.chain_dirty = true;
            } else {
                unsupported(ins.op);
            }
            break;
        }
        case 112:
            clear_enemy_bullets(g, true);
            break;
        case 113: {
            const int s0 = n(0), s1 = n(1);
            if (s0 < 0) st.em_flags &= ~0x200u;
            else {
                st.em_sound = s0;
                st.em_flags |= 0x200u;
            }
            st.transform_sound = s1;
            break;
        }
        default:
            unsupported(ins.op);
            break;
    }
}

/* Interrupts and boss communication are approximated: the boss scripts use
 * them for phase transitions, which we drive from life thresholds instead. */
void call_sub_preserve(Ctx &ctx, int sub)
{
    if (sub < 0 || sub >= s_rt->stage.sub_count || ctx.depth >= 8) return;
    SavedCtx &saved = ctx.stack[ctx.depth++];
    saved.pc = ctx.pc;
    saved.sub = ctx.sub;
    saved.timer = ctx.timer;
    saved.wait = ctx.wait;
    memcpy(saved.vi, ctx.vi, sizeof(ctx.vi));
    memcpy(saved.vc, ctx.vc, sizeof(ctx.vc));
    memcpy(saved.via, ctx.via, sizeof(ctx.via));
    memcpy(saved.vf, ctx.vf, sizeof(ctx.vf));
    memcpy(saved.vfa, ctx.vfa, sizeof(ctx.vfa));
    memcpy(saved.ve, ctx.ve, sizeof(ctx.ve));
    memcpy(saved.interp, ctx.interp, sizeof(ctx.interp));
    start_sub(ctx, sub);
    for (int k = 0; k < 4; ++k) {
        ctx.via[k] = s_rt->int_args[k];
        ctx.vfa[k] = s_rt->flt_args[k];
    }
}

void exec_boss(Access a, EState &st, const EInsn &ins)
{
    switch (ins.op) {
        case 86: {
            const int32_t slot = int_operand(a, ins, 2);
            EState *boss = (slot >= 0 && slot < 8) ? s_rt->boss_slots[slot] : nullptr;
            int32_t value = int32_t(raw_arg(ins, 1));
            if (is_var(ins, 1) && boss != nullptr) {
                Access ba{boss->ctx, *boss};
                value = read_int(ba, value);
            }
            if (int32_t *p = int_target(a, ins, 0)) *p = value;
            break;
        }
        case 87: {
            const int32_t slot = int_operand(a, ins, 2);
            EState *boss = (slot >= 0 && slot < 8) ? s_rt->boss_slots[slot] : nullptr;
            if (boss != nullptr) {
                float value = read_f32(raw_arg(ins, 1));
                if (is_var(ins, 1)) {
                    Access ba{boss->ctx, *boss};
                    value = read_float(ba, int32_t(value));
                }
                if (float *p = float_target(a, ins, 0)) *p = value;
            }
            break;
        }
        case 88: {
            // Call a subroutine inside the selected boss ECL context.
            const int slot = int_operand(a, ins, 0);
            EState *boss = (slot >= 0 && slot < 8) ? s_rt->boss_slots[slot] : nullptr;
            if (boss != nullptr && boss->used) {
                call_sub_preserve(boss->ctx, int_operand(a, ins, 1));
            }
            break;
        }
        case 89: {
            const int slot = int_operand(a, ins, 0);
            EState *boss = (slot >= 0 && slot < 8) ? s_rt->boss_slots[slot] : nullptr;
            if (boss != nullptr && boss->used) {
                boss->ctx.pending_interrupt = int16_t(int_operand(a, ins, 1));
            }
            break;
        }
        case 125:
            a.ctx.pending_interrupt = int16_t(int_operand(a, ins, 0));
            break;
        case 126: {
            const int sub = int_operand(a, ins, 0);
            const int index = int_operand(a, ins, 1);
            if (index >= 0 && index < 32) a.ctx.interrupt_subs[index] = int16_t(sub);
            break;
        }
        case 135: {
            // Asynchronous script slots 0..3.
            if (ins.size < 20) break;
            const int slot = int_operand(a, ins, 0);
            if (slot < 0 || slot >= 4) break;
            const int old = st.async_slot[slot];
            if (old >= 0) {
                s_rt->async_pool[old].used = false;
                st.async_slot[slot] = -1;
            }
            const int sub = int16_t(int_operand(a, ins, 1));
            if (sub >= 0 && sub < s_rt->stage.sub_count) {
                for (int i = 0; i < kMaxAsync; ++i) {
                    if (s_rt->async_pool[i].used) continue;
                    AsyncCtx &ac = s_rt->async_pool[i];
                    ac.used = true;
                    ac.owner = int16_t(&st - &s_rt->ents[0]);
                    memcpy(ac.ctx.vi, st.ctx.vi, sizeof(ac.ctx.vi));
                    memcpy(ac.ctx.vc, st.ctx.vc, sizeof(ac.ctx.vc));
                    memcpy(ac.ctx.via, st.ctx.via, sizeof(ac.ctx.via));
                    memcpy(ac.ctx.vf, st.ctx.vf, sizeof(ac.ctx.vf));
                    memcpy(ac.ctx.vfa, st.ctx.vfa, sizeof(ac.ctx.vfa));
                    memcpy(ac.ctx.ve, st.ctx.ve, sizeof(ac.ctx.ve));
                    ac.ctx = Ctx{};
                    start_sub(ac.ctx, sub);
                    memcpy(ac.ctx.vi, a.ctx.vi, sizeof(ac.ctx.vi));
                    memcpy(ac.ctx.vc, a.ctx.vc, sizeof(ac.ctx.vc));
                    memcpy(ac.ctx.via, a.ctx.via, sizeof(ac.ctx.via));
                    memcpy(ac.ctx.vf, a.ctx.vf, sizeof(ac.ctx.vf));
                    memcpy(ac.ctx.vfa, a.ctx.vfa, sizeof(ac.ctx.vfa));
                    memcpy(ac.ctx.ve, a.ctx.ve, sizeof(ac.ctx.ve));
                    st.async_slot[slot] = int16_t(i);
                    break;
                }
            }
            break;
        }
        default:
            unsupported(ins.op);
            break;
    }
    (void)st;
}

void exec_anim(Access a, EState &st, const EInsn &ins)
{
    const auto n = [&](uint32_t x) { return int_operand(a, ins, x); };
    const auto load = [&](int slot, int file_flag, int script) {
        if (slot < 0 || slot > 2) return;
        AnmFile *f = nullptr;
        if (file_flag) {
            f = s_rt->stage_anm != nullptr
                    ? const_cast<AnmFile *>(s_rt->stage_anm)
                    : nullptr;
            if (f == nullptr && s_rt->anm[0].base != nullptr) f = &s_rt->anm[0];
        } else if (s_rt->anm[0].base != nullptr) {
            f = &s_rt->anm[0];
        }
        if (f == nullptr) return;
        if (script < 0) {
            st.anim[slot].script_index = -1;
            return;
        }
        anm_start(f, st.anim[slot], script);
    };
    switch (ins.op) {
        case 54:  // animation slot 0 from enemy.anm
            load(0, 0, n(0));
            st.flags2 &= ~4;
            break;
        case 58:  // animation slot 0 from the stage sheet
            load(0, 1, n(0));
            st.flags2 |= 4;
            break;
        case 55:
        case 59: {  // pose set: six consecutive scripts from [base]
            const int base = n(0);
            for (int i = 0; i < 6; ++i) st.poses[i] = int16_t(base + i);
            st.pose_direction = -1;
            if (ins.op == 59) st.flags2 |= 4;
            else st.flags2 &= ~4;
            break;
        }
        case 56:
        case 60: {  // pose set: six explicit scripts
            for (int i = 0; i < 6; ++i) st.poses[i] = int16_t(n(uint32_t(i)));
            st.pose_direction = -1;
            if (ins.op == 60) st.flags2 |= 4;
            else st.flags2 &= ~4;
            break;
        }
        case 57:
        case 61: {  // satellite animation (slot 1/2)
            if (ins.op == 61) st.flags2 |= 4;
            const int slot = n(0);
            const int script = n(1);
            if (slot >= 0 && slot <= 1) {
                if (script >= 0) load(slot + 1, (st.flags2 & 4) ? 1 : 0, script);
                else st.anim[slot + 1].script_index = -1;
            }
            if (ins.op == 61) st.flags2 |= 4;
            else st.flags2 &= ~4;
            break;
        }
        case 62:  // slot 0 from poses[5] using the current sheet
            load(0, (st.flags2 & 4) ? 1 : 0, st.poses[5]);
            st.flags2 |= 4;
            break;
        default:
            break;
    }
    st.anim_timer = 0;
}

void anm_load_slot0(EState &st, int file_flag, int script)
{
    AnmFile *f = nullptr;
    if (file_flag) {
        f = s_rt->stage_anm != nullptr ? const_cast<AnmFile *>(s_rt->stage_anm) : nullptr;
        if (f == nullptr && s_rt->anm[0].base != nullptr) f = &s_rt->anm[0];
    } else if (s_rt->anm[0].base != nullptr) {
        f = &s_rt->anm[0];
    }
    if (f == nullptr) return;
    if (script < 0) {
        st.anim[0].script_index = -1;
        return;
    }
    anm_start(f, st.anim[0], script);
}

// ECL animation update_pose: switch the main animation between the idle,
// left-facing and right-facing pose scripts depending on horizontal velocity.
void update_enemy_pose(EState &st)
{
    if (st.life <= 0 || st.poses[3] < 0) return;
    int direction = 0;
    const bool mirror = (st.flags & 0x40000) != 0;
    if (st.vx < -0.01f) direction = mirror ? 2 : 1;
    else if (st.vx > 0.01f) direction = mirror ? 1 : 2;
    if (direction == st.pose_direction) return;
    const int script = direction == 1 ? st.poses[3]
                     : direction == 2 ? st.poses[4]
                     : st.pose_direction == -1 ? st.poses[0]
                     : st.pose_direction == 1 ? st.poses[1] : st.poses[2];
    anm_load_slot0(st, (st.flags2 & 4) ? 1 : 0, script);
    st.pose_direction = int8_t(direction);
}

void update_enemy_animations(EState &st)
{
    AnmVm &main_vm = st.anim[0];
    if (main_vm.pc != nullptr) {
        if (anm_step(main_vm)) main_vm.script_index = -1;
    }
    for (int slot = 1; slot < 3; ++slot) {
        AnmVm &vm = st.anim[slot];
        if (vm.script_index < 0) continue;
        if (anm_step(vm)) vm.script_index = -1;
    }
}

static bool s_face_streamed[44] = {};
bool parse_face_blob_into(AnmFile &f, const uint8_t *payload, size_t span)
{
    if (payload == nullptr || span < 8) return false;
    f.sprite_count = uint16_t(payload[0] | (payload[1] << 8));
    f.script_count = uint16_t(payload[2] | (payload[3] << 8));
    f.base = payload;
    f.offsets = reinterpret_cast<const uint32_t *>(payload + 4);
    const size_t table_at = 4 + size_t(f.script_count) * 4;
    if (f.sprite_count == 0 || table_at + size_t(f.sprite_count) * 12 > span) {
        f = AnmFile{};
        return false;
    }
    Sprite *table = static_cast<Sprite *>(heap_caps_calloc(
        f.sprite_count, sizeof(Sprite), MALLOC_CAP_SPIRAM));
    if (table == nullptr) {
        f = AnmFile{};
        return false;
    }
    for (int n = 0; n < int(f.sprite_count); ++n) {
        const uint8_t *row = payload + table_at + size_t(n) * 12;
        uint16_t sw = uint16_t(row[0] | (row[1] << 8));
        uint16_t sh = uint16_t(row[2] | (row[3] << 8));
        const uint32_t poff = uint32_t(row[4]) | (uint32_t(row[5]) << 8) |
                              (uint32_t(row[6]) << 16) | (uint32_t(row[7]) << 24);
        const uint32_t moff = uint32_t(row[8]) | (uint32_t(row[9]) << 8) |
                              (uint32_t(row[10]) << 16) | (uint32_t(row[11]) << 24);
        if (size_t(poff) + size_t(sw) * sh * 2 > span ||
            size_t(moff) + size_t(((sw + 7) >> 3)) * sh > span) {
            sw = 0;
            sh = 0;
        }
        table[n].pix = sw != 0 ? reinterpret_cast<const uint16_t *>(payload + poff) : nullptr;
        table[n].mbits = sw != 0 ? payload + moff : nullptr;
        table[n].w = sw;
        table[n].h = sh;
    }
    f.sprites = table;
    return true;
}


const AnmFile *face_anm_by_key(const char *key)
{
    if (s_rt == nullptr || key == nullptr) return nullptr;
    static const char *const kFaces[19] = {
        "f_rm", "f_yk", "f_mr", "f_al", "f_sk", "f_rs", "f_ym", "f_yy",
        "f_s01", "f_s02", "f_s03", "f_s4a", "f_s4b", "f_s05", "f_s05b",
        "f_s06", "f_s07", "f_s08m", "f_s08",
    };
    for (int i = 0; i < 19; ++i) {
        if (strcmp(kFaces[i], key) == 0) {
            AnmFile &f = s_rt->anm[25 + i];
            if (f.base == nullptr && !s_face_streamed[25 + i]) {
                char bname[24];
                snprintf(bname, sizeof(bname), "fce_%s", key);
                size_t span = 0;
                uint8_t *blob = game_stream_blob(bname, span);
                if (blob != nullptr && span >= 8) {
                    AnmFile tmp;
                    if (parse_face_blob_into(tmp, blob, span)) {
                        f = tmp;
                        s_face_streamed[25 + i] = true;
                    }
                }
            }
            return f.base != nullptr ? &f : nullptr;
        }
    }
    return nullptr;
}

const AnmFile *stage_anm_for(int variant)
{
    if (s_rt == nullptr) return nullptr;
    int idx = -1;
    const int route = variant_stage_route(variant);
    if (route >= 0) {
        // route 0..8 = 1,2,3,4A,4B,5,6A,6B,EX -> sheets s1,s2,s3,s4a,s4b,s5,s6,s7,s8
        idx = route + 1;
    } else if (variant_is_last_word(variant)) {
        // Last Word sheets in kAnmKeys order: al, rm, sk, ym, yy, yk
        idx = 10 + (variant - 21);
    }
    if (idx < 0 || idx >= 16) return nullptr;
    return s_rt->anm[idx].base != nullptr ? &s_rt->anm[idx] : nullptr;
}

// Title card sheet for a main stage route (practice / Last Word have none).
const AnmFile *card_anm_for(int variant)
{
    if (s_rt == nullptr) return nullptr;
    if (variant_is_practice(variant) || variant_is_last_word(variant)) return nullptr;
    const int route = variant_stage_route(variant);
    if (route < 0) return nullptr;
    const int card_idx = 16 + route;   // t1,t2,t3,t4a,t4b,t5,t6,t7,t8
    return s_rt->anm[card_idx].base != nullptr ? &s_rt->anm[card_idx] : nullptr;
}

void exec_native(Access a, EState &st, const EInsn &ins, Game &g);

void spell_end(Game &g)
{
    if (!g.spell_active) {
        g.spell_name = nullptr;
        g.spell_timer = 0;
        g.spell_flags &= ~1u;
        return;
    }
    const bool captured = (g.spell_flags & 4u) != 0 && (g.spell_flags & 8u) == 0;
    g.spell_active = 0;
    g.spell_result_kind = captured ? 1 : 2;
    g.spell_result_timer = captured ? 90 : 70;
    if (captured) {
        g.score += g.spell_bonus_cur;
        const int threshold = g.spell_initial_timeout - g.spell_initial_timeout / 7;
        const int remaining = g.spell_timeout;
        int items;
        if (g.spell_time700) {
            items = 700;
        } else if (remaining >= threshold) {
            items = 1000;
        } else if (remaining < 180) {
            items = 100;
        } else {
            const int divisor = threshold - 180;
            items = divisor != 0 ? 100 + (remaining - 180) * 900 / divisor : 100;
        }
        game_add_time_orbs(g, items);
        g.captured_spells++;
        s_rt->captured_spells = g.captured_spells;
        if (g.spell_number >= 0 && g.spell_number < 222) {
            g.spell_captures[g.spell_number] = 1;
            save_note_spell_capture(g.spell_number, int(remaining));
            save_note_lw_clear(g.spell_number, game_save_diff_index(g));
        }
        g.spell_flags |= 0x200u;
        if ((g.game_flags & 0x180u) != 0) {
            g.game_flags = (g.game_flags & ~0x80u) | 0x100u;
        }
    } else {
        g.spell_flags &= ~0x200u;
        if ((g.game_flags & 0x180u) != 0) g.game_flags &= ~0x180u;
    }
    g.spell_flags &= ~(1u | 2048u);
    if (s_rt->boss_slots[0] != nullptr) s_rt->boss_slots[0]->flags &= ~0x8000000u;
    g.spell_name = nullptr;
    g.spell_timer = 0;
    g.spell_timeout = 0;
    g.spell_captured = 0;
    g.spell_banner_hidden = false;
    g.blindness_color = 0;
}

void spell_tick(Game &g)
{
    if (g.spell_result_timer > 0) g.spell_result_timer--;
    if (!g.spell_active) return;
    EState *boss = s_rt->boss_slots[0] != nullptr ? s_rt->boss_slots[0]
                 : (s_rt->boss_slots[1] != nullptr ? s_rt->boss_slots[1] : nullptr);
    if (boss != nullptr && boss->timeout > 0) {
        g.spell_timeout = boss->timeout > boss->lifetime ? boss->timeout - boss->lifetime : 0;
    }
    const bool no_decay = (g.spell_flags & 0x800u) != 0 ||
                          (boss != nullptr && (boss->flags & 0x8000000u) != 0);
    if (!no_decay && g.spell_bonus_decay != 0 && g.spell_bonus_cur > 0) {
        const uint32_t step = g.spell_bonus_decay / 60;
        g.spell_bonus_cur = g.spell_bonus_cur > step ? g.spell_bonus_cur - step : 0;
        g.spell_bonus_cur -= g.spell_bonus_cur % 10;
    }
    g.spell_timer = g.spell_timeout;
    if (g.spell_timeout <= 0 && (boss == nullptr || boss->timeout <= 0)) {
        if (!(g.spell_flags & 8u)) {
            g.spell_flags = (g.spell_flags & ~4u) | 8u;
            g.spell_captured = 0;
        }
    }
}

bool exec_one(Game &g, EState &st, const EInsn &ins, Ctx &ctx)
{
    Access a{ctx, st};
    const auto n = [&](uint32_t x) { return int_operand(a, ins, x); };
    const auto f = [&](uint32_t x) { return float_operand(a, ins, x); };
    switch (ins.op) {
        case 0:
        case 3:
            return true;
        case 1:
            ctx.finished = true;
            return true;
        case 2:
            ctx.wait = n(0);
            return true;
        case 4:
            jump_to(ctx, ins.offset + int32_t(raw_arg(ins, 1)),
                    int32_t(raw_arg(ins, 0)));
            return false;
        case 5: {
            int32_t *counter = int_target(a, ins, 2);
            if (counter == nullptr) return true;
            *counter -= 1;
            if (*counter > 0) {
                jump_to(ctx, ins.offset + int32_t(raw_arg(ins, 1)),
                        int32_t(raw_arg(ins, 0)));
                return false;
            }
            return true;
        }
        case 6: {
            if (int32_t *p = int_target(a, ins, 0)) *p = n(1);
            return true;
        }
        case 7: {
            if (float *p = float_target(a, ins, 0)) *p = f(1);
            return true;
        }
        case 8: {
            if (int32_t *p = int_target(a, ins, 0)) *p = (rnd() & 1) ? n(1) : -n(1);
            return true;
        }
        case 9: {
            if (float *p = float_target(a, ins, 0)) *p = (rnd() & 1) ? f(1) : -f(1);
            return true;
        }
        case 10: if (int32_t *p = int_target(a, ins, 0)) *p += n(1); return true;
        case 11: if (int32_t *p = int_target(a, ins, 0)) *p -= n(1); return true;
        case 12: if (int32_t *p = int_target(a, ins, 0)) *p *= n(1); return true;
        case 13: if (int32_t *p = int_target(a, ins, 0)) { int32_t d = n(1); if (d) *p /= d; } return true;
        case 14: if (int32_t *p = int_target(a, ins, 0)) { int32_t d = n(1); if (d) *p %= d; } return true;
        case 15: if (float *p = float_target(a, ins, 0)) *p += f(1); return true;
        case 16: if (float *p = float_target(a, ins, 0)) *p -= f(1); return true;
        case 17: if (float *p = float_target(a, ins, 0)) *p *= f(1); return true;
        case 18: if (float *p = float_target(a, ins, 0)) { float d = f(1); if (d != 0) *p /= d; } return true;
        case 19: if (float *p = float_target(a, ins, 0)) { float d = f(1); if (d != 0) *p = fmodf(*p, d); } return true;
        case 20: if (int32_t *p = int_target(a, ins, 0)) *p = n(1) + n(2); return true;
        case 21: if (int32_t *p = int_target(a, ins, 0)) *p = n(1) - n(2); return true;
        case 22: if (int32_t *p = int_target(a, ins, 0)) *p = n(1) * n(2); return true;
        case 23: { int32_t *p = int_target(a, ins, 0); int32_t d = n(2); if (p) *p = d ? n(1) / d : 0; return true; }
        case 24: { int32_t *p = int_target(a, ins, 0); int32_t d = n(2); if (p) *p = d ? n(1) % d : 0; return true; }
        case 25: if (float *p = float_target(a, ins, 0)) *p = f(1) + f(2); return true;
        case 26: if (float *p = float_target(a, ins, 0)) *p = f(1) - f(2); return true;
        case 27: if (float *p = float_target(a, ins, 0)) *p = f(1) * f(2); return true;
        case 28: if (float *p = float_target(a, ins, 0)) *p = f(1) / f(2); return true;
        case 29: if (float *p = float_target(a, ins, 0)) *p = fmodf(f(1), f(2)); return true;
        case 30: if (int32_t *p = int_target(a, ins, 0)) *p += 1; return true;
        case 31: if (int32_t *p = int_target(a, ins, 0)) *p -= 1; return true;
        case 32: if (float *p = float_target(a, ins, 0)) *p = sinf(f(1)); return true;
        case 33: if (float *p = float_target(a, ins, 0)) *p = cosf(f(1)); return true;
        case 34: {
            const float y = f(3) - f(2);
            const float x = f(2) - f(1);
            (void)x;
            (void)y;
            if (float *p = float_target(a, ins, 0)) *p = atan2f(f(4) - f(2), f(3) - f(1));
            return true;
        }
        case 35: {
            if (float *p = float_target(a, ins, 0)) *p = (f(1) - f(2)) * f(3) + f(2);
            return true;
        }
        case 36: {
            const float target = read_f32(raw_arg(ins, 0));
            for (Interp &slot : ctx.interp) {
                if (!slot.active || slot.target == target) {
                    slot.active = 1;
                    slot.time = 0;
                    slot.target = target;
                    slot.duration = n(1);
                    slot.curve = n(2);
                    slot.easing = n(3);
                    for (int k = 0; k < 4; ++k) slot.values[k] = f(uint32_t(4 + k));
                    break;
                }
            }
            return true;
        }
        case 37:
            if (float *t = float_target(a, ins, 0)) *t = wrap_pi(f(0));
            return true;
        case 38: {
            const float angle = f(2);
            const float radius = f(3);
            if (float *x = float_target(a, ins, 0)) *x = cosf(angle) * radius;
            if (float *y = float_target(a, ins, 1)) *y = sinf(angle) * radius;
            return true;
        }
        case 39: {
            const float dx = f(1) - f(3);
            const float dy = f(2) - f(4);
            if (float *p = float_target(a, ins, 0)) *p = sqrtf(dx * dx + dy * dy);
            return true;
        }
        case 40: case 41: case 42: case 43: case 44: case 45:
        case 46: case 47: case 48: case 49: case 50: case 51: {
            bool cond = false;
            if (ins.op & 1) {
                const float x = f(0), y = f(1);
                switch (ins.op) {
                    case 41: cond = x == y; break;
                    case 43: cond = x != y; break;
                    case 45: cond = x < y; break;
                    case 47: cond = x <= y; break;
                    case 49: cond = x > y; break;
                    case 51: cond = x >= y; break;
                    default: break;
                }
            } else {
                const int32_t x = n(0), y = n(1);
                switch (ins.op) {
                    case 40: cond = x == y; break;
                    case 42: cond = x != y; break;
                    case 44: cond = x < y; break;
                    case 46: cond = x <= y; break;
                    case 48: cond = x > y; break;
                    case 50: cond = x >= y; break;
                    default: break;
                }
            }
            if (cond) {
                jump_to(ctx, ins.offset + int32_t(raw_arg(ins, 3)),
                        int32_t(raw_arg(ins, 2)));
                return false;
            }
            return true;
        }
        case 52: {
            const int sub = int32_t(raw_arg(ins, 0));
            if (sub < 0 || sub >= s_rt->stage.sub_count || ctx.depth >= 8) return true;
            SavedCtx &saved = ctx.stack[ctx.depth++];
            saved.pc = ctx.pc;
            saved.sub = ctx.sub;
            saved.timer = ctx.timer;
            saved.wait = ctx.wait;
            memcpy(saved.vi, ctx.vi, sizeof(ctx.vi));
            memcpy(saved.vc, ctx.vc, sizeof(ctx.vc));
            memcpy(saved.via, ctx.via, sizeof(ctx.via));
            memcpy(saved.vf, ctx.vf, sizeof(ctx.vf));
            memcpy(saved.vfa, ctx.vfa, sizeof(ctx.vfa));
            memcpy(saved.ve, ctx.ve, sizeof(ctx.ve));
            memcpy(saved.interp, ctx.interp, sizeof(ctx.interp));
            start_sub(ctx, sub);
            for (int k = 0; k < 4; ++k) {
                ctx.via[k] = s_rt->int_args[k];
                ctx.vfa[k] = s_rt->flt_args[k];
            }
            return false;
        }
        case 53: {
            if (ctx.depth == 0) {
                ctx.finished = true;
                return true;
            }
            SavedCtx &saved = ctx.stack[--ctx.depth];
            const int32_t resume = ctx.pc;
            ctx.pc = saved.pc;
            ctx.sub = saved.sub;
            ctx.timer = saved.timer;
            ctx.wait = saved.wait;
            memcpy(ctx.vi, saved.vi, sizeof(ctx.vi));
            memcpy(ctx.vc, saved.vc, sizeof(ctx.vc));
            memcpy(ctx.via, saved.via, sizeof(ctx.via));
            memcpy(ctx.vf, saved.vf, sizeof(ctx.vf));
            memcpy(ctx.vfa, saved.vfa, sizeof(ctx.vfa));
            memcpy(ctx.ve, saved.ve, sizeof(ctx.ve));
            memcpy(ctx.interp, saved.interp, sizeof(ctx.interp));
            ctx.pc = resume;
            return false;
        }
        case 54: case 55: case 56: case 57: case 58: case 59:
        case 60: case 61: case 62:
            exec_anim(a, st, ins);
            return true;
        case 63: case 64: case 65: case 66: case 67: case 68:
        case 69: case 70: case 71: case 72: case 73: case 74:
        case 75: case 76: case 178:
            exec_motion(a, st, ins);
            return true;
        case 77:
            st.hitbox_x = f(0);
            st.hitbox_y = f(1);
            if (st.enemy_slot >= 0) {
                Enemy &en = g.enemies[st.enemy_slot];
                int32_t r = int32_t(st.hitbox_x * kScale);
                if (r < 8) r = 8;
                en.hit_r = uint8_t(r > 60 ? 60 : r);
            }
            return true;
        case 78:
            return true;
        case 82: {
            const float r = f(0);
            st.protect = r * r;
            return true;
        }
        case 79: {
            const uint32_t v = uint32_t(n(0));
            uint32_t fl = st.flags & ~0x1000005cu;
            fl |= (v & 1u) ? 0u : 0x40u;
            fl |= (v & 2u) ? 0u : 4u;
            fl |= (v & 4u) ? 0u : 8u;
            fl |= (v & 8u) ? 0x10u : 0u;
            fl |= (v & 16u) ? 0x10000000u : 0u;
            st.flags = fl;
            st.flags2 = (st.flags2 & ~0x40u) | ((v & 32u) ? 0x40u : 0u);
            return true;
        }
        case 80:
        case 81: {
            const uint32_t v = uint32_t(n(0));
            const bool en = (ins.op == 80);
            auto set_bit = [](auto &word, uint32_t mask, bool on) {
                if (on) word |= mask; else word &= ~mask;
            };
            if (v & 1u) set_bit(st.flags, 0x40u, !en);
            if (v & 2u) set_bit(st.flags, 4u, !en);
            if (v & 4u) set_bit(st.flags, 8u, !en);
            if (v & 8u) set_bit(st.flags, 0x10u, en);
            if (v & 16u) set_bit(st.flags, 0x10000000u, en);
            if (v & 32u) set_bit(st.flags2, 0x40u, en);
            return true;
        }
        case 83:
            st.flags2 = (st.flags2 & ~2u) | ((uint32_t(n(0)) & 1u) << 1);
            return true;
        case 86: case 87: case 88: case 89:
        case 125: case 126: case 135:
            exec_boss(a, st, ins);
            return true;
        case 90: case 91: case 92: case 93: case 94: {
            const bool familiar = ins.op <= 92;
            const int sub = int32_t(raw_arg(ins, 0));
            float x, y;
            const float base_x = f(1);
            const float base_y = f(2);
            if (ins.op == 91 || ins.op == 92) {
                x = st.x + base_x;
                y = st.y + base_y;
            } else {
                x = base_x;
                y = base_y;
            }
            const int life = n(familiar ? 3 : 4);
            const int item = n(familiar ? 4 : 5);
            const int score = n(familiar ? 5 : 6);
            EState *child = alloc_state();
            if (child != nullptr) {
                memcpy(child->ctx.vi, st.ctx.vi, sizeof(child->ctx.vi));
                memcpy(child->ctx.vc, st.ctx.vc, sizeof(child->ctx.vc));
                memcpy(child->ctx.via, st.ctx.via, sizeof(child->ctx.via));
                memcpy(child->ctx.vf, st.ctx.vf, sizeof(child->ctx.vf));
                memcpy(child->ctx.vfa, st.ctx.vfa, sizeof(child->ctx.vfa));
                memcpy(child->ctx.ve, st.ctx.ve, sizeof(child->ctx.ve));
                spawn_ecl_enemy(g, *child, sub, x, y, life, item, score);
                child->parent = int16_t(&st - &s_rt->ents[0]);
                child->flags |= 0x100u;
                child->flags = (child->flags & ~0x800u) | (uint32_t(s_rt->youkai) << 11);
                child->draw_layer = s_rt->youkai ? 0 : 2;
                child->flags &= ~4u;
                child->flags2 = (child->flags2 & ~2u) | (uint32_t(s_rt->youkai) << 1);
                if (ins.op == 92) child->flags |= 0x200u;
            }
            return true;
        }
        case 96: case 97: case 98: case 99: case 100: case 101:
        case 102: case 103: case 104:
        case 105: case 106: case 107: case 108: case 109:
        case 110: case 111: case 112: case 113:
            exec_emitter(a, st, ins, g);
            return true;
        case 122: {
            // Original spell declaration: 12-byte header followed by
            // i16 portrait, u16 number, u32 bonus, then XOR-encrypted names.
            uint16_t number = 0;
            int16_t portrait = 0;
            uint32_t bonus = 0;
            if (ins.size >= 0xf4) {
                const uint8_t *p = reinterpret_cast<const uint8_t *>(&ins.args[0]);
                memcpy(&portrait, p, 2);
                memcpy(&number, p + 2, 2);
                memcpy(&bonus, p + 4, 4);
                char name[48];
                for (int i = 0; i < 48; ++i) name[i] = char(p[8 + i] ^ 0xaa);
                name[47] = '\0';
                s_rt->current_spell = int32_t(number);
                g.spell_number = int32_t(number);
                g.spell_name_sjis = p + 8;
                const char *utf8 = spell_card_name(number);
                if (utf8 != nullptr && utf8[0] != '\0') {
                    g.spell_name = utf8;
                } else {
                    const char *const *table = s_rt->stage_id == 2
                        ? kSpellsStage2 : kSpellsStage1;
                    if (g.spell_index < 0 || g.spell_index >= 4) g.spell_index = 0;
                    g.spell_name = table[g.spell_index++];
                }
                const char *owner = spell_card_owner(number);
                if (owner != nullptr && owner[0] != '\0') g.boss_name = owner;
                g.spell_bonus = bonus;
                g.spell_portrait = portrait & 0xFF;
            } else {
                const char *const *table = s_rt->stage_id == 2
                    ? kSpellsStage2 : kSpellsStage1;
                if (g.spell_index < 0 || g.spell_index >= 4) g.spell_index = 0;
                g.spell_name = table[g.spell_index++];
                g.spell_number = (s_rt->stage_id == 2 ? 30 : 10) + g.spell_index;
                g.spell_bonus = 1000000;
                number = uint16_t(g.spell_number);
                bonus = 1000000;
                g.spell_name_sjis = nullptr;
            }
            // Spell state machine (original requires a boss timeout timer).
            const int timeout = st.timeout > 0 ? st.timeout : (st.timeout == 0 ? 1800 : 0);
            if (timeout > 0 && number < 222) {
                g.spell_active = 1;
                g.spell_captured = 1;
                g.spell_banner_hidden = false;
                uint32_t sf = g.spell_flags & ~uint32_t(1 | 4 | 8 | 16 | 512 | 1024 | 2048);
                sf |= 1u | 4u;
                if ((g.game_flags & 0x80u) != 0) sf |= 0x20u;
                g.spell_flags = sf;
                g.spell_time700 = (st.flags & 0x8000000u) ? 1 : 0;
                s_rt->spell_ring_fixed = false;
                g.spell_timeout = timeout;
                g.spell_initial_timeout = timeout;
                g.spell_bonus_cur = bonus;
                g.spell_bonus_initial = bonus;
                g.spell_bonus_decay = (bonus - bonus / 7) / uint32_t(timeout / 60);
                save_note_spell_attempt(int(number));
                g.spell_attempts[number]++;
                clear_enemy_bullets(g, true);
            }
            g.spell_timer = 300;
            g.flash_timer = 6;
            g.sfx_seq[SFX_SPELL]++;
            break;
        }
        case 123:
            spell_end(g);
            break;
        case 127: case 129: case 130: case 131: case 132: case 133:
        case 134: case 138: case 160: case 175: case 177:
        case 182: case 183:
            exec_lifecycle(a, st, ins, g);
            return true;
        case 136:
        case 137:
            exec_native(a, st, ins, g);
            return true;
        case 143: case 144: case 145: case 149: case 150: case 151:
        case 152: case 153: case 155: case 156: case 159: case 165:
        case 166: case 169: case 173:
            exec_control(a, st, ins);
            return true;
        case 95: case 124: case 128: case 157:
        case 139: case 140: case 141: case 142: case 146: case 147:
        case 148: case 158: case 161: case 162: case 163: case 164:
        case 168: case 174: case 176: case 179: case 180: case 181:
        case 184:
            exec_scene(a, st, ins, g);
            return true;
        case 114: case 115: case 116: case 117: case 118: case 119:
        case 120: case 121: case 154: case 167: case 170: case 171:
        case 172:
            exec_laser(a, st, ins, g);
            return true;
        default:
            unsupported(ins.op);
            return true;
    }
    return true;
}

// Native callbacks 136 (immediate) / 137 (per-frame). `args[0]` mirrors the
// raw argument at instruction offset +16 (legacy raw(1)).

void native8_orbit(Game &g, EState &self, Ctx &ctx)
{
    (void)g;
    if (self.parent < 0 || self.parent >= kMaxEcl) return;
    EState *sibs[kMaxEcl];
    int ns = 0;
    for (int i = 0; i < kMaxEcl; ++i) {
        EState &o = s_rt->ents[i];
        if (o.used && o.parent == self.parent) sibs[ns++] = &o;
    }
    for (int i = 1; i < ns; ++i) {
        EState *key = sibs[i];
        int j = i - 1;
        while (j >= 0 && sibs[j]->spawn_seq > key->spawn_seq) {
            sibs[j + 1] = sibs[j];
            --j;
        }
        sibs[j + 1] = key;
    }
    const int32_t group = ctx.vc[2];
    int32_t count = 0, first = -1;
    for (int k = 0; k < ns; ++k) {
        EState *o = sibs[k];
        const int32_t oc2 = (o == &self) ? group : o->ctx.vc[2];
        if (oc2 != group) continue;
        o->ctx.vc[1] = count;
        if (o == &self) ctx.vc[1] = count;
        if (count == 0) first = k;
        ++count;
    }
    ctx.vi[5] = 0;
    if (ctx.vi[6] != count) {
        if (ctx.vi[6]) ctx.vi[5] = 1;
        ctx.vi[6] = count;
    }
    const int32_t index = ctx.vc[1];
    ctx.vi[7] = int32_t(uint32_t(ctx.vi[7]) + 1u);
    if (index == 0) return;
    if (first < 0 || count <= 0) return;
    EState *f = sibs[first];
    float target = wrap_pi(f->orbit_a + float(index) * (2.0f * kPi) / float(count));
    if (f->ctx.vi[7] != ctx.vi[7]) target = wrap_pi(target + f->orbit_v);
    float delta = target - wrap_pi(self.orbit_a + self.orbit_v);
    if (fabsf(delta) > kPi) delta += (delta <= 0.0f ? 2.0f * kPi : -2.0f * kPi);
    self.orbit_a = wrap_pi(self.orbit_a + delta * 0.02f);
}

void native_run(Game &g, EState &st, Ctx &ctx, int id, const uint32_t *args)
{
    if (id < 0 || id >= 32) return;
    switch (id) {
        case 0:
            g.blindness_color = uint32_t(ctx.vi[0]);
            g.blindness_radius = ctx.vf[0];
            break;
        case 1:
            game_screen_effect(g, 3, 60, 1, -1, 0, 0xffffffffu);
            break;
        case 17:
            game_screen_effect(g, 3, 180, 1, -1, 0, 0xffffffffu);
            break;
        case 10:
            game_screen_effect(g, 3, 30, 5, 0x40ffffff, 0, 0x40ffffffu);
            game_screen_effect(g, 7, 4, 120, 190, 60, 0);
            break;
        case 13:
            g.bg_tint = 0xffc03030u;
            break;
        case 15:
            game_screen_effect(g, 7, 16, 20, 20, 20, 0);
            break;
        case 2: {
            // Fairy bounce: reflect on stage bounds.
            if (st.x <= 0.0f || st.x >= kEclW) st.dir = kPi - st.dir;
            if (st.y < -64.0f) st.dir = -st.dir;
            break;
        }
        case 3:
            game_start_spell_bg(g, 0);
            break;
        case 20:
            game_start_spell_bg(g, 1);
            break;
        case 6:
            game_start_spell_bg(g, 2);
            break;
        case 5:
            game_end_spell_bg(g);
            break;
        case 8:
            native8_orbit(g, st, ctx);
            break;
        case 4:
        case 7:
        case 21:
            warp_bullets(g, id);
            break;
        case 9:
        case 11:
        case 25: {
            // Giant presentation lasers: 590 px long, 160/240/288 wide,
            // refreshed every frame (expires shortly after the callback ends).
            if (st.big_laser != nullptr && !st.big_laser->used) {
                st.big_laser = nullptr;
            }
            if (st.big_laser == nullptr) st.big_laser = laser_create(g);
            Laser *l = st.big_laser;
            if (l == nullptr) break;
            const float origin_x = st.x - ctx.vf[0];
            const float origin_y = st.y - ctx.vf[1];
            l->x = origin_x + 295.0f;
            l->y = origin_y;
            l->angle = 0.0f;
            l->speed = 0.0f;
            l->start_off = 0.0f;
            l->end_off = 590.0f;
            l->length = 590.0f;
            l->width = id == 9 ? 160.0f : (id == 11 ? 240.0f : 288.0f);
            l->width2 = l->width;
            l->start = 0;
            l->duration = 2;
            l->stop = 2;
            l->hit_start = 0;
            l->hit_stop = 2;
            l->color = 1;
            l->flags = 0;
            l->state = 1;
            l->timer = 0;
            l->used = 1;
            break;
        }
        case 12:
        case 14: {
            // Reisen's illusion bullets (stage 5): temporarily redirect every
            // bullet at the angle/speed given in the ECL locals; id 14 restores
            // the original heading and speed.
            const float swap_angle = ctx.vf[0];
            const float swap_speed = ctx.vf[1] * kScale;
            for (int i = 0; i < kMaxBullets; ++i) {
                Bullet &b = g.bullets[i];
                if (!b.alive) continue;
                if (id == 12) {
                    if (b.reisen != 0) continue;
                    b.reisen = 1;
                    b.vx = cosf(swap_angle) * swap_speed;
                    b.vy = sinf(swap_angle) * swap_speed;
                } else if (b.reisen != 0) {
                    b.reisen = 0;
                    const float ang = b.angle * (kPi / 180.0f);
                    b.vx = cosf(ang) * b.speed;
                    b.vy = sinf(ang) * b.speed;
                }
            }
            break;
        }
        case 16: {
            // Bullets hit familiars: mark the familiar's counters[2] = 60 and
            // copy the owner's integers[7].  Flags mask comes from the callback
            // raw(1) argument (usually 0x100000).
            const uint32_t mask = args[0] != 0 ? args[0] : 0x100000u;
            const int self = int(&st - &s_rt->ents[0]);
            for (int bi = 0; bi < kMaxBullets; ++bi) {
                const Bullet &b = g.bullets[bi];
                if (!b.alive || !(b.ex_bflags & mask)) continue;
                const float ex = (b.x - kOffX) / kScale;
                const float ey = b.y / kScale;
                for (int ei = 0; ei < kMaxEcl; ++ei) {
                    EState &other = s_rt->ents[ei];
                    if (!other.used || other.parent != int16_t(self)) continue;
                    const float dx = ex - other.x, dy = ey - other.y;
                    if (dx * dx + dy * dy < 4096.0f) {
                        other.ctx.vc[2] = 60;
                        other.ctx.vi[7] = ctx.vi[7];
                    }
                }
            }
            break;
        }
        case 27: {
            // Turn flagged bullets into enemies (sub from counters[2], life 800,
            // item -2, score 10).
            const uint32_t mask = args[0] != 0 ? args[0] : 0x100000u;
            const int sub = int(ctx.vc[2]);
            for (int bi = 0; bi < kMaxBullets; ++bi) {
                Bullet &b = g.bullets[bi];
                if (!b.alive || !(b.ex_bflags & mask)) continue;
                b.ex_bflags &= ~mask;
                const float ex = (b.x - kOffX) / kScale;
                const float ey = b.y / kScale;
                EState *ns = alloc_state();
                if (ns != nullptr && sub >= 0 && sub < s_rt->stage.sub_count) {
                    ctx.vf[0] = atan2f(s_rt->player_y - ey, s_rt->player_x - ex);
                    spawn_ecl_enemy(g, *ns, sub, ex, ey, 800, -2, 10);
                }
            }
            break;
        }
        case 28:
        case 29: {
            // Slowdown zoom: divide or restore global rate; restore cancels all
            // current slowdowns.
            const int32_t divisor = int32_t(args[0]);
            if (id == 28) {
                s_rt->enemy_rate = divisor != 0 ? 1.0f / float(divisor) : 1.0f;
            } else {
                s_rt->enemy_rate = 1.0f;
            }
            g.flash_timer = 4;
            break;
        }
        case 18: {
            const int32_t divisor = int32_t(args[0]);
            s_rt->enemy_rate = divisor != 0 ? 1.0f / float(divisor) : 1.0f;
            break;
        }
        case 19:
            ctx.vi[0] = s_rt->current_spell;
            break;
        case 22:
            // Spell Resurrection announcement (style 1, no bonus label).
            g.spell_flags = (g.spell_flags | 1024u) & ~17u;
            g.spell_name = "\xe3\x80\x8c\xe3\x83\xaa\xe3\x82\xb6\xe3\x83\xac\xe3\x82\xaf\xe3\x82\xb7\xe3\x83\xa7\xe3\x83\xb3\xe3\x80\x8d";
            g.spell_banner_hidden = false;
            g.announce_timer = 180;
            game_emit_se(g, 14, 0);   // se_cat00 spell announcement sound
            break;
        case 23:
            // end_enemy_announcement: purely retires the banner UI.
            g.spell_banner_hidden = true;
            break;
        case 24:
            ctx.vi[0] = g.captured_spells;
            s_rt->captured_spells = g.captured_spells;
            break;
        case 30:
            break;
        case 31: {
            const int kind = g.player.bombs > 0 ? 3 : 5;
            spawn_item(g, screen_x(st.x), screen_y(st.y), kind);
            break;
        }
        case 26:
            g.world_paused = (args[0] & 0xFFu) != 0;
            break;
        default:
            break;
    }
    (void)g;
    (void)ctx;
    (void)args;
}

void exec_native(Access a, EState &st, const EInsn &ins, Game &g)
{
    const int32_t id = int_operand(a, ins, 0);
    if (ins.op == 136) {
        uint32_t args[4] = {};
        for (int k = 0; k < 4; ++k) args[k] = raw_arg(ins, uint32_t(1 + k));
        native_run(g, st, a.ctx, id, args);
        return;
    }
    if (id < 0) {
        a.ctx.native_id = -1;
        return;
    }
    if (id >= 32) return;
    a.ctx.native_id = int16_t(id);
    for (int k = 0; k < 4; ++k) a.ctx.native_args[k] = raw_arg(ins, uint32_t(1 + k));
}

void step_ctx(Game &g, EState &st, Ctx &ctx)
{
    if (ctx.pc < 0 || ctx.finished) return;
    if (ctx.pending_interrupt >= 0) {
        const int id = ctx.pending_interrupt;
        ctx.pending_interrupt = -1;
        if (id >= 0 && id < 32) {
            const int sub = ctx.interrupt_subs[id];
            if (sub >= 0 && sub < s_rt->stage.sub_count && ctx.depth < 8) {
                // Original interrupt(): pushes return frame, switches main pc,
                // and PRESERVES local parameters (no int_args overwrite).
                SavedCtx &saved = ctx.stack[ctx.depth++];
                saved.pc = ctx.pc;
                saved.sub = ctx.sub;
                saved.timer = ctx.timer;
                saved.wait = ctx.wait;
                memcpy(saved.vi, ctx.vi, sizeof(ctx.vi));
                memcpy(saved.vc, ctx.vc, sizeof(ctx.vc));
                memcpy(saved.via, ctx.via, sizeof(ctx.via));
                memcpy(saved.vf, ctx.vf, sizeof(ctx.vf));
                memcpy(saved.vfa, ctx.vfa, sizeof(ctx.vfa));
                memcpy(saved.ve, ctx.ve, sizeof(ctx.ve));
                memcpy(saved.interp, ctx.interp, sizeof(ctx.interp));
                start_sub(ctx, sub);
            }
        }
    }
    if (ctx.native_id >= 0 && st.life > 0) {
        native_run(g, st, ctx, ctx.native_id, ctx.native_args);
    }
    if (ctx.wait > 0) {
        ctx.wait--;
        return;
    }
    int budget = 256;
    while (budget-- > 0) {
        if (ctx.pc < 0 || uint32_t(ctx.pc) + 12 > s_rt->stage.size) {
            ctx.finished = true;
            break;
        }
        const EInsn ins = insn_at(s_rt->stage, ctx.pc);
        if (ins.time > ctx.timer) break;
        if (ins.time < ctx.timer) {
            ctx.pc += ins.size;
            continue;
        }
        bool advance = true;
        if (ctx.sub == 34 && ctx.depth == 0 && st.phase_timer <= 2) {
        }
        if ((ins.diff & s_rt->diff_mask) == s_rt->diff_mask) {
            advance = exec_one(g, st, ins, ctx);
        }
        if (ctx.finished) break;
        const int32_t next = ctx.pc + ins.size;
        if (ctx.wait > 0) {
            if (advance) ctx.pc = next;
            return;
        }
        if (advance) ctx.pc = next;
    }
    ctx.timer++;
}

void reset_emitter_template(EState &st)
{
    memset(st.extras, 0, sizeof(st.extras));
    st.chain_dirty = true;
    st.em_sound = 7;
    st.transform_sound = 25;
    st.em_flags = 0;
    st.emitter_period = 0;
    st.emitter_time = 0;
    st.em_ox = st.em_oy = 0;
}

void switch_main_ctx(Ctx &ctx, int sub)
{
    // Original switch_main + reset_emitter: jump to subroutine start, reset
    // timer/wait and stack depth, but PRESERVE locals and interrupt_subs.
    if (sub < 0 || sub >= s_rt->stage.sub_count) return;
    ctx.sub = sub;
    ctx.pc = int32_t(s_rt->stage.sub_off[sub]);
    ctx.timer = 0;
    ctx.wait = 0;
    ctx.depth = 0;
    ctx.finished = false;
}

void cancel_async_for(EState &st)
{
    const int self_idx = int(&st - s_rt->ents);
    for (int i = 0; i < kMaxAsync; ++i) {
        if (s_rt->async_pool[i].used && s_rt->async_pool[i].owner == self_idx) {
            s_rt->async_pool[i].used = false;
        }
    }
    for (int k = 0; k < 4; ++k) st.async_slot[k] = -1;
}

void kill_non_bosses_for(Game &g, const EState &self)
{
    // Original EnemyPopulation::kill_non_bosses: non-boss enemies get life=0
    // (and immediate death_sub switch if registered); they die via EnemyDeath.
    (void)self;
    for (int i = 0; i < kMaxEcl; ++i) {
        EState &o = s_rt->ents[i];
        if (!o.used || (o.flags & 2u)) continue;
        o.life = 0;
        if (o.enemy_slot >= 0 && o.enemy_slot < kMaxEnemies &&
            g.enemies[o.enemy_slot].alive) {
            g.enemies[o.enemy_slot].hp = 0;
        }
        if (o.death_sub >= 0 && o.death_sub < s_rt->stage.sub_count) {
            switch_main_ctx(o.ctx, o.death_sub);
            o.death_sub = -1;
        }
    }
}

void drop_rewards_for(Game &g, EState &st, float dx, float dy, bool add_score)
{
    if (add_score) {
        g.score += uint32_t(st.score > 0 ? st.score : 100);
    }
    const int reward = int(st.item);
    if (reward >= 0 && reward <= 8) {
        spawn_item(g, dx, dy, reward);
    } else if (reward == -1) {
        static const uint8_t kCycle[32] = {
            0, 0, 1, 0, 1, 0, 0, 0, 1, 1, 0, 0, 1, 1, 1, 0,
            1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 1, 0, 0,
        };
        if ((s_rt->drop_enemies % 3) == 0) {
            spawn_item(g, dx, dy, kCycle[s_rt->drop_item_index & 31]);
            s_rt->drop_item_index = (s_rt->drop_item_index + 1) & 31;
        }
        s_rt->drop_enemies++;
    }
    for (int i = 0; i < st.power_items; ++i) {
        const float px = dx + (rnd_unit() * 128.0f - 64.0f) * kScale;
        const float py = dy + (rnd_unit() * 128.0f - 64.0f) * kScale;
        spawn_item(g, px, py, g.player.power < 128 ? 0 : 1);
    }
    for (int i = 0; i < st.point_items; ++i) {
        const float px = dx + (rnd_unit() * 128.0f - 64.0f) * kScale;
        const float py = dy + (rnd_unit() * 128.0f - 64.0f) * kScale;
        spawn_item(g, px, py, 1);
    }
    st.power_items = 0;
    st.point_items = 0;
}

void sync_ecl_hp(Game &g, EState &st)
{
    if (st.enemy_slot >= 0 && st.enemy_slot < kMaxEnemies &&
        g.enemies[st.enemy_slot].alive) {
        Enemy &e = g.enemies[st.enemy_slot];
        e.hp = st.life;
        e.ecl_flags = st.flags;
        e.ecl_flags2 = st.flags2;
        e.boss = (st.flags & 2u) ? 1 : 0;
    }
}

// Exact translation of original EnemyDeath::run (EnemyDeath.cpp).
void apply_enemy_death(Game &g, EState &st)
{
    if (!st.used) return;
    const float dx = screen_x(resolved_x(st));
    const float dy = screen_y(resolved_y(st));
    st.flags2 |= 8;
    st.timeout = -1;
    st.timeout_timer = 0;
    for (int i = 0; i < 4; ++i) { st.thresholds[i] = -1; st.threshold_subs[i] = -1; }
    cancel_async_for(st);

    const uint32_t mode = (st.flags >> 20) & 7u;
    if (mode <= 2u) {
        if (mode < 2u) {
            g.score += uint32_t(st.score > 0 ? st.score : 100);
            if (g.score > g.high_score) g.high_score = g.score;
            if (mode == 0u) {
                st.flags &= ~1u;
            } else {
                st.flags = (st.flags | 0x800000u) & ~0x4cu;
            }
            if (st.flags & 2u) {
                g.boss_alive = 0;
            }
        }
        drop_rewards_for(g, st, dx, dy, false);
        if ((st.flags & 2u) && g.last_spell_timer <= 0) {
            clear_enemy_bullets(g, true);
        }
        st.life = 0;
        spawn_burst(g, dx, dy, rgb(240, 110, 220), 12, 5.0f);
    } else if (mode == 3u) {
        st.life = 1;
        st.flags &= ~0x700008u;
        g.boss_alive = 0;
        st.flags &= ~0xc0000000u;
        if (g.player.invuln < 90) g.player.invuln = 90;
    }

    if (st.death_sub >= 0 && st.death_sub < s_rt->stage.sub_count) {
        reset_emitter_template(st);
        for (int i = 0; i < 4; ++i) { st.thresholds[i] = -1; st.threshold_subs[i] = -1; }
        st.timeout = -1;
        cancel_async_for(st);
        const int sub = st.death_sub;
        st.death_sub = -1;
        switch_main_ctx(st.ctx, sub);
    }

    if ((st.flags & 1u) == 0u) {
        for (int i = 0; i < 8; ++i) {
            if (s_rt->boss_slots[i] == &st) s_rt->boss_slots[i] = nullptr;
        }
        if (st.enemy_slot >= 0 && st.enemy_slot < kMaxEnemies) {
            g.enemies[st.enemy_slot].alive = 0;
        }
        st.boss = 0;
        st.used = false;
        return;
    }

    st.boss = (st.flags & 2u) ? 1 : 0;
    if (st.life < 0) st.life = 0;
    if (st.life > 0) st.flags2 &= ~8;
    sync_ecl_hp(g, st);
}

void apply_life_changes(Game &g, EState &st)
{
    // Original EnemySimulation inner loop: run check_life / check_timeout and
    // immediately step the switched subroutine on the same frame.
    for (int guard = 0; guard < 8; ++guard) {
        if (!st.used || st.ctx.finished) break;
        st.flags2 &= ~0x30;
        bool changed = false;
        for (int i = 0; i < 4; ++i) {
            if (st.thresholds[i] < 0) continue;
            const int32_t thr = st.thresholds[i];
            if (st.life < thr) {
                const int sub = st.threshold_subs[i];
                if (sub < 0 || sub >= s_rt->stage.sub_count) continue;
                st.life = thr;
                switch_main_ctx(st.ctx, sub);
                st.thresholds[i] = -1;
                st.timeout = -1;
                st.timeout_timer = 0;
                // Original check_life does NOT reset lifetime here.
                cancel_async_for(st);
                reset_emitter_template(st);
                st.flags2 &= ~0x30;
                kill_non_bosses_for(g, st);
                if (g.player.invuln < 70) g.player.invuln = 70;
                changed = true;
                break;
            }
        }
        if (!changed && st.timeout >= 0 && st.lifetime >= st.timeout) {
            int32_t highest = 0;
            int selected = -1;
            for (int i = 0; i < 4; ++i) {
                if (st.thresholds[i] >= 0 && highest < st.thresholds[i]) {
                    highest = st.thresholds[i];
                    selected = i;
                }
            }
            if (highest > 0 && selected >= 0) {
                st.life = highest;
                st.thresholds[selected] = -1;
            }
            const int sub = st.timeout_sub;
            if (sub >= 0 && sub < s_rt->stage.sub_count) {
                switch_main_ctx(st.ctx, sub);
                st.timeout = -1;
                st.timeout_sub = st.death_sub;
                st.lifetime = 0;
                st.timeout_timer = 0;
                if (!(st.flags & 0x8000000u)) {
                    if (g.spell_active) {
                        g.spell_flags = (g.spell_flags & ~4u) | 8u;
                        g.spell_captured = 0;
                        g.spell_bonus_cur = 0;
                    }
                    clear_enemy_bullets(g, true);
                }
                reset_emitter_template(st);
                cancel_async_for(st);
                kill_non_bosses_for(g, st);
                if (g.player.invuln < 70) g.player.invuln = 70;
                changed = true;
            } else {
                st.timeout = -1;
            }
        }
        if (!changed) break;
        sync_ecl_hp(g, st);
        if (!st.ctx.finished) {
            step_ctx(g, st, st.ctx);
            update_interpolation(st.ctx, st);
        }
    }
    if (st.life > 0) st.flags2 &= ~8;
    sync_ecl_hp(g, st);
}

}  // namespace

bool ecl_parse_blob_to_anm(const uint8_t *blob, size_t size, AnmFile &out)
{
    return parse_face_blob_into(out, blob, size);
}

void ecl_stream_faces_reset()
{
    if (s_rt == nullptr) return;
    for (int k = 25; k < 44; ++k) {
        if (s_face_streamed[k]) {
            if (s_rt->anm[k].sprites != nullptr) {
                heap_caps_free(s_rt->anm[k].sprites);
            }
            s_rt->anm[k] = AnmFile{};
            s_face_streamed[k] = false;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

// Raw TH08 ECL files are used directly (version 0x800). Their offsets are
// byte offsets from the start of the file, and variable-size instructions keep
// full payloads such as the 0xf4-byte spell declaration (op 122).
bool parse_stage_blob(const uint8_t *blob, size_t size)
{
    if (blob == nullptr || size < 72) return false;
    uint32_t version = 0;
    int16_t sub_count = 0, tl_count = 0;
    memcpy(&version, blob, 4);
    memcpy(&sub_count, blob + 4, 2);
    memcpy(&tl_count, blob + 6, 2);
    if (version != 0x800 || sub_count <= 0 || sub_count > 256 ||
        tl_count < 1 || tl_count > 15) {
        return false;
    }
    Stage stage;
    stage.blob = blob;
    stage.size = uint32_t(size);
    stage.sub_count = sub_count;
    stage.timeline_count = tl_count;
    stage.sub_off = reinterpret_cast<const uint32_t *>(blob + 72);
    stage.tl_off = reinterpret_cast<const uint32_t *>(blob + 8);

    // Validate sub ranges and instruction layout within each subroutine.
    for (uint32_t i = 0; i < stage.sub_off[0]; ++i) {
        (void)i;
    }
    const size_t table_end = 72 + size_t(sub_count) * 4;
    if (table_end > size) return false;
    for (int i = 0; i < sub_count; ++i) {
        const uint32_t start = stage.sub_off[i];
        const uint32_t end = i + 1 < sub_count ? stage.sub_off[i + 1]
                                               : stage.tl_off[0];
        if (start < table_end || (start & 3) != 0 || end > size ||
            end <= start) {
            return false;
        }
        bool terminated = false;
        for (uint32_t cursor = start; cursor < end;) {
            if (end - cursor < 12) return false;
            uint16_t isize = 0;
            memcpy(&isize, blob + cursor + 6, 2);
            if (isize < 12 || (isize & 3) != 0 || uint32_t(isize) > end - cursor) {
                return false;
            }
            cursor += isize;
            if (isize == 0) return false;
        }
        (void)terminated;
    }
    for (int i = 0; i < tl_count; ++i) {
        const uint32_t start = stage.tl_off[i];
        const uint32_t end = stage.tl_off[i + 1];
        if (start < table_end || (start & 3) != 0 || end > size ||
            end < start) {
            return false;
        }
    }
    stage.valid = true;
    s_rt->stage = stage;
    return true;
}


bool ecl_pack_load(const uint8_t *pack, size_t pack_size)
{
    if (s_rt != nullptr) return s_rt->stage.valid;
    s_rt = static_cast<Runtime *>(heap_caps_calloc(1, sizeof(Runtime), MALLOC_CAP_SPIRAM));
    if (s_rt == nullptr) return false;

    static const char *const kNames[] = {
        "ecl_ecldata1", "ecl_ecldata2", "ecl_ecldata3", "ecl_ecldata4a",
        "ecl_ecldata4b", "ecl_ecldata5", "ecl_ecldata6", "ecl_ecldata7",
        "ecl_ecldata8", "ecl_ecldata1sp", "ecl_ecldata2sp", "ecl_ecldata3sp",
        "ecl_ecldata4asp", "ecl_ecldata4bsp", "ecl_ecldata5sp",
        "ecl_ecldata6sp", "ecl_ecldata7sp", "ecl_ecldata8sp",
        "ecl_ecldata_al", "ecl_ecldata_rm", "ecl_ecldata_sk",
        "ecl_ecldata_ym", "ecl_ecldata_yy", "ecl_ecldata_yk",
    };
    const uint16_t count = uint16_t(pack[6] | (pack[7] << 8));
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t *candidate = pack + 24 + size_t(i) * 32;
        if (uint16_t(candidate[16] | (candidate[17] << 8)) != 0xFFFF) continue;
        int idx = -1;
        for (int k = 0; k < 24; ++k) {
            if (strncmp(reinterpret_cast<const char *>(candidate), kNames[k], 16) == 0) {
                idx = k;
                break;
            }
        }
        if (idx < 0) continue;
        const uint32_t offset = uint32_t(candidate[20]) | (uint32_t(candidate[21]) << 8) |
                                (uint32_t(candidate[22]) << 16) |
                                (uint32_t(candidate[23]) << 24);
        const uint32_t size = uint32_t(candidate[24]) | (uint32_t(candidate[25]) << 8) |
                              (uint32_t(candidate[26]) << 16) |
                              (uint32_t(candidate[27]) << 24);
        if (size_t(offset) + size <= pack_size) {
            s_rt->blobs[idx] = pack + offset;
            s_rt->blob_sizes[idx] = size;
        }
    }
    if (s_rt->blobs[0] == nullptr && s_rt->blobs[1] == nullptr) {
        ESP_LOGE(TAG, "no ECL data in pack");
        return false;
    }
    // --- ANM animation sheets (only present in the full pack) ---------------
    // Blob layout: u16 sprite_count, u16 script_count, u32 offsets[scripts],
    // script byte blocks. Sprites are separate pack entries `an<key>_<index>`.
    static const char *const kAnmKeys[44] = {
        "en", "s1", "s2", "s3", "s4a", "s4b", "s5", "s6", "s7", "s8",
        "al", "rm", "sk", "ym", "yy", "yk",
        "t1", "t2", "t3", "t4a", "t4b", "t5", "t6", "t7", "t8",
        "f_rm", "f_yk", "f_mr", "f_al", "f_sk", "f_rs", "f_ym", "f_yy",
        "f_s01", "f_s02", "f_s03", "f_s4a", "f_s4b", "f_s05", "f_s05b",
        "f_s06", "f_s07", "f_s08m", "f_s08",
    };
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t *candidate = pack + 24 + size_t(i) * 32;
        if (uint16_t(candidate[16] | (candidate[17] << 8)) != 0xFFFF) continue;
        const char *name = reinterpret_cast<const char *>(candidate);
        const bool is_anm = strncmp(name, "anm_", 4) == 0;
        const bool is_face = !is_anm && strncmp(name, "fce_", 4) == 0;
        if (!is_anm && !is_face) continue;
        const uint32_t off = uint32_t(candidate[20]) |
                             (uint32_t(candidate[21]) << 8) |
                             (uint32_t(candidate[22]) << 16) |
                             (uint32_t(candidate[23]) << 24);
        const uint32_t span = uint32_t(candidate[24]) |
                              (uint32_t(candidate[25]) << 8) |
                              (uint32_t(candidate[26]) << 16) |
                              (uint32_t(candidate[27]) << 24);
        if (span < 4 || size_t(off) + span > pack_size) continue;
        const uint8_t *payload = pack + off;
        const int first = is_face ? 25 : 0;
        const int last = is_face ? 44 : 25;
        for (int k = first; k < last; ++k) {
            if (strcmp(name + 4, kAnmKeys[k]) != 0) continue;
            AnmFile &f = s_rt->anm[k];
            f.sprite_count = uint16_t(payload[0] | (payload[1] << 8));
            f.script_count = uint16_t(payload[2] | (payload[3] << 8));
            f.base = payload;
            f.offsets = reinterpret_cast<const uint32_t *>(payload + 4);
            if (!is_face && f.sprite_count > 0 && f.sprites == nullptr) {
                f.sprites = static_cast<Sprite *>(heap_caps_calloc(
                    f.sprite_count, sizeof(Sprite), MALLOC_CAP_SPIRAM));
                if (f.sprites == nullptr) f.sprite_count = 0;
            }
            if (is_face && f.sprites == nullptr && f.sprite_count > 0) {
                if (faces_external()) {
                    f = AnmFile{};
                } else {
                    AnmFile tmp;
                    if (parse_face_blob_into(tmp, payload, span)) {
                        f = tmp;
                        s_face_streamed[k] = false;
                    }
                }
            }
            break;
        }
    }
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t *candidate = pack + 24 + size_t(i) * 32;
        if (uint16_t(candidate[16] | (candidate[17] << 8)) == 0xFFFF) continue;
        const char *name = reinterpret_cast<const char *>(candidate);
        if (strncmp(name, "an", 2) != 0) continue;
        for (int k = 0; k < 25; ++k) {
            const size_t keylen = strlen(kAnmKeys[k]);
            if (strncmp(name + 2, kAnmKeys[k], keylen) != 0) continue;
            if (name[2 + keylen] != '_') continue;
            int idx = 0;
            const char *p = name + 3 + keylen;
            bool digits_ok = *p != '\0';
            for (; *p != '\0'; ++p) {
                if (*p < '0' || *p > '9') { digits_ok = false; break; }
                idx = idx * 10 + (*p - '0');
                if (idx > 4096) { digits_ok = false; break; }
            }
            if (!digits_ok) continue;
            AnmFile &f = s_rt->anm[k];
            if (f.sprites == nullptr || idx < 0 || idx >= int(f.sprite_count)) break;
            const uint32_t pix = uint32_t(candidate[20]) |
                                 (uint32_t(candidate[21]) << 8) |
                                 (uint32_t(candidate[22]) << 16) |
                                 (uint32_t(candidate[23]) << 24);
            const uint32_t mask = uint32_t(candidate[24]) |
                                  (uint32_t(candidate[25]) << 8) |
                                  (uint32_t(candidate[26]) << 16) |
                                  (uint32_t(candidate[27]) << 24);
            Sprite &s = f.sprites[idx];
            s.pix = reinterpret_cast<const uint16_t *>(pack + pix);
            if ((candidate[28] & 1) != 0 && mask != 0) {
                // Bit-packed row-major alpha (MSB first), see Pack.add().
                s.mask = nullptr;
                s.mbits = pack + mask;
            } else {
                s.mask = mask != 0 ? pack + mask : nullptr;
            }
            s.w = uint16_t(candidate[16] | (candidate[17] << 8));
            s.h = uint16_t(candidate[18] | (candidate[19] << 8));
            break;
        }
    }
    // Legacy alias: ecl_stage1/2 blobs from the old fixed-record compiler are
    // ignored; raw blobs are required.
    s_rt->stage_id = 1;
    ESP_LOGI(TAG, "ECL pack: stage1=%s stage2=%s total_blobs=%d",
             s_rt->blobs[0] != nullptr ? "yes" : "no",
             s_rt->blobs[1] != nullptr ? "yes" : "no", 24);
    return true;
}

void ecl_pack_shutdown()
{
    if (s_rt == nullptr) return;
    for (int i = 0; i < 44; ++i) {
        if (s_rt->anm[i].sprites != nullptr) {
            heap_caps_free(s_rt->anm[i].sprites);
            s_rt->anm[i].sprites = nullptr;
        }
    }
    heap_caps_free(s_rt);
    s_rt = nullptr;
}

int ecl_blob_index(int variant)
{
    return variant_ecl_index(variant);
}

// (blob index is reported through ecl_debug_summary as eb=<index>)
static int ecl_current_blob_index_unused() { return -1; }

bool ecl_stage_available(int variant)
{
    if (s_rt == nullptr) return false;
    const int idx = ecl_blob_index(variant);
    return idx >= 0 && s_rt->blobs[idx] != nullptr;
}

bool ecl_stage_start(Game &g)
{
    if (s_rt == nullptr) return false;
    const int variant = g.stage_variant;
    const int idx = ecl_blob_index(variant);
    if (idx < 0 || !parse_stage_blob(s_rt->blobs[idx], s_rt->blob_sizes[idx])) {
        ESP_LOGE(TAG, "stage %d blob missing", variant);
        return false;
    }
    {
        static const int8_t kStageNum[9] = {1, 2, 3, 4, 4, 5, 6, 7, 8};
        const int route = variant_stage_route(variant);
        s_rt->stage_id = route >= 0 ? kStageNum[route] : 0;
    }
    memset(s_rt->ents, 0, sizeof(s_rt->ents));
    memset(s_rt->async_pool, 0, sizeof(s_rt->async_pool));
    memset(s_rt->boss_slots, 0, sizeof(s_rt->boss_slots));
    s_rt->tl_pc = int32_t(s_rt->stage.tl_off[0]);
    s_rt->tl_timer = 0;
    s_rt->tl_done = false;
    s_rt->done_timer = 0;
    s_rt->started = true;
    s_rt->unsupported = 0;
    s_rt->item_power = 0;
    s_rt->rank = 0;
    s_rt->rank_fraction = 0;
    s_rt->drop_enemies = 0;
    s_rt->drop_item_index = 0;
    s_rt->boss_seen = false;
    for (int i = 0; i < 4; ++i) s_rt->signals[i] = -1;
    s_rt->diff_mask = 1u << (g.settings.difficulty & 3);
    s_rt->stage_route = variant_stage_route(variant);
    s_rt->stage_anm = stage_anm_for(variant);
    s_rt->card_file = card_anm_for(variant);
    s_rt->card_active = false;
    s_rng = 0x12345678u;
    g.spell_index = 0;
    g.spell_name = nullptr;
    g.boss_name = nullptr;
    g.spell_active = 0;
    g.spell_captured = 0;
    g.spell_timeout = 0;
    g.spell_timer = 0;
    g.captured_spells = 0;
    s_rt->captured_spells = 0;
    if (variant_is_last_word(variant)) {
        static const char *const kWho[6] = {
            "ALICE", "REMILIA", "SAKUYA", "YOUMU", "YUYUKO", "YUKARI",
        };
        set_banner(g, "LAST WORD", kWho[variant - 21], 150);
    } else if (variant_is_practice(variant)) {
        set_banner(g, "SPELL PRACTICE", stage_route_label(variant_stage_route(variant)), 150);
    }
    ESP_LOGI(TAG, "ECL stage %d start", variant);
    return true;
}

void ecl_stage_tick(Game &g)
{
    if (s_rt == nullptr || !s_rt->started) return;
    s_rt->player_x = (g.player.x - kOffX) / kScale;
    s_rt->player_y = g.player.y / kScale;
    s_rt->shot = g.character;
    s_rt->youkai = game_is_player_youkai(g) ? 1 : 0;
    s_rt->time_orbs = g.time_orbs;
    s_rt->last_spell_quota = g.last_spell_requirement;
    s_rt->difficulty = g.settings.difficulty;
    spell_tick(g);
    s_rt->spell_flags_mirror = g.spell_flags;
    s_rt->spell_remaining = g.spell_timeout;
    step_timeline(g);

    for (int i = 0; i < kMaxEcl; ++i) {
        EState &st = s_rt->ents[i];
        if (!st.used) continue;
        if (st.enemy_slot < 0) {
            // Locate the linked enemy slot (spawn order can shuffle slots).
            for (int k = 0; k < kMaxEnemies; ++k) {
                if (g.enemies[k].alive && g.enemies[k].ecl_slot == i) {
                    st.enemy_slot = int16_t(k);
                    break;
                }
            }
        }
        const bool frozen = ecl_is_frozen_now(g, st);
        if (!frozen) {
            st.phase_timer++;
            if (st.enemy_slot >= 0) {
                Enemy &en = g.enemies[st.enemy_slot];
                if (en.alive) st.life = en.hp;
            }
            step_ctx(g, st, st.ctx);
            update_interpolation(st.ctx, st);
            for (int slot = 0; slot < 4; ++slot) {
                const int ai = st.async_slot[slot];
                if (ai < 0 || ai >= kMaxAsync) continue;
                AsyncCtx &ac = s_rt->async_pool[ai];
                if (!ac.used) {
                    st.async_slot[slot] = -1;
                    continue;
                }
                step_ctx(g, st, ac.ctx);
                update_interpolation(ac.ctx, st);
                if (ac.ctx.finished) {
                    ac.used = false;
                    st.async_slot[slot] = -1;
                }
            }
            if (!st.used) continue;
            update_motion(st);
            repeat_shot(g, st);
            update_enemy_pose(st);
            if (!g.world_paused) st.lifetime++;
            if (st.flags & 0x100u) {
                st.flags = (st.flags & ~0x800u) | (uint32_t(s_rt->youkai) << 11);
                st.draw_layer = s_rt->youkai ? 0 : 2;
                if (st.base_fx != 0) st.base_fx = s_rt->youkai ? 2 : 1;
            }
            if ((st.flags2 & 2u) != 0 && !(st.flags & 0x800u) && (st.lifetime & 1) == 0) {
                game_spawn_effect(g, 38, 1, 0xffffffffu, 0, 0, 0, st.x, st.y, -1, 0.0f);
            }
            apply_life_changes(g, st);
        }
        if (!st.used) continue;
        if (st.enemy_slot >= 0) {
            sync_enemy(g, st);
            // On-screen latch for offscreen recycling (0x1000000).
            if (st.x >= 0.0f && st.x <= kEclW && st.y >= -32.0f && st.y <= kEclH + 32.0f) {
                st.flags |= 0x1000000u;
            }
            if (g.enemies[st.enemy_slot].alive) {
                g.enemies[st.enemy_slot].ecl_flags = st.flags;
            }
        }
        // Contact collision and body graze (original EnemyContact).
        if (!frozen && g.mode == Mode::Playing && g.player.death_timer == 0 &&
            g.last_spell_timer <= 0 && st.life > 0) {
            const float sx = screen_x(resolved_x(st)), sy = screen_y(resolved_y(st));
            const float dx = sx - g.player.x, dy = sy - g.player.y;
            const float d2 = dx * dx + dy * dy;
            if ((st.flags & 4u) != 0 && (st.flags & 0x830u) == 0) {
                float hr = (st.hitbox_x + st.hitbox_y) * 0.5f * kScale / 1.5f;
                if (hr < 5.0f) hr = 5.0f;
                if (d2 < hr * hr) {
                    if (!st.boss && !(st.flags & 0x80u)) {
                        st.life -= 10;
                        if (st.enemy_slot >= 0) g.enemies[st.enemy_slot].hp = st.life;
                    }
                    game_damage_player(g);
                }
            }
            if ((st.flags & 0x80u) != 0 && (st.lifetime % 6) == 0) {
                float gr = (st.hitbox_x + st.hitbox_y) * 0.5f * kScale / 0.7f;
                if (d2 < gr * gr) {
                    g.player.graze++;
                    g.score += 120;
                    g.sfx_seq[SFX_GRAZE]++;
                }
            }
        }
        if (st.enemy_slot >= 0) {
            g.enemies[st.enemy_slot].ecl_flags = st.flags;
            g.enemies[st.enemy_slot].ecl_flags2 = st.flags2;
        }
        if (st.life > 0) st.flags2 &= ~8;
        if (!st.used) continue;
        if (!frozen && ((st.life <= 0 && (st.flags2 & 0x48) == 0) ||
                        (st.flags & 0x400u))) {
            apply_enemy_death(g, st);
            if (!st.used) continue;
            if (st.enemy_slot >= 0) sync_enemy(g, st);
        }
        if (st.ctx.finished ||
            (!st.boss && st.phase_timer > 1200 && !(st.flags & 0x10000000u))) {
            despawn(g, st);
        }
    }

    // Root enemy slots own the ECL state via ecl_slot.
    for (int k = 0; k < kMaxEnemies; ++k) {
        Enemy &e = g.enemies[k];
        if (e.alive && e.ecl_slot >= 0) {
            EState &st = s_rt->ents[e.ecl_slot];
            st.enemy_slot = int16_t(k);
            e.x = screen_x(resolved_x(st));
            e.y = screen_y(resolved_y(st));
            e.hp = st.life;
            e.maxhp = st.initial_life;
            e.ecl_flags = st.flags;
            e.ecl_flags2 = st.flags2;
            e.ecl_frozen = ecl_is_frozen_now(g, st) ? 1 : 0;
        }
    }

    if (s_rt->tl_done && g.mode == Mode::Playing) {
        bool any = false;
        bool any_boss = false;
        for (int i = 0; i < kMaxEcl; ++i) {
            if (!s_rt->ents[i].used) continue;
            any = true;
            if (s_rt->ents[i].boss) any_boss = true;
        }
        // Never force-kill a live boss: only clear once bosses are gone (or the
        // timeline is done and no non-boss leftovers hold it for >5 s).
        if (!any_boss) {
            if (any) s_rt->done_timer++;
            if (!any || s_rt->done_timer > 300) {
                for (int i = 0; i < kMaxEcl; ++i) {
                    if (s_rt->ents[i].used) despawn(g, s_rt->ents[i]);
                }
                g.boss_alive = 0;
                g.boss_name = nullptr;
                g.spell_name = nullptr;
                g.spell_timer = 0;
                g.spell_active = 0;
                g.dlg.active = 0;
                g.dlg.message = -1;
                g.mode = Mode::Clear;
                g.dlg.active = 0; g.dlg.message = -1;
                g.clear_frame = 0;
                save_record_score(g.character, game_save_diff_index(g), g.score);
                const int route = variant_stage_route(g.stage_variant);
                if (route >= 0 && !variant_is_practice(g.stage_variant)) {
                    save_note_route_clear(route, game_save_diff_index(g));
                }
            }
        } else {
            s_rt->done_timer = 0;
        }
    }
}

void ecl_enemy_tick(Game &g, Enemy &e)
{
    (void)g;
    (void)e;
    // The ECL state is advanced once per frame from ecl_stage_tick.
}

void ecl_enemy_defeated(Game &g, Enemy &e)
{
    if (s_rt == nullptr || e.ecl_slot < 0 || e.ecl_slot >= kMaxEcl) {
        return;
    }
    EState &st = s_rt->ents[e.ecl_slot];
    if (!st.used || !e.alive) return;

    st.life = e.hp;
    apply_life_changes(g, st);
    if (st.life > 0 || (st.flags2 & 0x48) != 0 || ecl_is_frozen_now(g, st)) {
        sync_ecl_hp(g, st);
        return;
    }
    apply_enemy_death(g, st);
    if (!st.used) {
        e.alive = 0;
        e.hp = 0;
    } else {
        e.ecl_flags = st.flags;
        e.ecl_flags2 = st.flags2;
        e.hp = st.life;
    }
}
void ecl_debug_summary(char *out, size_t size)
{
    if (s_rt == nullptr) {
        snprintf(out, size, "no runtime");
        return;
    }
    int written = 0;
    int shown = 0;
    const bool has_cur = s_rt->tl_pc >= 0 &&
                         uint32_t(s_rt->tl_pc) + 8 <= s_rt->stage.size;
    const ETL cur = has_cur ? tl_at(s_rt->stage, s_rt->tl_pc) : ETL{};
    int cur_blob = -1;
    for (int i = 0; i < 24; ++i) {
        if (s_rt->blobs[i] != nullptr && s_rt->stage.blob == s_rt->blobs[i]) {
            cur_blob = i;
            break;
        }
    }
    int bosses = 0;
    for (int i = 0; i < kMaxEcl; ++i) {
        if (s_rt->ents[i].used && s_rt->ents[i].boss) bosses++;
    }
    written += snprintf(out + written, size - written,
                        "tl@%d/%u eb=%d bl=%d t=%d cur=(t%d op%d) done=%d |",
                        s_rt->tl_pc, unsigned(s_rt->stage.size), cur_blob,
                        bosses,
                        s_rt->tl_timer, has_cur ? cur.time : -99,
                        has_cur ? cur.op : -1, s_rt->tl_done ? 1 : 0);
    for (int i = 0; i < kMaxEcl && shown < 5; ++i) {
        EState &st = s_rt->ents[i];
        if (!st.used) continue;
        written += snprintf(out + written, size - written,
                            " #%d sub=%d t=%d pc=%d (%.1f,%.1f) sp=%.2f mode=%u "
                            "life=%d thr=%d/%d ts=%d",
                            i, st.ctx.sub, st.ctx.timer, st.ctx.pc, st.x, st.y,
                            st.speed, (st.flags >> 12) & 3, st.life,
                            st.thresholds[0], st.threshold_subs[0], st.thresholds[1]);
        shown++;
    }
    if (written <= 0) out[0] = '\0';
}

bool ecl_stage_complete(const Game &g)
{
    (void)g;
    if (s_rt == nullptr || !s_rt->tl_done) return false;
    for (int i = 0; i < kMaxEcl; ++i) {
        if (s_rt->ents[i].used) return false;
    }
    return true;
}

void ecl_add_rank(int amount)
{
    if (s_rt == nullptr) return;
    s_rt->rank_fraction += amount;
    while (s_rt->rank_fraction > 99) {
        s_rt->rank++;
        s_rt->rank_fraction -= 100;
    }
    if (s_rt->rank > 32) s_rt->rank = 32;
}

void ecl_subtract_rank(int amount)
{
    if (s_rt == nullptr) return;
    s_rt->rank_fraction -= amount;
    while (s_rt->rank_fraction < 0) {
        s_rt->rank--;
        s_rt->rank_fraction += 100;
    }
    if (s_rt->rank < 0) s_rt->rank = 0;
}

/* ------------------------------------------------------------------ */
/* Enemy drawing (ANM)                                                */
/* ------------------------------------------------------------------ */

namespace {
inline float norm_angle_cl(float angle)
{
    constexpr float kPi = 3.1415927410125732f;
    constexpr float kTwoPi = 6.283185482025147f;
    while (angle > kPi) angle -= kTwoPi;
    while (angle < -kPi) angle += kTwoPi;
    return angle;
}
}  // namespace

/* ------------------------------------------------------------------ */
/* Stage title card                                                   */
/* ------------------------------------------------------------------ */

bool ecl_stage_intro_begin(const Game &g)
{
    (void)g;
    if (s_rt == nullptr || s_rt->card_file == nullptr) return false;
    for (int i = 0; i < 4; ++i) {
        if (!anm_start(s_rt->card_file, s_rt->card[i], i)) return false;
    }
    s_rt->card_active = true;
    return true;
}

void ecl_stage_intro_tick(Game &g)
{
    (void)g;
    if (s_rt == nullptr || !s_rt->card_active) return;
    for (int i = 0; i < 4; ++i) {
        if (s_rt->card[i].pc != nullptr) anm_step(s_rt->card[i]);
    }
}

void ecl_stage_intro_draw(Game &g)
{
    (void)g;
    if (s_rt == nullptr || !s_rt->card_active) return;
    // The original card is authored in 640x480 display space with the
    // 384x448 playfield at (32,16). Map onto our 460x460 surface.
    constexpr float kOffXOrig = 32.0f;
    constexpr float kOffYOrig = 16.0f;
    for (int i = 0; i < 4; ++i) {
        AnmVm copy = s_rt->card[i];
        copy.scale_x *= kScale / 0.8f;   // card sprites are packed at 0.8 scale
        copy.scale_y *= kScale / 0.8f;
        const float cx = kOffX + (copy.pos_x - kOffXOrig) * kScale;
        const float cy = (copy.pos_y - kOffYOrig) * kScale;
        anm_draw(copy, cx, cy);
    }
}

void ecl_dialogue_faces(Game &g, const AnmFile *out[4])
{
    for (int i = 0; i < 4; ++i) out[i] = nullptr;
    if (s_rt == nullptr) return;
    // Player team faces (human / youkai) come from the selected shot type.
    const int ch = g.character;
    const char *human = "f_rm";
    const char *youkai = "f_yk";
    if (ch == 1 || ch == 6 || ch == 7) { human = "f_mr"; youkai = "f_al"; }
    else if (ch == 2 || ch == 8 || ch == 9) { human = "f_sk"; youkai = "f_rs"; }
    else if (ch == 3 || ch == 10 || ch == 11) { human = "f_ym"; youkai = "f_yy"; }
    out[0] = face_anm_by_key(human);
    out[1] = face_anm_by_key(youkai);
    // Enemy faces by stage route (6A = Eirin, 6B = Kaguya, EX = Mokou).
    const int route = variant_stage_route(g.stage_variant);
    if (route >= 0) {
        switch (route) {
            case 0: out[2] = face_anm_by_key("f_s01"); break;
            case 1: out[2] = face_anm_by_key("f_s02"); break;
            case 2: out[2] = face_anm_by_key("f_s03"); break;
            case 3: out[2] = face_anm_by_key("f_s4a"); break;
            case 4: out[2] = face_anm_by_key("f_s4b"); break;
            case 5:
                out[2] = face_anm_by_key("f_s05");
                out[3] = face_anm_by_key("f_s05b");
                break;
            case 6: out[2] = face_anm_by_key("f_s06"); break;
            case 7:
                out[2] = face_anm_by_key("f_s07");
                out[3] = face_anm_by_key("f_s06");
                break;
            case 8:
                out[2] = face_anm_by_key("f_s08");
                out[3] = face_anm_by_key("f_s03");
                break;
            default: break;
        }
    } else if (variant_is_last_word(g.stage_variant)) {
        static const char *const kLwFace[6] = {
            "f_al", "f_rs", "f_sk", "f_ym", "f_yy", "f_yk",
        };
        out[2] = face_anm_by_key(kLwFace[g.stage_variant - 21]);
    }
}

bool ecl_draw_enemy(Game &g, const Enemy &e)
{
    if (s_rt == nullptr || e.ecl_slot < 0 || e.ecl_slot >= kMaxEcl) return false;
    EState &st = s_rt->ents[e.ecl_slot];
    if (!st.used) return false;
    if ((st.flags & 0x10u) != 0) return true;   // 0x10 hidden: nothing drawn
    float dir = 0.0f;
    if (st.vx != 0.0f || st.vy != 0.0f) dir = atan2f(st.vy, st.vx);
    const auto place_sat = [&](int slot) {
        const AnmVm &vm = st.anim[slot];
        if (vm.script_index < 0) return;
        AnmVm copy = vm;
        if (copy.type != 0) {
            copy.rot_z = norm_angle_cl(copy.rot_z + (slot == 1 ? dir : -dir));
        }
        const bool use_main = (st.flags2 & 0x100) != 0;
        const float ox = use_main ? st.anim[0].pos2_x : copy.pos2_x;
        const float oy = use_main ? st.anim[0].pos2_y : copy.pos2_y;
        anm_draw(copy, e.x + ox, e.y + oy);
    };
    place_sat(1);
    if ((st.flags & 0x20u) == 0 && st.anim[0].file != nullptr) {
        AnmVm copy = st.anim[0];
        if ((st.flags & 0x2000000u) != 0) {
            copy.rot_z = dir;   // op145: rotation.z = direction (assignment)
        }
        anm_draw(copy, e.x + copy.pos2_x, e.y + copy.pos2_y);
    } else if (st.anim[0].file == nullptr && (st.flags & 0x20u) == 0) {
        return false;
    }
    place_sat(2);
    return true;
}

}  // namespace dm

namespace dm {

/* ------------------------------------------------------------------ */
/* Public helpers for effects / bullet extras                          */
/* ------------------------------------------------------------------ */

const Sprite *ecl_bullet_sprite(Game &g, int type, int color)
{
    return bullet_sprite(g, type, color);
}

uint8_t ecl_bullet_radius(int type)
{
    return bullet_radius(type);
}

bool ecl_fx_owner_pos(Game &g, int ecl_slot, float &sx, float &sy, uint32_t &flags)
{
    if (s_rt == nullptr || ecl_slot < 0 || ecl_slot >= kMaxEcl) return false;
    EState &st = s_rt->ents[ecl_slot];
    if (!st.used) return false;
    sx = screen_x(resolved_x(st));
    sy = screen_y(resolved_y(st));
    flags = st.flags;
    (void)g;
    return true;
}

void ecl_defeat_bosses(Game &g)
{
    if (s_rt == nullptr) return;
    for (int i = 0; i < kMaxEcl; ++i) {
        EState &st = s_rt->ents[i];
        if (!st.used || !st.boss) continue;
        st.flags &= ~0x40000000u;
        st.flags2 &= ~0x80u;
        st.thresholds[0] = st.thresholds[1] = st.thresholds[2] = st.thresholds[3] = -1;
        st.life = 0;
        if (st.enemy_slot >= 0 && g.enemies[st.enemy_slot].alive) {
            g.enemies[st.enemy_slot].ecl_flags = st.flags;
            g.enemies[st.enemy_slot].hp = 0;
            ecl_enemy_defeated(g, g.enemies[st.enemy_slot]);
        }
    }
}

void ecl_spell_ring_pos(Game &g, float &sx, float &sy)
{
    if (s_rt != nullptr && s_rt->spell_ring_fixed &&
        (g.spell_flags & 0x40u) != 0) {
        sx = screen_x(s_rt->spell_ring_x);
        sy = screen_y(s_rt->spell_ring_y);
        return;
    }
    if (s_rt != nullptr) {
        for (int i = 0; i < 8; ++i) {
            EState *b = s_rt->boss_slots[i];
            if (b != nullptr && b->used) {
                sx = screen_x(resolved_x(*b));
                sy = screen_y(resolved_y(*b));
                return;
            }
        }
    }
    sx = kOffX + 192.0f * kScale;
    sy = 150.0f;
}

}  // namespace dm
