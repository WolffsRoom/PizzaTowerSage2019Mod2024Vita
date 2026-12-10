#include "fmod_wrapper.h"
#include "pak_archive.h"
#include "audio/fmod_cache_policy.h"
#include "audio/fmod_lifecycle.h"
#include "audio/fmod_music_loop_policy.h"
#include "audio/fmod_event_alias.h"
#include "audio/fmod_diagnostics_policy.h"
#include "audio/fmod_retry_policy.h"
#include "audio_system.h"
#include "file_system.h"
#include "runner.h"
#include "utils.h"
#ifdef USE_OPENAL
#include "wave.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <time.h>

// Portable case-insensitive string compare
#ifdef _MSC_VER
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

#include "stb_ds.h"

#if defined(USE_OPENAL) && defined(__APPLE__)
#include <OpenAL/al.h>
#include <OpenAL/alc.h>
#elif defined(USE_OPENAL)
#include <AL/al.h>
#include <AL/alc.h>
#else
/* The desktop runner uses miniaudio.  Mapped WAV and OGG files are routed
 * through AudioSystem below; these declarations keep the OpenAL-only fallback
 * branches out of the platform headers without linking OpenAL on Windows. */
typedef unsigned int ALuint;
typedef int ALint;
typedef int ALenum;
typedef int ALsizei;
typedef float ALfloat;
#define AL_NO_ERROR 0
#define AL_SIZE 0
#define AL_CHANNELS 0
#define AL_BITS 0
#define AL_FREQUENCY 0
#define AL_FORMAT_MONO8 0
#define AL_FORMAT_MONO16 0
#define AL_FORMAT_STEREO8 0
#define AL_FORMAT_STEREO16 0
#define AL_BUFFER 0
#define AL_GAIN 0
#define AL_PITCH 0
#define AL_SOURCE_STATE 0
#define AL_PLAYING 1
#define AL_PAUSED 2
#define AL_SEC_OFFSET 0
static void alGetBufferi(ALuint b, ALenum p, ALint* v) { (void)b; (void)p; *v = 0; }
static void alGenBuffers(ALsizei n, ALuint* b) { (void)n; *b = 0; }
static ALenum alGetError(void) { return AL_NO_ERROR; }
static void alBufferData(ALuint b, ALenum f, const void* d, ALsizei s, ALsizei r) { (void)b;(void)f;(void)d;(void)s;(void)r; }
static void alDeleteBuffers(ALsizei n, const ALuint* b) { (void)n; (void)b; }
static void alGenSources(ALsizei n, ALuint* s) { (void)n; *s = 0; }
static void alDeleteSources(ALsizei n, const ALuint* s) { (void)n; (void)s; }
static void alSourcei(ALuint s, ALenum p, ALint v) { (void)s;(void)p;(void)v; }
static void alSourcef(ALuint s, ALenum p, ALfloat v) { (void)s;(void)p;(void)v; }
static void alSourcePlay(ALuint s) { (void)s; }
static void alSourcePause(ALuint s) { (void)s; }
static void alSourceStop(ALuint s) { (void)s; }
static void alGetSourcei(ALuint s, ALenum p, ALint* v) { (void)s;(void)p;*v = 0; }
static void alGetSourcef(ALuint s, ALenum p, ALfloat* v) { (void)s;(void)p;*v = 0.0f; }
#endif

#ifdef PLATFORM_VITA
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#endif

// ===[ Event name → WAV path mapping ]===

// Built on first FMOD_Bank_Load call by scanning sound_wav/sfx[0]/ and sound_wav/music[0]/.
// Key: event name (lowercase, no extension). Value: relative path including filename.
typedef struct {
    char* key;
    char* value;
    uint64_t fileSize;
    bool useStream;
} EventEntry;
typedef struct { char* key; int32_t value; } EventKeyHash;
typedef struct { char* key; int32_t value; } LoggedKeyHash;
static EventEntry* gEventMap = NULL;
static EventKeyHash* gEventKeyIndex = NULL;
static EventKeyHash* gPathToEventIndex = NULL;
static LoggedKeyHash* gLoggedLookupSet = NULL;
#define FMOD_WAV_STREAM_THRESHOLD_BYTES (512ULL * 1024ULL)
#ifdef PLATFORM_VITA
typedef struct { char path[256]; uint64_t retryAt; } FmodUploadFailure;
static FmodUploadFailure gUploadFailures[16];
static unsigned gUploadFailureCursor;
static bool fmod_uploadCoolingDown(const char* path) {
    uint64_t now = sceKernelGetProcessTimeWide();
    for (unsigned i = 0; i < 16; ++i)
        if (strcmp(path, gUploadFailures[i].path) == 0)
            return FmodRetry_shouldWait(now, gUploadFailures[i].retryAt);
    return false;
}
static void fmod_noteUploadFailure(const char* path) {
    unsigned slot = 16;
    for (unsigned i = 0; i < 16; ++i)
        if (strcmp(path, gUploadFailures[i].path) == 0) { slot = i; break; }
    if (slot == 16) slot = gUploadFailureCursor++ % 16;
    snprintf(gUploadFailures[slot].path, sizeof(gUploadFailures[slot].path), "%s", path);
    gUploadFailures[slot].retryAt = sceKernelGetProcessTimeWide() + FMOD_UPLOAD_RETRY_US;
}
#endif

// ===[ Loaded sound buffer cache ]===

#define FMOD_CACHE_SIZE 256
#define FMOD_CACHE_BUDGET_BYTES (32ULL * 1024ULL * 1024ULL)

typedef struct {
    bool active;
    char name[256];  // resolved physical path key
    ALuint buffer;
    float lengthSeconds;
    uint32_t references;
    uint64_t lastUsed;
    uint64_t bytes;
} CachedSound;

static CachedSound gCache[FMOD_CACHE_SIZE];
static uint64_t gCacheUseCounter = 0;
static uint64_t gCacheResidentBytes = 0;

// ===[ Active instance pool ]===

#define FMOD_MAX_INSTANCES 1024
#define FMOD_INSTANCE_ID_BASE 200000

typedef struct {
    FmodLifecycle lifecycle;
    bool loop;
    ALuint alSource;
    ALuint alBuffer;
    int32_t cacheIndex;
    bool ownsAlBuffer;
    float volume;
    float pitch;
    float lengthSeconds;
    uint32_t manifestLengthMs;
    char eventName[128];
    bool backendStream;
    char mappedPath[256];
    int32_t streamIndex;
    int32_t backendInstance;
    int32_t descIndex;
    bool isMusic;
    bool paused;
    char lastParamName[32];
    float lastParamValue;
    uint64_t startedAtUs;
    bool startedValid;
} FmodInstance;

static uint64_t fmod_monotonicMicros(void) {
#ifdef PLATFORM_VITA
    return sceKernelGetProcessTimeWide();
#elif defined(_WIN32)
    return 0;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
    }
    return 0;
#endif
}

static FmodInstance gInstances[FMOD_MAX_INSTANCES];
static int32_t gHighestActiveInstance = -1;
static bool gScanned = false;
static AudioSystem* gAudioSystem = NULL;

// ===[ YYFMOD / fmod_events.txt manifest support (Pizza Tower '19 Plus etc.) ]===
#define FMOD_DESC_ID_BASE 300000
#define FMOD_BUS_ID_ALL   400000
#define FMOD_BUS_ID_MUSIC 400001
#define FMOD_BUS_ID_SFX   400002

typedef struct {
    char paramName[32];
    int32_t paramVal;
    char path[160];
} FmodParamVariant;

typedef struct {
    char eventPath[160];
    char** variantPaths;        // stb_ds array of owned strings
    uint32_t lengthMs;
    FmodParamVariant* params;   // stb_ds array
    bool isMusic;
} FmodManifestEvent;

static FmodManifestEvent* gManifestEvents = NULL;
static EventKeyHash* gManifestEventIndex = NULL;
static bool gManifestLoaded = false;
static float gStudioMasterVol = 1.0f;
static float gStudioMusicVol = 1.0f;
static float gStudioSfxVol = 1.0f;
static float gStudioDynamicMuVol = 1.0f;
static bool gMusicBusPaused = false;
static bool gSfxBusPaused = false;
static uint32_t gStudioRngState = 0x12345678u;

static void fmod_applyPauseState(FmodInstance* inst) {
    if (inst == NULL || !inst->lifecycle.active) return;
    bool effPaused = inst->paused || (inst->isMusic ? gMusicBusPaused : gSfxBusPaused);
    if (inst->backendStream && gAudioSystem && inst->backendInstance >= 0) {
        if (effPaused) gAudioSystem->vtable->pauseSound(gAudioSystem, inst->backendInstance);
        else gAudioSystem->vtable->resumeSound(gAudioSystem, inst->backendInstance);
        return;
    }
    if (inst->alSource) {
        ALint state = 0;
        alGetSourcei(inst->alSource, AL_SOURCE_STATE, &state);
        if (effPaused) {
            if (state == AL_PLAYING) alSourcePause(inst->alSource);
        } else {
            if (state == AL_PAUSED) alSourcePlay(inst->alSource);
        }
    }
}

static void fmod_releaseInstance(FmodInstance* inst);
static void fmod_detachWavBackend(FmodInstance* inst);

static ALuint fmod_allocAlSource(void) {
#ifdef USE_OPENAL
    while (alGetError() != AL_NO_ERROR) {}
    ALuint source = 0;
    alGenSources(1, &source);
    if (source != 0 && alGetError() == AL_NO_ERROR) {
        return source;
    }
    if (source != 0) {
        alDeleteSources(1, &source);
        source = 0;
    }
    // Reclaim any finished WAV sources immediately before retrying.
    for (int32_t i = 0; i <= gHighestActiveInstance; ++i) {
        FmodInstance* cand = &gInstances[i];
        if (!cand->lifecycle.active || cand->backendStream || cand->alSource == 0) continue;
        ALint state = 0;
        alGetSourcei(cand->alSource, AL_SOURCE_STATE, &state);
        if (state != AL_PLAYING && state != AL_PAUSED) {
            fmod_detachWavBackend(cand);
            if (FmodLifecycle_shouldDestroy(&cand->lifecycle)) {
                fmod_releaseInstance(cand);
            }
        }
    }
    while (alGetError() != AL_NO_ERROR) {}
    alGenSources(1, &source);
    if (source != 0 && alGetError() == AL_NO_ERROR) {
        return source;
    }
    if (source != 0) {
        alDeleteSources(1, &source);
    }
#endif
    return 0;
}

static uint32_t fmod_nextRand(void) {
    gStudioRngState = gStudioRngState * 1664525u + 1013904223u;
    return gStudioRngState >> 16;
}

static void toLowerStr(char* dst, size_t dstSize, const char* src);

static float fmod_eventMixGain(const FmodInstance* inst) {
    if (!inst) return 1.0f;
    const char* p = (inst->eventName[0] != '\0') ? inst->eventName : inst->mappedPath;
    if (!p || p[0] == '\0') return 1.0f;
    char lower[160];
    toLowerStr(lower, sizeof(lower), p);
    // Raw-extracted WAVs from FMOD banks lose per-event FMOD Studio mixer attenuation.
    // Rebalance hot skidding/braking/machroll SFX (RMS 0.16-0.24 vs 0.015-0.035 normal SFX).
    if (strstr(lower, "machturn") != NULL || strstr(lower, "machslideboost") != NULL) return 0.26f;
    if (strstr(lower, "machbreak") != NULL || strstr(lower, "sfx_break.wav") != NULL) return 0.34f;
    if (strstr(lower, "noisemachbreak") != NULL || strstr(lower, "noisemachslide") != NULL) return 0.45f;
    if (strstr(lower, "machroll") != NULL) return 0.50f;
    return 1.0f;
}

static float fmod_effectiveGain(const FmodInstance* inst) {
    if (!inst) return 1.0f;
    float mix = fmod_eventMixGain(inst);
    float g = inst->volume * mix;
    if (gManifestLoaded) {
        g *= gStudioMasterVol * (inst->isMusic ? gStudioMusicVol : gStudioSfxVol);
    }
    if (g < 0.0f) g = 0.0f;
    if (g > 1.0f) g = 1.0f;
    return g;
}

static void fmod_applyEffectiveGain(FmodInstance* inst) {
    if (!inst || !inst->lifecycle.active) return;
    float g = fmod_effectiveGain(inst);
    if (inst->backendStream && gAudioSystem && inst->backendInstance >= 0) {
        gAudioSystem->vtable->setSoundGain(gAudioSystem, inst->backendInstance, g, 0);
    } else if (inst->alSource) {
        alSourcef(inst->alSource, AL_GAIN, g);
    }
}

static void fmod_refreshAllStudioGains(void) {
    for (int32_t i = 0; i <= gHighestActiveInstance; i++) {
        if (gInstances[i].lifecycle.active) {
            fmod_applyEffectiveGain(&gInstances[i]);
        }
    }
}

