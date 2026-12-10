#ifndef PIZZA_TEXTURE_RESIDENCY_POLICY_H
#define PIZZA_TEXTURE_RESIDENCY_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#include "gl/pizza_texture_quality_policy.h"

typedef enum PizzaTextureResidencyState {
    PIZZA_TEXTURE_ABSENT = 0,
    PIZZA_TEXTURE_RESIDENT,
    PIZZA_TEXTURE_STAGING,
    PIZZA_TEXTURE_DEFERRED
} PizzaTextureResidencyState;

typedef struct PizzaTextureAdmission {
    bool allowed;
    bool preserveResident;
    uint64_t finalBytes;
    uint64_t peakBytes;
} PizzaTextureAdmission;

typedef struct PizzaTextureResidency {
    PizzaTextureResidencyState state;
    uint32_t textureId;
    uint64_t bytes;
    uint32_t stagingTextureId;
    uint64_t stagingBytes;
} PizzaTextureResidency;

static inline PizzaTextureAdmission PizzaTextureResidency_admit(
    uint64_t residentBytes, uint64_t oldBytes, uint64_t newBytes,
    uint64_t hardLimit, uint64_t transientLimit
) {
    PizzaTextureAdmission result = {0};
    uint64_t oldClamped = oldBytes > residentBytes ? residentBytes : oldBytes;
    result.finalBytes = residentBytes - oldClamped + newBytes;
    result.peakBytes = residentBytes + newBytes;
    result.allowed = result.finalBytes <= hardLimit &&
        result.peakBytes <= hardLimit + transientLimit;
    result.preserveResident = !result.allowed && oldBytes > 0;
    return result;
}

static inline PizzaTextureResidency PizzaTextureResidency_makeResident(
    uint32_t textureId, uint64_t bytes
) {
    PizzaTextureResidency result = {0};
    result.state = PIZZA_TEXTURE_RESIDENT;
    result.textureId = textureId;
    result.bytes = bytes;
    return result;
}

static inline void PizzaTextureResidency_beginStaging(
    PizzaTextureResidency* residency, uint32_t textureId, uint64_t bytes
) {
    residency->state = PIZZA_TEXTURE_STAGING;
    residency->stagingTextureId = textureId;
    residency->stagingBytes = bytes;
}

static inline void PizzaTextureResidency_failStaging(PizzaTextureResidency* residency) {
    residency->state = residency->textureId != 0 ? PIZZA_TEXTURE_RESIDENT : PIZZA_TEXTURE_ABSENT;
    residency->stagingTextureId = 0;
    residency->stagingBytes = 0;
}

static inline uint32_t PizzaTextureResidency_commitStaging(PizzaTextureResidency* residency) {
    uint32_t oldId = residency->textureId;
    residency->textureId = residency->stagingTextureId;
    residency->bytes = residency->stagingBytes;
    residency->stagingTextureId = 0;
    residency->stagingBytes = 0;
    residency->state = PIZZA_TEXTURE_RESIDENT;
    return oldId;
}

static inline uint64_t PizzaTextureResidency_r444PhysicalBytes(
    uint32_t logicalWidth, uint32_t logicalHeight, PizzaTextureQuality quality
) {
    uint64_t width = PizzaTextureQuality_physicalExtent(logicalWidth, quality, 4);
    uint64_t height = PizzaTextureQuality_physicalExtent(logicalHeight, quality, 4);
    return width * height * 2ULL;
}

static inline bool PizzaTextureResidency_isVictimCandidate(
    bool loaded, bool requestedPage, bool usedThisFrame, bool protectedPage
) {
    return loaded && !requestedPage && !usedThisFrame && !protectedPage;
}

static inline bool PizzaTextureResidency_preferVictim(
    bool candidateStaleQuality, uint32_t candidateLastUsed,
    bool currentStaleQuality, uint32_t currentLastUsed
) {
    if (candidateStaleQuality != currentStaleQuality) return candidateStaleQuality;
    return candidateLastUsed < currentLastUsed;
}

#endif
