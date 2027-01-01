/**
 * @file dm_anm.cpp
 * @brief TH08 ANM bytecode runtime (see dm_anm.h).
 *
 * Ported from the original semantics documented in the legacy reference
 * (archive/legacy-th08/.../AnmExecutor.cpp), restricted to the 2D sprite
 * features the enemy/boss animation files actually use.
 */
#include "dm_anm.h"

#include <math.h>
#include <string.h>

namespace dm {
namespace {

constexpr float kPi = 3.1415927410125732f;
constexpr float kTwoPi = 6.283185482025147f;

inline int32_t wadd(int32_t a, int32_t b) { return int32_t(uint32_t(a) + uint32_t(b)); }
inline int32_t wsub(int32_t a, int32_t b) { return int32_t(uint32_t(a) - uint32_t(b)); }
inline int32_t wmul(int32_t a, int32_t b) { return int32_t(uint32_t(a) * uint32_t(b)); }

inline float add_angle(float angle, float delta)
{
    angle += delta;
    int iterations = 0;
    while (angle > kPi) { angle -= kTwoPi; if (iterations++ > 16) break; }
    while (angle < -kPi) { angle += kTwoPi; if (iterations++ > 16) break; }
    return angle;
}

inline uint8_t mix_byte(uint8_t from, uint8_t to, float t)
{
    const int v = int(t * float(int(to) - int(from))) + int(from);
    return uint8_t(v < 0 ? 0 : (v > 255 ? 255 : v));
}

inline float ease_weight(float w, uint8_t mode)
{
    switch (mode) {
        case 1: return w * w;
        case 2: return w * w * w;
        case 3: { const float sq = w * w; return sq * sq; }
        case 4: { const float inv = 1.0f - w; return 1.0f - inv * inv; }
        case 5: { const float inv = 1.0f - w; return 1.0f - inv * inv * inv; }
        case 6: { const float inv = 1.0f - w; const float sq = inv * inv; return 1.0f - sq * sq; }
        default: return w;
    }
}

uint32_t s_anm_rng = 0x2468ace1u;
inline uint32_t anm_rand()
{
    s_anm_rng ^= s_anm_rng << 13;
    s_anm_rng ^= s_anm_rng >> 17;
    s_anm_rng ^= s_anm_rng << 5;
    return s_anm_rng;
}
inline float anm_rand_unit() { return float(anm_rand() & 0xFFFFFF) / float(0xFFFFFF); }

struct Insn {
    int16_t op;
    uint16_t size;
    int16_t time;
    uint16_t mask;
    const uint8_t *args;
};

inline bool decode_insn(const uint8_t *pc, Insn &out)
{
    memcpy(&out.op, pc, 2);
    memcpy(&out.size, pc + 2, 2);
    memcpy(&out.time, pc + 4, 2);
    memcpy(&out.mask, pc + 6, 2);
    out.args = pc + 8;
    return true;
}

inline int32_t raw_i(const Insn &in, int n)
{
    int32_t v = 0;
    memcpy(&v, in.args + n * 4, 4);
    return v;
}
inline float raw_f(const Insn &in, int n)
{
    float v = 0;
    memcpy(&v, in.args + n * 4, 4);
    return v;
}

int32_t *vm_ivar(AnmVm &vm, int32_t id)
{
    switch (id) {
        case 10000: return &vm.iv[0];
        case 10001: return &vm.iv[1];
        case 10002: return &vm.iv[2];
        case 10003: return &vm.iv[3];
        case 10008: return &vm.ic[0];
        case 10009: return &vm.ic[1];
        default: return nullptr;
    }
}

float *vm_fvar(AnmVm &vm, int32_t id)
{
    switch (id) {
        case 10004: return &vm.fv[0];
        case 10005: return &vm.fv[1];
        case 10006: return &vm.fv[2];
        case 10007: return &vm.fv[3];
        default: return nullptr;
    }
}

int32_t vm_get_i(AnmVm &vm, int32_t id)
{
    if (int32_t *p = vm_ivar(vm, id)) return *p;
    if (float *p = vm_fvar(vm, id)) return int32_t(*p);
    return id;
}

float vm_get_f(AnmVm &vm, int32_t id)
{
    if (int32_t *p = vm_ivar(vm, id)) return float(*p);
    if (float *p = vm_fvar(vm, id)) return *p;
    return float(id);
}

void set_sprite(AnmVm &vm, int index)
{
    if (vm.file == nullptr) return;
    if (index < 0 || index >= int(vm.file->sprite_count)) return;
    vm.sprite_index = int16_t(index);
    vm.spr = &vm.file->sprites[index];
}

void advance(AnmVm &vm)
{
    if (vm.angvel_z != 0.0f) {
        vm.rot_z = add_angle(vm.rot_z, vm.angvel_z);
    }
    for (int i = 0; i < 7; ++i) {
        if (vm.it_end[i] <= 0) continue;
        vm.it_cur[i]++;
        float w;
        if (vm.it_cur[i] >= vm.it_end[i]) {
            w = 1.0f;
            vm.it_end[i] = 0;
        } else {
            w = float(vm.it_cur[i]) / float(vm.it_end[i]);
        }
        w = ease_weight(w, vm.it_mode[i]);
        switch (i) {
            case 0: {
                const float x = w * (vm.p1x - vm.p0x) + vm.p0x;
                const float y = w * (vm.p1y - vm.p0y) + vm.p0y;
                if (vm.use_pos_offset) { vm.pos2_x = x; vm.pos2_y = y; }
                else { vm.pos_x = x; vm.pos_y = y; }
                break;
            }
            case 1:
                vm.r = mix_byte(vm.c1_0[0], vm.c1_1[0], w);
                vm.g = mix_byte(vm.c1_0[1], vm.c1_1[1], w);
                vm.b = mix_byte(vm.c1_0[2], vm.c1_1[2], w);
                break;
            case 5:
                vm.r2 = mix_byte(vm.c2_0[0], vm.c2_1[0], w);
                vm.g2 = mix_byte(vm.c2_0[1], vm.c2_1[1], w);
                vm.b2 = mix_byte(vm.c2_0[2], vm.c2_1[2], w);
                break;
            case 2:
                vm.a = mix_byte(vm.a1_0, vm.a1_1, w);
                break;
            case 6:
                vm.a2 = mix_byte(vm.a2_0, vm.a2_1, w);
                break;
            case 3:
                vm.rot_z = add_angle((vm.r1z - vm.r0z) * w, vm.r0z);
                break;
            case 4:
                vm.scale_x = w * (vm.sc1x - vm.sc0x) + vm.sc0x;
                vm.scale_y = w * (vm.sc1y - vm.sc0y) + vm.sc0y;
                break;
        }
    }
    if (vm.scale_gr_y != 0.0f) vm.scale_y += vm.scale_gr_y;
    if (vm.scale_gr_x != 0.0f) vm.scale_x += vm.scale_gr_x;
    vm.time++;
}

}  // namespace

void anm_reset(AnmVm &vm) { vm = AnmVm{}; }

bool anm_start(const AnmFile *file, AnmVm &vm, int script)
{
    vm = AnmVm{};
    if (file == nullptr || file->base == nullptr) return false;
    if (script < 0 || script >= int(file->script_count)) return false;
    vm.file = file;
    vm.begin = file->base + file->offsets[script];
    vm.pc = vm.begin;
    vm.script_index = int16_t(script);
    vm.time = 0;
    if (anm_step(vm)) vm.script_index = -1;
    return true;
}

void anm_set_interrupt(AnmVm &vm, int16_t irq) { vm.pend_irq = irq; }

void anm_set_sprite(AnmVm &vm, int index)
{
    if (vm.file == nullptr) return;
    if (index < 0 || index >= int(vm.file->sprite_count)) return;
    vm.sprite_index = int16_t(index);
    vm.spr = &vm.file->sprites[index];
}

bool anm_step(AnmVm &vm)
{
    if (vm.pc == nullptr) return true;
    const Insn *unused_ = nullptr;
    (void)unused_;
    uint32_t budget = 0;
    auto jump = [&](int32_t offset, int32_t time) {
        vm.time = int16_t(time);
        vm.pc = vm.begin + offset;
    };
    auto interp = [&](uint32_t index, int32_t duration, uint8_t mode) {
        vm.it_cur[index] = 0;
        vm.it_end[index] = int16_t(duration);
        vm.it_mode[index] = mode;
    };
    for (;;) {
        if (++budget > 100000) { vm.pc = nullptr; return true; }
        if (vm.pend_irq != 0) {
            const uint8_t *label = nullptr;
            const uint8_t *cursor = vm.begin;
            while (cursor != nullptr) {
                Insn ci;
                decode_insn(cursor, ci);
                if (++budget > 100000 || ci.size < 8) { vm.pc = nullptr; return true; }
                if (ci.op == -1) break;
                if (ci.op == 21) {
                    const int32_t value = raw_i(ci, 0);
                    if (value == vm.pend_irq) { label = cursor; break; }
                    if (value == -1) label = cursor;
                }
                cursor += ci.size;
            }
            vm.pend_irq = 0;
            vm.stopped = 0;
            if (label == nullptr) {
                vm.time--;
                break;
            }
            vm.irq_return_time = vm.time;
            vm.irq_return_pc = vm.pc;
            Insn label_ins;
            decode_insn(label, label_ins);
            vm.pc = label + label_ins.size;
            Insn next;
            decode_insn(vm.pc, next);
            vm.time = next.time;
            vm.visible = 1;
        }
        Insn in;
        decode_insn(vm.pc, in);
        if (in.time > vm.time) break;
        const int op = in.op;
        if (op == -1 || op == 1 || op == 2) {
            if (op != 2) vm.visible = 0;
            vm.pc = nullptr;
            return true;
        }
        if (in.size < 8) { vm.pc = nullptr; return true; }
        const auto I = [&](int n) -> int32_t {
            const int32_t v = raw_i(in, n);
            return (in.mask & (uint16_t(1) << n)) ? vm_get_i(vm, v) : v;
        };
        const auto F = [&](int n) -> float {
            const float v = raw_f(in, n);
            return (in.mask & (uint16_t(1) << n)) ? vm_get_f(vm, int32_t(v)) : v;
        };
        const auto setI = [&](int n, int32_t value) {
            if (in.mask & (uint16_t(1) << n)) {
                if (int32_t *p = vm_ivar(vm, raw_i(in, n))) *p = value;
            }
        };
        const auto setF = [&](int n, float value) {
            if (in.mask & (uint16_t(1) << n)) {
                if (float *p = vm_fvar(vm, int32_t(raw_f(in, n)))) *p = value;
            }
        };
        bool finish = false;
        switch (op) {
            case 0: break;
            case 3:
                vm.visible = 1;
                set_sprite(vm, I(0));
                break;
            case 4:
                jump(raw_i(in, 0), raw_i(in, 1));
                continue;
            case 5: {
                int32_t v;
                if (in.mask & 1u) {
                    int32_t *p = vm_ivar(vm, raw_i(in, 0));
                    v = wsub(p != nullptr ? *p : raw_i(in, 0), 1);
                    if (p != nullptr) *p = v;
                } else {
                    v = wsub(raw_i(in, 0), 1);
                }
                if (v > 0) {
                    jump(raw_i(in, 1), raw_i(in, 2));
                    continue;
                }
                break;
            }
            case 6:
                if (vm.use_pos_offset) { vm.pos2_x = F(0); vm.pos2_y = F(1); }
                else { vm.pos_x = F(0); vm.pos_y = F(1); }
                break;
            case 7:
                vm.scale_x = F(0);
                vm.scale_y = F(1);
                break;
            case 8: vm.a = uint8_t(I(0)); break;
            case 9:
                vm.r = uint8_t(I(0));
                vm.g = uint8_t(I(1));
                vm.b = uint8_t(I(2));
                break;
            case 10: vm.flip ^= 1; vm.scale_x = -vm.scale_x; break;
            case 11: vm.flip ^= 2; vm.scale_y = -vm.scale_y; break;
            case 12:
                vm.rot_z = F(2);
                break;
            case 13:
                vm.angvel_z = F(2);
                break;
            case 14:
                vm.scale_gr_x = F(0);
                vm.scale_gr_y = F(1);
                break;
            case 15:
                vm.a1_0 = vm.a;
                vm.a1_1 = uint8_t(I(0));
                interp(2, I(1), 0);
                break;
            case 16:
                vm.blend = I(0) != 0 ? 1 : 0;
                break;
            case 17:
            case 18:
            case 19: {
                interp(0, I(3), op == 17 ? 0 : (op == 18 ? 4 : 6));
                vm.p0x = vm.use_pos_offset ? vm.pos2_x : vm.pos_x;
                vm.p0y = vm.use_pos_offset ? vm.pos2_y : vm.pos_y;
                vm.p1x = F(0);
                vm.p1y = F(1);
                break;
            }
            case 20:
            case 23:
                if (op == 23) vm.visible = 0;
                vm.stopped = 1;
                vm.time--;
                finish = true;
                break;
            case 21: break;
            case 22: vm.anchor = 3; break;
            case 24: vm.use_pos_offset = uint8_t(I(0)); break;
            case 25: vm.type = int16_t(I(0)); break;
            case 26: break;  // AddU (unused by enemy animations)
            case 27: break;  // AddV
            case 28: vm.visible = uint8_t(I(0)); break;
            case 29:
                interp(4, I(2), 0);
                vm.sc0x = vm.scale_x;
                vm.sc0y = vm.scale_y;
                vm.sc1x = F(0);
                vm.sc1y = F(1);
                break;
            case 30: break;  // z write disable
            case 31: break;
            case 32:
                interp(0, I(0), uint8_t(I(1)));
                vm.p0x = vm.use_pos_offset ? vm.pos2_x : vm.pos_x;
                vm.p0y = vm.use_pos_offset ? vm.pos2_y : vm.pos_y;
                vm.p1x = F(2);
                vm.p1y = F(3);
                break;
            case 33:
            case 86: {
                const bool second = op == 86;
                interp(second ? 5 : 1, I(0), uint8_t(I(1)));
                uint8_t *ini = second ? vm.c2_0 : vm.c1_0;
                uint8_t *fin = second ? vm.c2_1 : vm.c1_1;
                const uint8_t cr = second ? vm.r2 : vm.r;
                const uint8_t cg = second ? vm.g2 : vm.g;
                const uint8_t cb = second ? vm.b2 : vm.b;
                ini[0] = cr; ini[1] = cg; ini[2] = cb;
                fin[0] = uint8_t(I(2));
                fin[1] = uint8_t(I(3));
                fin[2] = uint8_t(I(4));
                break;
            }
            case 34:
            case 87: {
                const bool second = op == 87;
                interp(second ? 6 : 2, I(0), uint8_t(I(1)));
                if (second) { vm.a2_0 = vm.a2; vm.a2_1 = uint8_t(I(2)); }
                else { vm.a1_0 = vm.a; vm.a1_1 = uint8_t(I(2)); }
                break;
            }
            case 35:
                interp(3, I(0), uint8_t(I(1)));
                vm.r0z = vm.rot_z;
                vm.r1z = F(2);
                break;
            case 36:
                interp(4, I(0), uint8_t(I(1)));
                vm.sc0x = vm.scale_x;
                vm.sc0y = vm.scale_y;
                vm.sc1x = F(2);
                vm.sc1y = F(3);
                break;
            case 37: setI(0, I(1)); break;
            case 38: setF(0, F(1)); break;
            case 39: setI(0, wadd(I(0), I(1))); break;
            case 40: setF(0, F(0) + F(1)); break;
            case 41: setI(0, wsub(I(0), I(1))); break;
            case 42: setF(0, F(0) - F(1)); break;
            case 43: setI(0, wmul(I(0), I(1))); break;
            case 44: setF(0, F(0) * F(1)); break;
            case 45: { const int32_t d = I(1); if (d != 0) setI(0, I(0) / d); break; }
            case 46: { const float d = F(1); if (d != 0.0f) setF(0, F(0) / d); break; }
            case 47: { const int32_t d = I(1); if (d != 0) setI(0, I(0) % d); break; }
            case 48: { const float d = F(1); if (d != 0.0f) setF(0, fmodf(F(0), d)); break; }
            case 49: setI(0, wadd(I(1), I(2))); break;
            case 50: setF(0, F(1) + F(2)); break;
            case 51: setI(0, wsub(I(1), I(2))); break;
            case 52: setF(0, F(1) - F(2)); break;
            case 53: setI(0, wmul(I(1), I(2))); break;
            case 54: setF(0, F(1) * F(2)); break;
            case 55: { const int32_t d = I(2); if (d != 0) setI(0, I(1) / d); break; }
            case 56: { const float d = F(2); if (d != 0.0f) setF(0, F(1) / d); break; }
            case 57: { const int32_t d = I(2); if (d != 0) setI(0, I(1) % d); break; }
            case 58: { const float d = F(2); if (d != 0.0f) setF(0, fmodf(F(1), d)); break; }
            case 59: { const uint32_t lim = uint32_t(I(1)); setI(0, lim != 0u ? int32_t(anm_rand() % lim) : 0); break; }
            case 60: setF(0, anm_rand_unit() * F(1)); break;
            case 61: setF(0, sinf(F(1))); break;
            case 62: setF(0, cosf(F(1))); break;
            case 63: setF(0, tanf(F(1))); break;
            case 64: setF(0, acosf(F(1))); break;
            case 65: setF(0, atanf(F(1))); break;
            case 66: setF(0, add_angle(F(0), 0.0f)); break;
            case 67: case 68: case 69: case 70: case 71: case 72:
            case 73: case 74: case 75: case 76: case 77: case 78: {
                bool cond;
                const int cmp = (op - 67) / 2;
                if (op & 1) {
                    const int32_t x = I(0), y = I(1);
                    cond = cmp == 0 ? x == y : cmp == 1 ? x != y : cmp == 2 ? x < y
                         : cmp == 3 ? x <= y : cmp == 4 ? x > y : x >= y;
                } else {
                    const float x = F(0), y = F(1);
                    cond = cmp == 0 ? x == y : cmp == 1 ? x != y : cmp == 2 ? x < y
                         : cmp == 3 ? x <= y : cmp == 4 ? x > y : x >= y;
                }
                if (cond) {
                    jump(raw_i(in, 2), raw_i(in, 3));
                    continue;
                }
                break;
            }
            case 79:
                if (vm.wait_timer == 0) vm.wait_timer = int16_t(I(0));
                else vm.wait_timer--;
                if (vm.wait_timer <= 0) vm.wait_timer = 0;
                else { vm.time--; finish = true; }
                break;
            case 80: case 81: break;
            case 82: vm.blend = I(0) != 0 ? 1 : 0; break;
            case 83: break;
            case 84:
                vm.r2 = uint8_t(I(0));
                vm.g2 = uint8_t(I(1));
                vm.b2 = uint8_t(I(2));
                break;
            case 85: vm.a2 = uint8_t(I(0)); break;
            case 88: vm.flag17 = in.args[1]; break;
            case 89:
                vm.time = vm.irq_return_time;
                vm.pc = vm.irq_return_pc;
                continue;
            default: break;
        }
        if (finish) break;
        vm.pc += in.size;
    }
    advance(vm);
    return false;
}

void anm_draw(const AnmVm &vm, float cx, float cy)
{
    if (vm.spr == nullptr || !vm.visible || vm.update_flag == 0) return;
    uint8_t cr, cg, cb, ca;
    if (vm.flag17) { cr = vm.r2; cg = vm.g2; cb = vm.b2; ca = vm.a2; }
    else { cr = vm.r; cg = vm.g; cb = vm.b; ca = vm.a; }
    if (ca == 0) return;
    const float hw = float(vm.spr->w) * vm.scale_x * 0.5f;
    const float hh = float(vm.spr->h) * vm.scale_y * 0.5f;
    if (vm.anchor & 1) cx += hw;
    if (vm.anchor & 2) cy += hh;
    gfx_blit_anm(*vm.spr, cx, cy, vm.scale_x, vm.scale_y, vm.rot_z,
                 cr, cg, cb, ca, vm.blend != 0);
}

}  // namespace dm
