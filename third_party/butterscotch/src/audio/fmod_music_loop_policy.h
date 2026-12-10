#ifndef _BS_FMOD_MUSIC_LOOP_POLICY_H_
#define _BS_FMOD_MUSIC_LOOP_POLICY_H_

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

// FMOD Studio stores loop metadata in its bank. The replacement backend
// cannot read that metadata, so persistent external music instances recover
// their expected background loop semantics from the catalog path.
static inline bool FmodMusicLoopPolicy_isLoopingSfx(const char* mappedPath) {
    if (mappedPath == NULL) return false;
    const char* base = strrchr(mappedPath, '/');
    const char* alt = strrchr(mappedPath, '\\');
    if (alt != NULL && (base == NULL || alt > base)) base = alt;
    base = (base != NULL) ? base + 1 : mappedPath;
    static const char* const kLoopingSfx[] = {
        "mach.wav",
        "machroll.wav",
        "windloop.wav",
        "sfx_escaperumble.wav",
        "fuse.wav",
        "crossloop.wav",
        "alarm.wav",
        "policesiren.wav",
        "tvstatic.wav",
        "monstergoop.wav",
        "pizzafacemoving.wav",
        "rushdown1.wav",
        "ratsniff.wav",
    };
    for (size_t i = 0; i < sizeof(kLoopingSfx) / sizeof(kLoopingSfx[0]); ++i) {
        const char* a = base;
        const char* b = kLoopingSfx[i];
        while (*a && *b) {
            char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
            char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
            if (ca != cb) break;
            ++a; ++b;
        }
        if (*a == '\0' && *b == '\0') return true;
    }
    return false;
}

static inline bool FmodMusicLoopPolicy_shouldLoopInstance(const char* mappedPath) {
    if (mappedPath == NULL) return false;
    return strstr(mappedPath, "/music[") != NULL ||
           strstr(mappedPath, "\\music[") != NULL ||
           FmodMusicLoopPolicy_isLoopingSfx(mappedPath);
}

static inline bool FmodMusicLoopPolicy_shouldLoopOneShot(const char* mappedPath) {
    (void)mappedPath;
    return false;
}

#endif
