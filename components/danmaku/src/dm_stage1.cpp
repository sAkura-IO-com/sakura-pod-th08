#include "dm_game_internal.h"

namespace dm {
namespace {

const Sprite *blue(Game &g) { return g.assets.fairy_blue; }
const Sprite *red(Game &g) { return g.assets.fairy_red; }
const Sprite *yellow(Game &g) { return g.assets.fairy_yel; }

Enemy *spawn(Game &g, const Sprite *frames, float x, float y, float vx,
             float vy, int hp, int pattern, float stop_y, int score)
{
    Enemy *e = spawn_enemy(g, frames, 8, x, y, vx, vy, hp, pattern, stop_y, score);
    if (e != nullptr) {
        e->amp = 0.0f;
        e->freq = 1.0f;
        e->wave_phase = float((int(x) * 7 + int(y) * 13) % 360);
    }
    return e;
}

/* 1. Intro --------------------------------------------------------------- */
bool seg_intro(Game &g, int t)
{
    (void)g;
    return t >= 190;
}

/* 2. Aimed fairy line ---------------------------------------------------- */
bool seg_wave1(Game &g, int t)
{
    if (t < 300 && t % 45 == 0) {
        const int i = t / 45;
        Enemy *e = spawn(g, blue(g), 80.0f + float(i) * 60.0f, -30.0f, 0.0f,
                         1.9f, 24, P_AIM3, 95.0f + float(i % 3) * 34.0f, 1200);
        if (e != nullptr) {
            e->amp = 26.0f;
            e->freq = 1.1f;
        }
    }
    return t >= 470;
}

/* 3. Side fairies with rings -------------------------------------------- */
bool seg_wave2(Game &g, int t)
{
    if (t < 340 && t % 55 == 0) {
        const int i = t / 55;
        const bool left = (i & 1) == 0;
        Enemy *e = spawn(g, i & 2 ? red(g) : blue(g), left ? -24.0f : 484.0f,
                         84.0f + float(i) * 16.0f, left ? 1.8f : -1.8f, 0.15f,
                         30, P_RING, -1.0f, 1500);
        (void)e;
    }
    return t >= 500;
}

/* 4. V formation with rice bullets -------------------------------------- */
bool seg_wave3(Game &g, int t)
{
    if (t < 220 && t % 18 == 0) {
        const int i = t / 18;
        const float offset = float(i - 6) * 34.0f;
        Enemy *e = spawn(g, yellow(g), 230.0f + offset, -40.0f,
                         offset * 0.006f, 2.3f, 26, P_RICE,
                         110.0f + float(i % 4) * 20.0f, 1400);
        if (e != nullptr) e->amp = 30.0f;
    }
    return t >= 430;
}

/* 5. Elite fairy wave (midboss feel) ------------------------------------ */
bool seg_elite(Game &g, int t)
{
    if (t == 0) {
        Enemy *e = spawn(g, red(g), 230.0f, -40.0f, 0.0f, 1.4f, 260,
                         P_MIDBOSS, 120.0f, 12000);
        if (e != nullptr) {
            e->amp = 90.0f;
            e->freq = 0.9f;
            e->base_x = 230.0f;
            e->hit_r = 22;
            g.midboss_alive = 1;
        }
        set_banner(g, "MIDBOSS", nullptr, 110);
    }
    if (g.midboss_alive != 0) {
        bool found = false;
        for (int i = 0; i < kMaxEnemies; ++i) {
            if (g.enemies[i].alive && g.enemies[i].hit_r == 22) found = true;
        }
        if (!found) g.midboss_alive = 0;
    }
    return (g.midboss_alive == 0 && t > 60) || t > 60 * 45;
}

/* 6. Spiral rain --------------------------------------------------------- */
bool seg_wave4(Game &g, int t)
{
    if (t < 360 && t % 32 == 0) {
        const int i = t / 32;
        Enemy *e = spawn(g, i & 1 ? yellow(g) : blue(g),
                         60.0f + float((i * 97) % 340), -30.0f, 0.0f, 1.5f,
                         28, P_SPIRAL, 80.0f + float(i % 3) * 42.0f, 1500);
        if (e != nullptr) e->amp = 40.0f;
    }
    return t >= 470;
}

/* 7. Boss entrance ------------------------------------------------------- */
bool seg_boss_intro(Game &g, int t)
{
    if (t == 0) {
        spawn_boss(g, 230.0f, -50.0f, 700);
        set_banner(g, "WRIGGLE NIGHTBUG", "STAGE 1 BOSS", 150);
    }
    return t >= 110;
}

/* 8. Boss fight ---------------------------------------------------------- */
bool seg_boss(Game &g, int t)
{
    if (g.boss_alive == 0) return true;
    if (t > 60 * 95) {
        // Timeout: clear the field and let the stage close out.
        clear_enemy_bullets(g, true);
        for (int i = 0; i < kMaxEnemies; ++i) {
            if (g.enemies[i].alive && g.enemies[i].boss) g.enemies[i].alive = 0;
        }
        g.boss_alive = 0;
        return true;
    }
    return false;
}

/* 9. Stage clear --------------------------------------------------------- */
bool seg_clear(Game &g, int t)
{
    (void)g;
    return t >= 260;
}

}  // namespace

const StageSegment kStage1Segments[] = {
    {"STAGE 1", "SONG OF THE NIGHT SPARROW", seg_intro},
    {nullptr, nullptr, seg_wave1},
    {nullptr, nullptr, seg_wave2},
    {nullptr, nullptr, seg_wave3},
    {nullptr, nullptr, seg_elite},
    {"", "", seg_wave4},
    {nullptr, nullptr, seg_boss_intro},
    {nullptr, nullptr, seg_boss},
    {"STAGE CLEAR", "THANK YOU FOR PLAYING", seg_clear},
};

const int kStage1SegmentCount = int(sizeof(kStage1Segments) / sizeof(kStage1Segments[0]));

}  // namespace dm
