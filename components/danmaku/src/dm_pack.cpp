#include "danmaku.h"

#ifdef DM_HAS_PACK
extern const unsigned char game_pack_bin_start[] asm("_binary_game_pack_bin_start");
extern const unsigned char game_pack_bin_end[] asm("_binary_game_pack_bin_end");
#endif

extern "C" const unsigned char *danmaku_embedded_pack(size_t *size)
{
#ifdef DM_HAS_PACK
    if (size != nullptr) {
        *size = size_t(game_pack_bin_end - game_pack_bin_start);
    }
    return game_pack_bin_start;
#else
    if (size != nullptr) *size = 0;
    return nullptr;
#endif
}
