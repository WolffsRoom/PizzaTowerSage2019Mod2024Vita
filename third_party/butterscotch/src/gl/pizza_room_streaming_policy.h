#ifndef PIZZA_ROOM_STREAMING_POLICY_H
#define PIZZA_ROOM_STREAMING_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#define PIZZA_ROOM_STREAMING_MIB (1024ULL * 1024ULL)
#define PIZZA_ROOM_STREAMING_RESIDENT_BYTES (144ULL * PIZZA_ROOM_STREAMING_MIB)
#define PIZZA_ROOM_STREAMING_TRANSIENT_BYTES (8ULL * PIZZA_ROOM_STREAMING_MIB)
#define PIZZA_TOWER_ORIGINAL_TEXTURE_PAGE_COUNT 287U

static inline bool PizzaRoomStreaming_shouldLoadOriginalManifest(uint32_t texturePageCount) {
    return texturePageCount == PIZZA_TOWER_ORIGINAL_TEXTURE_PAGE_COUNT;
}

typedef struct PizzaRoomPreloadBudget {
    uint64_t byteLimit;
    uint64_t bytesUsed;
    uint64_t microsLimit;
    uint64_t microsUsed;
} PizzaRoomPreloadBudget;

static inline uint64_t PizzaRoomStreaming_residentBudgetBytes(void) {
    return PIZZA_ROOM_STREAMING_RESIDENT_BYTES;
}

static inline uint64_t PizzaRoomStreaming_transientBudgetBytes(void) {
    return PIZZA_ROOM_STREAMING_TRANSIENT_BYTES;
}

static inline uint64_t PizzaRoomStreaming_maxDuringReplacementBytes(void) {
    return PIZZA_ROOM_STREAMING_RESIDENT_BYTES + PIZZA_ROOM_STREAMING_TRANSIENT_BYTES;
}

static inline bool PizzaRoomStreaming_isProtected(bool core, bool gui, bool currentRoom) {
    return core || gui || currentRoom;
}

static inline bool PizzaRoomStreaming_isVictimCandidate(bool loaded, bool requested,
                                                         bool core, bool gui,
                                                         bool currentRoom) {
    return loaded && !requested && !PizzaRoomStreaming_isProtected(core, gui, currentRoom);
}

static inline bool PizzaRoomStreaming_manifestPinsPage(bool core, bool currentRoom,
                                                        bool preloadRoom) {
    /* A manifest is a prediction, not a lifetime pin. Animation pages omitted
       from static room lists still need space in the shared budget. */
    (void)currentRoom;
    (void)preloadRoom;
    return core;
}

static inline bool PizzaRoomStreaming_shouldPreload(int32_t currentRoomIndex,
                                                     int32_t requestedRoomIndex) {
    return requestedRoomIndex >= 0 && requestedRoomIndex != currentRoomIndex;
}

static inline PizzaRoomPreloadBudget PizzaRoomStreaming_makeBudget(uint64_t bytes,
                                                                    uint64_t micros) {
    PizzaRoomPreloadBudget result;
    result.byteLimit = bytes;
    result.bytesUsed = 0;
    result.microsLimit = micros;
    result.microsUsed = 0;
    return result;
}

static inline bool PizzaRoomStreaming_tryConsume(PizzaRoomPreloadBudget* budget,
                                                  uint64_t bytes,
                                                  uint64_t micros) {
    if (bytes > budget->byteLimit - budget->bytesUsed) return false;
    if (micros > budget->microsLimit - budget->microsUsed) return false;
    budget->bytesUsed += bytes;
    budget->microsUsed += micros;
    return true;
}

static inline bool PizzaRoomStreaming_canStageReplacement(uint64_t residentBytes,
                                                           uint64_t oldBytes,
                                                           uint64_t newBytes) {
    uint64_t oldClamped = oldBytes > residentBytes ? residentBytes : oldBytes;
    uint64_t finalBytes = residentBytes - oldClamped;
    if (newBytes > PIZZA_ROOM_STREAMING_RESIDENT_BYTES - finalBytes) return false;
    if (newBytes > PizzaRoomStreaming_maxDuringReplacementBytes() - residentBytes) return false;
    return true;
}

static inline bool PizzaRoomStreaming_workingSetFits(uint32_t pageCount,
                                                      uint64_t bytesPerPage,
                                                      uint64_t budgetBytes) {
    if (pageCount == 0 || bytesPerPage == 0) return true;
    return bytesPerPage <= budgetBytes / pageCount;
}

#endif
