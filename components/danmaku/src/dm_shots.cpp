/**
 * @file dm_shots.cpp
 * @brief Player shot system driven by the original .sht shot definitions.
 *
 * Mirrors the original shot streams: 128 live shots, stream selection by power,
 * human/focused variant, bomb streams, option shots/lasers and the per-shot
 * update callbacks (homing, accelerating, player laser, option laser).
 */
#include "dm_game_internal.h"

#include <math.h>
#include <string.h>

#include "esp_log.h"

namespace dm {
namespace {

constexpr const char *TAG = "dm_shots";
inline uint16_t C_WHITE_FN() { return rgb(255, 255, 255); }
#define C_WHITE C_WHITE_FN()
inline uint16_t COL(uint8_t r, uint8_t g, uint8_t b) { return rgb(r, g, b); }
constexpr float kPi = 3.14159265358979f;

inline float wrap_angle(float a)
{
    while (a > kPi) a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}

// PlayerOptionKind kinds: 1 Yukari, 2 Alice, 3 RemiliaTeam, 4 RemiliaSolo,
// 5 Yuyuko, 6 YoumuTeam, 7 YoumuSolo (table from legacy PlayerOptions::initialize).
void option_kinds_for_character(int character, uint8_t out[4])
{
    for (int i = 0; i < 4; ++i) out[i] = 0;
    switch (character) {
        case 0: out[0] = 1; break;                              // Reimu team (Yukari)
        case 1: out[0] = 2; break;                              // Marisa team (Alice)
        case 2: for (int i = 0; i < 4; ++i) out[i] = 3; break;  // Sakuya team (Remilia x4)
        case 3: out[0] = out[1] = 5; break;                     // Youmu team (Yuyuko x2)
        case 5: out[0] = 1; break;                              // Yukari solo? (index5: Yukari)
        case 7: out[0] = 2; break;                              // Alice solo
        case 9: for (int i = 0; i < 4; ++i) out[i] = 4; break;  // Remilia solo x4
        case 10: out[2] = 7; break;                             // Youmu solo
        case 11: out[0] = out[1] = 5; break;                    // Yuyuko solo x2
        default: break;
    }
}

// Legacy player_direction codes: 1 down, 2 up, 3 right, 4 left, 5 down-right,
// 6 down-left, 7 up-right, 8 up-left (verified against player_direction()).
int movement_direction_code(float dx, float dy)
{
    const bool l = dx < -0.25f, r = dx > 0.25f, u = dy < -0.25f, d = dy > 0.25f;
    if (r && d) return 5;
    if (l && d) return 6;
    if (r && u) return 7;
    if (l && u) return 8;
    if (d) return 1;
    if (u) return 2;
    if (r) return 3;
    if (l) return 4;
    return 0;
}

void turn_youmu(Player &p, int idx, int dir)
{
    static const float directions[9] = {
        0, 1.57079637f, -1.57079637f, 0, kPi, 0.78539819f,
        2.3561945f, -0.78539819f, -2.3561945f,
    };
    if (dir <= 0 || dir > 8) return;
    float target = directions[dir];
    float diff = fabsf(target - p.option_shot_angle[idx]);
    if (diff > kPi) {
        target += (p.option_shot_angle[idx] <= target) ? -2.0f * kPi : 2.0f * kPi;
        diff = fabsf(target - p.option_shot_angle[idx]);
    }
    if (diff <= 1.57079637f) {
        p.option_shot_angle[idx] = wrap_angle(p.option_shot_angle[idx] + (target - p.option_shot_angle[idx]) * 0.07f);
    } else {
        p.option_shot_angle[idx] = wrap_angle(target);
    }
}

// Per-frame option update, ported from legacy PlayerOptions::update().
void update_options(Game &g)
{
    Player &p = g.player;
    // Record movement history (index 15 ~ 15 frames ago) for trailing options.
    for (int i = 15; i > 0; --i) {
        p.pos_hist[i][0] = p.pos_hist[i - 1][0];
        p.pos_hist[i][1] = p.pos_hist[i - 1][1];
    }
    p.pos_hist[0][0] = p.x;
    p.pos_hist[0][1] = p.y;
    const float dx = p.x - float(p.prev_px);
    const float dy = p.y - float(p.prev_py);
    p.prev_px = int(p.x);
    p.prev_py = int(p.y);
    const int dir = movement_direction_code(dx, dy);

    uint8_t want[4];
    option_kinds_for_character(g.character, want);
    // For teams, options live only in human/youkai form (PlayerForm rules):
    // focused = team options (table kinds), unfocused = none except Youmu team's
    // slot 2 (YoumuTeam) which is active in both forms. Solos: active always.
    uint8_t active_kind[4];
    if (g.character < 4) {
        for (int i = 0; i < 4; ++i) {
            active_kind[i] = p.focus ? want[i] : ((g.character == 3 && i == 2) ? 6 : 0);
        }
    } else {
        for (int i = 0; i < 4; ++i) active_kind[i] = want[i];
    }

    const bool shooting = p.shooting_timer >= 0;
    float enemy_x = 0, enemy_y = 0;
    bool has_enemy = false;
    if (shooting) {
        float best = 1e9f;
        for (int i = 0; i < kMaxEnemies; ++i) {
            const Enemy &e = g.enemies[i];
            if (!e.alive) continue;
            const float d = (e.x - p.x) * (e.x - p.x) + (e.y - p.y) * (e.y - p.y);
            if (d < best) { best = d; enemy_x = e.x; enemy_y = e.y; has_enemy = true; }
        }
    }

    for (int i = 0; i < 4; ++i) {
        const uint8_t kind = active_kind[i];
        if (kind != p.option_kind[i] || kind == 0) {
            p.option_kind[i] = kind;
            p.option_state[i] = kind != 0 ? 1 : 0;
            p.option_timer[i] = 0;
            if (kind != 0) {
                p.option_center[i][0] = p.x;
                p.option_center[i][1] = p.y;
                p.option_vel[i][0] = p.option_vel[i][1] = 0.0f;
                p.option_orbit_a[i] = 0.0f;
                if (kind == 1 || kind == 2) {
                    p.options[i][0] = p.x;
                    p.options[i][1] = p.y - (kind == 1 ? 96.0f : 32.0f);
                    if (p.options[i][1] < 32.0f) p.options[i][1] = 32.0f;
                } else if (kind == 5) {
                    p.option_orbit_a[i] = i == 0 ? 0.0f : -kPi;
                } else if (kind == 6 || kind == 7) {
                    p.option_shot_angle[i] = -kPi * 0.5f;
                } else if (kind == 3 || kind == 4) {
                    p.option_orbit_a[i] = (i & 1) ? kPi : 0.0f;
                }
            }
        }
        uint8_t &st = p.option_state[i];
        if (kind == 0 || st == 0) {
            p.options[i][0] = p.x;
            p.options[i][1] = p.y;
            continue;
        }
        p.option_timer[i]++;
        switch (kind) {
            case 1: {  // Yukari: spring approach above player (or enemy while shooting)
                if (st == 1) {
                    p.options[i][0] = p.x;
                    p.options[i][1] = p.y - 96.0f;
                    if (p.options[i][1] < 32.0f) p.options[i][1] = 32.0f;
                    st = 2;
                    break;
                }
                bool to_enemy = (p.option_timer[i] >= 10 && shooting && has_enemy);
                float tx = to_enemy ? enemy_x : p.x;
                float ty = (to_enemy ? enemy_y + 32.0f : p.y - 96.0f);
                if (ty < 32.0f) ty = 32.0f;
                const float rate = 1.0f / 16.0f;
                float des_x = (tx - p.options[i][0]) * rate;
                float des_y = (ty - p.options[i][1]) * rate;
                p.option_vel[i][0] += (des_x - p.option_vel[i][0]) * 0.2f;
                p.option_vel[i][1] += (des_y - p.option_vel[i][1]) * 0.2f;
                p.options[i][0] += p.option_vel[i][0];
                p.options[i][1] += p.option_vel[i][1];
                if (fabsf(p.option_vel[i][0]) < 0.05f) p.option_vel[i][0] = 0.0f;
                if (!to_enemy && p.option_timer[i] < 10) p.option_timer[i] = 10;  // settle
                break;
            }
            case 2:  // Alice: directly above player by 32
                st = 2;
                p.options[i][0] = p.x;
                p.options[i][1] = p.y - 32.0f;
                break;
            case 3: case 4: {  // Remilia team/solo: 4 slots orbiting offsets
                st = 2;
                static const float ox[4] = {-30, -10, 10, 30};
                static const float oy[4] = {-16, -32, -32, -16};
                static const float da[4] = {
                    0.0258948f, -0.0351707f, 0.0351707f, -0.0258948f,
                };
                const float tcx = p.x + ox[i], tcy = p.y + oy[i];
                if (p.option_timer[i] < 12) {
                    p.option_center[i][0] = tcx;
                    p.option_center[i][1] = tcy;
                } else {
                    p.option_center[i][0] += (tcx - p.option_center[i][0]) * 0.2f;
                    p.option_center[i][1] += (tcy - p.option_center[i][1]) * 0.2f;
                    p.option_orbit_a[i] = wrap_angle(p.option_orbit_a[i] + da[i]);
                }
                p.options[i][0] = p.option_center[i][0] + cosf(p.option_orbit_a[i]) * 8.0f;
                p.options[i][1] = p.option_center[i][1] + sinf(p.option_orbit_a[i]) * 8.0f;
                break;
            }
            case 5: {  // Yuyuko: 2 slots orbiting beside player
                st = 2;
                const float s = i == 0 ? -1.0f : 1.0f;
                const float tx = p.x + s * 32.0f;
                p.option_orbit_a[i] = wrap_angle(p.option_orbit_a[i] + s * 0.0523599f);
                p.option_center[i][0] += (tx - p.option_center[i][0]) * 0.09f;
                p.option_center[i][1] += (p.y - p.option_center[i][1]) * 0.09f;
                p.options[i][0] = p.option_center[i][0] + cosf(p.option_orbit_a[i]) * 6.0f;
                p.options[i][1] = p.option_center[i][1] + sinf(p.option_orbit_a[i]) * 6.0f;
                break;
            }
            case 6: case 7: {  // Youmu team / solo: trailing orbit + facing
                st = 2;
                p.option_orbit_a[i] = wrap_angle(p.option_orbit_a[i] + 0.0523599f);
                const float hx = p.pos_hist[15][0], hy = p.pos_hist[15][1];
                p.option_center[i][0] += (hx - p.option_center[i][0]) * 0.05f;
                p.option_center[i][1] += (hy - p.option_center[i][1]) * 0.05f;
                p.options[i][0] = p.option_center[i][0] + cosf(p.option_orbit_a[i]) * 8.0f;
                p.options[i][1] = p.option_center[i][1] + sinf(p.option_orbit_a[i]) * 8.0f;
                if (kind == 6 || !p.focus) turn_youmu(p, i, dir);
                break;
            }
            default:
                break;
        }
    }
    p.orbit_angle = p.option_shot_angle[2];
    p.option_angle = -kPi * 0.5f;   // original option_angle stays -pi/2
}

// Raw 56-byte ShotDefinition layout from the archive.
struct DefView {
    int16_t interval;
    int16_t phase;
    float ox, oy;
    float sx, sy;
    float angle;
    float speed;
    int16_t damage;
    int16_t gauge;
    int16_t option;
    int16_t kind;       // reserved22 -> shot.kind
    int16_t animation;
    int16_t sound;
    uint32_t create;
    uint32_t update;
    uint32_t draw;
    uint32_t hit;
};

inline DefView view(const uint8_t *p)
{
    DefView d{};
    memcpy(&d, p, sizeof(DefView));
    return d;
}

inline float aim_angle(float from_x, float from_y, float to_x, float to_y)
{
    return atan2f(to_y - from_y, to_x - from_x);
}

// The player's forward target: nearest live enemy (used by EnemyAimed).
bool find_enemy_target(const Game &g, float x, float y, float *ox, float *oy)
{
    float best = 1e9f;
    bool found = false;
    for (int i = 0; i < kMaxEnemies; ++i) {
        const Enemy &e = g.enemies[i];
        if (!e.alive) continue;
        const float dx = e.x - x, dy = e.y - y;
        const float d = dx * dx + dy * dy;
        if (d < best) {
            best = d;
            *ox = e.x;
            *oy = e.y;
            found = true;
        }
    }
    return found;
}

bool init_shot(Game &g, PlayerShot &s, const DefView &d)
{
    if (d.option < 0 || d.option > 4) return false;
    if (d.option) {
        const int slot = d.option - 1;
        s.option = uint8_t(d.option);
        // Inactive option slots (e.g. unfocused team form) do not fire.
        if (g.player.option_state[slot] == 0) return false;
        s.x = g.player.options[slot][0] + d.ox;
        s.y = g.player.options[slot][1] + d.oy;
    } else {
        s.option = 0;
        s.x = g.player.x + d.ox;
        s.y = g.player.y + d.oy;
    }
    s.size_x = d.sx;
    s.size_y = d.sy;
    s.angle = d.angle;
    s.speed = d.speed;
    s.vx = cosf(d.angle) * d.speed;
    s.vy = sinf(d.angle) * d.speed;
    s.timer = 0;
    s.focused = g.player.focus ? 1 : 0;
    s.kind = d.kind;
    s.damage = d.damage;
    s.animation_index = d.animation;
    s.gauge_bonus = (g.character & 1) && d.gauge > 0;
    return true;
}

bool create_shot(Game &g, PlayerShot &s, int frame, const uint8_t *defp)
{
    const DefView d = view(defp);
    if (d.create == 4) {  // Laser
        if (d.phase < 0 || d.phase >= 3) return false;
        PlayerShotLaserSlot &slot = g.player.lasers[d.phase];
        if (slot.shot >= 0) {
            if (slot.def != defp) {
                g.pshots[slot.shot].state = 0;
                slot.shot = -1;
            }
            return false;
        }
        slot.timer = 999;
        slot.shot = int16_t(&s - &g.pshots[0]);
        slot.def = defp;
        s.laser_slot = d.phase;
        s.interval = d.interval;
        if (!init_shot(g, s, d)) {
            slot.shot = -1;
            slot.def = nullptr;
            return false;
        }
        for (int k = 0; k < 32; ++k) s.history[k * 2] = -999.0f;
        s.x = -999.0f;
        return true;
    }
    if ((d.create == 2 || d.create == 8) && g.player.bombs <= 0 &&
        g.player.death_timer > 0) {
        // Outside bombs are unavailable while bombing; kept simple.
    }
    if (d.interval <= 0) return false;
    if (frame % d.interval != d.phase) return false;
    if (!init_shot(g, s, d)) return false;
    const float half_pi = kPi * 0.5f;
    switch (d.create) {
        case 1:  // EnemyAimed
        case 5: {  // TargetAimed
            float tx = 0, ty = 0;
            if (d.create == 1) {
                if (!find_enemy_target(g, s.x, s.y, &tx, &ty)) return true;
            } else {
                if (!find_enemy_target(g, s.x, s.y, &tx, &ty)) return true;
            }
            const float angle = aim_angle(s.x, s.y, tx, ty) + d.angle + half_pi;
            s.speed = d.speed * 1.5f;
            s.vx = cosf(angle) * s.speed;
            s.vy = sinf(angle) * s.speed;
            s.angle = angle;
            break;
        }
        case 6: {  // OptionAimed
            const float angle = g.player.option_angle + d.angle + half_pi;
            s.vx = cosf(angle) * s.speed;
            s.vy = sinf(angle) * s.speed;
            s.angle = angle;
            break;
        }
        case 7: {  // RandomSpread
            const float a = (float(rand()) / float(RAND_MAX) * 2.0f - 1.0f) *
                            kPi / 48.0f - half_pi;
            s.angle = a;
            s.vx = cosf(a) * s.speed;
            s.vy = sinf(a) * s.speed;
            break;
        }
        case 8: {  // OrbitAimed
            const float angle = g.player.orbit_angle + d.angle;
            s.vx = cosf(angle) * s.speed;
            s.vy = sinf(angle) * s.speed;
            s.angle = angle;
            break;
        }
        default:
            break;
    }
    return true;
}

int select_stream(const Game &g, int focus)
{
    if (!g.shots_ready) return -1;
    const int n = g.shot_stream_count[focus];
    const uint8_t *data = g.shot_data[focus];
    if (data == nullptr || n <= 0) return -1;
    for (int i = 0; i < n; ++i) {
        if (g.player.power < g.shot_streams[focus][i].power_limit) return i;
    }
    return -1;
}

void emit_stream(Game &g, int focus, int frame)
{
    const int sidx = select_stream(g, focus);
    if (sidx < 0) return;
    const ShotStreamRT &st = g.shot_streams[focus][sidx];
    int index = 0;
    for (int i = 0; i < kMaxPlayerShots && index < st.count; ++i) {
        PlayerShot &s = g.pshots[i];
        if (s.state != 0) continue;
        while (index < st.count) {
            const uint8_t *defp = st.defs + size_t(index) * 56;
            ++index;
            if (create_shot(g, s, frame, defp)) {
                s.state = 1;
                s.def = defp;
                s.update = uint8_t(view(defp).update);
                s.draw = uint8_t(view(defp).draw);
                s.hit = uint8_t(view(defp).hit);
                break;
            }
            if (index >= st.count) return;
        }
    }
}

void update_shot(Game &g, PlayerShot &s)
{
    switch (s.update) {
        case 1: {  // Homing
            if (s.state == 1 && s.timer < 40 && (s.timer & 1) == 0) {
                float tx = 0, ty = 0;
                if (find_enemy_target(g, s.x, s.y, &tx, &ty)) {
                    float x = tx - s.x, y = ty - s.y;
                    const float m = sqrtf(x * x + y * y);
                    if (m > 0.01f) {
                        const float sp = s.speed;
                        x = x / m * sp + s.vx;
                        y = y / m * sp + s.vy;
                        const float mag = sqrtf(x * x + y * y);
                        const float sp2 = mag > 10.0f ? 10.0f : (mag < 1.0f ? 1.0f : mag);
                        s.speed = sp2;
                        s.vx = x * sp2 / (mag > 0.001f ? mag : 1.0f);
                        s.vy = y * sp2 / (mag > 0.001f ? mag : 1.0f);
                    }
                }
            } else if (s.speed < 10.0f) {
                s.speed += 0.33333334f;
                const float m = sqrtf(s.vx * s.vx + s.vy * s.vy);
                if (m > 0.001f) {
                    s.vx = s.vx * s.speed / m;
                    s.vy = s.vy * s.speed / m;
                }
            }
            s.angle = atan2f(s.vy, s.vx);
            break;
        }
        case 3:  // Accelerating
            if (s.state == 1) {
                s.vy -= (float(rand()) / float(RAND_MAX)) * 0.1f + 0.27f;
            }
            break;
        case 4: {  // Player laser
            if (s.laser_slot < 0 || s.laser_slot >= 3) break;
            PlayerShotLaserSlot &slot = g.player.lasers[s.laser_slot];
            if (slot.timer <= 0) {
                slot.timer = 0;
                slot.shot = -1;
                s.state = 0;
                break;
            }
            s.x += s.def != nullptr ? float(view(s.def).ox) : 0.0f;
            s.scale_y = s.y / 14.0f;
            s.size_y = s.y;
            s.y = s.y * 0.5f;
            if (slot.timer < 100) slot.timer--;
            if (g.player.focus) { /* gauge tint handled in draw */ }
            break;
        }
        case 5: {  // Option laser
            if (s.laser_slot < 0 || s.laser_slot >= 3) break;
            PlayerShotLaserSlot &slot = g.player.lasers[s.laser_slot];
            const int oidx = (s.option >= 1 && s.option <= 4) ? int(s.option) - 1 : 0;
            const bool option_active = g.player.option_state[oidx] != 0;
            if (slot.shot != int16_t(&s - &g.pshots[0]) || !option_active ||
                g.player.death_timer > 0) {
                slot.shot = -1;
                s.update = 0;
                if (!option_active) break;
            }
            for (int k = 31; k > 0; --k) {
                s.history[k * 2] = s.history[(k - 1) * 2];
                s.history[k * 2 + 1] = s.history[(k - 1) * 2 + 1] - 1.0f;
            }
            s.history[0] = s.x;
            s.history[1] = s.y;
            s.x = g.player.options[oidx][0];
            s.y = g.player.options[oidx][1] - 208.0f;
            s.size_y = 448.0f;
            break;
        }
        default:
            break;
    }
}

}  // namespace

bool shots_ready(const Game &g) { return g.shots_ready; }

void shots_reset(Game &g)
{
    memset(g.pshots, 0, sizeof(g.pshots));
    for (int i = 0; i < 3; ++i) {
        g.player.lasers[i].timer = 0;
        g.player.lasers[i].shot = -1;
        g.player.lasers[i].def = nullptr;
    }
    for (int i = 0; i < 4; ++i) {
        g.player.option_state[i] = 0;
        g.player.option_kind[i] = 0;
        g.player.option_timer[i] = 0;
        g.player.option_shot_angle[i] = 0;
        g.player.options[i][0] = g.player.x;
        g.player.options[i][1] = g.player.y;
        g.player.option_center[i][0] = g.player.x;
        g.player.option_center[i][1] = g.player.y;
    }
    g.player.option_angle = -1.57079637f;
    g.player.orbit_angle = 0;
    g.player.shooting_timer = -1;
    g.shots_ready = false;
    g.shot_stream_count[0] = g.shot_stream_count[1] = 0;
}

void shots_load(Game &g)
{
    g.shot_stream_count[0] = g.shot_stream_count[1] = 0;
    bool ok = true;
    for (int focus = 0; focus < 2; ++focus) {
        const uint8_t *data = g.shot_data[focus];
        if (data == nullptr) {
            ok = false;
            continue;
        }
        {
            // ShotProfile header (56 bytes, see legacy ShotResource.hpp).
            auto rd_f = [&](int off) { float v; memcpy(&v, data + off, 4); return v; };
            auto rd_i = [&](int off) { int32_t v; memcpy(&v, data + off, 4); return v; };
            ShotProfileLite sp;
            sp.initial_bombs = rd_f(4);
            sp.deathbomb_limit = rd_i(8);
            sp.hit_size = rd_f(12);
            sp.graze_size = rd_f(16);
            sp.item_homing = rd_f(20);
            sp.item_radius = rd_f(24);
            sp.item_collect_line = rd_f(28);
            sp.normal_speed = rd_f(36);
            sp.focus_speed = rd_f(40);
            sp.normal_diag = rd_f(44);
            sp.focus_diag = rd_f(48);
            sp.item_fall = rd_f(52);
            g.player.profile[focus] = sp;
        }
        uint16_t stream_count = 0;
        memcpy(&stream_count, data + 2, 2);
        if (stream_count == 0 || stream_count > 16) {
            ok = false;
            continue;
        }
        g.shot_stream_count[focus] = stream_count;
        for (int i = 0; i < stream_count; ++i) {
            const uint8_t *table = data + 56 + size_t(i) * 8;
            uint32_t cursor = 0;
            int32_t limit = 0;
            memcpy(&cursor, table, 4);
            memcpy(&limit, table + 4, 4);
            size_t count = 0;
            while (size_t(cursor) + 56 <= 1024 * 1024) {
                int16_t interval = 0;
                memcpy(&interval, data + cursor, 2);
                if (interval < 0) break;
                // Conservatively stop at the next cursor: definitions are
                // contiguous 56-byte records until a negative interval.
                ++count;
                cursor += 56;
                if (count > 64) break;
            }
            g.shot_streams[focus][i].power_limit = limit;
            g.shot_streams[focus][i].defs = data + 0;  // patched below
            g.shot_streams[focus][i].count = int32_t(count);
            // Re-read the real start cursor.
            uint32_t start = 0;
            memcpy(&start, table, 4);
            g.shot_streams[focus][i].defs = data + start;
        }
    }
    g.shots_ready = ok && g.shot_stream_count[0] > 0 && g.shot_stream_count[1] > 0;
    ESP_LOGI(TAG, "shots loaded=%d streams=%d/%d", g.shots_ready ? 1 : 0,
             g.shot_stream_count[0], g.shot_stream_count[1]);
}

void shots_tick(Game &g)
{
    if (!g.shots_ready) return;
    Player &p = g.player;
    // Auto shooting pulse (same 20-frame cadence as the original).
    if (p.shooting_timer < 0) p.shooting_timer = 0;
    const int frame = p.shooting_timer;
    if (p.death_timer == 0 && (g.game_flags & 0x2000u) == 0) {
        emit_stream(g, p.focus ? 1 : 0, frame);
    }
    p.shooting_timer++;
    if (p.shooting_timer >= 20) p.shooting_timer = -1;
    if (p.shooting_timer < 0) p.shooting_timer = 0;

    // Options follow the original per-character option behaviours.
    update_options(g);

    for (int i = 0; i < kMaxPlayerShots; ++i) {
        PlayerShot &s = g.pshots[i];
        if (s.state == 0) continue;
        update_shot(g, s);
        if (s.state == 0) continue;
        if (s.update != 4 && s.update != 5) {
            const float rate = 1.0f;
            s.x += s.vx * rate;
            s.y += s.vy * rate;
        }
        if (s.update != 4 && s.update != 5 && s.update != 5) {
            if (s.y < -64.0f || s.y > kScreenH + 64.0f || s.x < -64.0f ||
                s.x > kScreenW + 64.0f) {
                s.state = 0;
                continue;
            }
        }
        s.timer++;
    }
}

void shots_damage_enemy(Game &g, Enemy &e)
{
    if (!g.shots_ready) return;
    // Original combat gates: game_flags 0x2000 absorbs player shots (time items,
    // no HP damage); enemy flags 0x40 hit enable and 0x830 mask (0x10/0x20/0x800).
    if ((g.game_flags & 0x2000u) != 0) return;
    if (e.ecl_slot >= 0 &&
        ((e.ecl_flags & 0x40u) == 0 || (e.ecl_flags & 0x830u) != 0 || e.ecl_frozen)) {
        return;
    }
    const float esize = float(e.hit_r) * 2.0f;
    const float ex0 = e.x - esize * 0.5f, ex1 = e.x + esize * 0.5f;
    const float ey0 = e.y - esize * 0.5f, ey1 = e.y + esize * 0.5f;
    int total = 0;
    for (int i = 0; i < kMaxPlayerShots; ++i) {
        PlayerShot &s = g.pshots[i];
        if (s.state != 1) continue;
        bool hit = false;
        if (s.kind == 5) {
            // Option laser: vertical damage strip along this shot's column.
            const float sx = s.x;
            hit = !(ex1 < sx - 8.0f) && !(ex0 > sx + 8.0f);
        } else {
            const float sx0 = s.x - s.size_x * 0.5f, sx1 = s.x + s.size_x * 0.5f;
            const float sy0 = s.y - s.size_y * 0.5f, sy1 = s.y + s.size_y * 0.5f;
            hit = !(ex1 < sx0) && !(ex0 > sx1) && !(ey1 < sy0) && !(ey0 > sy1);
        }
        if (!hit) continue;
        if ((s.kind == 4 || s.kind == 5) && (s.timer & 1)) continue;
        int dmg = s.damage;
        if (g.player.death_timer > 0 || g.mode != Mode::Playing) continue;
        total += dmg < 1 ? 1 : dmg;
        if (s.kind != 4 && s.kind != 5 && s.kind != 6) {
            if (s.state == 1) {
                s.state = 2;
                if (s.kind != 3) {
                    s.vx /= 8.0f;
                    s.vy /= 8.0f;
                }
            }
        }
    }
    if (gauge_youkai_bonus(g)) total = total * 106 / 100;
    if (total > 0) {
        // Enemy flag 0x8 enables HP deduction; with 0x40 on and 0x8 off bullets
        // still register hits, flash and score without reducing HP.
        if (e.ecl_slot < 0 || (e.ecl_flags & 0x8u) != 0) {
            e.hp -= total;
        } else {
            g.score += uint32_t(total);
        }
        e.flash = 3;
        g.sfx_seq[SFX_HIT]++;
    }
}

void shots_render(Game &g)
{
    for (int i = 0; i < kMaxPlayerShots; ++i) {
        const PlayerShot &s = g.pshots[i];
        if (s.state == 0) continue;
        if (s.kind == 5) {
            // Option laser: bright vertical strip from the option upward.
            const float sx = s.x;
            gfx_fill_blend(int(sx) - 5, 42, 10, kScreenH - 72,
                           g.player.focus ? COL(255, 210, 120)
                                          : COL(140, 200, 255), 90);
            gfx_fill_blend(int(sx) - 2, 42, 4, kScreenH - 72, C_WHITE, 170);
            continue;
        }
        if (s.kind == 4) {
            // Player laser: a tall beam over the player.
            gfx_fill_blend(int(s.x) - 4, 42, 8, int(s.size_y),
                           COL(200, 230, 255), 110);
            gfx_fill_blend(int(s.x) - 1, 42, 2, int(s.size_y), C_WHITE, 200);
            continue;
        }
        const Sprite &spr = s.state == 2 ? g.assets.b8[(4 + (i & 3)) % 16]
                                          : g.assets.b8[7];
        const int w = spr.w, h = spr.h;
        gfx_blit(spr, int(s.x) - w / 2, int(s.y) - h / 2);
    }
}

}  // namespace dm
