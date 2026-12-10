#ifndef _BS_FMOD_CACHE_POLICY_H_
#define _BS_FMOD_CACHE_POLICY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Prefer unused storage.  Once the cache is full, evict only an unreferenced
 * buffer, choosing the least recently used one.  A referenced OpenAL buffer
 * must never be deleted while an instance still has it attached. */
static inline int32_t FmodCachePolicy_selectSlot(const bool* active,
                                                 const uint32_t* references,
                                                 const uint64_t* lastUsed,
                                                 size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (!active[i]) return (int32_t)i;
    }

    int32_t oldest = -1;
    for (size_t i = 0; i < count; ++i) {
        if (references[i] != 0) continue;
        if (oldest < 0 || lastUsed[i] < lastUsed[(size_t)oldest]) {
            oldest = (int32_t)i;
        }
    }
    return oldest;
}

static inline bool FmodCachePolicy_needsSpace(uint64_t residentBytes,
                                               uint64_t incomingBytes,
                                               uint64_t budgetBytes) {
    return incomingBytes > budgetBytes ||
           residentBytes > budgetBytes - incomingBytes;
}

static inline bool FmodCachePolicy_canEverFit(uint64_t incomingBytes,
                                               uint64_t budgetBytes) {
    return incomingBytes <= budgetBytes;
}

static inline int32_t FmodCachePolicy_selectEviction(const bool* active,
                                                      const uint32_t* references,
                                                      const uint64_t* lastUsed,
                                                      const uint64_t* bytes,
                                                      size_t count) {
    int32_t oldest = -1;
    for (size_t i = 0; i < count; ++i) {
        if (!active[i] || references[i] != 0 || bytes[i] == 0) continue;
        if (oldest < 0 || lastUsed[i] < lastUsed[(size_t)oldest]) {
            oldest = (int32_t)i;
        }
    }
    return oldest;
}

#endif
