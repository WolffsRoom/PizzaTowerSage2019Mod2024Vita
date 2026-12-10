#ifndef _BS_PIZZA_VITA_DIAGNOSTICS_POLICY_H_
#define _BS_PIZZA_VITA_DIAGNOSTICS_POLICY_H_

#include <stdbool.h>
#include <stdint.h>

#define PIZZA_VITA_DIAGNOSTICS_INTERVAL_FRAMES 300U

typedef struct {
    uint32_t shaderSwitches;
    uint32_t textureUploads;
    uint32_t textureEvictions;
    uint32_t guiDraws;
    uint32_t guiTextureMisses;
    uint32_t guiHostPasses;
    uint32_t guiApplicationSurfacePasses;
    uint64_t textureUploadMicros;
} PizzaVitaDiagnostics;

#define PIZZA_VITA_ROOM_TRACKED_PAGES 32U

typedef struct {
    uint64_t entryResidentBytes;
    uint64_t residentSampleTotalBytes;
    uint64_t residentPeakBytes;
    uint64_t workingSetBytes;
    uint64_t textureUploadBytes;
    uint64_t textureUploadMicros;
    uint64_t largestUploadMicros;
    uint64_t frameTotalMicros;
    uint64_t worstFrameMicros;
    uint32_t workingSetPages;
    uint32_t residentSamples;
    uint32_t textureUploads;
    uint32_t textureEvictions;
    uint32_t textureDeferrals;
    uint32_t allocationFailures;
    uint32_t frameCount;
    uint32_t framesOver40ms;
    uint32_t framesOver80ms;
    uint32_t uploadPageIds[PIZZA_VITA_ROOM_TRACKED_PAGES];
    uint32_t uploadPageCounts[PIZZA_VITA_ROOM_TRACKED_PAGES];
    uint32_t uploadPageSlots;
} PizzaVitaRoomDiagnostics;

static inline void PizzaVitaRoomDiagnostics_begin(PizzaVitaRoomDiagnostics* room,
                                                   uint64_t entryResidentBytes,
                                                   uint32_t workingSetPages,
                                                   uint64_t workingSetBytes) {
    *room = (PizzaVitaRoomDiagnostics){0};
    room->entryResidentBytes = entryResidentBytes;
    room->residentPeakBytes = entryResidentBytes;
    room->workingSetPages = workingSetPages;
    room->workingSetBytes = workingSetBytes;
}

static inline void PizzaVitaRoomDiagnostics_sampleResident(PizzaVitaRoomDiagnostics* room,
                                                            uint64_t residentBytes) {
    room->residentSampleTotalBytes += residentBytes;
    room->residentSamples++;
    if (residentBytes > room->residentPeakBytes) room->residentPeakBytes = residentBytes;
}

static inline uint64_t PizzaVitaRoomDiagnostics_averageResidentBytes(
    const PizzaVitaRoomDiagnostics* room
) {
    return room->residentSamples == 0 ? room->entryResidentBytes
        : room->residentSampleTotalBytes / room->residentSamples;
}

static inline void PizzaVitaRoomDiagnostics_noteUpload(PizzaVitaRoomDiagnostics* room,
                                                        uint64_t bytes,
                                                        uint64_t micros,
                                                        uint32_t pageId) {
    room->textureUploads++;
    room->textureUploadBytes += bytes;
    room->textureUploadMicros += micros;
    if (micros > room->largestUploadMicros) room->largestUploadMicros = micros;
    for (uint32_t i = 0; i < room->uploadPageSlots; ++i) {
        if (room->uploadPageIds[i] == pageId) {
            room->uploadPageCounts[i]++;
            return;
        }
    }
    if (room->uploadPageSlots < PIZZA_VITA_ROOM_TRACKED_PAGES) {
        uint32_t slot = room->uploadPageSlots++;
        room->uploadPageIds[slot] = pageId;
        room->uploadPageCounts[slot] = 1;
    }
}

static inline uint32_t PizzaVitaRoomDiagnostics_repeatedUploadsForPage(
    const PizzaVitaRoomDiagnostics* room, uint32_t pageId
) {
    for (uint32_t i = 0; i < room->uploadPageSlots; ++i)
        if (room->uploadPageIds[i] == pageId) return room->uploadPageCounts[i];
    return 0;
}

static inline void PizzaVitaRoomDiagnostics_noteEviction(PizzaVitaRoomDiagnostics* room) {
    room->textureEvictions++;
}

static inline void PizzaVitaRoomDiagnostics_noteDeferred(PizzaVitaRoomDiagnostics* room) {
    room->textureDeferrals++;
}

static inline void PizzaVitaRoomDiagnostics_noteAllocationFailure(PizzaVitaRoomDiagnostics* room) {
    room->allocationFailures++;
}

static inline void PizzaVitaRoomDiagnostics_noteFrame(PizzaVitaRoomDiagnostics* room,
                                                       uint64_t frameMicros) {
    room->frameCount++;
    room->frameTotalMicros += frameMicros;
    if (frameMicros > room->worstFrameMicros) room->worstFrameMicros = frameMicros;
    if (frameMicros > 40000ULL) room->framesOver40ms++;
    if (frameMicros > 80000ULL) room->framesOver80ms++;
}

static inline void PizzaVitaDiagnostics_noteShaderSwitch(PizzaVitaDiagnostics* diagnostics) {
    diagnostics->shaderSwitches++;
}

static inline void PizzaVitaDiagnostics_noteTextureUpload(PizzaVitaDiagnostics* diagnostics) {
    diagnostics->textureUploads++;
}

static inline void PizzaVitaDiagnostics_noteTextureEviction(PizzaVitaDiagnostics* diagnostics) {
    diagnostics->textureEvictions++;
}

static inline void PizzaVitaDiagnostics_noteGuiDraw(PizzaVitaDiagnostics* diagnostics) {
    diagnostics->guiDraws++;
}

static inline void PizzaVitaDiagnostics_noteGuiTextureMiss(PizzaVitaDiagnostics* diagnostics) {
    diagnostics->guiTextureMisses++;
}

static inline void PizzaVitaDiagnostics_noteGuiTarget(PizzaVitaDiagnostics* diagnostics,
                                                       bool hostFramebuffer) {
    if (hostFramebuffer) diagnostics->guiHostPasses++;
    else diagnostics->guiApplicationSurfacePasses++;
}

static inline void PizzaVitaDiagnostics_addTextureUploadMicros(PizzaVitaDiagnostics* diagnostics,
                                                               uint64_t micros) {
    diagnostics->textureUploadMicros += micros;
}

static inline bool PizzaVitaDiagnostics_shouldFlush(uint32_t frame) {
    return frame != 0 && frame % PIZZA_VITA_DIAGNOSTICS_INTERVAL_FRAMES == 0;
}

static inline void PizzaVitaDiagnostics_reset(PizzaVitaDiagnostics* diagnostics) {
    diagnostics->shaderSwitches = 0;
    diagnostics->textureUploads = 0;
    diagnostics->textureEvictions = 0;
    diagnostics->guiDraws = 0;
    diagnostics->guiTextureMisses = 0;
    diagnostics->guiHostPasses = 0;
    diagnostics->guiApplicationSurfacePasses = 0;
    diagnostics->textureUploadMicros = 0;
}

#endif
