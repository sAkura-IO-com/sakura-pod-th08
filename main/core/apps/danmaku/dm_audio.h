/**
 * @file dm_audio.h
 * @brief BGM streaming + SFX mixing for the danmaku engine.
 *
 * The engine only bumps per-effect counters; this module owns the audio task,
 * decodes nothing (the pack stores 22050 Hz mono s16le samples) and streams
 * the stage track straight out of the user's thbgm.dat.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace dm_audio {

bool start(const uint8_t *pack, size_t pack_size);
void stop();
void trigger(int effect);
/** Play logical SoundEffects ID 0..45 with stereo pan in [-1000, 1000]. */
void play_se_logical(int id, int pan = 0);
/** Music keeps playing when false is only used for hard pauses. */
void set_music(bool on);
void set_volumes(int bgm_percent, int sfx_percent);
/** Switch BGM track by name (e.g. "th08_04.wav"); no-op if missing. */
void set_track(const char *name);

}  // namespace dm_audio