static void fmod_clearManifest(void) {
    if (gManifestEventIndex) {
        for (ptrdiff_t i = 0; i < shlen(gManifestEventIndex); i++) {
            free(gManifestEventIndex[i].key);
        }
        shfree(gManifestEventIndex);
        gManifestEventIndex = NULL;
    }
    for (ptrdiff_t i = 0; i < arrlen(gManifestEvents); i++) {
        for (ptrdiff_t j = 0; j < arrlen(gManifestEvents[i].variantPaths); j++) {
            free(gManifestEvents[i].variantPaths[j]);
        }
        arrfree(gManifestEvents[i].variantPaths);
        arrfree(gManifestEvents[i].params);
    }
    arrfree(gManifestEvents);
    gManifestEvents = NULL;
    gManifestLoaded = false;
}

static void fmod_log(const char* message, const char* value) {
    fprintf(stderr, "FMOD: %s%s%s\n", message,
            value != NULL ? " " : "", value != NULL ? value : "");
#ifdef PLATFORM_VITA
    extern void PizzaVita_logLine(const char*);
    char line[512];
    snprintf(line, sizeof(line), "FMOD: %s%s%s", message, value ? " " : "", value ? value : "");
    PizzaVita_logLine(line);
#endif
}

// ===[ Helpers ]===

static void toLowerStr(char* dst, size_t dstSize, const char* src) {
    size_t i = 0;
    while (src[i] && i < dstSize - 1) {
        dst[i] = (char)tolower((unsigned char)src[i]);
        i++;
    }
    dst[i] = '\0';
}

static void fmod_logLookupOnce(const char* message, const char* requested,
                               const char* value) {
#ifdef PLATFORM_VITA
    /* Routine alias/variant/play logs wrote 100+ lines synchronously to SD card
     * during obj_fmod_Create_0 and gameplay. Keep only errors/missing events. */
    if (message != NULL &&
        (strcmp(message, "event_alias") == 0 ||
         strcmp(message, "event_variant") == 0 ||
         strcmp(message, "event_path_alias") == 0 ||
         strcmp(message, "play_wav") == 0 ||
         strcmp(message, "play_stream") == 0)) {
        return;
    }
#endif
    char rawKey[512];
    char key[512];
    snprintf(rawKey, sizeof(rawKey), "%s|%s", message, requested);
    toLowerStr(key, sizeof(key), rawKey);
    if (shgeti(gLoggedLookupSet, key) >= 0) return;
    shput(gLoggedLookupSet, safeStrdup(key), 1);
    fmod_log(message, value);
}

// Extract the last path component from an FMOD event path.
// "event:/music/entrance" → "entrance"
// "event:/sfx/barrel" → "barrel"
static const char* extractEventName(const char* eventPath) {
    if (eventPath == NULL) return "";
    const char* lastSlash = strrchr(eventPath, '/');
    return (lastSlash != NULL) ? lastSlash + 1 : eventPath;
}

// Find the FileSystem through the runner
static FileSystem* getFileSystem(VMContext* ctx) {
    if (ctx == NULL || ctx->runner == NULL) return NULL;
    return ctx->runner->fileSystem;
}

static AudioSystem* getAudioSystem(VMContext* ctx) {
    if (ctx == NULL || ctx->runner == NULL) return NULL;
    return ctx->runner->audioSystem;
}

// Scan sound_wav/sfx[0]/ and sound_wav/music[0]/ to build event name → path map
static void fmod_scanDirectories(VMContext* ctx) {
    if (gScanned) return;
    gScanned = true;

    FileSystem* fs = getFileSystem(ctx);
    if (fs == NULL) return;

    const char* dirs[] = { "sound_wav/sfx[0]", "sound_wav/music[0]" };

    for (size_t d = 0; d < sizeof(dirs) / sizeof(dirs[0]); d++) {
        FileSystemDirEntry* entries = fs->vtable->listDirectory(fs, dirs[d]);
        uint64_t* entrySizes = NULL;
#ifdef PLATFORM_VITA
        const char* vitaAbsoluteRoot = NULL;
        /* Vita's libc directory enumeration is not reliable for paths with
         * square brackets.  Enumerate these two extracted FMOD folders with
         * sceIo and keep relative paths for OverlayFileSystem reads. */
        if (entries == NULL || arrlen(entries) == 0) {
            const char* roots[] = {
                "ux0:data/pizzatower/pizzatowervita",
                "ux0:data/pizzatower"
            };
            char vitaDir[256] = {0};
            SceUID dir = -1;
            for (size_t root = 0; root < sizeof(roots) / sizeof(roots[0]); ++root) {
                snprintf(vitaDir, sizeof(vitaDir), "%s/%s", roots[root], dirs[d]);
                dir = sceIoDopen(vitaDir);
                if (dir >= 0) {
                    vitaAbsoluteRoot = roots[root];
                    char probe[320];
                    snprintf(probe, sizeof(probe), "dir=%s status=found", vitaDir);
                    fmod_log("scan_path", probe);
                    break;
                }
                char probe[320];
                snprintf(probe, sizeof(probe), "dir=%s status=missing", vitaDir);
                fmod_log("scan_path", probe);
            }
            if (dir >= 0) {
                SceIoDirent ent;
                memset(&ent, 0, sizeof(ent));
                while (sceIoDread(dir, &ent) > 0) {
                    if (strcmp(ent.d_name, ".") != 0 && strcmp(ent.d_name, "..") != 0) {
                        FileSystemDirEntry item = {0};
                        item.name = safeStrdup(ent.d_name);
                        item.isDirectory = SCE_S_ISDIR(ent.d_stat.st_mode);
                        arrput(entries, item);
                        arrput(entrySizes, ent.d_stat.st_size > 0 ? (uint64_t)ent.d_stat.st_size : 0ULL);
                    }
                    memset(&ent, 0, sizeof(ent));
                }
                sceIoDclose(dir);
            }
        }
#endif
        if (entries == NULL) {
            arrfree(entrySizes);
            continue;
        }

        int count = arrlen(entries);
        int sizeCount = arrlen(entrySizes);
        for (int i = 0; i < count; i++) {
            const char* filename = entries[i].name;
            if (filename == NULL || entries[i].isDirectory) {
                free(entries[i].name);
                continue;
            }

            // Effects remain WAV; music is converted to streaming OGG.
            const char* ext = strrchr(filename, '.');
            if (ext == NULL || (strcasecmp(ext, ".wav") != 0 && strcasecmp(ext, ".ogg") != 0)) {
                free(entries[i].name);
                continue;
            }

            // Build the event key: lowercase filename without extension
            char key[128];
            size_t nameLen = ext - filename;
            if (nameLen >= sizeof(key)) {
                free(entries[i].name);
                continue;
            }
            for (size_t k = 0; k < nameLen; k++) {
                key[k] = (char)tolower((unsigned char)filename[k]);
            }
            key[nameLen] = '\0';

            // Build the full relative path
            char fullPath[256];
#ifdef PLATFORM_VITA
            if (vitaAbsoluteRoot != NULL) {
                snprintf(fullPath, sizeof(fullPath), "%s/%s/%s", vitaAbsoluteRoot, dirs[d], filename);
            } else
#endif
            snprintf(fullPath, sizeof(fullPath), "%s/%s", dirs[d], filename);

            uint64_t fsize = (i < sizeCount) ? entrySizes[i] : 0ULL;
            if (fsize == 0ULL && strcasecmp(ext, ".wav") == 0) {
                uint64_t pakSize = 0;
                if (PakVfs_findAnyPath(fullPath, NULL, NULL, &pakSize) && pakSize > 0) {
                    fsize = pakSize;
                }
            }
#ifdef PLATFORM_VITA
            if (fsize == 0ULL && strcasecmp(ext, ".wav") == 0) {
                char phys[512];
                if (strncmp(fullPath, "ux0:", 4) == 0) {
                    snprintf(phys, sizeof(phys), "%s", fullPath);
                } else {
                    snprintf(phys, sizeof(phys), "ux0:data/pizzatower/pizzatowervita/%s", fullPath);
                }
                SceIoStat st;
                memset(&st, 0, sizeof(st));
                if (sceIoGetstat(phys, &st) >= 0 && st.st_size > 0) {
                    fsize = (uint64_t)st.st_size;
                }
            }
#endif
            bool isOgg = (strcasecmp(ext, ".ogg") == 0);
            bool useStream = isOgg || (fsize > FMOD_WAV_STREAM_THRESHOLD_BYTES);

            // Insert into map (first match wins: sfx takes priority over music)
            if (shgeti(gEventKeyIndex, key) < 0) {
                int32_t newIdx = (int32_t)arrlen(gEventMap);
                EventEntry entry = { safeStrdup(key), safeStrdup(fullPath), fsize, useStream };
                arrput(gEventMap, entry);
                shput(gEventKeyIndex, entry.key, newIdx);
                shput(gPathToEventIndex, entry.value, newIdx);
            }

            free(entries[i].name);
        }
        arrfree(entries);
        arrfree(entrySizes);
    }

    int32_t streamWavCount = 0;
    for (int32_t i = 0; i < arrlen(gEventMap); ++i) {
        const char* ext = strrchr(gEventMap[i].value, '.');
        if (gEventMap[i].useStream && ext != NULL && strcasecmp(ext, ".wav") == 0) {
            streamWavCount++;
        }
    }
    fprintf(stderr, "FMOD: Scanned %d event mappings (%d large WAVs streamed)\n",
            (int)arrlen(gEventMap), streamWavCount);
    char scanMessage[96];
    snprintf(scanMessage, sizeof(scanMessage), "mapped=%d wav_stream=%d",
             (int)arrlen(gEventMap), streamWavCount);
    fmod_log("scan_complete", scanMessage);
}

// Look up a WAV/OGG path by event name (O(1) hash lookup for exact & explicit aliases)
static const char* fmod_findEvent(const char* eventPathOrName) {
    const char* eventName = extractEventName(eventPathOrName);
    char key[128];
    toLowerStr(key, sizeof(key), eventName);
    ptrdiff_t exactIdx = shgeti(gEventKeyIndex, key);
    if (exactIdx >= 0) return gEventMap[gEventKeyIndex[exactIdx].value].value;

    const char* pathTarget = FmodEventAlias_explicitPathTarget(eventPathOrName);
    if (pathTarget != NULL) {
        ptrdiff_t hi = shgeti(gEventKeyIndex, pathTarget);
        if (hi >= 0) {
            int32_t idx = gEventKeyIndex[hi].value;
            char detail[300];
            snprintf(detail, sizeof(detail), "requested=%s mapped=%s", eventPathOrName,
                     gEventMap[idx].key);
            fmod_logLookupOnce("event_path_alias", eventPathOrName, detail);
            return gEventMap[idx].value;
        }
    }
    const char* explicitTarget = FmodEventAlias_explicitTarget(key);
    if (explicitTarget != NULL) {
        ptrdiff_t hi = shgeti(gEventKeyIndex, explicitTarget);
        if (hi >= 0) {
            int32_t idx = gEventKeyIndex[hi].value;
            char detail[300];
            snprintf(detail, sizeof(detail), "requested=%s mapped=%s", key,
                     gEventMap[idx].key);
            fmod_logLookupOnce("event_alias", key, detail);
            return gEventMap[idx].value;
        }
    }
    /* Extracted music commonly keeps the original `mu_` prefix while the
     * corresponding FMOD event is requested without it (title -> mu_title).
     * Extracted SFX follows the same convention (step -> sfx_step). */
    for (int32_t i = 0; i < arrlen(gEventMap); ++i) {
        if (FmodEventAlias_matches(key, gEventMap[i].key)) {
            char detail[300];
            snprintf(detail, sizeof(detail), "requested=%s mapped=%s", key, gEventMap[i].key);
            fmod_logLookupOnce("event_alias", key, detail);
            return gEventMap[i].value;
        }
    }
    /* FMOD events often select among numbered samples.  The extracted bank
     * exposes those samples individually; choose the lexicographically first
     * variant so the result is deterministic on every filesystem. */
    int32_t numberedMatch = -1;
    for (int32_t i = 0; i < arrlen(gEventMap); ++i) {
        if (!FmodEventAlias_matchesNumberedVariant(key, gEventMap[i].key)) continue;
        if (numberedMatch < 0 ||
            strcmp(gEventMap[i].key, gEventMap[numberedMatch].key) < 0) {
            numberedMatch = i;
        }
    }
    if (numberedMatch >= 0) {
        char detail[300];
        snprintf(detail, sizeof(detail), "requested=%s mapped=%s", key,
                 gEventMap[numberedMatch].key);
        fmod_logLookupOnce("event_variant", key, detail);
        return gEventMap[numberedMatch].value;
    }
    return NULL;
}

static bool fmod_isOggPath(const char* path) {
    const char* ext = path ? strrchr(path, '.') : NULL;
    return ext != NULL && strcasecmp(ext, ".ogg") == 0;
}

