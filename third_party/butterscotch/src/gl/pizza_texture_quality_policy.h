#ifndef PIZZA_TEXTURE_QUALITY_POLICY_H
#define PIZZA_TEXTURE_QUALITY_POLICY_H

#include <stdbool.h>
#include <stdint.h>

typedef enum PizzaTextureQuality {
    PIZZA_TEXTURE_QUALITY_LOW = 0,
    PIZZA_TEXTURE_QUALITY_MEDIUM = 1,
    PIZZA_TEXTURE_QUALITY_HIGH = 2
} PizzaTextureQuality;

typedef struct PizzaTextureQualityTransition {
    PizzaTextureQuality active;
    PizzaTextureQuality pending;
    bool hasPending;
} PizzaTextureQualityTransition;

static inline PizzaTextureQuality PizzaTextureQuality_clamp(int value) {
    if (value < (int)PIZZA_TEXTURE_QUALITY_LOW) return PIZZA_TEXTURE_QUALITY_LOW;
    if (value > (int)PIZZA_TEXTURE_QUALITY_HIGH) return PIZZA_TEXTURE_QUALITY_HIGH;
    return (PizzaTextureQuality)value;
}

static inline PizzaTextureQuality PizzaTextureQuality_default(void) {
    return PIZZA_TEXTURE_QUALITY_LOW;
}

static inline PizzaTextureQuality PizzaTextureQuality_adjust(PizzaTextureQuality quality,
                                                              int delta) {
    return PizzaTextureQuality_clamp((int)quality + delta);
}

static inline uint32_t PizzaTextureQuality_scaleDivisor(PizzaTextureQuality quality) {
    switch (quality) {
        case PIZZA_TEXTURE_QUALITY_LOW: return 4;
        case PIZZA_TEXTURE_QUALITY_MEDIUM: return 2;
        case PIZZA_TEXTURE_QUALITY_HIGH:
        default: return 1;
    }
}

static inline uint32_t PizzaTextureQuality_physicalExtent(uint32_t logicalExtent,
                                                           PizzaTextureQuality quality,
                                                           uint32_t block) {
    uint32_t divisor = PizzaTextureQuality_scaleDivisor(quality);
    uint32_t extent = (logicalExtent + divisor - 1U) / divisor;
    if (block == 0) block = 1;
    if (extent < block) extent = block;
    return ((extent + block - 1U) / block) * block;
}

static inline const char* PizzaTextureQuality_profileName(PizzaTextureQuality quality) {
    switch (quality) {
        case PIZZA_TEXTURE_QUALITY_LOW: return "low";
        case PIZZA_TEXTURE_QUALITY_MEDIUM: return "medium";
        case PIZZA_TEXTURE_QUALITY_HIGH:
        default: return "high";
    }
}

static inline PizzaTextureQuality PizzaTextureQuality_resolveAvailable(
    PizzaTextureQuality requested,
    bool requestedAvailable
) {
    return requestedAvailable ? requested : PIZZA_TEXTURE_QUALITY_HIGH;
}

static inline PizzaTextureQuality PizzaTextureQuality_resolveComplete(
    PizzaTextureQuality requested,
    bool lowAvailable,
    bool mediumAvailable,
    bool highAvailable
) {
    requested = PizzaTextureQuality_clamp((int)requested);
    if (requested == PIZZA_TEXTURE_QUALITY_LOW && lowAvailable)
        return PIZZA_TEXTURE_QUALITY_LOW;
    if (requested == PIZZA_TEXTURE_QUALITY_MEDIUM && mediumAvailable)
        return PIZZA_TEXTURE_QUALITY_MEDIUM;
    if (requested == PIZZA_TEXTURE_QUALITY_HIGH && highAvailable)
        return PIZZA_TEXTURE_QUALITY_HIGH;
    if (lowAvailable) return PIZZA_TEXTURE_QUALITY_LOW;
    if (mediumAvailable) return PIZZA_TEXTURE_QUALITY_MEDIUM;
    return PIZZA_TEXTURE_QUALITY_HIGH;
}

static inline PizzaTextureQualityTransition PizzaTextureQualityTransition_create(void) {
    PizzaTextureQualityTransition transition;
    transition.active = PizzaTextureQuality_default();
    transition.pending = transition.active;
    transition.hasPending = false;
    return transition;
}

static inline void PizzaTextureQualityTransition_request(PizzaTextureQualityTransition* transition,
                                                          PizzaTextureQuality quality) {
    quality = PizzaTextureQuality_clamp((int)quality);
    if (quality == transition->active) {
        transition->hasPending = false;
        transition->pending = transition->active;
        return;
    }
    transition->pending = quality;
    transition->hasPending = true;
}

static inline bool PizzaTextureQualityTransition_takePending(
    PizzaTextureQualityTransition* transition,
    bool safeFrameBoundary
) {
    if (!safeFrameBoundary || !transition->hasPending) return false;
    transition->active = transition->pending;
    transition->hasPending = false;
    return true;
}

static inline bool PizzaTextureQuality_shouldInvalidateAllOnPreferenceChange(void) {
    return false;
}

static inline bool PizzaTextureQuality_shouldScheduleReplacement(
    bool loaded, PizzaTextureQuality loadedQuality, PizzaTextureQuality preferredQuality
) {
    return loaded && loadedQuality != preferredQuality;
}

#endif
