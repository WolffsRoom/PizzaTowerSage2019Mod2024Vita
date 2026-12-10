#ifndef PIZZA_ANIMATION_WARMUP_H
#define PIZZA_ANIMATION_WARMUP_H
#include "pizza_bc3_ram_cache_policy.h"
#include <string.h>
static inline bool PizzaAnimationWarmup_isCommonSprite(const char* name) {
    static const char* const common[] = {
        "spr_player_idle", "spr_player_jump", "spr_player_jump2",
        "spr_player_running", "spr_player_mach", "spr_player_mach1",
        "spr_player_mach3", "spr_player_mach4", "spr_player_mach2jump",
        "spr_player_mach3jump", "spr_playerN_idle", "spr_playerN_jump",
        "spr_playerN_mach", "spr_playerN_mach1", "spr_playerN_mach3",
        "spr_playerN_mach2jump", "spr_playerN_mach3jump"
    };
    if (!name) return false;
    for (unsigned i = 0; i < sizeof(common)/sizeof(common[0]); ++i)
        if (strcmp(name, common[i]) == 0) return true;
    return false;
}
static inline bool PizzaAnimationWarmup_canRead(bool transition, bool cached,
                                               uint64_t bytes, uint64_t freeBytes) {
    return transition && !cached && PizzaBc3RamCache_canStore(bytes) &&
           freeBytes >= bytes + 24ULL * 1024ULL * 1024ULL;
}
/* -1 keeps both characters until the save/controller state is known. */
static inline bool PizzaAnimationWarmup_matchesCharacter(const char* name, int character) {
    if (!PizzaAnimationWarmup_isCommonSprite(name)) return false;
    bool noise = strncmp(name, "spr_playerN_", 12) == 0;
    return character < 0 || noise == (character == 1);
}
static inline bool PizzaAnimationWarmup_appendPage(uint32_t* pages, uint32_t* count,
                                                  uint32_t page, uint32_t pageCount) {
    if (page >= pageCount || *count >= PIZZA_BC3_RAM_SLOTS) return false;
    for (uint32_t i = 0; i < *count; ++i) if (pages[i] == page) return false;
    pages[(*count)++] = page;
    return true;
}
#endif