static bool fmod_useAudioSystemForPath(const char* path) {
#ifdef USE_OPENAL
    if (path == NULL) return false;
    if (fmod_isOggPath(path)) return true;
    ptrdiff_t pi = shgeti(gPathToEventIndex, path);
    if (pi >= 0) {
        int32_t idx = gPathToEventIndex[pi].value;
        if (idx >= 0 && idx < arrlen(gEventMap)) {
            return gEventMap[idx].useStream;
        }
    }
    /* Manifest-backed events (e.g. fmod_events.txt in PT'19 Plus) are not in
     * gPathToEventIndex; stream any large WAV (>= 512 KiB, such as machroll.wav
     * 2.30 MiB) directly via AlAudioSystem to eliminate first-play SD hitches. */
    const char* ext = strrchr(path, '.');
    if (ext != NULL && strcasecmp(ext, ".wav") == 0) {
        uint64_t pakSize = 0;
        if (PakVfs_findAnyPath(path, NULL, NULL, &pakSize) &&
            pakSize > FMOD_WAV_STREAM_THRESHOLD_BYTES) {
            return true;
        }
#ifdef PLATFORM_VITA
        SceIoStat st;
        memset(&st, 0, sizeof(st));
        if (sceIoGetstat(path, &st) >= 0 &&
            st.st_size > (SceOff)FMOD_WAV_STREAM_THRESHOLD_BYTES) {
            return true;
        }
#endif
    }
    return false;
#else
    return path != NULL;
#endif
}

// Find a cached sound buffer by its resolved physical path.
static int32_t fmod_findCacheIndex(const char* resolvedPath) {
    for (int i = 0; i < FMOD_CACHE_SIZE; i++) {
        if (gCache[i].active && strcmp(gCache[i].name, resolvedPath) == 0) {
            gCache[i].lastUsed = ++gCacheUseCounter;
            return i;
        }
    }
    return -1;
}

// Find a free cache slot, or safely evict the least recently used buffer that
// has no live instance references.
static void fmod_evictCacheSlot(int32_t index) {
    if (index < 0 || index >= FMOD_CACHE_SIZE || !gCache[index].active) return;
    uint64_t removed = gCache[index].bytes;
    alDeleteBuffers(1, &gCache[index].buffer);
    gCacheResidentBytes = gCacheResidentBytes > removed
        ? gCacheResidentBytes - removed : 0;
    memset(&gCache[index], 0, sizeof(gCache[index]));
}

static int32_t fmod_cacheSlot(uint64_t incomingBytes) {
    if (!FmodCachePolicy_canEverFit(incomingBytes, FMOD_CACHE_BUDGET_BYTES))
        return -1;
    bool active[FMOD_CACHE_SIZE];
    uint32_t references[FMOD_CACHE_SIZE];
    uint64_t lastUsed[FMOD_CACHE_SIZE];
    uint64_t bytes[FMOD_CACHE_SIZE];
    for (int i = 0; i < FMOD_CACHE_SIZE; ++i) {
        active[i] = gCache[i].active;
        references[i] = gCache[i].references;
        lastUsed[i] = gCache[i].lastUsed;
        bytes[i] = gCache[i].bytes;
    }

    while (FmodCachePolicy_needsSpace(gCacheResidentBytes, incomingBytes,
                                       FMOD_CACHE_BUDGET_BYTES)) {
        int32_t victim = FmodCachePolicy_selectEviction(active, references,
                                                         lastUsed, bytes,
                                                         FMOD_CACHE_SIZE);
        if (victim < 0) return -1;
        fmod_evictCacheSlot(victim);
        active[victim] = false;
        bytes[victim] = 0;
    }

    int32_t index = FmodCachePolicy_selectSlot(active, references, lastUsed, FMOD_CACHE_SIZE);
    if (index >= 0 && gCache[index].active) {
        fmod_evictCacheSlot(index);
    }
    return index;
}

static void fmod_releaseSoundReference(FmodInstance* inst) {
    if (inst == NULL || inst->alBuffer == 0) return;
    if (inst->cacheIndex >= 0 && inst->cacheIndex < FMOD_CACHE_SIZE) {
        CachedSound* cached = &gCache[inst->cacheIndex];
        if (cached->active && cached->buffer == inst->alBuffer && cached->references > 0) {
            cached->references--;
            cached->lastUsed = ++gCacheUseCounter;
        }
    } else if (inst->ownsAlBuffer) {
        alDeleteBuffers(1, &inst->alBuffer);
    }
    inst->alBuffer = 0;
    inst->cacheIndex = -1;
    inst->ownsAlBuffer = false;
}

// Compute buffer length in seconds via AL queries
static float alBufferLengthSeconds(ALuint buffer) {
    ALint sizeInBytes = 0, channels = 0, bits = 0, frequency = 0;
    alGetBufferi(buffer, AL_SIZE, &sizeInBytes);
    alGetBufferi(buffer, AL_CHANNELS, &channels);
    alGetBufferi(buffer, AL_BITS, &bits);
    alGetBufferi(buffer, AL_FREQUENCY, &frequency);
    if (channels <= 0 || bits <= 0 || frequency <= 0) return 0.0f;
    int samples = (sizeInBytes * 8) / (channels * bits);
    return (float)samples / (float)frequency;
}

// Load a resolved WAV file from disk and cache it by physical path.  When
// retain is true the caller owns one cache reference, or owns the returned
// transient buffer when every cache slot is currently referenced.
static ALuint fmod_loadSoundPath(VMContext* ctx, const char* wavPath, bool retain,
                                int32_t* outCacheIndex, bool* outOwned,
                                float* outLengthSeconds) {
    if (outCacheIndex != NULL) *outCacheIndex = -1;
    if (outOwned != NULL) *outOwned = false;
    if (outLengthSeconds != NULL) *outLengthSeconds = 0.0f;
#ifndef USE_OPENAL
    (void)ctx;
    (void)wavPath;
    (void)retain;
    return 0;
#else
    int32_t cachedIndex = fmod_findCacheIndex(wavPath);
    if (cachedIndex >= 0) {
        CachedSound* cached = &gCache[cachedIndex];
        if (retain) cached->references++;
        if (outCacheIndex != NULL) *outCacheIndex = cachedIndex;
        if (outLengthSeconds != NULL) *outLengthSeconds = cached->lengthSeconds;
        return cached->buffer;
    }

#ifdef PLATFORM_VITA
    if (fmod_uploadCoolingDown(wavPath)) return 0;
    uint64_t loadBegin = sceKernelGetProcessTimeWide();
#endif
    FileSystem* fs = getFileSystem(ctx);
    if (fs == NULL) return 0;

#ifdef PLATFORM_VITA
    char physicalPath[512];
    if (strncmp(wavPath, "ux0:", 4) == 0) {
        snprintf(physicalPath, sizeof(physicalPath), "%s", wavPath);
    } else {
        snprintf(physicalPath, sizeof(physicalPath),
                 "ux0:data/pizzatower/pizzatowervita/%s", wavPath);
    }
    SceIoStat wavStat;
    memset(&wavStat, 0, sizeof(wavStat));
    uint64_t statBytes = 0;
    bool haveStat = false;
    if (sceIoGetstat(physicalPath, &wavStat) >= 0) {
        statBytes = (uint64_t)wavStat.st_size;
        haveStat = true;
    } else if (PakVfs_findAnyPath(wavPath, NULL, NULL, &statBytes)) {
        haveStat = true;
    }
    if (haveStat && !FmodCachePolicy_canEverFit(statBytes, FMOD_CACHE_BUDGET_BYTES)) {
        char detail[600];
        snprintf(detail, sizeof(detail), "path=%s file=%llu budget=%llu",
                 wavPath, (unsigned long long)statBytes,
                 (unsigned long long)FMOD_CACHE_BUDGET_BYTES);
        fmod_log("wav_too_large", detail);
        return 0;
    }
#endif

    uint8_t* fileData = NULL;
    int32_t fileSize = 0;
    if (!fs->vtable->readFileBinary(fs, wavPath, &fileData, &fileSize) || fileData == NULL || fileSize <= 0) {
        fmod_log("file_read_failed", wavPath);
        return 0;
    }

    WAVFile wav = WAV_ParseFileDataViewSized(fileData, (size_t)fileSize);

    if (wav.data == NULL || wav.data_length == 0) {
        free(fileData);
        fmod_log("wav_decode_failed", wavPath);
        return 0;
    }

    const uint64_t pcmBytes = wav.data_length;
    int32_t slotIndex = fmod_cacheSlot(pcmBytes);
    if (slotIndex < 0) {
        free(fileData);
        char detail[320];
        snprintf(detail, sizeof(detail), "path=%s pcm=%llu resident=%llu budget=%llu",
                 wavPath, (unsigned long long)pcmBytes,
                 (unsigned long long)gCacheResidentBytes,
                 (unsigned long long)FMOD_CACHE_BUDGET_BYTES);
        fmod_log("cache_budget_reject", detail);
        return 0;
    }

    /* Report this operation's error, not a stale error from an earlier call. */
    (void)alGetError();
    ALuint buffer = 0;
    alGenBuffers(1, &buffer);
    if (buffer == 0 || alGetError() != AL_NO_ERROR) {
        free(fileData);
#ifdef PLATFORM_VITA
        fmod_noteUploadFailure(wavPath);
#endif
        fmod_log(FmodDiagnosticsPolicy_name(FMOD_DIAGNOSTIC_OPENAL_BUFFER_CREATE),
                 wavPath);
        return 0;
    }

    ALenum format;
    if (wav.header.number_of_channels == 1)
        format = (wav.header.bits_per_sample == 8) ? AL_FORMAT_MONO8 : AL_FORMAT_MONO16;
    else
        format = (wav.header.bits_per_sample == 8) ? AL_FORMAT_STEREO8 : AL_FORMAT_STEREO16;

    alBufferData(buffer, format, wav.data, (ALsizei)wav.data_length, (ALsizei)wav.header.sample_rate);
    free(fileData);

    ALenum uploadError = alGetError();
    if (uploadError != AL_NO_ERROR) {
        alDeleteBuffers(1, &buffer);
#ifdef PLATFORM_VITA
        fmod_noteUploadFailure(wavPath);
        char detail[384];
        snprintf(detail, sizeof(detail), "path=%s al_error=0x%x pcm=%llu rate=%u channels=%u bits=%u load_us=%llu retry_us=%llu",
            wavPath, (unsigned)uploadError, (unsigned long long)pcmBytes,
            (unsigned)wav.header.sample_rate, (unsigned)wav.header.number_of_channels,
            (unsigned)wav.header.bits_per_sample,
            (unsigned long long)(sceKernelGetProcessTimeWide() - loadBegin),
            (unsigned long long)FMOD_UPLOAD_RETRY_US);
        fmod_log("openal_upload_detail", detail);
#endif
        fmod_log(FmodDiagnosticsPolicy_name(FMOD_DIAGNOSTIC_OPENAL_BUFFER_UPLOAD),
                 wavPath);
        return 0;
    }

    float length = alBufferLengthSeconds(buffer);
    if (outLengthSeconds != NULL) *outLengthSeconds = length;

    CachedSound* slot = &gCache[slotIndex];
    slot->active = true;
    strncpy(slot->name, wavPath, sizeof(slot->name) - 1);
    slot->name[sizeof(slot->name) - 1] = '\0';
    slot->buffer = buffer;
    slot->lengthSeconds = length;
    slot->references = retain ? 1u : 0u;
    slot->lastUsed = ++gCacheUseCounter;
    slot->bytes = pcmBytes;
    gCacheResidentBytes += pcmBytes;
    if (outCacheIndex != NULL) *outCacheIndex = slotIndex;

    return buffer;
#endif
}

static void fmod_releaseInstance(FmodInstance* inst);

// Find a free instance slot
static FmodInstance* fmod_findFreeInstance(void) {
    // First: find truly inactive slot
    for (int i = 0; i < FMOD_MAX_INSTANCES; i++) {
        if (!gInstances[i].lifecycle.active) {
            if (i > gHighestActiveInstance) gHighestActiveInstance = i;
            return &gInstances[i];
        }
    }
    // Second: recycle a stopped instance
    for (int i = 0; i < FMOD_MAX_INSTANCES; i++) {
        if (FmodLifecycle_shouldDestroy(&gInstances[i].lifecycle)) {
            FmodInstance* inst = &gInstances[i];
            fmod_releaseInstance(inst);
            if (i > gHighestActiveInstance) gHighestActiveInstance = i;
            return inst;
        }
    }
    return NULL;
}

// Look up instance by handle
static FmodInstance* fmod_findInstance(double handle) {
    int32_t id = (int32_t)handle;
    if (id < FMOD_INSTANCE_ID_BASE) return NULL;
    int32_t idx = id - FMOD_INSTANCE_ID_BASE;
    if (idx < 0 || idx >= FMOD_MAX_INSTANCES) return NULL;
    FmodInstance* inst = &gInstances[idx];
    if (!inst->lifecycle.active) return NULL;
    return inst;
}

// Release an instance
static void fmod_releaseInstance(FmodInstance* inst) {
    if (inst == NULL || !inst->lifecycle.active) return;
    if (inst->alSource) {
        alSourceStop(inst->alSource);
        alDeleteSources(1, &inst->alSource);
        inst->alSource = 0;
    }
    fmod_releaseSoundReference(inst);
    if (inst->backendStream && gAudioSystem) {
        if (inst->backendInstance >= 0) gAudioSystem->vtable->stopSound(gAudioSystem, inst->backendInstance);
        if (inst->streamIndex >= 0) gAudioSystem->vtable->destroyStream(gAudioSystem, inst->streamIndex);
    }
    inst->backendStream = false;
    inst->streamIndex = -1;
    inst->backendInstance = -1;
    inst->cacheIndex = -1;
    inst->ownsAlBuffer = false;
    memset(&inst->lifecycle, 0, sizeof(inst->lifecycle));
}

