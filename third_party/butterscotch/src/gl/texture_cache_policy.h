#ifndef _BS_TEXTURE_CACHE_POLICY_H_
#define _BS_TEXTURE_CACHE_POLICY_H_

#include <stdbool.h>
#include <stdint.h>

static inline bool TextureCachePolicy_shouldAttempt(uint32_t currentFrame,
                                                     uint32_t lastAttemptFrame,
                                                     uint32_t blockedFrame) {
    return lastAttemptFrame != currentFrame && (blockedFrame == 0 || currentFrame > blockedFrame);
}

static inline bool TextureCachePolicy_needsSpace(uint64_t residentBytes,
                                                  uint64_t uploadBytes,
                                                  uint64_t limitBytes) {
    return uploadBytes > limitBytes || residentBytes > limitBytes - uploadBytes;
}

static inline bool TextureCachePolicy_shouldDeferUpload(uint64_t residentBytes,
                                                         uint64_t uploadBytes,
                                                         uint64_t limitBytes,
                                                         bool maintenanceRequested) {
    (void)maintenanceRequested;
    return TextureCachePolicy_needsSpace(residentBytes, uploadBytes, limitBytes);
}

static inline bool TextureCachePolicy_shouldReplaceMaintenance(uint64_t requestedBytes,
                                                                uint64_t incomingBytes) {
    return requestedBytes == 0 || incomingBytes > requestedBytes;
}

static inline bool TextureCachePolicy_isRecentlyUsed(uint32_t currentFrame,
                                                     uint32_t lastUsedFrame,
                                                     uint32_t hotWindowFrames) {
    if (lastUsedFrame == 0 || hotWindowFrames == 0) return false;
    return (uint32_t)(currentFrame - lastUsedFrame) <= hotWindowFrames;
}
static inline bool TextureCachePolicy_isProtected(uint32_t currentFrame,
                                                   uint32_t protectedUntilFrame) {
    if (protectedUntilFrame == 0) return false;
    return (int32_t)(protectedUntilFrame - currentFrame) >= 0;
}

static inline bool TextureCachePolicy_isVictimCandidate(bool loaded,
                                                         bool requestedPage,
                                                         bool usedThisFrame,
                                                         bool protectedPage) {
    return loaded && !requestedPage && !usedThisFrame && !protectedPage;
}

static inline bool TextureCachePolicy_shouldReplacePriorityMaintenance(
    bool requestedIsGui,
    uint64_t requestedBytes,
    bool incomingIsGui,
    uint64_t incomingBytes
) {
    if (incomingIsGui != requestedIsGui) return incomingIsGui;
    return TextureCachePolicy_shouldReplaceMaintenance(requestedBytes, incomingBytes);
}

static inline bool TextureCachePolicy_canEverFit(uint64_t uploadBytes,
                                                  uint64_t limitBytes) {
    return uploadBytes <= limitBytes;
}

#endif

