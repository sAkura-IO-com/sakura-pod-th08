/**
 * Host simulator for the danmaku engine.
 *
 * Loads the generated pack, runs the fixed 60 Hz game loop without a panel and
 * writes PPM frames so gameplay can be inspected without flashing the device.
 *
 *   make -C tools/sim
 *   tools/sim/dm_sim pack.bin --frames 3000 --shots 0,600,1500 --prefix /tmp/shot
 *
 * Input scripting (frame indices are logic ticks):
 *   --tap 120,230,200          tap at (230,200) on frame 120
 *   --drag 200,100,400,700,300,400
 *                              press at (100,400) on frame 200, glide to
 *                              (300,400) at frame 700, release
 *   --hold 200,402,392         press and hold at (402,392) from frame 200
 *   --autoplay                 invincible demo movement
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "dm_game.h"
#include "dm_save.h"
#include "dm_ecl.h"

namespace {

struct Tap {
    int frame;
    float x, y;
};

struct Drag {
    int f0, f1;
    float x0, y0, x1, y1;
    bool release = true;
};

uint8_t *read_file(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (file == nullptr) {
        fprintf(stderr, "cannot open %s\n", path);
        return nullptr;
    }
    fseek(file, 0, SEEK_END);
    const long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *data = static_cast<uint8_t *>(malloc(size_t(length)));
    if (data == nullptr || fread(data, 1, size_t(length), file) != size_t(length)) {
        fclose(file);
        free(data);
        return nullptr;
    }
    fclose(file);
    *size = size_t(length);
    return data;
}

void write_ppm(const char *path, const uint16_t *fb)
{
    FILE *file = fopen(path, "wb");
    if (file == nullptr) {
        fprintf(stderr, "cannot write %s\n", path);
        return;
    }
    fprintf(file, "P6\n%d %d\n255\n", dm::kScreenW, dm::kScreenH);
    std::vector<unsigned char> row(size_t(dm::kScreenW) * 3);
    for (int y = 0; y < dm::kScreenH; ++y) {
        for (int x = 0; x < dm::kScreenW; ++x) {
            const uint16_t value =
                uint16_t((fb[y * dm::kScreenW + x] >> 8) | (fb[y * dm::kScreenW + x] << 8));
            row[size_t(x) * 3 + 0] = (unsigned char)(((value >> 11) & 31) * 255 / 31);
            row[size_t(x) * 3 + 1] = (unsigned char)(((value >> 5) & 63) * 255 / 63);
            row[size_t(x) * 3 + 2] = (unsigned char)((value & 31) * 255 / 31);
        }
        fwrite(row.data(), 1, row.size(), file);
    }
    fclose(file);
    printf("wrote %s\n", path);
}

void write_rgb(FILE *file, const uint16_t *fb)
{
    std::vector<unsigned char> row(size_t(dm::kScreenW) * 3);
    for (int y = 0; y < dm::kScreenH; ++y) {
        for (int x = 0; x < dm::kScreenW; ++x) {
            const uint16_t value =
                uint16_t((fb[y * dm::kScreenW + x] >> 8) | (fb[y * dm::kScreenW + x] << 8));
            row[size_t(x) * 3 + 0] = (unsigned char)(((value >> 11) & 31) * 255 / 31);
            row[size_t(x) * 3 + 1] = (unsigned char)(((value >> 5) & 63) * 255 / 63);
            row[size_t(x) * 3 + 2] = (unsigned char)((value & 31) * 255 / 31);
        }
        fwrite(row.data(), 1, row.size(), file);
    }
}

bool shot_due(const char *list, int frame)
{
    if (list == nullptr) return false;
    const char *cursor = list;
    while (cursor != nullptr && *cursor != '\0') {
        if (atoi(cursor) == frame) return true;
        cursor = strchr(cursor, ',');
        if (cursor != nullptr) ++cursor;
    }
    return false;
}

}  // namespace

struct SimEntry { char name[17]; uint32_t off, size; };
static SimEntry s_sim_entries[1024];
static int s_sim_entry_n = 0;
static FILE *s_sim_pack_fp = nullptr;

static long sim_pack_reader(const char *name, uint8_t *out, size_t cap)
{
    if (s_sim_pack_fp == nullptr || name == nullptr) return 0;
    for (int i = 0; i < s_sim_entry_n; ++i) {
        if (strncmp(s_sim_entries[i].name, name, 16) != 0) continue;
        const uint32_t sz = s_sim_entries[i].size;
        if (out == nullptr) return (long)sz;
        if (cap < sz) return 0;
        if (fseek(s_sim_pack_fp, long(s_sim_entries[i].off), SEEK_SET) != 0) return 0;
        const size_t got = fread(out, 1, sz, s_sim_pack_fp);
        return got == sz ? long(sz) : 0L;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s pack.bin [options]\n", argv[0]);
        return 1;
    }
    size_t pack_size = 0;
    uint8_t *pack = read_file(argv[1], &pack_size);
    if (pack == nullptr) return 1;

    int frames = 600;
    const char *prefix = "/tmp/dm_shot";
    const char *shot_list = nullptr;
    bool title = false;
    bool autoplay = getenv("DM_AUTOPLAY") != nullptr;
    int variant = 0;
    int difficulty = -1;
    int character = -1;
    bool force_focus = false;
    const char *swap_pack_path = nullptr;
    int swap_at_frame = -1;
    const char *save_file = nullptr;
    int stage_variant = 0;
    std::vector<Tap> taps;
    std::vector<Drag> drags;
    const char *last_bgm = nullptr;
    const char *video_path = nullptr;
    int video_fps = 30;
    int video_from = 0;
    int video_to = 1 << 30;
    int autoplay_until = -1;

    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--shots") == 0 && i + 1 < argc) {
            shot_list = argv[++i];
        } else if (strcmp(argv[i], "--prefix") == 0 && i + 1 < argc) {
            prefix = argv[++i];
        } else if (strcmp(argv[i], "--title") == 0) {
            title = true;
        } else if (strcmp(argv[i], "--autoplay") == 0) {
            autoplay = true;
        } else if (strcmp(argv[i], "--ecl") == 0) {
            variant = 1;
            if (stage_variant == 0) stage_variant = 1;
        } else if (strcmp(argv[i], "--diff") == 0 && i + 1 < argc) {
            difficulty = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--stage") == 0 && i + 1 < argc) {
            stage_variant = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--character") == 0 && i + 1 < argc) {
            character = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--focus") == 0) {
            force_focus = true;
        } else if (strcmp(argv[i], "--swap-pack") == 0 && i + 2 < argc) {
            swap_pack_path = argv[++i];
            swap_at_frame = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--save-file") == 0 && i + 1 < argc) {
            save_file = argv[++i];
        } else if (strcmp(argv[i], "--tap") == 0 && i + 1 < argc) {
            Tap tap{};
            sscanf(argv[++i], "%d,%f,%f", &tap.frame, &tap.x, &tap.y);
            taps.push_back(tap);
        } else if (strcmp(argv[i], "--drag") == 0 && i + 1 < argc) {
            Drag drag{};
            sscanf(argv[++i], "%d,%f,%f,%d,%f,%f", &drag.f0, &drag.x0, &drag.y0,
                   &drag.f1, &drag.x1, &drag.y1);
            drags.push_back(drag);
        } else if (strcmp(argv[i], "--hold") == 0 && i + 1 < argc) {
            Drag drag{};
            sscanf(argv[++i], "%d,%f,%f", &drag.f0, &drag.x0, &drag.y0);
            drag.f1 = 1 << 30;
            drag.x1 = drag.x0;
            drag.y1 = drag.y0;
            drag.release = false;
            drags.push_back(drag);
        } else if (strcmp(argv[i], "--video") == 0 && i + 1 < argc) {
            video_path = argv[++i];
        } else if (strcmp(argv[i], "--video-fps") == 0 && i + 1 < argc) {
            video_fps = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--video-from") == 0 && i + 1 < argc) {
            video_from = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--video-to") == 0 && i + 1 < argc) {
            video_to = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--autoplay-until") == 0 && i + 1 < argc) {
            autoplay_until = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--stream-faces") == 0) {
            // handled before game_init
        } else {
            fprintf(stderr, "unknown option %s\n", argv[i]);
            return 1;
        }
    }

    bool stream_faces = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--stream-faces") == 0) stream_faces = true;
    }
    // Open the pack file separately and stream blobs via fseek/fread on demand,
    // exactly like the real device reads streamed blobs from the SD card.
    s_sim_pack_fp = fopen(argv[1], "rb");
    if (s_sim_pack_fp != nullptr) {
        uint8_t hdr[24];
        if (fread(hdr, 1, 24, s_sim_pack_fp) == 24) {
            const unsigned cnt = unsigned(hdr[6]) | (unsigned(hdr[7]) << 8);
            uint8_t ent[32];
            for (unsigned e = 0; e < cnt && e < 1024; ++e) {
                if (fread(ent, 1, 32, s_sim_pack_fp) != 32) break;
                const uint16_t w = uint16_t(ent[16] | (ent[17] << 8));
                if (w != 0xFFFF) continue;  // stream blobs only
                SimEntry &se = s_sim_entries[s_sim_entry_n++];
                memcpy(se.name, ent, 16); se.name[16] = '\0';
                se.off = uint32_t(ent[20]) | (uint32_t(ent[21]) << 8) |
                         (uint32_t(ent[22]) << 16) | (uint32_t(ent[23]) << 24);
                se.size = uint32_t(ent[24]) | (uint32_t(ent[25]) << 8) |
                          (uint32_t(ent[26]) << 16) | (uint32_t(ent[27]) << 24);
            }
        }
    }
    if (s_sim_pack_fp != nullptr) dm::game_set_pack_reader(sim_pack_reader);
    dm::game_set_faces_external(stream_faces);

    if (!dm::game_init(pack, pack_size)) {
        fprintf(stderr, "game_init failed\n");
        return 1;
    }
    uint16_t *fb = static_cast<uint16_t *>(
        malloc(size_t(dm::kScreenW) * dm::kScreenH * 2));
    if (fb == nullptr) return 1;

    if (difficulty >= 0) dm::game_settings().difficulty = uint8_t(difficulty & 3);
    if (character >= 0) dm::game_set_character(character);
    if (!title) {
        dm::game_start_stage(stage_variant > 0 ? stage_variant : variant);
    }
    if (force_focus) dm::game().player.focus = true;
    if (autoplay) dm::game_set_autoplay(true);
    if (save_file != nullptr) {
        size_t fsz = 0;
        uint8_t *data = read_file(save_file, &fsz);
        if (data != nullptr) {
            if (dm::save_decode(dm::game_save_data(), data, fsz)) {
                printf("save file loaded: %u bytes, capture[0]=%d hi[0][1]=%u\n",
                       unsigned(fsz), int(dm::game_save_data().spell_capture[0]),
                       unsigned(dm::game_save_data().high_score[0][1]));
            } else {
                printf("save file invalid, ignored (%u bytes)\n", unsigned(fsz));
            }
            free(data);
        }
    }

    FILE *video_fp = nullptr;
    if (video_path != nullptr) {
        video_fp = fopen(video_path, "wb");
        if (video_fp == nullptr) {
            fprintf(stderr, "cannot open video %s\n", video_path);
            return 1;
        }
        if (video_fps < 1) video_fps = 1;
        if (video_fps > 60) video_fps = 60;
    }
    const int video_step = video_fps > 0 ? 60 / video_fps : 0;

    for (int frame = 0; frame <= frames; ++frame) {
        if (swap_at_frame == frame && swap_pack_path != nullptr) {
            size_t ss = 0;
            uint8_t *sd = read_file(swap_pack_path, &ss);
            if (sd == nullptr) { fprintf(stderr, "swap pack read failed\n"); return 2; }
            const int sv = dm::game().stage_variant;
            dm::game_shutdown();
            if (!dm::game_init(sd, ss)) { fprintf(stderr, "swap init failed\n"); return 3; }
            dm::game_settings().difficulty = uint8_t(difficulty >= 0 ? difficulty : 1);
            dm::game_start_stage(sv);
            // Keep the new pack buffer alive: engine pointers reference it.
            static std::vector<uint8_t*> s_kept_packs;
            s_kept_packs.push_back(sd);
            printf("swapped pack at frame %d (%u bytes) stage=%d\n", frame, unsigned(ss), sv);
        }
        if (shot_due(shot_list, frame)) {
            dm::game_render(fb);
            char path[512];
            snprintf(path, sizeof(path), "%s_%04d.ppm", prefix, frame);
            write_ppm(path, fb);
        }

        if (video_fp != nullptr && video_step > 0 && frame >= video_from &&
            frame <= video_to && (frame - video_from) % video_step == 0) {
            dm::game_render(fb);
            write_rgb(video_fp, fb);
        }

        dm::Input input{};
        for (const Tap &tap : taps) {
            if (tap.frame == frame) {
                input.pressed = true;
                input.touch_down = true;
                input.x = tap.x;
                input.y = tap.y;
            }
        }
        for (const Drag &drag : drags) {
            if (frame == drag.f0) {
                input.pressed = true;
                input.touch_down = true;
                input.x = drag.x0;
                input.y = drag.y0;
            } else if (frame > drag.f0 && frame <= drag.f1) {
                const float t = drag.f1 <= drag.f0
                                    ? 1.0f
                                    : float(frame - drag.f0) / float(drag.f1 - drag.f0);
                input.touch_down = true;
                input.x = drag.x0 + (drag.x1 - drag.x0) * t;
                input.y = drag.y0 + (drag.y1 - drag.y0) * t;
                if (frame == drag.f1 && drag.release) {
                    input.released = true;
                    input.touch_down = false;
                }
            }
        }
        if (force_focus && !autoplay) dm::game().player.focus = true;
        dm::game_update(input);
        if (autoplay_until >= 0 && frame >= autoplay_until) {
            dm::game_set_autoplay(false);
        }
        {
            const char *bgm = dm::game_bgm_name();
            if (bgm != last_bgm) {
                last_bgm = bgm;
                printf("bgm %s (frame %d)\n", bgm, frame);
            }
        }
        if (frame % 60 == 0) {
            char summary[2048];
            dm::game_debug_summary(summary, sizeof(summary));
            printf("frame=%d se=%u %s\n", frame, unsigned(dm::game().se_total_count), summary);
            if (getenv("DM_ECL_DEBUG") != nullptr) {
                char dbg[1024];
                dm::ecl_debug_summary(dbg, sizeof(dbg));
                printf("  ecl %s\n", dbg);
            }
        }
        if (dm::game_exit_requested()) {
            printf("quit at frame %d\n", frame);
            break;
        }
    }

    dm::game_render(fb);
    char path[512];
    snprintf(path, sizeof(path), "%s_final.ppm", prefix);
    write_ppm(path, fb);
    if (save_file != nullptr) {
        uint8_t buf[dm::kSaveBlobBytes];
        const size_t n = dm::save_encode(dm::game_save_data(), buf, sizeof(buf));
        FILE *sf = fopen(save_file, "wb");
        if (sf != nullptr && n > 0) {
            fwrite(buf, 1, n, sf);
            fclose(sf);
            const dm::SaveData &s = dm::game_save_data();
            printf("save file written: %u bytes, attempts=%d captures=%d hi[0][1]=%u\n",
                   unsigned(n), int(s.spell_attempt[0]), int(s.spell_capture[0]),
                   unsigned(s.high_score[0][1]));
        }
    }
    free(fb);
    free(pack);
    if (video_fp != nullptr) fclose(video_fp);
    printf("done\n");
    return 0;
}
