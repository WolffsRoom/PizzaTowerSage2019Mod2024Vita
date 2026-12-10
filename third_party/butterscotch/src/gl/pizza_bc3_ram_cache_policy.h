#ifndef PIZZA_BC3_RAM_CACHE_POLICY_H
#define PIZZA_BC3_RAM_CACHE_POLICY_H
#include <stdbool.h>
#include <stdint.h>
#define PIZZA_BC3_RAM_SLOTS 24
#define PIZZA_BC3_RAM_PAGE_LIMIT (4ULL * 1024ULL * 1024ULL)
/* At most 96 MiB retained, plus one <=4 MiB incoming payload.
 * Admission still requires 24 MiB free; emergency capture can reclaim all. */
static inline bool PizzaBc3RamCache_canStore(uint64_t bytes) {
    return bytes > 0 && bytes <= PIZZA_BC3_RAM_PAGE_LIMIT;
}
static inline int PizzaBc3RamCache_chooseSlot(const bool* occupied,
                                             const uint32_t* lastUsed) {
    int oldest = 0;
    for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i) {
        if (!occupied[i]) return i;
        if (lastUsed[i] < lastUsed[oldest]) oldest = i;
    }
    return oldest;
}
/* Prefer a cold/non-animation victim. Under emergency allocation pressure the
 * capture reclaim path still ignores this preference and can release all. */
static inline int PizzaBc3RamCache_choosePreferredSlot(const bool* occupied,
        const uint32_t* lastUsed, const bool* preferred) {
    int victim = -1;
    for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i) {
        if (!occupied[i]) return i;
        if (!preferred[i] && (victim < 0 || lastUsed[i] < lastUsed[victim])) victim = i;
    }
    return victim >= 0 ? victim : PizzaBc3RamCache_chooseSlot(occupied, lastUsed);
}
#endif
