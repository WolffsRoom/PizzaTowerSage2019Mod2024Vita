#ifndef _BS_PIZZA_VITA_TEXTURE_POLICY_H_
#define _BS_PIZZA_VITA_TEXTURE_POLICY_H_

#include <stdbool.h>
#include <stdint.h>

static inline bool PizzaVitaTexturePolicy_useBc3(uint32_t width, uint32_t height,
                                                  bool pairedR444Valid) {
#if defined(PIZZA_ROOM_ATLAS_BC3)
    /* Only 2048x2048 Hardoween atlases pre-encoded offline, not smaller
       UI/pixel-art pages. */
    return pairedR444Valid && width == 2048U && height == 2048U;
#elif defined(PIZZA_HARDOWEEN_TEXTURE_POLICY) || defined(PIZZA_DEMO_2021)
    (void)width;
    (void)height;
    (void)pairedR444Valid;
    return false;
#else
    return pairedR444Valid &&
           ((width == 2048U && height >= 1024U) ||
            (height == 2048U && width >= 1024U));
#endif
}

static inline bool PizzaVitaTexturePolicy_useBc3ForPage(uint32_t pageId,
                                                         uint32_t width,
                                                         uint32_t height,
                                                         bool pairedR444Valid) {
    (void)pageId;
    return PizzaVitaTexturePolicy_useBc3(width, height, pairedR444Valid);
}

static inline uint64_t PizzaVitaTexturePolicy_bc3Bytes(uint32_t width,
                                                        uint32_t height) {
    return (uint64_t)((width + 3U) / 4U) *
           (uint64_t)((height + 3U) / 4U) * 16ULL;
}

static inline uint64_t PizzaVitaTexturePolicy_r444Bytes(uint32_t width,
                                                         uint32_t height) {
    return (uint64_t)width * (uint64_t)height * 2ULL;
}

#endif