static void fmod_detachWavBackend(FmodInstance* inst) {
    if (inst == NULL || inst->backendStream) return;
    if (inst->alSource) {
        alSourceStop(inst->alSource);
        alDeleteSources(1, &inst->alSource);
        inst->alSource = 0;
    }
    fmod_releaseSoundReference(inst);
}

// Update playing state by querying AL
static void fmod_updateInstanceState(FmodInstance* inst) {
    if (!inst->lifecycle.active) return;
    if (inst->backendStream && gAudioSystem) {
        inst->lifecycle.playing = inst->backendInstance >= 0 && gAudioSystem->vtable->isPlaying(gAudioSystem, inst->backendInstance);
        return;
    }
    if (!inst->alSource) return;
    ALint state;
    alGetSourcei(inst->alSource, AL_SOURCE_STATE, &state);
    inst->lifecycle.playing = (state == AL_PLAYING || state == AL_PAUSED);
}

// ===[ Builtin implementations ]===

// FMOD_Init() → 0.0
static RValue builtin_fmod_init(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)args; (void)argCount;
    fprintf(stderr, "FMOD: Init (external audio compatibility backend)\n");
#ifdef USE_OPENAL
    fmod_log("init", "openal_backend");
#else
    fmod_log("init", "audio_system_backend");
#endif
    gAudioSystem = getAudioSystem(ctx);
    return RValue_makeReal(0.0);
}

// FMOD_Update() → 0.0
static RValue builtin_fmod_update(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx; (void)args; (void)argCount;
    // Clean up finished one-shot instances (scan only up to high-water mark)
    uint64_t nowUs = fmod_monotonicMicros();
    int32_t newHighest = -1;
    for (int32_t i = 0; i <= gHighestActiveInstance; i++) {
        FmodInstance* inst = &gInstances[i];
        if (!inst->lifecycle.active) continue;
        // Enforce FMOD manifest clip duration on trimmed non-looping SFX
        // (e.g. event:/sfx/misc/dragonhurt trims 12.5s eene_seal.wav to 500ms).
        if (!inst->isMusic && !inst->loop && !inst->paused &&
            inst->manifestLengthMs > 0 && inst->startedValid &&
            nowUs > inst->startedAtUs) {
            uint64_t elapsedUs = nowUs - inst->startedAtUs;
            if (elapsedUs >= (uint64_t)inst->manifestLengthMs * 1000ULL) {
                if (inst->backendStream && gAudioSystem != NULL && inst->backendInstance >= 0) {
                    gAudioSystem->vtable->stopSound(gAudioSystem, inst->backendInstance);
                } else if (inst->alSource != 0) {
                    alSourceStop(inst->alSource);
                }
                inst->lifecycle.playing = false;
            }
        }
        fmod_updateInstanceState(inst);
        if (inst->backendStream && inst->lifecycle.everStarted && !inst->lifecycle.playing &&
            inst->streamIndex >= 0 && gAudioSystem != NULL) {
            if (inst->backendInstance >= 0)
                gAudioSystem->vtable->stopSound(gAudioSystem, inst->backendInstance);
            gAudioSystem->vtable->destroyStream(gAudioSystem, inst->streamIndex);
            inst->streamIndex = -1;
            inst->backendInstance = -1;
        }
        if (!inst->backendStream && inst->lifecycle.everStarted &&
            !inst->lifecycle.playing && inst->alSource != 0) {
            fmod_detachWavBackend(inst);
        }
        if (FmodLifecycle_shouldDestroy(&inst->lifecycle)) {
            fmod_releaseInstance(inst);
        } else {
            newHighest = i;
        }
    }
    gHighestActiveInstance = newHighest;
    return RValue_makeReal(0.0);
}

// FMOD_Destroy() → 0.0
static RValue builtin_fmod_destroy(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx; (void)args; (void)argCount;
    fprintf(stderr, "FMOD: Destroy\n");
    // Release all instances
    for (int i = 0; i < FMOD_MAX_INSTANCES; i++) {
        if (gInstances[i].lifecycle.active) fmod_releaseInstance(&gInstances[i]);
    }
    gHighestActiveInstance = -1;
    // Free cached buffers
    for (int i = 0; i < FMOD_CACHE_SIZE; i++) {
        if (gCache[i].active) {
            alDeleteBuffers(1, &gCache[i].buffer);
            memset(&gCache[i], 0, sizeof(gCache[i]));
        }
    }
    gCacheUseCounter = 0;
    gCacheResidentBytes = 0;
#ifdef PLATFORM_VITA
    memset(gUploadFailures, 0, sizeof(gUploadFailures));
    gUploadFailureCursor = 0;
#endif
    // Free event map & hash indices
    shfree(gEventKeyIndex);
    gEventKeyIndex = NULL;
    shfree(gPathToEventIndex);
    gPathToEventIndex = NULL;
    for (int32_t i = 0; i < arrlen(gEventMap); ++i) {
        free(gEventMap[i].key);
        free(gEventMap[i].value);
    }
    arrfree(gEventMap);
    gEventMap = NULL;
    for (ptrdiff_t i = 0; i < shlen(gLoggedLookupSet); ++i) {
        free(gLoggedLookupSet[i].key);
    }
    shfree(gLoggedLookupSet);
    gLoggedLookupSet = NULL;
    fmod_clearManifest();
    gMusicBusPaused = false;
    gSfxBusPaused = false;
    gScanned = false;
    return RValue_makeReal(0.0);
}

#if defined(PLATFORM_VITA) && defined(USE_OPENAL)
static bool gCoreSfxPreloaded = false;
static void fmod_preloadCoreSfx(VMContext* ctx) {
    if (gCoreSfxPreloaded) return;
    gCoreSfxPreloaded = true;
    /* Preload high-frequency small gameplay SFX (~3-4 MiB total inside the 24 MiB
     * FMOD cache) at bank load so first-play actions never stall step_us for 50-250ms. */
    static const char* const kCoreKeys[] = {
        "jump",
        "sfx_step",
        "sfx_groundpound",
        "sfx_suplexdash",
        "sfx_taunt",
        "sfx_bumpwall",
        "sfx_machslide",
        "sfx_machslideboost",
        "sfx_breakblock1",
        "sfx_break",
        "sfx_breakmetal",
        "sfx_door",
        "sfx_collect",
        "sfx_collectpizza",
        "sfx_collecttoppin",
        "sfx_superjumpprep",
        "sfx_superjumprelease",
        "sfx_parry",
        "sfx_punch",
        "sfx_rollgetup",
        "dive",
        "sfx_killenemy",
        "sfx_hitenemy",
        "sfx_stompenemy",
        "sfx_explosion",
        "menumove",
        "menuselect1",
        "menulightswitch",
        "fileselect1",
        "toppinhelp",
        "machcancel2",
        "mach",
        "machroll",
        "windloop",
        "uppercut",
        "sfx_box",
        "sfx_killingblow",
        "tvstatic",
        "comboup1",
        "comboup2",
        "groundpoundstart",
        "machcancelland",
    };
    uint32_t loaded = 0;
    uint64_t bytesBefore = gCacheResidentBytes;
    for (size_t i = 0; i < sizeof(kCoreKeys) / sizeof(kCoreKeys[0]); ++i) {
        ptrdiff_t hi = shgeti(gEventKeyIndex, kCoreKeys[i]);
        if (hi < 0) continue;
        int32_t idx = gEventKeyIndex[hi].value;
        if (idx < 0 || idx >= arrlen(gEventMap)) continue;
        if (gEventMap[idx].useStream) continue;
        if (gCacheResidentBytes >= 16ULL * 1024ULL * 1024ULL) break;
        if (fmod_loadSoundPath(ctx, gEventMap[idx].value, false, NULL, NULL, NULL) != 0) {
            loaded++;
        }
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "cached=%u bytes=%llu",
             loaded, (unsigned long long)(gCacheResidentBytes - bytesBefore));
    fmod_log("preload_core_sfx", msg);
}
#endif

// FMOD_Bank_Load(bankPath) → 0.0
// The .bank files are proprietary FMOD Studio format; we can't parse them.
// Instead, scan sound_wav directories to build our event→file mapping.
static RValue builtin_fmod_bank_load(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)argCount;
    const char* bankPath = (argCount > 0 && args[0].type == RVALUE_STRING) ? args[0].string : "unknown";
    fprintf(stderr, "FMOD: Bank_Load(%s) → scanning sound_wav directories\n", bankPath);
    fmod_scanDirectories(ctx);
#if defined(PLATFORM_VITA) && defined(USE_OPENAL)
    fmod_preloadCoreSfx(ctx);
#endif
    return RValue_makeReal(0.0);
}

// FMOD_Event_CreateInstance(eventPath) → handle (real)
static RValue builtin_fmod_event_create_instance(VMContext* ctx, RValue* args, int32_t argCount) {
    if (argCount < 1 || args[0].type != RVALUE_STRING || args[0].string == NULL) {
        return RValue_makeReal(0.0);
    }

    const char* eventPath = args[0].string;
    const char* eventName = extractEventName(eventPath);

    const char* mappedPath = fmod_findEvent(eventPath);
    if (mappedPath == NULL) {
        fmod_logLookupOnce("event_not_found", eventPath, eventPath);
        return RValue_makeReal(0.0);
    }
    if (mappedPath != NULL && fmod_useAudioSystemForPath(mappedPath) && gAudioSystem != NULL) {
        FmodInstance* inst = fmod_findFreeInstance();
        if (inst == NULL) {
            fmod_log("create_instance_failed",
                     FmodDiagnosticsPolicy_name(FMOD_DIAGNOSTIC_NO_INSTANCE_SLOT));
            return RValue_makeReal(0.0);
        }
        memset(inst, 0, sizeof(*inst));
        inst->lifecycle = FmodLifecycle_created(false);
        inst->backendStream = true;
        inst->loop = FmodMusicLoopPolicy_shouldLoopInstance(mappedPath);
        strncpy(inst->mappedPath, mappedPath, sizeof(inst->mappedPath) - 1);
        inst->mappedPath[sizeof(inst->mappedPath) - 1] = '\0';
        inst->streamIndex = -1;
        inst->backendInstance = -1;
        inst->cacheIndex = -1;
        inst->volume = 1.0f;
        inst->pitch = 1.0f;
        strncpy(inst->eventName, eventName, sizeof(inst->eventName) - 1);
        int32_t handle = FMOD_INSTANCE_ID_BASE + (int32_t)(inst - gInstances);
        return RValue_makeReal((double)handle);
    }

    FmodInstance* inst = fmod_findFreeInstance();
    if (inst == NULL) {
        fmod_log("create_instance_failed", "no_free_instance_slots");
        return RValue_makeReal(0.0);
    }
    memset(inst, 0, sizeof(*inst));
    inst->lifecycle = FmodLifecycle_created(false);
    inst->loop = false;
    inst->cacheIndex = -1;
    inst->volume = 1.0f;
    inst->pitch = 1.0f;
    strncpy(inst->mappedPath, mappedPath, sizeof(inst->mappedPath) - 1);
    inst->mappedPath[sizeof(inst->mappedPath) - 1] = '\0';
    strncpy(inst->eventName, eventName, sizeof(inst->eventName) - 1);
    inst->eventName[sizeof(inst->eventName) - 1] = '\0';

    int32_t handle = FMOD_INSTANCE_ID_BASE + (int32_t)(inst - gInstances);
    return RValue_makeReal((double)handle);
}

// FMOD_Event_OneShot(eventPath) → 0.0 (fire and forget)
static RValue builtin_fmod_event_one_shot(VMContext* ctx, RValue* args, int32_t argCount) {
    if (argCount < 1 || args[0].type != RVALUE_STRING || args[0].string == NULL) {
        return RValue_makeReal(0.0);
    }

    const char* eventPath = args[0].string;
    const char* eventName = extractEventName(eventPath);

    const char* mappedPath = fmod_findEvent(eventPath);
    if (mappedPath == NULL) {
        fmod_logLookupOnce("event_not_found", eventPath, eventPath);
        return RValue_makeReal(0.0);
    }
    if (mappedPath != NULL && fmod_useAudioSystemForPath(mappedPath) && gAudioSystem != NULL) {
        FmodInstance* inst = fmod_findFreeInstance();
        if (inst == NULL) {
            fmod_log("oneshot_failed", "no_free_instance_slots");
            return RValue_makeReal(0.0);
        }
        memset(inst, 0, sizeof(*inst));
        inst->cacheIndex = -1;
        inst->streamIndex = gAudioSystem->vtable->createStream(gAudioSystem, mappedPath);
        if (inst->streamIndex < 0) {
            fmod_log("stream_create_failed", mappedPath);
            return RValue_makeReal(0.0);
        }
        inst->backendInstance = gAudioSystem->vtable->playSound(
            gAudioSystem, inst->streamIndex, 0,
            FmodMusicLoopPolicy_shouldLoopOneShot(mappedPath));
        if (inst->backendInstance < 0) {
            gAudioSystem->vtable->destroyStream(gAudioSystem, inst->streamIndex);
            fmod_log("stream_play_failed", mappedPath);
            return RValue_makeReal(0.0);
        }
        inst->lifecycle = FmodLifecycle_created(true);
        inst->lifecycle.releaseRequested = true;
        inst->backendStream = true;
        strncpy(inst->eventName, eventName, sizeof(inst->eventName) - 1);
        inst->eventName[sizeof(inst->eventName) - 1] = '\0';
        strncpy(inst->mappedPath, mappedPath, sizeof(inst->mappedPath) - 1);
        inst->mappedPath[sizeof(inst->mappedPath) - 1] = '\0';
        inst->isMusic = (strstr(eventName, "/music/") != NULL || strstr(mappedPath, "/music/") != NULL);
        inst->volume = 1.0f;
        inst->pitch = 1.0f;
        gAudioSystem->vtable->setSoundGain(gAudioSystem, inst->backendInstance, fmod_effectiveGain(inst), 0);
        fmod_logLookupOnce("play_stream", eventName, mappedPath);
        return RValue_makeReal(0.0);
    }

    int32_t cacheIndex = -1;
    bool ownsBuffer = false;
    float lengthSeconds = 0.0f;
    ALuint buffer = fmod_loadSoundPath(ctx, mappedPath, true, &cacheIndex,
                                      &ownsBuffer, &lengthSeconds);
    if (buffer == 0) return RValue_makeReal(0.0);

    FmodInstance* inst = fmod_findFreeInstance();
    if (inst == NULL) {
        fmod_log("oneshot_failed", "no_free_instance_slots");
        FmodInstance temporary = {0};
        temporary.alBuffer = buffer;
        temporary.cacheIndex = cacheIndex;
        temporary.ownsAlBuffer = ownsBuffer;
        fmod_releaseSoundReference(&temporary);
        return RValue_makeReal(0.0);
    }

    ALuint source = fmod_allocAlSource();
    if (source == 0) {
        FmodInstance temporary = {0};
        temporary.alBuffer = buffer;
        temporary.cacheIndex = cacheIndex;
        temporary.ownsAlBuffer = ownsBuffer;
        fmod_releaseSoundReference(&temporary);
        fmod_log("oneshot_failed", "openal_source_allocation");
        return RValue_makeReal(0.0);
    }

    memset(inst, 0, sizeof(*inst));
    inst->lifecycle = FmodLifecycle_created(true);
    inst->lifecycle.releaseRequested = true;
    inst->loop = false;
    inst->alSource = source;
    inst->alBuffer = buffer;
    inst->cacheIndex = cacheIndex;
    inst->ownsAlBuffer = ownsBuffer;
    inst->volume = 1.0f;
    inst->pitch = 1.0f;
    strncpy(inst->eventName, eventName, sizeof(inst->eventName) - 1);
    inst->eventName[sizeof(inst->eventName) - 1] = '\0';
    strncpy(inst->mappedPath, mappedPath, sizeof(inst->mappedPath) - 1);
    inst->mappedPath[sizeof(inst->mappedPath) - 1] = '\0';
    inst->isMusic = (strstr(eventName, "/music/") != NULL || strstr(mappedPath, "/music/") != NULL);

    alSourcei(source, AL_BUFFER, (ALint)buffer);
    alSourcef(source, AL_GAIN, fmod_effectiveGain(inst));
    alSourcef(source, AL_PITCH, inst->pitch);
    alSourcePlay(source);

    inst->lengthSeconds = lengthSeconds;
    inst->startedAtUs = fmod_monotonicMicros();
    inst->startedValid = true;
    if (gManifestLoaded && gManifestEventIndex != NULL) {
        char lowerKey[160];
        toLowerStr(lowerKey, sizeof(lowerKey), eventPath);
        ptrdiff_t mi = shgeti(gManifestEventIndex, lowerKey);
        if (mi >= 0) {
            int32_t dIdx = gManifestEventIndex[mi].value;
            if (dIdx >= 0 && dIdx < (int32_t)arrlen(gManifestEvents)) {
                inst->manifestLengthMs = gManifestEvents[dIdx].lengthMs;
            }
        }
    }
    fmod_logLookupOnce("play_wav", eventName, mappedPath);

    return RValue_makeReal(0.0);
}

// FMOD_EventInstance_Play(handle) → 0.0
static RValue builtin_fmod_event_instance_play(VMContext* ctx, RValue* args, int32_t argCount) {
    if (argCount < 1) return RValue_makeReal(0.0);

    double handle = RValue_toReal(args[0]);
    FmodInstance* inst = fmod_findInstance(handle);
    if (inst == NULL) return RValue_makeReal(0.0);

    if (inst->backendStream && gAudioSystem) {
        bool firstStart = FmodLifecycle_isFirstStart(&inst->lifecycle);
        bool backendPlaying = inst->backendInstance >= 0 &&
            gAudioSystem->vtable->isPlaying(gAudioSystem, inst->backendInstance);
        if (FmodLifecycle_shouldRestartBackend(&inst->lifecycle, backendPlaying)) {
            if (inst->backendInstance >= 0)
                gAudioSystem->vtable->stopSound(gAudioSystem, inst->backendInstance);
            if (inst->streamIndex >= 0)
                gAudioSystem->vtable->destroyStream(gAudioSystem, inst->streamIndex);
            inst->backendInstance = -1;
            inst->streamIndex = -1;
        }
        if (inst->streamIndex < 0)
            inst->streamIndex = gAudioSystem->vtable->createStream(gAudioSystem, inst->mappedPath);
        if (inst->streamIndex < 0) {
            fmod_log("stream_create_failed", inst->mappedPath);
            return RValue_makeReal(0.0);
        }
        if (inst->backendInstance < 0)
            inst->backendInstance = gAudioSystem->vtable->playSound(gAudioSystem, inst->streamIndex, 0, inst->loop);
        if (inst->backendInstance < 0) {
            gAudioSystem->vtable->destroyStream(gAudioSystem, inst->streamIndex);
            inst->streamIndex = -1;
            fmod_log("stream_play_failed", inst->mappedPath);
            return RValue_makeReal(0.0);
        }
        if (inst->backendInstance >= 0) {
            gAudioSystem->vtable->setSoundGain(gAudioSystem, inst->backendInstance, fmod_effectiveGain(inst), 0);
            if (inst->pitch > 0.0f && inst->pitch != 1.0f) {
                gAudioSystem->vtable->setSoundPitch(gAudioSystem, inst->backendInstance, inst->pitch);
            }
            inst->paused = false;
            inst->startedAtUs = fmod_monotonicMicros();
            inst->startedValid = true;
            FmodLifecycle_play(&inst->lifecycle);
            if ((inst->isMusic && gMusicBusPaused) || (!inst->isMusic && gSfxBusPaused)) {
                fmod_applyPauseState(inst);
            }
            if (firstStart)
                fmod_logLookupOnce("play_stream", inst->eventName, inst->mappedPath);
        }
        return RValue_makeReal(0.0);
    }
    if (!inst->alSource) {
        int32_t cacheIndex = -1;
        bool ownsBuffer = false;
        float lengthSeconds = 0.0f;
        ALuint buffer = fmod_loadSoundPath(ctx, inst->mappedPath, true,
                                          &cacheIndex, &ownsBuffer,
                                          &lengthSeconds);
        if (buffer == 0) {
            fmod_logLookupOnce("play_failed", inst->mappedPath, inst->mappedPath);
            return RValue_makeReal(0.0);
        }
        ALuint source = fmod_allocAlSource();
        if (source == 0) {
            FmodInstance temporary = {0};
            temporary.alBuffer = buffer;
            temporary.cacheIndex = cacheIndex;
            temporary.ownsAlBuffer = ownsBuffer;
            fmod_releaseSoundReference(&temporary);
            fmod_log("play_failed", "openal_source_allocation");
            return RValue_makeReal(0.0);
        }
        inst->alSource = source;
        inst->alBuffer = buffer;
        inst->cacheIndex = cacheIndex;
        inst->ownsAlBuffer = ownsBuffer;
        inst->lengthSeconds = lengthSeconds;
        alSourcei(source, AL_BUFFER, (ALint)buffer);
    }

    bool firstStart = FmodLifecycle_isFirstStart(&inst->lifecycle);
    alSourcef(inst->alSource, AL_GAIN, fmod_effectiveGain(inst));
    alSourcef(inst->alSource, AL_PITCH, inst->pitch);
    alSourcePlay(inst->alSource);
    inst->paused = false;
    inst->startedAtUs = fmod_monotonicMicros();
    inst->startedValid = true;
    FmodLifecycle_play(&inst->lifecycle);
    if ((inst->isMusic && gMusicBusPaused) || (!inst->isMusic && gSfxBusPaused)) {
        fmod_applyPauseState(inst);
    }
    if (firstStart)
        fmod_logLookupOnce("play_wav", inst->eventName, inst->mappedPath);
    return RValue_makeReal(0.0);
}

// FMOD_EventInstance_Stop(handle) → 0.0
static RValue builtin_fmod_event_instance_stop(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 1) return RValue_makeReal(0.0);

    double handle = RValue_toReal(args[0]);
    FmodInstance* inst = fmod_findInstance(handle);
    if (inst == NULL) return RValue_makeReal(0.0);
    if (inst->backendStream && gAudioSystem) {
        if (inst->backendInstance >= 0) gAudioSystem->vtable->stopSound(gAudioSystem, inst->backendInstance);
        if (inst->streamIndex >= 0) gAudioSystem->vtable->destroyStream(gAudioSystem, inst->streamIndex);
        inst->backendInstance = -1;
        inst->streamIndex = -1;
        FmodLifecycle_finished(&inst->lifecycle);
        return RValue_makeReal(0.0);
    }
    fmod_detachWavBackend(inst);
    FmodLifecycle_finished(&inst->lifecycle);
    return RValue_makeReal(0.0);
}

// FMOD_EventInstance_Release(handle) → 0.0
static RValue builtin_fmod_event_instance_release(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 1) return RValue_makeReal(0.0);

    double handle = RValue_toReal(args[0]);
    FmodInstance* inst = fmod_findInstance(handle);
    if (inst == NULL) return RValue_makeReal(0.0);

    FmodLifecycle_release(&inst->lifecycle);
    if (FmodLifecycle_shouldDestroy(&inst->lifecycle)) fmod_releaseInstance(inst);
    return RValue_makeReal(0.0);
}

// FMOD_EventInstance_IsPlaying(handle) → bool (0.0 or 1.0)
static RValue builtin_fmod_event_instance_is_playing(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 1) return RValue_makeReal(0.0);

    double handle = RValue_toReal(args[0]);
    FmodInstance* inst = fmod_findInstance(handle);
    if (inst == NULL) return RValue_makeReal(0.0);

    fmod_updateInstanceState(inst);
    return RValue_makeReal(inst->lifecycle.playing ? 1.0 : 0.0);
}

// FMOD_EventInstance_SetPaused(handle, paused) → 0.0
static RValue builtin_fmod_event_instance_set_paused(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 2) return RValue_makeReal(0.0);

    double handle = RValue_toReal(args[0]);
    int32_t paused = (int32_t)RValue_toReal(args[1]);
    FmodInstance* inst = fmod_findInstance(handle);
    if (inst == NULL) return RValue_makeReal(0.0);

    inst->paused = (paused != 0);
    fmod_applyPauseState(inst);
    return RValue_makeReal(0.0);
}

// FMOD_EventInstance_GetPaused(handle) → bool
static RValue builtin_fmod_event_instance_get_paused(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 1) return RValue_makeReal(0.0);

    double handle = RValue_toReal(args[0]);
    FmodInstance* inst = fmod_findInstance(handle);
    if (inst == NULL) return RValue_makeReal(0.0);
    if (gManifestLoaded || inst->backendStream || !inst->alSource) return RValue_makeReal(inst->paused ? 1.0 : 0.0);

    ALint state;
    alGetSourcei(inst->alSource, AL_SOURCE_STATE, &state);
    return RValue_makeReal((state == AL_PAUSED) ? 1.0 : 0.0);
}

// FMOD_EventInstance_SetVolume(handle, volume) — not in stub list but useful
static RValue builtin_fmod_event_instance_set_volume(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 2) return RValue_makeReal(0.0);

    double handle = RValue_toReal(args[0]);
    float volume = (float)RValue_toReal(args[1]);
    FmodInstance* inst = fmod_findInstance(handle);
    if (inst == NULL) return RValue_makeReal(0.0);

    inst->volume = volume;
    fmod_applyEffectiveGain(inst);
    return RValue_makeReal(0.0);
}

// FMOD_EventInstance_SetParameter(handle, paramName, value) → 0.0
static RValue builtin_fmod_event_instance_set_parameter(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 3) return RValue_makeReal(0.0);

    double handle = RValue_toReal(args[0]);
    const char* paramName = (args[1].type == RVALUE_STRING) ? args[1].string : "";
    double value = RValue_toReal(args[2]);

    FmodInstance* inst = fmod_findInstance(handle);
    if (inst == NULL) return RValue_makeReal(0.0);

    // Handle common FMOD parameters
    if (strcmp(paramName, "Volume") == 0 || strcmp(paramName, "volume") == 0) {
        inst->volume = (float)value;
        fmod_applyEffectiveGain(inst);
    } else if (strcmp(paramName, "Pitch") == 0 || strcmp(paramName, "pitch") == 0) {
        inst->pitch = (float)value;
        if (inst->backendStream && gAudioSystem && inst->backendInstance >= 0 && inst->pitch > 0.0f) {
            gAudioSystem->vtable->setSoundPitch(gAudioSystem, inst->backendInstance, inst->pitch);
        } else if (inst->alSource && inst->pitch > 0.0f) {
            alSourcef(inst->alSource, AL_PITCH, inst->pitch);
        }
    }
    return RValue_makeReal(0.0);
}

// FMOD_EventInstance_GetParameter(handle, paramName) → value
static RValue builtin_fmod_event_instance_get_parameter(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 2) return RValue_makeReal(0.0);

    double handle = RValue_toReal(args[0]);
    const char* paramName = (args[1].type == RVALUE_STRING) ? args[1].string : "";

    FmodInstance* inst = fmod_findInstance(handle);
    if (inst == NULL) return RValue_makeReal(0.0);

    if (strcmp(paramName, "Volume") == 0 || strcmp(paramName, "volume") == 0) {
        return RValue_makeReal((double)inst->volume);
    } else if (strcmp(paramName, "Pitch") == 0 || strcmp(paramName, "pitch") == 0) {
        return RValue_makeReal((double)inst->pitch);
    }
    return RValue_makeReal(0.0);
}

// FMOD_EventInstance_SetTimelinePosition(handle, posMs) → 0.0
static RValue builtin_fmod_event_instance_set_timeline_position(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 2) return RValue_makeReal(0.0);

    double handle = RValue_toReal(args[0]);
    float posSeconds = (float)RValue_toReal(args[1]) / 1000.0f;

    FmodInstance* inst = fmod_findInstance(handle);
    if (inst == NULL) return RValue_makeReal(0.0);
    if (inst->backendStream && gAudioSystem && inst->backendInstance >= 0) {
        gAudioSystem->vtable->setTrackPosition(gAudioSystem, inst->backendInstance, posSeconds);
        return RValue_makeReal(0.0);
    }
    if (!inst->alSource) return RValue_makeReal(0.0);

    alSourcef(inst->alSource, AL_SEC_OFFSET, posSeconds);
    return RValue_makeReal(0.0);
}

// FMOD_EventInstance_GetTimelinePosition(handle) → posMs
static RValue builtin_fmod_event_instance_get_timeline_position(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 1) return RValue_makeReal(0.0);

    double handle = RValue_toReal(args[0]);
    FmodInstance* inst = fmod_findInstance(handle);
    if (inst == NULL) return RValue_makeReal(0.0);
    if (inst->backendStream && gAudioSystem && inst->backendInstance >= 0) {
        float posSeconds = gAudioSystem->vtable->getTrackPosition(gAudioSystem, inst->backendInstance);
        return RValue_makeReal((double)(posSeconds * 1000.0f));
    }
    if (!inst->alSource) return RValue_makeReal(0.0);

    ALfloat posSeconds = 0.0f;
    alGetSourcef(inst->alSource, AL_SEC_OFFSET, &posSeconds);
    return RValue_makeReal((double)(posSeconds * 1000.0f));
}

// FMOD_Event_GetLength(eventPath) → lengthMs
static RValue builtin_fmod_event_get_length(VMContext* ctx, RValue* args, int32_t argCount) {
    if (argCount < 1 || args[0].type != RVALUE_STRING || args[0].string == NULL) {
        return RValue_makeReal(0.0);
    }

    const char* eventPath = args[0].string;
    const char* mappedPath = fmod_findEvent(eventPath);
    if (mappedPath == NULL) {
        fmod_logLookupOnce("event_not_found", eventPath, eventPath);
        return RValue_makeReal(0.0);
    }

    // Try cache first
    int32_t cachedIndex = fmod_findCacheIndex(mappedPath);
    if (cachedIndex >= 0) {
        return RValue_makeReal((double)(gCache[cachedIndex].lengthSeconds * 1000.0f));
    }

    // Load to get the length
    float lengthSeconds = 0.0f;
    fmod_loadSoundPath(ctx, mappedPath, false, NULL, NULL, &lengthSeconds);
    return RValue_makeReal((double)(lengthSeconds * 1000.0f));
}

// FMOD_Event_Load(eventPath) → 0.0 (preload; we load on demand)
static RValue builtin_fmod_event_load(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 1 || args[0].type != RVALUE_STRING || args[0].string == NULL) {
        return RValue_makeReal(0.0);
    }
    const char* eventPath = args[0].string;
    const char* mappedPath = fmod_findEvent(eventPath);
    if (mappedPath == NULL) {
        fmod_logLookupOnce("event_not_found", eventPath, eventPath);
        return RValue_makeReal(0.0);
    }
    /* Keep WAV sample data lazy on Vita.  Pizza Tower can request entire banks
     * at room startup; eagerly decoding those requests exhausted RAM. */
    return RValue_makeReal(0.0);
}

// ===[ Stubs for 3D, listener, global parameters ]===

static RValue fmod_stub(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx; (void)args; (void)argCount;
    return RValue_makeReal(0.0);
}

static RValue builtin_fmod_set_parameter(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx; (void)argCount;
    // Global parameter set — log and ignore
    if (argCount >= 2 && args[0].type == RVALUE_STRING) {
#ifndef PLATFORM_VITA
        fprintf(stderr, "FMOD: SetParameter(%s, %.2f) — ignored\n",
                args[0].string ? args[0].string : "?", RValue_toReal(args[1]));
#endif
    }
    return RValue_makeReal(0.0);
}

static RValue builtin_fmod_get_parameter(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx; (void)argCount;
    if (argCount >= 1 && args[0].type == RVALUE_STRING) {
#ifndef PLATFORM_VITA
        fprintf(stderr, "FMOD: GetParameter(%s) — returning 0\n",
                args[0].string ? args[0].string : "?");
#endif
    }
    return RValue_makeReal(0.0);
}

// FMOD_EventInstance_SetPaused_All(handle, paused) — same as SetPaused
static RValue builtin_fmod_event_instance_set_paused_all(VMContext* ctx, RValue* args, int32_t argCount) {
    return builtin_fmod_event_instance_set_paused(ctx, args, argCount);
}

// ===[ YYFMOD Studio API (fmod_studio_* / fmod_events.txt) ]===

static void fmod_loadManifest(VMContext* ctx) {
    if (gManifestLoaded) return;
    FileSystem* fs = getFileSystem(ctx);
    if (!fs) return;
    char* text = fs->vtable->readFileText(fs, "fmod_events.txt");
    if (!text) return;

    char* line = text;
    while (line && *line) {
        char* next = strchr(line, '\n');
        if (next) *next++ = '\0';
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' ')) line[--len] = '\0';
        if (len == 0 || line[0] == '#') { line = next; continue; }

        char* col1 = strchr(line, '\t');
        if (!col1) { line = next; continue; }
        *col1++ = '\0';
        char* col2 = strchr(col1, '\t');
        char* col3 = NULL;
        if (col2) {
            *col2++ = '\0';
            col3 = strchr(col2, '\t');
            if (col3) *col3++ = '\0';
        }

        FmodManifestEvent ev;
        memset(&ev, 0, sizeof(ev));
        snprintf(ev.eventPath, sizeof(ev.eventPath), "%s", line);
        ev.isMusic = (strncmp(ev.eventPath, "event:/music/", 13) == 0);
        ev.lengthMs = col2 ? (uint32_t)strtoul(col2, NULL, 10) : 0u;

        // Parse pipe-separated variant paths
        char* vp = col1;
        while (vp && *vp) {
            char* pipe = strchr(vp, '|');
            if (pipe) *pipe++ = '\0';
            if (*vp) arrput(ev.variantPaths, safeStrdup(vp));
            vp = pipe;
        }

        // Parse semicolon-separated param=val=path overrides
        if (col3 && *col3) {
            char* pp = col3;
            while (pp && *pp) {
                char* semi = strchr(pp, ';');
                if (semi) *semi++ = '\0';
                char* eq1 = strchr(pp, '=');
                char* eq2 = eq1 ? strchr(eq1 + 1, '=') : NULL;
                if (eq1 && eq2) {
                    *eq1 = '\0';
                    *eq2 = '\0';
                    FmodParamVariant pv;
                    memset(&pv, 0, sizeof(pv));
                    snprintf(pv.paramName, sizeof(pv.paramName), "%s", pp);
                    pv.paramVal = atoi(eq1 + 1);
                    snprintf(pv.path, sizeof(pv.path), "%s", eq2 + 1);
                    arrput(ev.params, pv);
                }
                pp = semi;
            }
            // Strip invariant parameters whose values all map to a single path.
            // Without this, setting e.g. escapestate=0 on event:/music/escape every frame
            // fights state=1 (mu_gerome.ogg) during Lap 2 and restarts two OGGs per frame.
            ptrdiff_t pCount = arrlen(ev.params);
            ptrdiff_t writeIdx = 0;
            for (ptrdiff_t pi = 0; pi < pCount; pi++) {
                bool hasDistinct = false;
                for (ptrdiff_t pj = 0; pj < pCount; pj++) {
                    if (strcasecmp(ev.params[pi].paramName, ev.params[pj].paramName) == 0 &&
                        strcmp(ev.params[pi].path, ev.params[pj].path) != 0) {
                        hasDistinct = true;
                        break;
                    }
                }
                if (hasDistinct) {
                    ev.params[writeIdx++] = ev.params[pi];
                }
            }
            arrsetlen(ev.params, writeIdx);
        }

        if (arrlen(ev.variantPaths) > 0) {
            int32_t idx = (int32_t)arrlen(gManifestEvents);
            arrput(gManifestEvents, ev);
            char lowerKey[160];
            toLowerStr(lowerKey, sizeof(lowerKey), ev.eventPath);
            shput(gManifestEventIndex, safeStrdup(lowerKey), idx);
        } else {
            arrfree(ev.params);
        }
        line = next;
    }
    free(text);
    gManifestLoaded = (arrlen(gManifestEvents) > 0);
    char msg[128];
    snprintf(msg, sizeof(msg), "events=%d", (int)arrlen(gManifestEvents));
    fmod_log("manifest_loaded", msg);
}

static bool fmod_shouldLoopStudioEvent(const char* eventPath, const char* mappedPath) {
    if (!eventPath) return false;
    char lower[160];
    toLowerStr(lower, sizeof(lower), eventPath);
    // Looping SFX events
    if (strstr(lower, "loop") != NULL || strstr(lower, "mach") != NULL ||
        strstr(lower, "rumble") != NULL || strstr(lower, "static") != NULL) {
        if (strstr(lower, "machcancel") == NULL && strstr(lower, "machslide") == NULL &&
            strstr(lower, "machbreak") == NULL && strstr(lower, "machturn") == NULL &&
            strstr(lower, "rollgetup") == NULL && strstr(lower, "superjumpcancel") == NULL &&
            strstr(lower, "superjumprelease") == NULL &&
            strstr(lower, "start") == NULL && strstr(lower, "end") == NULL &&
            strstr(lower, "stop") == NULL) {
            return true;
        }
    }
    if (strncmp(lower, "event:/music/", 13) != 0) return false;
    // Non-looping music stingers/jingles
    if (strstr(lower, "/rank") != NULL || strstr(lower, "/intro") != NULL ||
        strstr(lower, "jingle") != NULL || strstr(lower, "clear") != NULL ||
        strstr(lower, "gameover") != NULL || strstr(lower, "timesup") != NULL ||
        strstr(lower, "titlecard") != NULL) {
        return false;
    }
    if (mappedPath != NULL) {
        char lowerMapped[256];
        toLowerStr(lowerMapped, sizeof(lowerMapped), mappedPath);
        if (strstr(lowerMapped, "gameover") != NULL ||
            strstr(lowerMapped, "timesup") != NULL ||
            strstr(lowerMapped, "jingle") != NULL) {
            return false;
        }
    }
    return true;
}

static RValue builtin_fmod_last_result(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx; (void)args; (void)argCount;
    return RValue_makeReal(0.0); // FMOD_OK
}

static RValue builtin_fmod_fetch_callbacks(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount >= 1) {
        uintptr_t addr = 0;
#ifndef NO_RVALUE_INT64
        if (args[0].type == RVALUE_INT64) addr = (uintptr_t)args[0].int64;
        else
#endif
        addr = (uintptr_t)(int64_t)RValue_toReal(args[0]);
        if (addr != 0) {
            uint8_t* out = (uint8_t*)addr;
            out[0] = 254; // empty array
            out[1] = 0;
            out[2] = 0;
        }
    }
    return RValue_makeReal(0.0);
}

static RValue builtin_fmod_studio_system_create(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)args; (void)argCount;
    gAudioSystem = getAudioSystem(ctx);
    fmod_loadManifest(ctx);
    return RValue_makeReal(1.0);
}

static RValue builtin_fmod_studio_system_init(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)args; (void)argCount;
    gAudioSystem = getAudioSystem(ctx);
    fmod_loadManifest(ctx);
    return RValue_makeReal(0.0);
}

static RValue builtin_fmod_studio_system_get_core_system(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx; (void)args; (void)argCount;
    return RValue_makeReal(1.0);
}

static RValue builtin_fmod_studio_system_load_bank_file(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)args; (void)argCount;
    gAudioSystem = getAudioSystem(ctx);
    fmod_loadManifest(ctx);
    if (!gManifestLoaded) {
        fmod_scanDirectories(ctx);
    }
    return RValue_makeReal(1.0);
}

static RValue builtin_fmod_studio_system_get_event(VMContext* ctx, RValue* args, int32_t argCount) {
    if (argCount < 1 || args[0].type != RVALUE_STRING || args[0].string == NULL) {
        return RValue_makeReal(0.0);
    }
    if (!gManifestLoaded) fmod_loadManifest(ctx);
    char lower[160];
    toLowerStr(lower, sizeof(lower), args[0].string);
    ptrdiff_t hi = shgeti(gManifestEventIndex, lower);
    if (hi >= 0) {
        return RValue_makeReal((double)(FMOD_DESC_ID_BASE + gManifestEventIndex[hi].value));
    }
    fmod_logLookupOnce("studio_event_not_found", args[0].string, args[0].string);
    return RValue_makeReal(0.0);
}

static RValue builtin_fmod_studio_event_description_create_instance(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 1) return RValue_makeReal(0.0);
    int32_t descHandle = (int32_t)RValue_toReal(args[0]);
    int32_t descIdx = descHandle - FMOD_DESC_ID_BASE;
    if (descIdx < 0 || descIdx >= (int32_t)arrlen(gManifestEvents)) {
        return RValue_makeReal(0.0);
    }
    FmodManifestEvent* desc = &gManifestEvents[descIdx];
    int32_t vCount = (int32_t)arrlen(desc->variantPaths);
    if (vCount <= 0) return RValue_makeReal(0.0);

    // For music, start at variant 0 (default state=0); for multi-instrument SFX, randomize!
    int32_t pick = desc->isMusic ? 0 : (int32_t)(fmod_nextRand() % (uint32_t)vCount);
    const char* mappedPath = desc->variantPaths[pick];
    const char* eventName = extractEventName(desc->eventPath);

    FmodInstance* inst = fmod_findFreeInstance();
    if (inst == NULL) {
        fmod_log("create_instance_failed", "no_free_instance_slots");
        return RValue_makeReal(0.0);
    }
    memset(inst, 0, sizeof(*inst));
    inst->lifecycle = FmodLifecycle_created(false);
    inst->descIndex = descIdx;
    inst->isMusic = desc->isMusic;
    inst->loop = fmod_shouldLoopStudioEvent(desc->eventPath, mappedPath);
    inst->backendStream = (gAudioSystem != NULL && fmod_useAudioSystemForPath(mappedPath));
    inst->streamIndex = -1;
    inst->backendInstance = -1;
    inst->cacheIndex = -1;
    inst->volume = 1.0f;
    inst->pitch = 1.0f;
    inst->lengthSeconds = (float)desc->lengthMs / 1000.0f;
    inst->manifestLengthMs = desc->lengthMs;
    snprintf(inst->mappedPath, sizeof(inst->mappedPath), "%s", mappedPath);
    snprintf(inst->eventName, sizeof(inst->eventName), "%s", eventName);

    int32_t handle = FMOD_INSTANCE_ID_BASE + (int32_t)(inst - gInstances);
    return RValue_makeReal((double)handle);
}

static RValue builtin_fmod_studio_event_description_get_length(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 1) return RValue_makeReal(0.0);
    int32_t descHandle = (int32_t)RValue_toReal(args[0]);
    int32_t descIdx = descHandle - FMOD_DESC_ID_BASE;
    if (descIdx < 0 || descIdx >= (int32_t)arrlen(gManifestEvents)) {
        return RValue_makeReal(0.0);
    }
    return RValue_makeReal((double)gManifestEvents[descIdx].lengthMs);
}

static RValue builtin_fmod_studio_event_description_get_instance_list_mp(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 2) return RValue_makeReal(0.0);
    int32_t descHandle = (int32_t)RValue_toReal(args[0]);
    int32_t descIdx = descHandle - FMOD_DESC_ID_BASE;
    uintptr_t addr = 0;
#ifndef NO_RVALUE_INT64
    if (args[1].type == RVALUE_INT64) addr = (uintptr_t)args[1].int64;
    else
#endif
    addr = (uintptr_t)(int64_t)RValue_toReal(args[1]);
    if (addr == 0 || descIdx < 0 || descIdx >= (int32_t)arrlen(gManifestEvents)) {
        return RValue_makeReal(0.0);
    }

    double handles[64];
    uint16_t count = 0;
    for (int32_t i = 0; i <= gHighestActiveInstance && count < 64; i++) {
        if (gInstances[i].lifecycle.active && gInstances[i].descIndex == descIdx) {
            handles[count++] = (double)(FMOD_INSTANCE_ID_BASE + i);
        }
    }
    // Pack in YYFMOD ext_buffer_unpack wire format: 0xFE (array), u16 count, then [type=9(f64) + double] * count
    uint8_t* out = (uint8_t*)addr;
    size_t pos = 0;
    out[pos++] = 254; // array
    memcpy(out + pos, &count, sizeof(uint16_t)); pos += 2;
    for (uint16_t i = 0; i < count; i++) {
        out[pos++] = 9; // GML_BUFTYPE_F64
        memcpy(out + pos, &handles[i], sizeof(double)); pos += 8;
    }
    return RValue_makeReal(1.0);
}

static RValue builtin_fmod_studio_event_instance_get_playback_state(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 1) return RValue_makeReal(2.0); // FMOD_STUDIO_PLAYBACK_STOPPED
    FmodInstance* inst = fmod_findInstance(RValue_toReal(args[0]));
    if (!inst) return RValue_makeReal(2.0);
    fmod_updateInstanceState(inst);
    // FMOD_STUDIO_PLAYBACK_PLAYING = 0, STOPPED = 2
    return RValue_makeReal(inst->lifecycle.playing ? 0.0 : 2.0);
}

static RValue builtin_fmod_studio_event_instance_set_parameter_by_name_mp(VMContext* ctx, RValue* args, int32_t argCount) {
    if (argCount < 3) return RValue_makeReal(0.0);
    double handle = RValue_toReal(args[0]);
    const char* paramName = (args[1].type == RVALUE_STRING && args[1].string) ? args[1].string : "";
    double value = RValue_toReal(args[2]);
    FmodInstance* inst = fmod_findInstance(handle);
    if (!inst) return RValue_makeReal(0.0);

    snprintf(inst->lastParamName, sizeof(inst->lastParamName), "%s", paramName);
    inst->lastParamValue = (float)value;

    if (strcasecmp(paramName, "volume") == 0) {
        inst->volume = (float)value;
        fmod_applyEffectiveGain(inst);
        return RValue_makeReal(0.0);
    }
    if (strcasecmp(paramName, "pitch") == 0) {
        inst->pitch = (float)value;
        if (inst->pitch > 0.0f) {
            if (inst->backendStream && gAudioSystem && inst->backendInstance >= 0) {
                gAudioSystem->vtable->setSoundPitch(gAudioSystem, inst->backendInstance, inst->pitch);
            } else if (inst->alSource) {
                alSourcef(inst->alSource, AL_PITCH, inst->pitch);
            }
        }
        return RValue_makeReal(0.0);
    }

    // Check manifest parameter variants (e.g. rank=0..5, state=0..2, escapestate, character)
    if (inst->descIndex >= 0 && inst->descIndex < (int32_t)arrlen(gManifestEvents)) {
        FmodManifestEvent* desc = &gManifestEvents[inst->descIndex];
        int32_t iv = (int32_t)llround(value);
        const char* newPath = NULL;
        for (ptrdiff_t i = 0; i < arrlen(desc->params); i++) {
            if (strcasecmp(desc->params[i].paramName, paramName) == 0 && desc->params[i].paramVal == iv) {
                newPath = desc->params[i].path;
                break;
            }
        }
        if (newPath && strcmp(newPath, inst->mappedPath) != 0) {
            bool wasPlaying = inst->lifecycle.playing;
            bool wasPaused = inst->paused;
            if (wasPlaying) {
                RValue stopArg = RValue_makeReal(handle);
                builtin_fmod_event_instance_stop(ctx, &stopArg, 1);
            }
            snprintf(inst->mappedPath, sizeof(inst->mappedPath), "%s", newPath);
            inst->backendStream = (gAudioSystem != NULL && fmod_useAudioSystemForPath(newPath));
            if (wasPlaying) {
                RValue playArg = RValue_makeReal(handle);
                builtin_fmod_event_instance_play(ctx, &playArg, 1);
                if (wasPaused) {
                    RValue pauseArgs[2] = { RValue_makeReal(handle), RValue_makeReal(1.0) };
                    builtin_fmod_event_instance_set_paused(ctx, pauseArgs, 2);
                }
            }
        }
    }
    return RValue_makeReal(0.0);
}

static RValue builtin_fmod_studio_event_instance_get_parameter_by_name_mp(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 3) return RValue_makeReal(0.0);
    FmodInstance* inst = fmod_findInstance(RValue_toReal(args[0]));
    const char* paramName = (args[1].type == RVALUE_STRING && args[1].string) ? args[1].string : "";
    uintptr_t addr = 0;
#ifndef NO_RVALUE_INT64
    if (args[2].type == RVALUE_INT64) addr = (uintptr_t)args[2].int64;
    else
#endif
    addr = (uintptr_t)(int64_t)RValue_toReal(args[2]);
    if (!inst || addr == 0) return RValue_makeReal(0.0);

    double val = 0.0;
    if (strcasecmp(paramName, "volume") == 0) val = inst->volume;
    else if (strcasecmp(paramName, "pitch") == 0) val = inst->pitch;
    else if (strcasecmp(paramName, "purefat") == 0) {
        // Timeline-automated 'purefat' parameter for event:/music/introaudio (o_stjr.ogg).
        // Exact 48 kHz command-instrument trigger sample offsets extracted from Music.bank:
        //   0: Start (0..34432), 1: Side Shot (34432..61666), 2: Zoom Out (61666..114383),
        //   3: Truck Comes In (114383..189135), 4: Truck Stops (189135..208924),
        //   5: Truck Door Opens (208924..237714), 6: Show Logo (237714..349763),
        //   7: Fade Out (349763..412800 = 8.600s).
        double posSec = -1.0;
        if (inst->backendStream && gAudioSystem && inst->backendInstance >= 0) {
            fmod_updateInstanceState(inst);
            if (inst->lifecycle.playing) {
                posSec = (double)gAudioSystem->vtable->getTrackPosition(gAudioSystem, inst->backendInstance);
            } else if (inst->startedValid) {
                posSec = 999.0;
            }
        }
        if (posSec < 0.0 && inst->alSource) {
            ALfloat s = 0.0f;
            alGetSourcef(inst->alSource, AL_SEC_OFFSET, &s);
            posSec = (double)s;
        }
        if (posSec <= 0.0 && inst->startedValid) {
            uint64_t nowUs = fmod_monotonicMicros();
            if (nowUs > inst->startedAtUs) {
                posSec = (double)(nowUs - inst->startedAtUs) / 1000000.0;
            }
        }
        static const double kPurefatTimes[7] = {
            34432.0 / 48000.0,
            61666.0 / 48000.0,
            114383.0 / 48000.0,
            189135.0 / 48000.0,
            208924.0 / 48000.0,
            237714.0 / 48000.0,
            349763.0 / 48000.0,
        };
        int stage = 0;
        for (int k = 0; k < 7; ++k) {
            if (posSec >= kPurefatTimes[k]) stage = k + 1;
        }
        val = (double)stage;
    }
    else if (strcasecmp(paramName, inst->lastParamName) == 0) val = inst->lastParamValue;

    // Pack struct { value: f64, final_value: f64 } in YYFMOD ext_buffer_unpack format.
    // Note: ext_buffer_unpack reads each key recursively via ext_buffer_unpack(buf), so
    // every key string MUST be preceded by type tag 11 (buffer_string)!
    uint8_t* out = (uint8_t*)addr;
    size_t pos = 0;
    out[pos++] = 255; // struct
    uint16_t keys = 2;
    memcpy(out + pos, &keys, 2); pos += 2;
    const char* k1 = "value";
    out[pos++] = 11; // buffer_string
    memcpy(out + pos, k1, strlen(k1) + 1); pos += strlen(k1) + 1;
    out[pos++] = 9; // GML_BUFTYPE_F64
    memcpy(out + pos, &val, sizeof(double)); pos += 8;
    const char* k2 = "final_value";
    out[pos++] = 11; // buffer_string
    memcpy(out + pos, k2, strlen(k2) + 1); pos += strlen(k2) + 1;
    out[pos++] = 9; // GML_BUFTYPE_F64
    memcpy(out + pos, &val, sizeof(double)); pos += 8;
    return RValue_makeReal(1.0);
}

static RValue builtin_fmod_studio_system_set_parameter_by_name_mp(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 2 || args[0].type != RVALUE_STRING || !args[0].string) return RValue_makeReal(0.0);
    const char* name = args[0].string;
    float val = (float)RValue_toReal(args[1]);
    if (strcasecmp(name, "mastervol") == 0) {
        gStudioMasterVol = val;
        fmod_refreshAllStudioGains();
    } else if (strcasecmp(name, "musicvol") == 0) {
        gStudioMusicVol = val;
        fmod_refreshAllStudioGains();
    } else if (strcasecmp(name, "sfxvol") == 0) {
        gStudioSfxVol = val;
        fmod_refreshAllStudioGains();
    } else if (strcasecmp(name, "dynamicmuvol") == 0) {
        gStudioDynamicMuVol = val;
    }
    return RValue_makeReal(0.0);
}

static RValue builtin_fmod_studio_system_get_bus(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 1 || args[0].type != RVALUE_STRING || !args[0].string) return RValue_makeReal((double)FMOD_BUS_ID_ALL);
    if (strstr(args[0].string, "Music") != NULL || strstr(args[0].string, "music") != NULL) {
        return RValue_makeReal((double)FMOD_BUS_ID_MUSIC);
    }
    if (strstr(args[0].string, "SFX") != NULL || strstr(args[0].string, "sfx") != NULL) {
        return RValue_makeReal((double)FMOD_BUS_ID_SFX);
    }
    return RValue_makeReal((double)FMOD_BUS_ID_ALL);
}

static RValue builtin_fmod_studio_bus_set_paused(VMContext* ctx, RValue* args, int32_t argCount) {
    (void)ctx;
    if (argCount < 2) return RValue_makeReal(0.0);
    int32_t busId = (int32_t)RValue_toReal(args[0]);
    bool paused = (RValue_toReal(args[1]) != 0.0);
    if (busId == FMOD_BUS_ID_MUSIC) {
        gMusicBusPaused = paused;
    } else if (busId == FMOD_BUS_ID_SFX) {
        gSfxBusPaused = paused;
    } else {
        gMusicBusPaused = paused;
        gSfxBusPaused = paused;
    }
    for (int32_t i = 0; i <= gHighestActiveInstance; i++) {
        FmodInstance* inst = &gInstances[i];
        if (!inst->lifecycle.active) continue;
        if (busId == FMOD_BUS_ID_MUSIC && !inst->isMusic) continue;
        if (busId == FMOD_BUS_ID_SFX && inst->isMusic) continue;
        fmod_applyPauseState(inst);
    }
    return RValue_makeReal(0.0);
}

// ===[ Registration ]===

void FMODWrapper_registerBuiltins(VMContext* ctx) {
    fmod_log("register_builtins", "begin");
    // Core system
    VM_registerBuiltin(ctx, "FMOD_Init", builtin_fmod_init);
    VM_registerBuiltin(ctx, "FMOD_Update", builtin_fmod_update);
    VM_registerBuiltin(ctx, "FMOD_Destroy", builtin_fmod_destroy);

    // Banks
    VM_registerBuiltin(ctx, "FMOD_Bank_Load", builtin_fmod_bank_load);
    VM_registerBuiltin(ctx, "FMOD_Bank_LoadSampleData", fmod_stub);

    // Events
    VM_registerBuiltin(ctx, "FMOD_Event_CreateInstance", builtin_fmod_event_create_instance);
    VM_registerBuiltin(ctx, "FMOD_Event_OneShot", builtin_fmod_event_one_shot);
    VM_registerBuiltin(ctx, "FMOD_Event_OneShot_3D", builtin_fmod_event_one_shot);
    VM_registerBuiltin(ctx, "FMOD_Event_GetLength", builtin_fmod_event_get_length);
    VM_registerBuiltin(ctx, "FMOD_Event_Load", builtin_fmod_event_load);

    // Event instances
    VM_registerBuiltin(ctx, "FMOD_EventInstance_Play", builtin_fmod_event_instance_play);
    VM_registerBuiltin(ctx, "FMOD_EventInstance_Stop", builtin_fmod_event_instance_stop);
    VM_registerBuiltin(ctx, "FMOD_EventInstance_Release", builtin_fmod_event_instance_release);
    VM_registerBuiltin(ctx, "FMOD_EventInstance_IsPlaying", builtin_fmod_event_instance_is_playing);
    VM_registerBuiltin(ctx, "FMOD_EventInstance_SetPaused", builtin_fmod_event_instance_set_paused);
    VM_registerBuiltin(ctx, "FMOD_EventInstance_GetPaused", builtin_fmod_event_instance_get_paused);
    VM_registerBuiltin(ctx, "FMOD_EventInstance_SetPaused_All", builtin_fmod_event_instance_set_paused_all);
    VM_registerBuiltin(ctx, "FMOD_EventInstance_SetParameter", builtin_fmod_event_instance_set_parameter);
    VM_registerBuiltin(ctx, "FMOD_EventInstance_GetParameter", builtin_fmod_event_instance_get_parameter);
    VM_registerBuiltin(ctx, "FMOD_EventInstance_SetTimelinePosition", builtin_fmod_event_instance_set_timeline_position);
    VM_registerBuiltin(ctx, "FMOD_EventInstance_GetTimelinePosition", builtin_fmod_event_instance_get_timeline_position);

    // 3D and listener (no-op stubs)
    VM_registerBuiltin(ctx, "FMOD_EventInstance_Set3DAttributes", fmod_stub);
    VM_registerBuiltin(ctx, "FMOD_SetListenerAttributes", fmod_stub);
    VM_registerBuiltin(ctx, "FMOD_SetNumListeners", fmod_stub);

    // Global parameters
    VM_registerBuiltin(ctx, "FMOD_SetParameter", builtin_fmod_set_parameter);
    VM_registerBuiltin(ctx, "FMOD_GetParameter", builtin_fmod_get_parameter);

    // --- Lower case wrapper variants (some GMS runners use these) ---
    VM_registerBuiltin(ctx, "fmod_init", builtin_fmod_init);
    VM_registerBuiltin(ctx, "fmod_update", builtin_fmod_update);
    VM_registerBuiltin(ctx, "fmod_destroy", builtin_fmod_destroy);
    VM_registerBuiltin(ctx, "fmod_bank_load", builtin_fmod_bank_load);
    VM_registerBuiltin(ctx, "fmod_bank_load_sample_data", fmod_stub);
    VM_registerBuiltin(ctx, "fmod_event_create_instance", builtin_fmod_event_create_instance);
    VM_registerBuiltin(ctx, "fmod_event_one_shot", builtin_fmod_event_one_shot);
    VM_registerBuiltin(ctx, "fmod_event_one_shot_3d", builtin_fmod_event_one_shot);
    VM_registerBuiltin(ctx, "fmod_event_get_length", builtin_fmod_event_get_length);
    VM_registerBuiltin(ctx, "fmod_event_load", builtin_fmod_event_load);
    VM_registerBuiltin(ctx, "fmod_event_instance_play", builtin_fmod_event_instance_play);
    VM_registerBuiltin(ctx, "fmod_event_instance_stop", builtin_fmod_event_instance_stop);
    VM_registerBuiltin(ctx, "fmod_event_instance_release", builtin_fmod_event_instance_release);
    VM_registerBuiltin(ctx, "fmod_event_instance_is_playing", builtin_fmod_event_instance_is_playing);
    VM_registerBuiltin(ctx, "fmod_event_instance_set_paused", builtin_fmod_event_instance_set_paused);
    VM_registerBuiltin(ctx, "fmod_event_instance_get_paused", builtin_fmod_event_instance_get_paused);
    VM_registerBuiltin(ctx, "fmod_event_instance_set_paused_all", builtin_fmod_event_instance_set_paused_all);
    VM_registerBuiltin(ctx, "fmod_event_instance_set_parameter", builtin_fmod_event_instance_set_parameter);
    VM_registerBuiltin(ctx, "fmod_event_instance_get_parameter", builtin_fmod_event_instance_get_parameter);
    VM_registerBuiltin(ctx, "fmod_event_instance_set_timeline_pos", builtin_fmod_event_instance_set_timeline_position);
    VM_registerBuiltin(ctx, "fmod_event_instance_get_timeline_pos", builtin_fmod_event_instance_get_timeline_position);
    VM_registerBuiltin(ctx, "fmod_event_instance_set_3d_attributes", fmod_stub);
    VM_registerBuiltin(ctx, "fmod_set_listener_attributes", fmod_stub);
    VM_registerBuiltin(ctx, "fmod_set_num_listeners", fmod_stub);
    VM_registerBuiltin(ctx, "fmod_set_parameter", builtin_fmod_set_parameter);
    VM_registerBuiltin(ctx, "fmod_get_parameter", builtin_fmod_get_parameter);

    // --- YYFMOD Studio Extension API (Pizza Tower '19 Plus etc.) ---
    VM_registerBuiltin(ctx, "fmod_last_result", builtin_fmod_last_result);
    VM_registerBuiltin(ctx, "fmod_fetch_callbacks", builtin_fmod_fetch_callbacks);
    VM_registerBuiltin(ctx, "fmod_system_get_master_channel_group", builtin_fmod_studio_system_get_core_system);
    VM_registerBuiltin(ctx, "fmod_studio_system_create", builtin_fmod_studio_system_create);
    VM_registerBuiltin(ctx, "fmod_studio_system_init", builtin_fmod_studio_system_init);
    VM_registerBuiltin(ctx, "fmod_studio_system_get_core_system", builtin_fmod_studio_system_get_core_system);
    VM_registerBuiltin(ctx, "fmod_studio_system_load_bank_file", builtin_fmod_studio_system_load_bank_file);
    VM_registerBuiltin(ctx, "fmod_studio_bank_load_sample_data", fmod_stub);
    VM_registerBuiltin(ctx, "fmod_studio_system_update_multiplatform", builtin_fmod_update);
    VM_registerBuiltin(ctx, "fmod_studio_system_get_event", builtin_fmod_studio_system_get_event);
    VM_registerBuiltin(ctx, "fmod_studio_event_description_create_instance", builtin_fmod_studio_event_description_create_instance);
    VM_registerBuiltin(ctx, "fmod_studio_event_description_get_length", builtin_fmod_studio_event_description_get_length);
    VM_registerBuiltin(ctx, "fmod_studio_event_description_get_instance_list_multiplatform", builtin_fmod_studio_event_description_get_instance_list_mp);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_start", builtin_fmod_event_instance_play);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_stop", builtin_fmod_event_instance_stop);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_release", builtin_fmod_event_instance_release);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_get_playback_state", builtin_fmod_studio_event_instance_get_playback_state);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_set_paused", builtin_fmod_event_instance_set_paused);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_get_paused", builtin_fmod_event_instance_get_paused);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_get_timeline_position", builtin_fmod_event_instance_get_timeline_position);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_set_timeline_position", builtin_fmod_event_instance_set_timeline_position);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_set_volume", builtin_fmod_event_instance_set_volume);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_set_parameter_by_name_multiplatform", builtin_fmod_studio_event_instance_set_parameter_by_name_mp);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_get_parameter_by_name_multiplatform", builtin_fmod_studio_event_instance_get_parameter_by_name_mp);
    VM_registerBuiltin(ctx, "fmod_studio_system_set_parameter_by_name_multiplatform", builtin_fmod_studio_system_set_parameter_by_name_mp);
    VM_registerBuiltin(ctx, "fmod_studio_system_get_bus", builtin_fmod_studio_system_get_bus);
    VM_registerBuiltin(ctx, "fmod_studio_bus_set_paused", builtin_fmod_studio_bus_set_paused);
    VM_registerBuiltin(ctx, "fmod_studio_event_instance_set_3d_attributes_multiplatform", fmod_stub);
    VM_registerBuiltin(ctx, "fmod_studio_system_set_listener_attributes_multiplatform", fmod_stub);

    // Auto-stub any remaining unused YYFMOD extension functions present in FUNC
    if (ctx && ctx->dataWin && ctx->dataWin->func.functions) {
        for (uint32_t i = 0; i < ctx->dataWin->func.functionCount; i++) {
            const char* fn = ctx->dataWin->func.functions[i].name;
            if (fn && strncmp(fn, "fmod_", 5) == 0) {
                if (shgeti(ctx->builtinMap, (char*)fn) < 0 &&
                    shgeti(ctx->codeIndexByName, (char*)fn) < 0) {
                    VM_registerBuiltin(ctx, fn, fmod_stub);
                }
            }
        }
    }

    fprintf(stderr, "FMOD: Registered %d+ builtins (external audio + YYFMOD Studio backend)\n", 54);
    fmod_log("register_builtins", "complete");
}
