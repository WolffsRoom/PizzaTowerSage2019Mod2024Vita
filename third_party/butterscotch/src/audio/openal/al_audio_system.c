// On Windows, include windows.h first so its headers are processed before stb_vorbis
// defines single-letter macros (L, C, R) that conflict with winnt.h struct field names.
#ifdef _WIN32
#include <windows.h>
#endif

#include "stb_vorbis.c"
#include "al_audio_system.h"
#include "data_win.h"
#include "pak_archive.h"
#include "utils.h"

static stb_vorbis* openVorbisFileOrPak(const char* path, int* err) {
    stb_vorbis* v = stb_vorbis_open_filename(path, err, nullptr);
    if (v != nullptr) return v;
    const char* pakPath = nullptr;
    uint64_t pakOff = 0, pakSize = 0;
    if (PakVfs_findAnyPath(path, &pakPath, &pakOff, &pakSize)) {
        FILE* vf = fopen(pakPath, "rb");
        if (vf != nullptr) {
            fseek(vf, (long)pakOff, SEEK_SET);
            v = stb_vorbis_open_file_section(vf, 1, err, nullptr, (unsigned int)pakSize);
            if (v == nullptr) fclose(vf);
        }
    }
    return v;
}
#include "wave.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stb_ds.h"

#ifdef PLATFORM_VITA
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
int g_pizzaVitaTraceFrames = 0;
static void vitaAudioLog(const char* phase, const char* requested, const char* resolved) {
    /* Only write audio diagnostics to SD on failures so routine music/SFX plays never stall frametime. */
    if (phase != nullptr && strstr(phase, "fail") == nullptr) {
        return;
    }
    extern void PizzaVita_logLine(const char* message);
    char line[640];
    snprintf(line, sizeof(line), "AUDIO_STREAM=%s requested=%s resolved=%s",
             phase, requested != nullptr ? requested : "-", resolved != nullptr ? resolved : "-");
    PizzaVita_logLine(line);
}

static inline void alInstLock(SoundInstance* inst) {
    if (inst != nullptr && inst->streamLockCreated) {
        sceKernelLockLwMutex(&inst->streamLock, 1, NULL);
    }
}

static inline void alInstUnlock(SoundInstance* inst) {
    if (inst != nullptr && inst->streamLockCreated) {
        sceKernelUnlockLwMutex(&inst->streamLock, 1);
    }
}
#else
static inline void alInstLock(SoundInstance* inst) { (void)inst; }
static inline void alInstUnlock(SoundInstance* inst) { (void)inst; }
#endif

// ===[ Helpers ]===

static bool alSourceIsPlaying(ALuint source) {
    ALint state;
    alGetSourcei(source, AL_SOURCE_STATE, &state);
    return state == AL_PLAYING;
}

static bool alSourceHasStopped(ALuint source) {
    ALint state;
    alGetSourcei(source, AL_SOURCE_STATE, &state);
    return state == AL_STOPPED;
}

static bool alSourceIsLooping(ALuint source) {
    ALint state;
    alGetSourcei(source, AL_LOOPING, &state);
    return state != AL_FALSE;
}

// Source - https://stackoverflow.com/a/7995655
// Posted by Karl
// Retrieved 2026-05-05, License - CC BY-SA 3.0
static void alGetSourceLengthSec(ALuint buffer, float* out) {
    ALint sizeInBytes;
    ALint channels;
    ALint bits;

    alGetBufferi(buffer, AL_SIZE, &sizeInBytes);
    alGetBufferi(buffer, AL_CHANNELS, &channels);
    alGetBufferi(buffer, AL_BITS, &bits);

    int lengthInSamples = sizeInBytes * 8 / (channels * bits);
    ALint frequency;

    alGetBufferi(buffer, AL_FREQUENCY, &frequency);

    *out = (float)lengthInSamples / (float)frequency;
}

// Tears down whatever AL state is attached to a slot and marks it inactive.
static void releaseInstance(SoundInstance* inst) {
    if (!inst->active)
        return;

    alInstLock(inst);
    inst->streamReady = false;
    alSourceStop(inst->alSource);

    if (inst->streaming) {
        // Drain anything still queued so the buffer names are detachable.
        ALint queued = 0;
        alGetSourcei(inst->alSource, AL_BUFFERS_QUEUED, &queued);
        repeat(queued, i) {
            ALuint b;
            alSourceUnqueueBuffers(inst->alSource, 1, &b);
        }
        alDeleteSources(1, &inst->alSource);
        alDeleteBuffers(AL_STREAM_BUFFER_COUNT, inst->streamBuffers);
        if (inst->vorbis != nullptr) {
            stb_vorbis_close((stb_vorbis*) inst->vorbis);
            inst->vorbis = nullptr;
        }
        if (inst->wavFile != nullptr) {
            fclose(inst->wavFile);
            inst->wavFile = nullptr;
        }
        inst->wavDataStart = 0;
        inst->wavDataSize = 0;
        inst->wavReadPos = 0;
        free(inst->decodeScratch);
        inst->decodeScratch = nullptr;
#ifdef PLATFORM_VITA
        for (int s = 0; s < AL_STREAM_STAGE_SLOTS; ++s) {
            free(inst->stagePcm[s]);
            inst->stagePcm[s] = nullptr;
            inst->stageBytes[s] = 0;
        }
        inst->stageCapacityBytes = 0;
        inst->stageRead = 0;
        inst->stageWrite = 0;
        inst->stageCount = 0;
        inst->decoderEof = false;
#endif
        inst->streaming = false;
    } else {
        alDeleteSources(1, &inst->alSource);
        if (!inst->sharedBuffer) alDeleteBuffers(1, &inst->alBuffer);
    }

    inst->active = false;
    inst->sharedBuffer = false;
    inst->pausedByDisabled = false;
    inst->pausedByTransition = false;
    inst->pausedByGame = false;
    alInstUnlock(inst);
}

static ALuint findCachedSfxBuffer(AlAudioSystem* ma, int32_t soundIndex) {
    repeat(MAX_SFX_BUFFER_CACHE, i)
        if (ma->sfxBufferCache[i].active && ma->sfxBufferCache[i].soundIndex == soundIndex)
            return ma->sfxBufferCache[i].buffer;
    return 0;
}

static bool cacheSfxBuffer(AlAudioSystem* ma, int32_t soundIndex, ALuint buffer) {
    repeat(MAX_SFX_BUFFER_CACHE, i) {
        if (!ma->sfxBufferCache[i].active) {
            ma->sfxBufferCache[i].active = true;
            ma->sfxBufferCache[i].soundIndex = soundIndex;
            ma->sfxBufferCache[i].buffer = buffer;
            return true;
        }
    }
    return false;
}

// Decode the next PCM chunk from inst->wavFile or inst->vorbis into "dst" (NO OpenAL calls).
// Wraps around on EOF if inst->loop is set.
// Returns false when no more samples are available (decoder exhausted and not looping, or read failed).
static bool streamDecodeChunk(SoundInstance* inst, int16_t* dst, uint32_t* outBytes) {
    if (dst == nullptr || outBytes == nullptr || inst->streamChannels <= 0) return false;
    if (inst->wavFile != nullptr) {
        uint32_t maxBytes = (uint32_t)(AL_STREAM_BUFFER_SAMPLES * inst->streamChannels * (int)sizeof(int16_t));
        uint32_t remaining = inst->wavReadPos < inst->wavDataSize ? inst->wavDataSize - inst->wavReadPos : 0;
        if (remaining == 0) {
            if (!inst->loop) return false;
            inst->wavReadPos = 0;
            fseek(inst->wavFile, (long)inst->wavDataStart, SEEK_SET);
            remaining = inst->wavDataSize;
        }
        uint32_t toRead = remaining < maxBytes ? remaining : maxBytes;
        size_t got = fread(dst, 1, toRead, inst->wavFile);
        if (got == 0) return false;
        inst->wavReadPos += (uint32_t)got;
        *outBytes = (uint32_t)got;
        return true;
    }
    if (inst->vorbis == nullptr) return false;
    stb_vorbis* v = (stb_vorbis*) inst->vorbis;
    int samples = stb_vorbis_get_samples_short_interleaved(v, inst->streamChannels, dst, AL_STREAM_BUFFER_SAMPLES * inst->streamChannels);
    if (0 >= samples) {
        if (!inst->loop) return false;
        stb_vorbis_seek_start(v);
        samples = stb_vorbis_get_samples_short_interleaved(v, inst->streamChannels, dst, AL_STREAM_BUFFER_SAMPLES * inst->streamChannels);
        if (0 >= samples) return false;
    }
    *outBytes = (uint32_t)(samples * inst->streamChannels * (int)sizeof(int16_t));
    return true;
}

static bool streamFillBuffer(SoundInstance* inst, ALuint buf) {
    uint32_t gotBytes = 0;
    if (!streamDecodeChunk(inst, inst->decodeScratch, &gotBytes) || gotBytes == 0) return false;
    alBufferData(buf, inst->streamFormat, inst->decodeScratch, (ALsizei)gotBytes, inst->streamSampleRate);
    return true;
}

static SoundInstance* findFreeSlot(AlAudioSystem* ma) {
    // First pass: find an inactive slot
    repeat(MAX_SOUND_INSTANCES, i) {
        if (!ma->instances[i].active) {
            return &ma->instances[i];
        }
    }

    // Second pass: evict the lowest-priority ended sound.
    // Streaming instances can briefly report AL_STOPPED during an underrun, so exclude them from eviction to keep music alive across SFX bursts.
    SoundInstance* best = nullptr;
    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->streaming)
            continue;

        if (!alSourceIsPlaying(inst->alSource)) {
            if (best == nullptr || best->priority > inst->priority) {
                best = inst;
            }
        }
    }

    if (best != nullptr) {
        releaseInstance(best);
    }

    return best;
}

static inline bool isSoundInstanceId(int32_t soundOrInstance) {
    return soundOrInstance >= SOUND_INSTANCE_ID_BASE &&
           soundOrInstance < AUDIO_STREAM_INDEX_BASE;
}

static SoundInstance* findInstanceById(AlAudioSystem* ma, int32_t instanceId) {
    if (!isSoundInstanceId(instanceId)) return nullptr;
    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active && inst->instanceId == instanceId) return inst;
    }
    return nullptr;
}

static int32_t allocateInstanceId(AlAudioSystem* ma) {
    const int32_t span = AUDIO_STREAM_INDEX_BASE - SOUND_INSTANCE_ID_BASE;
    for (int32_t tries = 0; tries < span; ++tries) {
        if (ma->nextInstanceCounter < 0 || ma->nextInstanceCounter >= span) {
            ma->nextInstanceCounter = 0;
        }
        int32_t candidate = SOUND_INSTANCE_ID_BASE + ma->nextInstanceCounter++;
        if (findInstanceById(ma, candidate) == nullptr) {
            return candidate;
        }
    }
    return SOUND_INSTANCE_ID_BASE;
}

static char* resolveSharedMusicPath(FileSystem* fs, const char* filename) {
    const char* relative = filename;
    // GML may pass a path already expanded by the overlay (including ux0: and
    // a mod directory). The shared music library is flat, so recover the final
    // filename before trying pizzatowervita/music.
    const char* lastSlash = strrchr(relative, '/');
    const char* lastBackslash = strrchr(relative, '\\');
    if (lastBackslash != nullptr && (lastSlash == nullptr || lastBackslash > lastSlash)) lastSlash = lastBackslash;
    if (lastSlash != nullptr && (strstr(relative, "ux0:") == relative || strstr(relative, "mods/") != nullptr)) {
        relative = lastSlash + 1;
    }
    while (strncmp(relative, "../", 3) == 0 || strncmp(relative, "./", 2) == 0) {
        relative += relative[1] == '.' ? 3 : 2;
    }
    if (strncmp(relative, "mus/", 4) == 0) relative += 4;
    else if (strncmp(relative, "music/", 6) == 0) relative += 6;

#ifdef PLATFORM_VITA
    // Avoid routing an already absolute Vita path back through OverlayFileSystem.
    // This is also the reliable fallback used by Chapter 5's synchronized logo.
    char vitaPath[640];
    SceIoStat st;
    snprintf(vitaPath, sizeof(vitaPath), "ux0:data/pizzatower/mods/PTBR/music/%s", relative);
    if (sceIoGetstat(vitaPath, &st) >= 0) return safeStrdup(vitaPath);
    snprintf(vitaPath, sizeof(vitaPath), "ux0:data/pizzatower/music/%s", relative);
    if (sceIoGetstat(vitaPath, &st) >= 0) return safeStrdup(vitaPath);
#endif

    char shared[560];
    snprintf(shared, sizeof(shared), "../music/%s", relative);
    char* resolved = fs->vtable->resolvePath(fs, shared);
    if (resolved != nullptr && fs->vtable->fileExists(fs, resolved)) return resolved;
    free(resolved);
    return nullptr;
}

// Helper: resolve external audio file path from Sound entry
static char* resolveExternalPath(AlAudioSystem* ma, Sound* sound) {
    const char* file = sound->file;
    if (file == nullptr || file[0] == '\0') return nullptr;

    // Check only the basename. Paths such as "../mus/field_of_hopes" contain
    // dots in "../" but still need the .ogg suffix.
    const char* basename = strrchr(file, '/');
    basename = basename != nullptr ? basename + 1 : file;
    bool hasExtension = (strchr(basename, '.') != nullptr);

    char filename[512];
    if (hasExtension) {
        snprintf(filename, sizeof(filename), "%s", file);
    } else {
        snprintf(filename, sizeof(filename), "%s.ogg", file);
    }

    char* resolved = ma->fileSystem->vtable->resolvePath(ma->fileSystem, filename);
    if (resolved != nullptr && ma->fileSystem->vtable->fileExists(ma->fileSystem, resolved)) return resolved;
    free(resolved);
    return resolveSharedMusicPath(ma->fileSystem, filename);
}

static float instanceCategoryGain(AlAudioSystem* ma, SoundInstance* inst) {
    return inst->music ? ma->musicGain : ma->sfxGain;
}

// ===[ Vtable Implementations ]===

#ifdef PLATFORM_VITA
// Pure CPU/file Vorbis & WAV decoder on Core 2.
// NEVER calls OpenAL APIs (al*) so all OpenAL context/source/buffer operations
// stay strictly single-threaded on Core 0, eliminating multithreaded AL races/deadlocks.
static int alVitaStreamWorkerThread(SceSize args, void* argp) {
    (void)args;
    AlAudioSystem* ma = *(AlAudioSystem**)argp;
    if (ma == nullptr) return 0;

    while (!ma->streamThreadStop) {
        if (!ma->streamThreadPaused) {
            repeat(MAX_SOUND_INSTANCES, i) {
                SoundInstance* inst = &ma->instances[i];
                if (!inst->active || !inst->streaming || !inst->streamReady) continue;
                if (inst->decoderEof || inst->stageCount >= AL_STREAM_STAGE_SLOTS) continue;

                alInstLock(inst);
                if (inst->active && inst->streaming && inst->streamReady &&
                    !inst->decoderEof && inst->stageCapacityBytes > 0) {
                    int decoded = 0;
                    while (inst->stageCount < AL_STREAM_STAGE_SLOTS && decoded < 2) {
                        int slot = inst->stageWrite;
                        if (inst->stagePcm[slot] == nullptr) {
                            inst->stagePcm[slot] = (int16_t*)malloc(inst->stageCapacityBytes);
                            if (inst->stagePcm[slot] == nullptr) break;
                        }
                        uint32_t gotBytes = 0;
                        if (streamDecodeChunk(inst, inst->stagePcm[slot], &gotBytes) && gotBytes > 0) {
                            inst->stageBytes[slot] = gotBytes;
                            inst->stageWrite = (slot + 1) % AL_STREAM_STAGE_SLOTS;
                            inst->stageCount++;
                            decoded++;
                        } else {
                            inst->decoderEof = true;
                            break;
                        }
                    }
                }
                alInstUnlock(inst);
            }
        }
        sceKernelDelayThread(8000);
    }
    return 0;
}
#endif

static void maInit(AudioSystem* audio, DataWin* dataWin, FileSystem* fileSystem) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;
    arrput(ma->base.audioGroups, dataWin);
    ma->fileSystem = fileSystem;

    ma->alDevice = alcOpenDevice(nullptr);
    ma->alContext = alcCreateContext(ma->alDevice, nullptr);
    alcMakeContextCurrent(ma->alContext);
    if (ma->alDevice == nullptr || ma->alContext == nullptr) {
#ifdef PLATFORM_VITA
        extern void PizzaVita_logLine(const char* message);
        PizzaVita_logLine("AUDIO_INIT=failed");
#endif
        fprintf(stderr, "Audio: Failed to initialize OpenAL engine (error %d)\n", alGetError());
        return;
    }

    memset(ma->instances, 0, sizeof(ma->instances));
    ma->musicGain = 1.0f;
    ma->sfxGain = 1.0f;
    ma->nextInstanceCounter = 0;

#ifdef PLATFORM_VITA
    repeat(MAX_SOUND_INSTANCES, i) {
        if (sceKernelCreateLwMutex(&ma->instances[i].streamLock, "bs_al_inst",
                                   SCE_KERNEL_MUTEX_ATTR_RECURSIVE, 0, NULL) >= 0) {
            ma->instances[i].streamLockCreated = true;
        }
    }
    ma->streamThreadStop = false;
    ma->streamThreadPaused = false;
    ma->streamThreadId = sceKernelCreateThread(
        "bs_al_stream", alVitaStreamWorkerThread, 0xA8, 128 * 1024, 0,
        SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (ma->streamThreadId >= 0) {
        AlAudioSystem* selfPtr = ma;
        if (sceKernelStartThread(ma->streamThreadId, sizeof(selfPtr), &selfPtr) < 0) {
            sceKernelDeleteThread(ma->streamThreadId);
            ma->streamThreadId = -1;
        }
    }
    {
        extern void PizzaVita_logLine(const char* message);
        PizzaVita_logLine(ma->streamThreadId >= 0 ? "AUDIO_INIT=ok stream_thread=core2"
                                                  : "AUDIO_INIT=ok stream_thread=sync");
    }
#endif
    fprintf(stderr, "Audio: OpenAL engine initialized\n");
}

static void maDestroy(AudioSystem* audio) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

#ifdef PLATFORM_VITA
    if (ma->streamThreadId >= 0) {
        ma->streamThreadStop = true;
        sceKernelWaitThreadEnd(ma->streamThreadId, NULL, NULL);
        sceKernelDeleteThread(ma->streamThreadId);
        ma->streamThreadId = -1;
    }
#endif

    // Uninit all active sound instances
    repeat(MAX_SOUND_INSTANCES, i) {
        releaseInstance(&ma->instances[i]);
#ifdef PLATFORM_VITA
        if (ma->instances[i].streamLockCreated) {
            sceKernelDeleteLwMutex(&ma->instances[i].streamLock);
            ma->instances[i].streamLockCreated = false;
        }
#endif
    }

    // Free stream entries
    repeat(MAX_AUDIO_STREAMS, i) {
        if (ma->streams[i].active) {
            free(ma->streams[i].filePath);
        }
    }

    // Free cached SFX OpenAL buffers
    repeat(MAX_SFX_BUFFER_CACHE, i) {
        if (ma->sfxBufferCache[i].active) {
            alDeleteBuffers(1, &ma->sfxBufferCache[i].buffer);
            ma->sfxBufferCache[i].active = false;
            ma->sfxBufferCache[i].buffer = 0;
        }
    }

    // Free loaded audio groups. The main data.win is owned by the caller, so skip index 0.
    if (arrlen(ma->base.audioGroups) > 1) {
        for (int32_t i = 1; i < (int32_t) arrlen(ma->base.audioGroups); i++) {
            DataWin_free(ma->base.audioGroups[i]);
        }
    }
    arrfree(ma->base.audioGroups);

    alcMakeContextCurrent(nullptr);
    alcDestroyContext(ma->alContext);
    alcCloseDevice(ma->alDevice);
    free(ma);
}

static void maUpdate(AudioSystem* audio, float deltaTime) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (!inst->active) continue;

        // Handle gain fading (for cases where we do manual fading)
        if (inst->fadeTimeRemaining > 0.0f) {
            inst->fadeTimeRemaining -= deltaTime;
            if (0.0f >= inst->fadeTimeRemaining) {
                inst->fadeTimeRemaining = 0.0f;
                inst->currentGain = inst->targetGain;
            } else {
                float t = 1.0f - (inst->fadeTimeRemaining / inst->fadeTotalTime);
                inst->currentGain = inst->startGain + (inst->targetGain - inst->startGain) * t;
            }
            alSourcef(inst->alSource, AL_GAIN, inst->currentGain * instanceCategoryGain(ma, inst));
        }

        if (inst->streaming) {
#ifdef PLATFORM_VITA
            if (ma->streamThreadId >= 0) {
                ALint processed = 0;
                alGetSourcei(inst->alSource, AL_BUFFERS_PROCESSED, &processed);
                int uploaded = 0;
                while (processed > 0 && uploaded < 4) {
                    bool haveChunk = false;
                    bool eofNow = false;
                    uint32_t chunkBytes = 0;
                    alInstLock(inst);
                    if (inst->stageCount > 0 && inst->decodeScratch != nullptr) {
                        int slot = inst->stageRead;
                        chunkBytes = inst->stageBytes[slot];
                        if (chunkBytes > inst->stageCapacityBytes) chunkBytes = inst->stageCapacityBytes;
                        if (inst->stagePcm[slot] != nullptr && chunkBytes > 0) {
                            memcpy(inst->decodeScratch, inst->stagePcm[slot], chunkBytes);
                            haveChunk = true;
                        }
                        inst->stageRead = (slot + 1) % AL_STREAM_STAGE_SLOTS;
                        inst->stageCount--;
                    } else if (inst->decoderEof) {
                        eofNow = true;
                    }
                    alInstUnlock(inst);

                    if (!haveChunk && !eofNow) {
                        break; // Worker still decoding; keep AL buffer queued until next frame.
                    }

                    ALuint buf = 0;
                    alSourceUnqueueBuffers(inst->alSource, 1, &buf);
                    processed--;

                    ALint sizeBytes = 0, bits = 0, channels = 0;
                    alGetBufferi(buf, AL_SIZE, &sizeBytes);
                    alGetBufferi(buf, AL_BITS, &bits);
                    alGetBufferi(buf, AL_CHANNELS, &channels);
                    if (bits > 0 && channels > 0) {
                        inst->playedSamples += (uint64_t)(sizeBytes * 8 / (bits * channels));
                    }

                    if (haveChunk && !inst->streamEnded) {
                        alBufferData(buf, inst->streamFormat, inst->decodeScratch,
                                     (ALsizei)chunkBytes, inst->streamSampleRate);
                        alSourceQueueBuffers(inst->alSource, 1, &buf);
                        uploaded++;
                    } else if (eofNow) {
                        inst->streamEnded = true;
                    }
                }

                // Top up remaining initial AL buffers from pre-decoded Core 2 PCM chunks.
                int primedNow = 0;
                while (!inst->streamEnded &&
                       inst->streamPrimedCount < inst->streamBufferTarget &&
                       primedNow < 2) {
                    bool haveChunk = false;
                    bool eofNow = false;
                    uint32_t chunkBytes = 0;
                    alInstLock(inst);
                    if (inst->stageCount > 0 && inst->decodeScratch != nullptr) {
                        int slot = inst->stageRead;
                        chunkBytes = inst->stageBytes[slot];
                        if (chunkBytes > inst->stageCapacityBytes) chunkBytes = inst->stageCapacityBytes;
                        if (inst->stagePcm[slot] != nullptr && chunkBytes > 0) {
                            memcpy(inst->decodeScratch, inst->stagePcm[slot], chunkBytes);
                            haveChunk = true;
                        }
                        inst->stageRead = (slot + 1) % AL_STREAM_STAGE_SLOTS;
                        inst->stageCount--;
                    } else if (inst->decoderEof) {
                        eofNow = true;
                    }
                    alInstUnlock(inst);

                    if (haveChunk) {
                        ALuint buf = inst->streamBuffers[inst->streamPrimedCount];
                        alBufferData(buf, inst->streamFormat, inst->decodeScratch,
                                     (ALsizei)chunkBytes, inst->streamSampleRate);
                        alSourceQueueBuffers(inst->alSource, 1, &buf);
                        inst->streamPrimedCount++;
                        primedNow++;
                    } else {
                        if (eofNow) inst->streamEnded = true;
                        break;
                    }
                }

                ALint queued = 0;
                alGetSourcei(inst->alSource, AL_BUFFERS_QUEUED, &queued);
                if (inst->streamEnded && queued == 0) {
                    releaseInstance(inst);
                    continue;
                }
                if (!inst->pausedByGame && !inst->pausedByDisabled && !inst->pausedByTransition &&
                    alSourceHasStopped(inst->alSource) && queued > 0) {
                    alSourcePlay(inst->alSource);
                }
                continue;
            }
#endif
            // Recycle any buffers AL has finished with: count their samples toward the play position, then refill from the decoder and re-queue at the tail.
            ALint processed = 0;
            alGetSourcei(inst->alSource, AL_BUFFERS_PROCESSED, &processed);
            int decodedThisFrame = 0;
            while (processed > 0 && decodedThisFrame < 1) {
                ALuint buf;
                alSourceUnqueueBuffers(inst->alSource, 1, &buf);
                processed--;

                ALint sizeBytes = 0, bits = 0, channels = 0;
                alGetBufferi(buf, AL_SIZE, &sizeBytes);
                alGetBufferi(buf, AL_BITS, &bits);
                alGetBufferi(buf, AL_CHANNELS, &channels);
                if (bits > 0 && channels > 0) {
                    inst->playedSamples += (uint64_t) (sizeBytes * 8 / (bits * channels));
                }

                if (!inst->streamEnded) {
                    if (streamFillBuffer(inst, buf)) {
                        alSourceQueueBuffers(inst->alSource, 1, &buf);
                        decodedThisFrame++;
                    } else {
                        inst->streamEnded = true;
                    }
                }
            }

            if (!inst->streamEnded && decodedThisFrame == 0 &&
                inst->streamPrimedCount < inst->streamBufferTarget) {
                ALuint buf = inst->streamBuffers[inst->streamPrimedCount];
                if (streamFillBuffer(inst, buf)) {
                    alSourceQueueBuffers(inst->alSource, 1, &buf);
                    inst->streamPrimedCount++;
                } else {
                    inst->streamEnded = true;
                }
            }

            // Reap once the queue has fully drained on a non-looping track.
            ALint queued = 0;
            alGetSourcei(inst->alSource, AL_BUFFERS_QUEUED, &queued);
            if (inst->streamEnded && queued == 0) {
                releaseInstance(inst);
                continue;
            }

            // Underrun recovery: AL goes to AL_STOPPED if the queue runs dry.
            // Kick it back on as soon as we have buffers queued again (unless paused).
            if (!inst->pausedByGame && !inst->pausedByDisabled && !inst->pausedByTransition &&
                alSourceHasStopped(inst->alSource) && queued > 0) {
                alSourcePlay(inst->alSource);
            }
            continue;
        }

        // Clean up ended non-looping sounds (ma_sound_at_end avoids reaping still-loading async sounds)
        if (!inst->pausedByTransition && !inst->pausedByDisabled && !inst->pausedByGame &&
            alSourceHasStopped(inst->alSource) && !alSourceIsLooping(inst->alSource)) {
            releaseInstance(inst);
        }
    }
}

static int32_t maPlaySound(AudioSystem* audio, int32_t soundIndex, int32_t priority, bool loop) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    // Check if this is a stream index (created by audio_create_stream)
    bool isStream = (soundIndex >= AUDIO_STREAM_INDEX_BASE);
    Sound* sound = nullptr;
    char* streamPath = nullptr;

    if (isStream) {
        int32_t streamSlot = soundIndex - AUDIO_STREAM_INDEX_BASE;
        if (0 > streamSlot || streamSlot >= MAX_AUDIO_STREAMS || !ma->streams[streamSlot].active) {
            fprintf(stderr, "Audio: Invalid stream index %d\n", soundIndex);
            return -1;
        }
        streamPath = ma->streams[streamSlot].filePath;
    } else {
        DataWin* dw = ma->base.audioGroups[0]; // Audio Group 0 should always be data.win
        if (0 > soundIndex || (uint32_t) soundIndex >= dw->sond.count) {
            fprintf(stderr, "Audio: Invalid sound index %d\n", soundIndex);
            return -1;
        }
        sound = &dw->sond.sounds[soundIndex];
    }

    SoundInstance* slot = findFreeSlot(ma);
    if (slot == nullptr) {
        fprintf(stderr, "Audio: No free sound slots for sound %d\n", soundIndex);
        return -1;
    }

    int32_t slotIndex = (int32_t) (slot - ma->instances);

    slot->streaming = false;
    slot->streamReady = false;
    slot->sharedBuffer = false;
    slot->vorbis = nullptr;
    slot->wavFile = nullptr;
    slot->wavDataStart = 0;
    slot->wavDataSize = 0;
    slot->wavReadPos = 0;
    slot->decodeScratch = nullptr;
    slot->streamEnded = false;
    slot->playedSamples = 0;
#ifdef PLATFORM_VITA
    for (int s = 0; s < AL_STREAM_STAGE_SLOTS; ++s) {
        slot->stagePcm[s] = nullptr;
        slot->stageBytes[s] = 0;
    }
    slot->stageCapacityBytes = 0;
    slot->stageRead = 0;
    slot->stageWrite = 0;
    slot->stageCount = 0;
    slot->decoderEof = false;
#endif
    slot->music = isStream;
    if (isStream && streamPath != nullptr) {
        if (strstr(streamPath, "/sfx[") != nullptr || strstr(streamPath, "\\sfx[") != nullptr ||
            strstr(streamPath, "/sfx/") != nullptr || strstr(streamPath, "\\sfx\\") != nullptr) {
            slot->music = false;
        }
    }
    if (sound != nullptr) {
        const char* categoryName = sound->file != nullptr ? sound->file : sound->name;
        slot->music = categoryName != nullptr && strncmp(categoryName, "snd_", 4) != 0 &&
                      strncmp(categoryName, "sfx_", 4) != 0 &&
                      strncmp(categoryName, "AUDIO_INTRONOISE", 16) != 0;
    }

    if (isStream) {
        const char* ext = streamPath != nullptr ? strrchr(streamPath, '.') : nullptr;
        bool isWavStream = ext != nullptr &&
            (ext[1] == 'w' || ext[1] == 'W') &&
            (ext[2] == 'a' || ext[2] == 'A') &&
            (ext[3] == 'v' || ext[3] == 'V') && ext[4] == '\0';

        if (isWavStream) {
            uint64_t wavBaseOff = 0;
            FILE* wf = fopen(streamPath, "rb");
            if (wf == nullptr) {
                const char* pakPath = nullptr;
                uint64_t pakOff = 0, pakSize = 0;
                if (PakVfs_findAnyPath(streamPath, &pakPath, &pakOff, &pakSize)) {
                    wf = fopen(pakPath, "rb");
                    if (wf != nullptr) {
                        wavBaseOff = pakOff;
                        fseek(wf, (long)wavBaseOff, SEEK_SET);
                    }
                }
            }
            if (wf == nullptr) {
                fprintf(stderr, "Audio: Failed to open WAV stream '%s'\n", streamPath);
                return -1;
            }
            uint8_t hdr[256];
            size_t hgot = fread(hdr, 1, sizeof(hdr), wf);
            uint16_t audioFmt = 0, ch = 0, bits = 0;
            uint32_t sr = 0, dataOff = 0, dataSz = 0;
            if (hgot >= 44 && memcmp(hdr, "RIFF", 4) == 0 && memcmp(hdr + 8, "WAVE", 4) == 0) {
                size_t off = 12;
                while (off + 8 <= hgot) {
                    const uint8_t* c = hdr + off;
                    uint32_t csz = (uint32_t)c[4] | ((uint32_t)c[5] << 8) | ((uint32_t)c[6] << 16) | ((uint32_t)c[7] << 24);
                    if (memcmp(c, "fmt ", 4) == 0 && csz >= 16 && off + 8 + 16 <= hgot) {
                        audioFmt = (uint16_t)c[8] | ((uint16_t)c[9] << 8);
                        ch = (uint16_t)c[10] | ((uint16_t)c[11] << 8);
                        sr = (uint32_t)c[12] | ((uint32_t)c[13] << 8) | ((uint32_t)c[14] << 16) | ((uint32_t)c[15] << 24);
                        bits = (uint16_t)c[22] | ((uint16_t)c[23] << 8);
                    } else if (memcmp(c, "data", 4) == 0) {
                        dataOff = (uint32_t)(off + 8);
                        dataSz = csz;
                        break;
                    }
                    off += 8 + csz + (csz & 1U);
                }
            }
            if (!(audioFmt == 1 && (ch == 1 || ch == 2) && sr > 0 && bits == 16 && dataSz > 0)) {
                fclose(wf);
                fprintf(stderr, "Audio: Unsupported WAV stream format '%s' (fmt=%u ch=%u bits=%u sr=%u)\n",
                        streamPath, (unsigned)audioFmt, (unsigned)ch, (unsigned)bits, (unsigned)sr);
                return -1;
            }
            slot->streaming = true;
            slot->loop = loop;
            slot->wavFile = wf;
            slot->wavDataStart = (uint32_t)(wavBaseOff + dataOff);
            slot->wavDataSize = dataSz;
            slot->wavReadPos = 0;
            slot->streamChannels = (int)ch;
            slot->streamSampleRate = (int)sr;
            slot->streamFormat = (ch == 2) ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16;
            slot->streamLengthSeconds = (float)dataSz / (float)(sr * ch * 2U);
            slot->streamBufferTarget = slot->music ? AL_STREAM_BUFFER_COUNT : 8;
            slot->decodeScratch = (int16_t *)safeMalloc(AL_STREAM_BUFFER_SAMPLES * ch * sizeof(int16_t));

            alGenSources(1, &slot->alSource);
            alGenBuffers(AL_STREAM_BUFFER_COUNT, slot->streamBuffers);
            fseek(wf, (long)slot->wavDataStart, SEEK_SET);
            int primed = 0;
            const int initialWavBuffers = slot->music ? 2 : 2;
            for (int i = 0; i < initialWavBuffers; ++i) {
                if (!streamFillBuffer(slot, slot->streamBuffers[i])) break;
                alSourceQueueBuffers(slot->alSource, 1, &slot->streamBuffers[i]);
                primed++;
            }
            if (primed == 0) {
                fclose(wf);
                slot->wavFile = nullptr;
                alDeleteSources(1, &slot->alSource);
                alDeleteBuffers(AL_STREAM_BUFFER_COUNT, slot->streamBuffers);
                free(slot->decodeScratch);
                slot->decodeScratch = nullptr;
                slot->streaming = false;
                return -1;
            }
            slot->streamPrimedCount = primed;
        } else {
            // Streaming path: open the decoder, queue a few small buffers, and let maUpdate() top them up.
            // This avoids the multi-hundred-millisecond hang of decoding a whole song into PCM on the main thread.
            int err = 0;
            stb_vorbis* v = stb_vorbis_open_filename(streamPath, &err, nullptr);
            if (v == nullptr) {
                const char* pakPath = nullptr;
                uint64_t pakOff = 0, pakSize = 0;
                if (PakVfs_findAnyPath(streamPath, &pakPath, &pakOff, &pakSize)) {
                    FILE* vf = fopen(pakPath, "rb");
                    if (vf != nullptr) {
                        fseek(vf, (long)pakOff, SEEK_SET);
                        v = stb_vorbis_open_file_section(vf, 1, &err, nullptr, (unsigned int)pakSize);
                        if (v == nullptr) fclose(vf);
                    }
                }
            }
            if (v == nullptr) {
                fprintf(stderr, "Audio: Failed to open stream '%s' (stb_vorbis err %d)\n", streamPath, err);
                return -1;
            }
            stb_vorbis_info info = stb_vorbis_get_info(v);

            slot->streaming = true;
            slot->loop = loop;
            slot->vorbis = v;
            slot->streamChannels = info.channels;
            slot->streamSampleRate = (int) info.sample_rate;
            slot->streamFormat = (info.channels == 2) ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16;
            slot->streamLengthSeconds = stb_vorbis_stream_length_in_seconds(v);
            slot->streamBufferTarget = AL_STREAM_BUFFER_COUNT;
            slot->decodeScratch = (int16_t *)safeMalloc(AL_STREAM_BUFFER_SAMPLES * info.channels * sizeof(int16_t));

            alGenSources(1, &slot->alSource);
            alGenBuffers(AL_STREAM_BUFFER_COUNT, slot->streamBuffers);

            int primed = 0;
            // Two blocks are enough to start cleanly while avoiding a noticeable
            // main-thread pause the first time a song is opened. The update loop
            // grows the queue to its full transition-safe target afterwards.
            const int initialStreamBuffers = 2;
            for (int i = 0; initialStreamBuffers > i; i++) {
                if (!streamFillBuffer(slot, slot->streamBuffers[i])) break;
                alSourceQueueBuffers(slot->alSource, 1, &slot->streamBuffers[i]);
                primed++;
            }

            if (primed == 0) {
                // Empty file or decode failure: tear everything down cleanly.
                alDeleteSources(1, &slot->alSource);
                alDeleteBuffers(AL_STREAM_BUFFER_COUNT, slot->streamBuffers);
                stb_vorbis_close(v);
                free(slot->decodeScratch);
                slot->streaming = false;
                slot->sharedBuffer = false;
                slot->vorbis = nullptr;
                slot->decodeScratch = nullptr;
                return -1;
            }
            slot->streamPrimedCount = primed;
        }
    } else {
        alGenSources(1, &slot->alSource);
        alGenBuffers(1, &slot->alBuffer);
        bool isRegular = (sound->flags & AUDIO_ENTRY_FLAG_REGULAR) == AUDIO_ENTRY_FLAG_REGULAR;
        bool isEmbedded = (sound->flags & AUDIO_ENTRY_FLAG_IS_EMBEDDED) != 0;
        bool isCompressed = (sound->flags & AUDIO_ENTRY_FLAG_IS_COMPRESSED) != 0;
        bool inAudo = !isRegular || isEmbedded || isCompressed;

        if (inAudo) {
           // Embedded audio: decode from AUDO chunk memory
            if (0 > sound->audioFile || (uint32_t) sound->audioFile >= ma->base.audioGroups[sound->audioGroup]->audo.count) {
                alDeleteBuffers(1, &slot->alBuffer);
                alDeleteSources(1, &slot->alSource);
                fprintf(stderr, "Audio: Invalid audio file index %d for sound '%s'\n", sound->audioFile, sound->name);
                return -1;
            }

            DataWin* audioDw = ma->base.audioGroups[sound->audioGroup];
            AudioEntry* entry = &audioDw->audo.entries[sound->audioFile];
            ALuint cachedSfx = (!slot->music && entry->dataSize <= 1024U * 1024U)
                ? findCachedSfxBuffer(ma, soundIndex)
                : 0;
            if (cachedSfx != 0) {
                alDeleteBuffers(1, &slot->alBuffer);
                slot->alBuffer = cachedSfx;
                slot->sharedBuffer = true;
                alSourcei(slot->alSource, AL_BUFFER, slot->alBuffer);
            } else {
            uint8_t* transientData = nullptr;
            const uint8_t* audioData = entry->data;
            bool startedWavStream = false;
            if (audioData == nullptr && entry->dataSize > 64U * 1024U && audioDw->lazyLoadFilePath != nullptr) {
                FILE* wf = fopen(audioDw->lazyLoadFilePath, "rb");
                if (wf != nullptr) {
                    uint8_t hdr[256];
                    fseek(wf, (long)(audioDw->lazyLoadBaseOffset + entry->dataOffset), SEEK_SET);
                    size_t hgot = fread(hdr, 1, sizeof(hdr) < entry->dataSize ? sizeof(hdr) : entry->dataSize, wf);
                    if (hgot >= 4 && memcmp(hdr, "OggS", 4) == 0) {
                        fseek(wf, (long)(audioDw->lazyLoadBaseOffset + entry->dataOffset), SEEK_SET);
                        int err = 0;
                        stb_vorbis* v = stb_vorbis_open_file_section(wf, 1, &err, nullptr, (unsigned int)entry->dataSize);
                        if (v != nullptr) {
                            stb_vorbis_info info = stb_vorbis_get_info(v);
                            alDeleteBuffers(1, &slot->alBuffer);
                            slot->alBuffer = 0;
                            slot->streaming = true;
                            slot->loop = loop;
                            slot->vorbis = v;
                            slot->streamChannels = info.channels;
                            slot->streamSampleRate = (int)info.sample_rate;
                            slot->streamFormat = (info.channels == 2) ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16;
                            slot->streamLengthSeconds = stb_vorbis_stream_length_in_seconds(v);
                            slot->streamBufferTarget = AL_STREAM_BUFFER_COUNT;
                            slot->decodeScratch = (int16_t*)safeMalloc(AL_STREAM_BUFFER_SAMPLES * info.channels * sizeof(int16_t));
                            alGenBuffers(AL_STREAM_BUFFER_COUNT, slot->streamBuffers);
                            int primed = 0;
                            for (int i = 0; i < 2; ++i) {
                                if (!streamFillBuffer(slot, slot->streamBuffers[i])) break;
                                alSourceQueueBuffers(slot->alSource, 1, &slot->streamBuffers[i]);
                                primed++;
                            }
                            if (primed > 0) {
                                slot->streamPrimedCount = primed;
                                startedWavStream = true;
                                wf = nullptr; /* Owned and closed by stb_vorbis_close(v) */
                            } else {
                                stb_vorbis_close(v);
                                wf = nullptr;
                                slot->vorbis = nullptr;
                                alDeleteSources(1, &slot->alSource);
                                alDeleteBuffers(AL_STREAM_BUFFER_COUNT, slot->streamBuffers);
                                free(slot->decodeScratch);
                                slot->decodeScratch = nullptr;
                                slot->streaming = false;
                                return -1;
                            }
                        }
                    } else if (entry->dataSize > 1024U * 1024U && hgot >= 44 && memcmp(hdr, "RIFF", 4) == 0 && memcmp(hdr + 8, "WAVE", 4) == 0) {
                        uint16_t audioFmt = 0, ch = 0, bits = 0;
                        uint32_t sr = 0, dataOff = 0, dataSz = 0;
                        size_t off = 12;
                        while (off + 8 <= hgot) {
                            const uint8_t* c = hdr + off;
                            uint32_t csz = (uint32_t)c[4] | ((uint32_t)c[5] << 8) | ((uint32_t)c[6] << 16) | ((uint32_t)c[7] << 24);
                            if (memcmp(c, "fmt ", 4) == 0 && csz >= 16 && off + 8 + 16 <= hgot) {
                                audioFmt = (uint16_t)c[8] | ((uint16_t)c[9] << 8);
                                ch = (uint16_t)c[10] | ((uint16_t)c[11] << 8);
                                sr = (uint32_t)c[12] | ((uint32_t)c[13] << 8) | ((uint32_t)c[14] << 16) | ((uint32_t)c[15] << 24);
                                bits = (uint16_t)c[22] | ((uint16_t)c[23] << 8);
                            } else if (memcmp(c, "data", 4) == 0) {
                                dataOff = (uint32_t)(off + 8);
                                dataSz = csz;
                                break;
                            }
                            off += 8 + csz + (csz & 1U);
                        }
                        if (audioFmt == 1 && (ch == 1 || ch == 2) && sr > 0 && bits == 16 && dataSz > 0 && dataOff + dataSz <= entry->dataSize) {
                            alDeleteBuffers(1, &slot->alBuffer);
                            slot->alBuffer = 0;
                            slot->streaming = true;
                            slot->loop = loop;
                            slot->wavFile = wf;
                            slot->wavDataStart = (uint32_t)(audioDw->lazyLoadBaseOffset + entry->dataOffset + dataOff);
                            slot->wavDataSize = dataSz;
                            slot->wavReadPos = 0;
                            slot->streamChannels = (int)ch;
                            slot->streamSampleRate = (int)sr;
                            slot->streamFormat = (ch == 2) ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16;
                            slot->streamLengthSeconds = (float)dataSz / (float)(sr * ch * 2U);
                            slot->streamBufferTarget = AL_STREAM_BUFFER_COUNT;
                            slot->decodeScratch = (int16_t*)safeMalloc(AL_STREAM_BUFFER_SAMPLES * ch * sizeof(int16_t));
                            alGenBuffers(AL_STREAM_BUFFER_COUNT, slot->streamBuffers);
                            fseek(wf, (long)slot->wavDataStart, SEEK_SET);
                            int primed = 0;
                            for (int i = 0; i < 4; ++i) {
                                if (!streamFillBuffer(slot, slot->streamBuffers[i])) break;
                                alSourceQueueBuffers(slot->alSource, 1, &slot->streamBuffers[i]);
                                primed++;
                            }
                            if (primed > 0) {
                                slot->streamPrimedCount = primed;
                                startedWavStream = true;
#ifdef PLATFORM_VITA
                                {
                                    extern void PizzaVita_logLine(const char* message);
                                    char aline[192];
                                    snprintf(aline, sizeof(aline), "AUDIO_WAV_STREAM name=%s bytes=%u ch=%u sr=%u",
                                             sound->name ? sound->name : "?", (unsigned)dataSz, (unsigned)ch, (unsigned)sr);
                                    PizzaVita_logLine(aline);
                                }
#endif
                            } else {
                                fclose(wf);
                                slot->wavFile = nullptr;
                                alDeleteSources(1, &slot->alSource);
                                alDeleteBuffers(AL_STREAM_BUFFER_COUNT, slot->streamBuffers);
                                free(slot->decodeScratch);
                                slot->decodeScratch = nullptr;
                                slot->streaming = false;
                                return -1;
                            }
                        }
                    }
                    if (!startedWavStream && slot->wavFile == nullptr && wf != nullptr) fclose(wf);
                }
            }
            if (!startedWavStream) {
            if (audioData == nullptr && entry->dataSize > 64U * 1024U && audioDw->lazyLoadFilePath != nullptr) {
            FILE* of = fopen(audioDw->lazyLoadFilePath, "rb");
            if (of != nullptr) {
                uint8_t magic[4] = {0};
                fseek(of, (long)(audioDw->lazyLoadBaseOffset + entry->dataOffset), SEEK_SET);
                if (fread(magic, 1, 4, of) == 4 && memcmp(magic, "OggS", 4) == 0) {
                    fseek(of, (long)(audioDw->lazyLoadBaseOffset + entry->dataOffset), SEEK_SET);
                    int err = 0;
                    stb_vorbis* v = stb_vorbis_open_file_section(of, 1, &err, nullptr, (unsigned int)entry->dataSize);
                    if (v != nullptr) {
                        float seconds = stb_vorbis_stream_length_in_seconds(v);
                        stb_vorbis_close(v);
                        return seconds;
                    }
                    return 0.0f;
                }
                fclose(of);
            }
        }
        if (audioData == nullptr && entry->dataSize > 0 && audioDw->lazyLoadFile != nullptr) {
                transientData = (uint8_t*)safeMalloc(entry->dataSize);
                long previous = ftell(audioDw->lazyLoadFile);
                fseek(audioDw->lazyLoadFile, (long)(audioDw->lazyLoadBaseOffset + entry->dataOffset), SEEK_SET);
                size_t got = fread(transientData, 1, entry->dataSize, audioDw->lazyLoadFile);
                fseek(audioDw->lazyLoadFile, previous, SEEK_SET);
                if (got != entry->dataSize) {
                    free(transientData);
                    alDeleteBuffers(1, &slot->alBuffer);
                    alDeleteSources(1, &slot->alSource);
#ifdef PLATFORM_VITA
                    {
                        extern void PizzaVita_logLine(const char* message);
                        char aline[192];
                        snprintf(aline, sizeof(aline), "AUDIO_LAZY_READ_FAIL name=%s got=%u want=%u",
                                 sound->name ? sound->name : "?", (unsigned)got, (unsigned)entry->dataSize);
                        PizzaVita_logLine(aline);
                    }
#endif
                    fprintf(stderr, "Audio: Failed lazy read for sound '%s'\n", sound->name);
                    return -1;
                }
                audioData = transientData;
            }
            if (audioData == nullptr) {
                alDeleteBuffers(1, &slot->alBuffer);
                alDeleteSources(1, &slot->alSource);
                fprintf(stderr, "Audio: Missing AUDO data for sound '%s'\n", sound->name);
                return -1;
            }
            bool uploadedOk = false;
            if (entry->dataSize >= 4 && memcmp(audioData, "OggS", 4) == 0) {
                int channels = 0, sampleRate = 0;
                short* pcm = nullptr;
                int samples = stb_vorbis_decode_memory(audioData, (int)entry->dataSize, &channels, &sampleRate, &pcm);
                if (0 >= samples || pcm == nullptr) {
                    free(transientData);
                    alDeleteBuffers(1, &slot->alBuffer);
                    alDeleteSources(1, &slot->alSource);
                    fprintf(stderr, "Audio: Failed embedded OGG decode for sound '%s'\n", sound->name);
                    return -1;
                }
                while (alGetError() != AL_NO_ERROR) {}
                alBufferData(slot->alBuffer, channels == 2 ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16,
                             pcm, samples * channels * (int)sizeof(short), sampleRate);
                uploadedOk = (alGetError() == AL_NO_ERROR);
                free(pcm);
            } else {
                WAVFile wav = WAV_ParseFileDataViewSized((uint8_t*)audioData, entry->dataSize);
                if (wav.data != nullptr && wav.data_length > 0 && wav.header.sample_rate > 0) {
                    uint32_t format;
                    if (wav.header.number_of_channels == 1)
                        format = wav.header.bits_per_sample == 8 ? AL_FORMAT_MONO8 : AL_FORMAT_MONO16;
                    else
                        format = wav.header.bits_per_sample == 8 ? AL_FORMAT_STEREO8 : AL_FORMAT_STEREO16;
                    while (alGetError() != AL_NO_ERROR) {}
                    alBufferData(slot->alBuffer, format, wav.data, wav.data_length, wav.header.sample_rate);
                    ALenum alErr = alGetError();
                    uploadedOk = (alErr == AL_NO_ERROR);
#ifdef PLATFORM_VITA
                    if (alErr != AL_NO_ERROR) {
                        extern void PizzaVita_logLine(const char* message);
                        char aline[192];
                        snprintf(aline, sizeof(aline), "AUDIO_PLAY_ERR name=%s bytes=%u ch=%u sr=%u err=0x%x",
                                 sound->name ? sound->name : "?", (unsigned)wav.data_length,
                                 (unsigned)wav.header.number_of_channels,
                                 (unsigned)wav.header.sample_rate, (unsigned)alErr);
                        PizzaVita_logLine(aline);
                    }
#endif
                } else {
#ifdef PLATFORM_VITA
                    extern void PizzaVita_logLine(const char* message);
                    char aline[192];
                    snprintf(aline, sizeof(aline), "AUDIO_PLAY_WAV_FAIL name=%s size=%u",
                             sound->name ? sound->name : "?", (unsigned)entry->dataSize);
                    PizzaVita_logLine(aline);
#endif
                }
            }
            alSourcei(slot->alSource, AL_BUFFER, slot->alBuffer);
            if (uploadedOk && !slot->music && entry->dataSize <= 1024U * 1024U) {
                if (cacheSfxBuffer(ma, soundIndex, slot->alBuffer))
                    slot->sharedBuffer = true;
            }
            free(transientData);
            }
            }
        } else {
            // External OGG music is streamed on Vita. Decoding an entire track on the
            // main thread caused long stalls at room transitions and consumed a large
            // temporary PCM buffer.
            char* path = resolveExternalPath(ma, sound);
            if (path == nullptr) {
#ifdef PLATFORM_VITA
                vitaAudioLog("external_resolve_failed", sound->file, nullptr);
#endif
                fprintf(stderr, "Audio: Could not resolve path for sound '%s'\n", sound->name);
                return -1;
            }
#ifdef PLATFORM_VITA
            vitaAudioLog("external_resolved", sound->file, path);
#endif
            ALuint cachedSfx = !slot->music ? findCachedSfxBuffer(ma, soundIndex) : 0;
            if (cachedSfx != 0) {
                alDeleteBuffers(1, &slot->alBuffer);
                slot->alBuffer = cachedSfx;
                slot->sharedBuffer = true;
                alSourcei(slot->alSource, AL_BUFFER, slot->alBuffer);
                free(path);
#ifdef PLATFORM_VITA
                vitaAudioLog("sfx_cache_hit", sound->file, nullptr);
#endif
            } else if (!slot->music) {
                int channels = 0, sampleRate = 0;
                short* pcm = nullptr;
                int samples = stb_vorbis_decode_filename(path, &channels, &sampleRate, &pcm);
                if (samples <= 0 || pcm == nullptr) {
                    alDeleteBuffers(1, &slot->alBuffer);
                    alDeleteSources(1, &slot->alSource);
                    free(path);
                    return -1;
                }
                alBufferData(slot->alBuffer, channels == 2 ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16,
                             pcm, samples * channels * (int)sizeof(short), sampleRate);
                free(pcm);
                alSourcei(slot->alSource, AL_BUFFER, slot->alBuffer);
                if (cacheSfxBuffer(ma, soundIndex, slot->alBuffer)) slot->sharedBuffer = true;
                free(path);
#ifdef PLATFORM_VITA
                vitaAudioLog("sfx_cache_created", sound->file, nullptr);
#endif
            } else {
            int err = 0;
            stb_vorbis* v = openVorbisFileOrPak(path, &err);
            if (v == nullptr) {
#ifdef PLATFORM_VITA
                vitaAudioLog("external_decode_failed", sound->file, path);
#endif
                alDeleteBuffers(1, &slot->alBuffer);
                alDeleteSources(1, &slot->alSource);
                free(path);
                return -1;
            }
            stb_vorbis_info info = stb_vorbis_get_info(v);
            alDeleteBuffers(1, &slot->alBuffer);
            slot->streaming = true;
            slot->loop = loop;
            slot->vorbis = v;
            slot->streamChannels = info.channels;
            slot->streamSampleRate = (int)info.sample_rate;
            slot->streamFormat = info.channels == 2 ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16;
            slot->streamLengthSeconds = stb_vorbis_stream_length_in_seconds(v);
            slot->streamBufferTarget = slot->music ? AL_STREAM_BUFFER_COUNT : 3;
            slot->decodeScratch = (int16_t*)safeMalloc(AL_STREAM_BUFFER_SAMPLES * info.channels * sizeof(int16_t));
            alGenBuffers(AL_STREAM_BUFFER_COUNT, slot->streamBuffers);
            int primed = 0;
            const int initialStreamBuffers = slot->music ? 2 : 1;
            for (int i = 0; i < initialStreamBuffers; ++i) {
                if (!streamFillBuffer(slot, slot->streamBuffers[i])) break;
                alSourceQueueBuffers(slot->alSource, 1, &slot->streamBuffers[i]);
                primed++;
            }
            if (primed == 0) {
                alDeleteSources(1, &slot->alSource);
                alDeleteBuffers(AL_STREAM_BUFFER_COUNT, slot->streamBuffers);
                stb_vorbis_close(v);
                free(slot->decodeScratch);
                slot->streaming = false;
                slot->vorbis = nullptr;
                slot->decodeScratch = nullptr;
                free(path);
                return -1;
            }
            slot->streamPrimedCount = primed;
            free(path);
            }
        }
    }

    // Apply properties
    float volume = isStream ? 1.0f : sound->volume;
    float pitch = isStream ? 1.0f : sound->pitch;
    alSourcef(slot->alSource, AL_GAIN, volume * instanceCategoryGain(ma, slot));

    if (pitch != 1.0f) {
        alSourcef(slot->alSource, AL_PITCH, pitch != 0.0f ? pitch : 1.0f);
    }
    // AL_LOOPING on a streaming source only loops the currently-playing buffer, not the whole queue,
    // so streaming looping is handled by streamFillBuffer calling stb_vorbis_seek_start when the decoder runs out.
    if (!slot->streaming)
        alSourcei(slot->alSource, AL_LOOPING, loop ? AL_TRUE : AL_FALSE);

    // Set up instance tracking with unique monotonic IDs so stale handles kept
    // in GML variables (e.g., mach1snd/mach2snd in scr_playersounds) can never
    // accidentally stop or mutate a newly spawned sound that reuses the same slot.
    (void)slotIndex;
    alInstLock(slot);
    slot->active = true;
    slot->soundIndex = soundIndex;
    slot->instanceId = allocateInstanceId(ma);
    slot->currentGain = volume;
    slot->targetGain = volume;
    slot->fadeTimeRemaining = 0.0f;
    slot->fadeTotalTime = 0.0f;
    slot->startGain = volume;
    slot->priority = priority;

    alSourcePlay(slot->alSource);
    if (slot->streaming) {
#ifdef PLATFORM_VITA
        slot->stageCapacityBytes = (uint32_t)(AL_STREAM_BUFFER_SAMPLES * slot->streamChannels * (int)sizeof(int16_t));
        slot->stageRead = 0;
        slot->stageWrite = 0;
        slot->stageCount = 0;
        slot->decoderEof = false;
#endif
        slot->streamReady = true;
    }
    alInstUnlock(slot);

#ifdef PLATFORM_VITA
    if (slot->streaming) {
        const char* requested = isStream ? streamPath : (sound != nullptr ? sound->file : nullptr);
        vitaAudioLog("play_started", requested, slot->music ? "music" : "sfx");
    }
#endif

    return slot->instanceId;
}

static void maStopSound(AudioSystem* audio, int32_t soundOrInstance) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    if (isSoundInstanceId(soundOrInstance)) {
        // Stop specific instance
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) releaseInstance(inst);
    } else {
        // Stop all instances of this sound resource
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                releaseInstance(inst);
            }
        }
    }
}

static void maStopAll(AudioSystem* audio) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;
#ifdef PLATFORM_VITA
    extern void PizzaVita_logLine(const char* message);
    PizzaVita_logLine("AUDIO=stop_all_begin");
#endif

    repeat(MAX_SOUND_INSTANCES, i) {
        releaseInstance(&ma->instances[i]);
    }
#ifdef PLATFORM_VITA
    PizzaVita_logLine("AUDIO=stop_all_end");
#endif
}

static bool maIsPlaying(AudioSystem* audio, int32_t soundOrInstance) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    if (isSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst == nullptr)
            return false;

        // Streaming sources can flip to AL_STOPPED for a frame during underrun, so trust the active flag instead (cleared by maUpdate when fully drained).
        if (inst->streaming)
            return inst->active;

        return alSourceIsPlaying(inst->alSource);
    } else {
        // Check if any instance of this sound resource is playing
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (!inst->active || inst->soundIndex != soundOrInstance) continue;
            if (inst->streaming) return true;
            if (alSourceIsPlaying(inst->alSource)) return true;
        }
        return false;
    }
}

static void maPauseSound(AudioSystem* audio, int32_t soundOrInstance) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    if (isSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            alSourcePause(inst->alSource);
            inst->pausedByGame = true;
        }
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                alSourcePause(inst->alSource);
                inst->pausedByGame = true;
            }
        }
    }
}

static void maResumeSound(AudioSystem* audio, int32_t soundOrInstance) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    if (isSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            inst->pausedByGame = false;
            alSourcePlay(inst->alSource);
        }
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                inst->pausedByGame = false;
                alSourcePlay(inst->alSource);
            }
        }
    }
}

static void maPauseAll(AudioSystem* audio) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active && alSourceIsPlaying(inst->alSource)) {
            inst->pausedByGame = true;
            alSourcePause(inst->alSource);
        }
    }
}

static void maResumeAll(AudioSystem* audio) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active && !inst->pausedByDisabled && !inst->pausedByTransition) {
            inst->pausedByGame = false;
            alSourcePlay(inst->alSource);
        }
    }
}

static void alSuspend(AudioSystem* audio) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;
#ifdef PLATFORM_VITA
    ma->streamThreadPaused = true;
#endif

    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active && alSourceIsPlaying(inst->alSource)) {
            alInstLock(inst);
            alSourcePause(inst->alSource);
            alInstUnlock(inst);
        }
    }
}

static void alResume(AudioSystem* audio) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (!inst->active) continue;
        if (inst->pausedByGame || inst->pausedByDisabled || inst->pausedByTransition) continue;
        alInstLock(inst);
        ALint state = 0;
        alGetSourcei(inst->alSource, AL_SOURCE_STATE, &state);
        if (state == AL_PAUSED) {
            alSourcePlay(inst->alSource);
        }
        alInstUnlock(inst);
    }
#ifdef PLATFORM_VITA
    ma->streamThreadPaused = false;
#endif
}

static void maSetSoundGain(AudioSystem* audio, int32_t soundOrInstance, float gain, uint32_t timeMs) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    if (isSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            if (timeMs == 0) {
                inst->currentGain = gain;
                inst->targetGain = gain;
                inst->fadeTimeRemaining = 0.0f;
                alSourcef(inst->alSource, AL_GAIN, gain * instanceCategoryGain(ma, inst));
            } else {
                inst->startGain = inst->currentGain;
                inst->targetGain = gain;
                inst->fadeTotalTime = (float) timeMs / 1000.0f;
                inst->fadeTimeRemaining = inst->fadeTotalTime;
            }
        }
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                if (timeMs == 0) {
                    inst->currentGain = gain;
                    inst->targetGain = gain;
                    inst->fadeTimeRemaining = 0.0f;
                    alSourcef(inst->alSource, AL_GAIN, gain * instanceCategoryGain(ma, inst));
                } else {
                    inst->startGain = inst->currentGain;
                    inst->targetGain = gain;
                    inst->fadeTotalTime = (float) timeMs / 1000.0f;
                    inst->fadeTimeRemaining = inst->fadeTotalTime;
                }
            }
        }
    }
}

static float maGetSoundGain(AudioSystem* audio, int32_t soundOrInstance) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    if (isSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) return inst->currentGain;
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                return inst->currentGain;
            }
        }
    }
    return 0.0f;
}

static void maSetSoundPitch(AudioSystem* audio, int32_t soundOrInstance, float pitch) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    if (isSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            alSourcef(inst->alSource, AL_PITCH, pitch);
        }
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                alSourcef(inst->alSource, AL_PITCH, pitch);
            }
        }
    }
}

static float maGetSoundPitch(AudioSystem* audio, int32_t soundOrInstance) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    float pitch = 1.0f;
    if (isSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) alGetSourcef(inst->alSource, AL_PITCH, &pitch);
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                alGetSourcef(inst->alSource, AL_PITCH, &pitch);
            }
        }
    }
    return pitch;
}

// For streaming instances AL_SEC_OFFSET resets per buffer in the queue, so we combine the dequeued-sample tally with the offset into the currently-playing buffer to report a position over the whole track.
static float streamCursorSeconds(SoundInstance* inst) {
    if (0 >= inst->streamSampleRate)
        return 0.0f;

    alInstLock(inst);
    ALint sampleOffset = 0;
    alGetSourcei(inst->alSource, AL_SAMPLE_OFFSET, &sampleOffset);
    uint64_t total = inst->playedSamples + (uint64_t) sampleOffset;
    int sr = inst->streamSampleRate;
    alInstUnlock(inst);
    return sr > 0 ? (float) total / (float) sr : 0.0f;
}

static float maGetTrackPosition(AudioSystem* audio, int32_t soundOrInstance) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    if (isSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            if (inst->streaming) return streamCursorSeconds(inst);
            float cursor;
            alGetSourcef(inst->alSource, AL_SEC_OFFSET, &cursor);
            return cursor;
        }
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                if (inst->streaming) return streamCursorSeconds(inst);
                float cursor;
                alGetSourcef(inst->alSource, AL_SEC_OFFSET, &cursor);
                return cursor;
            }
        }
    }
    return 0.0f;
}

static void seekInstancePosition(SoundInstance* inst, float positionSeconds) {
    if (inst == nullptr || !inst->active) return;
    if (positionSeconds < 0.0f) positionSeconds = 0.0f;
    if (!inst->streaming) {
        alSourcef(inst->alSource, AL_SEC_OFFSET, positionSeconds);
        while (alGetError() != AL_NO_ERROR) {}
        return;
    }
    if (inst->streamSampleRate <= 0) return;
    alInstLock(inst);
    if (!inst->active || !inst->streaming) {
        alInstUnlock(inst);
        return;
    }
    if (inst->streamLengthSeconds > 0.0f && positionSeconds >= inst->streamLengthSeconds) {
        positionSeconds = inst->loop ? fmodf(positionSeconds, inst->streamLengthSeconds) : inst->streamLengthSeconds;
    }
    uint32_t targetSample = (uint32_t)(positionSeconds * (float)inst->streamSampleRate);

    alSourceStop(inst->alSource);
    ALint queued = 0;
    alGetSourcei(inst->alSource, AL_BUFFERS_QUEUED, &queued);
    repeat(queued, q) {
        ALuint b = 0;
        alSourceUnqueueBuffers(inst->alSource, 1, &b);
    }

    if (inst->vorbis != nullptr) {
        stb_vorbis* v = (stb_vorbis*)inst->vorbis;
        if (!stb_vorbis_seek(v, targetSample)) {
            stb_vorbis_seek_start(v);
            targetSample = 0;
        }
    } else if (inst->wavFile != nullptr) {
        uint32_t frameBytes = (uint32_t)(inst->streamChannels * (int)sizeof(int16_t));
        uint32_t byteOff = targetSample * frameBytes;
        if (byteOff >= inst->wavDataSize) {
            byteOff = (inst->loop && inst->wavDataSize > 0) ? (byteOff % inst->wavDataSize) : 0;
            targetSample = frameBytes > 0 ? byteOff / frameBytes : 0;
        }
        inst->wavReadPos = byteOff;
        fseek(inst->wavFile, (long)(inst->wavDataStart + byteOff), SEEK_SET);
    }

    inst->playedSamples = targetSample;
    inst->streamEnded = false;
#ifdef PLATFORM_VITA
    inst->stageRead = 0;
    inst->stageWrite = 0;
    inst->stageCount = 0;
    inst->decoderEof = false;
#endif
    int primed = 0;
    const int initialBuffers = 2;
    for (int i = 0; i < initialBuffers && i < AL_STREAM_BUFFER_COUNT; ++i) {
        if (!streamFillBuffer(inst, inst->streamBuffers[i])) break;
        alSourceQueueBuffers(inst->alSource, 1, &inst->streamBuffers[i]);
        primed++;
    }
    inst->streamPrimedCount = primed;
    if (primed > 0 && !inst->pausedByGame && !inst->pausedByDisabled && !inst->pausedByTransition) {
        alSourcePlay(inst->alSource);
    }
    while (alGetError() != AL_NO_ERROR) {}
    alInstUnlock(inst);
}

static void maSetTrackPosition(AudioSystem* audio, int32_t soundOrInstance, float positionSeconds) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    if (isSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            seekInstancePosition(inst, positionSeconds);
        }
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                seekInstancePosition(inst, positionSeconds);
            }
        }
    }
}

// Total length of a loaded sound. Works on both SOND index and active instance ids.
static float maGetSoundLength(AudioSystem* audio, int32_t soundOrInstance) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    SoundInstance* match = nullptr;
    if (isSoundInstanceId(soundOrInstance)) {
        match = findInstanceById(ma, soundOrInstance);
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                match = inst;
                break;
            }
        }
    }
    if (match != nullptr) {
        if (match->streaming) return match->streamLengthSeconds;
        float seconds = 0.0f;
        alGetSourceLengthSec(match->alBuffer, &seconds);
        return seconds;
    }

    // No active instance: GMS audio_sound_length(soundIndex) must still return the asset's duration.
    if (soundOrInstance >= SOUND_INSTANCE_ID_BASE || soundOrInstance >= AUDIO_STREAM_INDEX_BASE)
        return 0.0f;

    DataWin* dw = ma->base.audioGroups[0];
    if (dw == nullptr || 0 > soundOrInstance || (uint32_t) soundOrInstance >= dw->sond.count)
        return 0.0f;

    Sound* sound = &dw->sond.sounds[soundOrInstance];

    bool isRegular = (sound->flags & AUDIO_ENTRY_FLAG_REGULAR) == AUDIO_ENTRY_FLAG_REGULAR;
    bool isEmbedded = (sound->flags & AUDIO_ENTRY_FLAG_IS_EMBEDDED) != 0;
    bool isCompressed = (sound->flags & AUDIO_ENTRY_FLAG_IS_COMPRESSED) != 0;
    bool inAudo = !isRegular || isEmbedded || isCompressed;
    if (inAudo) {
        if (0 > sound->audioFile || (uint32_t) sound->audioFile >= ma->base.audioGroups[sound->audioGroup]->audo.count) return 0.0f;
        DataWin* audioDw = ma->base.audioGroups[sound->audioGroup];
        AudioEntry* entry = &audioDw->audo.entries[sound->audioFile];
        uint8_t* transientData = nullptr;
        const uint8_t* audioData = entry->data;
        if (audioData == nullptr && entry->dataSize > 64U * 1024U && audioDw->lazyLoadFilePath != nullptr) {
            FILE* of = fopen(audioDw->lazyLoadFilePath, "rb");
            if (of != nullptr) {
                uint8_t magic[4] = {0};
                fseek(of, (long)(audioDw->lazyLoadBaseOffset + entry->dataOffset), SEEK_SET);
                if (fread(magic, 1, 4, of) == 4 && memcmp(magic, "OggS", 4) == 0) {
                    fseek(of, (long)(audioDw->lazyLoadBaseOffset + entry->dataOffset), SEEK_SET);
                    int err = 0;
                    stb_vorbis* v = stb_vorbis_open_file_section(of, 1, &err, nullptr, (unsigned int)entry->dataSize);
                    if (v != nullptr) {
                        float seconds = stb_vorbis_stream_length_in_seconds(v);
                        stb_vorbis_close(v);
                        return seconds;
                    }
                    return 0.0f;
                }
                fclose(of);
            }
        }
        if (audioData == nullptr && entry->dataSize > 0 && audioDw->lazyLoadFile != nullptr) {
            transientData = (uint8_t*)safeMalloc(entry->dataSize);
            long previous = ftell(audioDw->lazyLoadFile);
            fseek(audioDw->lazyLoadFile, (long)(audioDw->lazyLoadBaseOffset + entry->dataOffset), SEEK_SET);
            size_t got = fread(transientData, 1, entry->dataSize, audioDw->lazyLoadFile);
            fseek(audioDw->lazyLoadFile, previous, SEEK_SET);
            if (got != entry->dataSize) { free(transientData); return 0.0f; }
            audioData = transientData;
        }
        if (audioData == nullptr) return 0.0f;

        float seconds = 0.0f;
        if (entry->dataSize >= 4 && memcmp(audioData, "OggS", 4) == 0) {
            int err = 0;
            stb_vorbis* v = stb_vorbis_open_memory(audioData, (int)entry->dataSize, &err, nullptr);
            if (v != nullptr) {
                seconds = stb_vorbis_stream_length_in_seconds(v);
                stb_vorbis_close(v);
            }
        } else {
            WAVFile wav = WAV_ParseFileDataViewSized((uint8_t*)audioData, entry->dataSize);
            if (wav.header.byte_rate > 0) seconds = (float)wav.header.data_size / (float)wav.header.byte_rate;
        }
        free(transientData);
        return seconds;
    }

    char* path = resolveExternalPath(ma, sound);
    if (path == nullptr) return 0.0f;
    int err = 0;
    stb_vorbis* v = openVorbisFileOrPak(path, &err);
    free(path);
    if (v == nullptr) return 0.0f;
    float seconds = stb_vorbis_stream_length_in_seconds(v);
    stb_vorbis_close(v);
    return seconds;
}

static void maSetMasterGainForListener(AudioSystem* audio, float gain, int32_t id) {
    (void)audio;
    (void)id;
    alListenerf(AL_GAIN, gain);
}

static void maSetMasterGain(AudioSystem* audio, float gain) {
    (void)audio;
    alListenerf(AL_GAIN, gain);
}

static void maSetChannelCount(MAYBE_UNUSED AudioSystem* audio, MAYBE_UNUSED int32_t count) {
    // miniaudio handles channel management internally, this is a no-op
}

static void maGroupLoad(AudioSystem* audio, int32_t groupIndex) {
    if (groupIndex > 0) {
        int sz = snprintf(nullptr, 0, "audiogroup%d.dat", groupIndex);
        char *buf = (char *)safeMalloc(sz + 1);
        snprintf(buf, sz + 1, "audiogroup%d.dat", groupIndex);

        // The original runner does not care if the file doesn't exist (this may happen if someone uses "audio_group_load" on a non-existent group)
        FileSystem* fileSystem = ((AlAudioSystem*)audio)->fileSystem;
        char* resolvedPath = fileSystem->vtable->resolvePath(fileSystem, buf);
        bool existsLoose = (resolvedPath != nullptr && fileSystem->vtable->fileExists(fileSystem, resolvedPath));
        bool existsInPak = !existsLoose && (PakVfs_exists(buf) || (resolvedPath != nullptr && PakVfs_findAnyPath(resolvedPath, nullptr, nullptr, nullptr)));
        if (!existsLoose && !existsInPak) {
            fprintf(stderr, "Audio: Wanted to load Audio Group %d, but Audio Group %d does not exist!\n", groupIndex, groupIndex);
            free(resolvedPath);
            free(buf);
            return;
        }

        DataWinParserOptions options = {0};
        options.parseAudo = true;
        options.lazyLoadAudio = true;
        const char* parsePath = existsLoose ? resolvedPath : buf;
        DataWin *audioGroup = DataWin_parse(parsePath, options);
        arrput(audio->audioGroups, audioGroup);
        free(resolvedPath);
        free(buf);
    }
}

static bool maGroupIsLoaded(MAYBE_UNUSED AudioSystem* audio, MAYBE_UNUSED int32_t groupIndex) {
    return (arrlen(audio->audioGroups) > groupIndex);
}

// ===[ Audio Streams ]===

static int32_t maCreateStream(AudioSystem* audio, const char* filename) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    // Find a free stream slot
    int32_t freeSlot = -1;
    repeat(MAX_AUDIO_STREAMS, i) {
        if (!ma->streams[i].active) {
            freeSlot = (int32_t) i;
            break;
        }
    }

    if (0 > freeSlot) {
        fprintf(stderr, "Audio: No free stream slots for '%s'\n", filename);
        return -1;
    }

    char* resolved = ma->fileSystem->vtable->resolvePath(ma->fileSystem, filename);
    if (resolved == nullptr || !ma->fileSystem->vtable->fileExists(ma->fileSystem, resolved)) {
        free(resolved);
        resolved = resolveSharedMusicPath(ma->fileSystem, filename);
    }
    if (resolved == nullptr) {
#ifdef PLATFORM_VITA
        vitaAudioLog("resolve_failed", filename, nullptr);
#endif
        fprintf(stderr, "Audio: Could not resolve path for stream '%s'\n", filename);
        return -1;
    }

    ma->streams[freeSlot].active = true;
    ma->streams[freeSlot].filePath = resolved;

    int32_t streamIndex = AUDIO_STREAM_INDEX_BASE + freeSlot;
#ifdef PLATFORM_VITA
    vitaAudioLog("resolved", filename, resolved);
#endif
    fprintf(stderr, "Audio: Created stream %d for '%s' -> '%s'\n", streamIndex, filename, resolved);
    return streamIndex;
}

static bool maDestroyStream(AudioSystem* audio, int32_t streamIndex) {
    AlAudioSystem* ma = (AlAudioSystem*) audio;

    int32_t slotIndex = streamIndex - AUDIO_STREAM_INDEX_BASE;
    if (0 > slotIndex || slotIndex >= MAX_AUDIO_STREAMS) {
        fprintf(stderr, "Audio: Invalid stream index %d for destroy\n", streamIndex);
        return false;
    }

    AudioStreamEntry* entry = &ma->streams[slotIndex];
    if (!entry->active) return false;

    // Stop all sound instances that were playing this stream
    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active && inst->soundIndex == streamIndex) {
            releaseInstance(inst);
        }
    }

    free(entry->filePath);
    entry->filePath = nullptr;
    entry->active = false;
    fprintf(stderr, "Audio: Destroyed stream %d\n", streamIndex);
    return true;
}

// ===[ Vtable ]===

static AudioSystemVtable AlAudioSystemVtable;

// ===[ Lifecycle ]===

AlAudioSystem* AlAudioSystem_create(void) {
    AlAudioSystem* ma = (AlAudioSystem *)safeCalloc(1, sizeof(AlAudioSystem));
    AlAudioSystemVtable.init = maInit;
    AlAudioSystemVtable.destroy = maDestroy;
    AlAudioSystemVtable.update = maUpdate;
    AlAudioSystemVtable.playSound = maPlaySound;
    AlAudioSystemVtable.stopSound = maStopSound;
    AlAudioSystemVtable.stopAll = maStopAll;
    AlAudioSystemVtable.isPlaying = maIsPlaying;
    AlAudioSystemVtable.pauseSound = maPauseSound;
    AlAudioSystemVtable.resumeSound = maResumeSound;
    AlAudioSystemVtable.pauseAll = maPauseAll;
    AlAudioSystemVtable.resumeAll = maResumeAll;
    AlAudioSystemVtable.suspend = alSuspend;
    AlAudioSystemVtable.resume = alResume;
    AlAudioSystemVtable.setSoundGain = maSetSoundGain;
    AlAudioSystemVtable.getSoundGain = maGetSoundGain;
    AlAudioSystemVtable.setSoundPitch = maSetSoundPitch;
    AlAudioSystemVtable.getSoundPitch = maGetSoundPitch;
    AlAudioSystemVtable.getTrackPosition = maGetTrackPosition;
    AlAudioSystemVtable.setTrackPosition = maSetTrackPosition;
    AlAudioSystemVtable.getSoundLength = maGetSoundLength;
    AlAudioSystemVtable.setMasterGain = maSetMasterGain;
    AlAudioSystemVtable.setMasterGainForListener = maSetMasterGainForListener;
    AlAudioSystemVtable.setChannelCount = maSetChannelCount;
    AlAudioSystemVtable.groupLoad = maGroupLoad;
    AlAudioSystemVtable.groupIsLoaded = maGroupIsLoaded;
    AlAudioSystemVtable.createStream = maCreateStream;
    AlAudioSystemVtable.destroyStream = maDestroyStream;
    ma->base.vtable = &AlAudioSystemVtable;
    return ma;
}

void AlAudioSystem_setCategoryGains(AlAudioSystem* ma, float musicGain, float sfxGain) {
    if (ma == nullptr) return;
    ma->musicGain = musicGain;
    ma->sfxGain = sfxGain;
    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active) alSourcef(inst->alSource, AL_GAIN, inst->currentGain * instanceCategoryGain(ma, inst));
    }
}

#if defined(PIZZA_DEMO_2021)
uint32_t AlAudioSystem_preloadCoreSfx(AlAudioSystem* ma) {
    if (ma == nullptr || arrlen(ma->base.audioGroups) <= 0) return 0;
    DataWin* dw = ma->base.audioGroups[0];
    if (dw == nullptr || dw->lazyLoadFile == nullptr) return 0;

    static const char* const kCoreSfx[] = {
        /* Core movement & mach */
        "sfx_jump",
        "sfx_step",
        "sfx_mach1",
        "sfx_mach2",
        "sfx_mach3",
        "sfx_mach4",
        "sfx_machroll",
        "sfx_machslide",
        "sfx_machslideboost",
        "sfx_machpunch",
        "sfx_rollgetup",
        "sfx_suplexdash",
        "sfx_superjumpprep",
        "sfx_superjumphold",
        "sfx_superjumprelease",
        "sfx_groundpound",
        "sfx_bumpwall",
        "sfx_taunt",
        "sfx_parry",
        "sfx_woosh",
        "sfx_breakdance",
        /* Destruction, combat & hazards */
        "sfx_break",
        "sfx_breakblock1",
        "sfx_breakblock2",
        "sfx_breakmetal",
        "sfx_explosion",
        "sfx_hitenemy",
        "sfx_killenemy",
        "sfx_killingblow",
        "sfx_stompenemy",
        "sfx_punch",
        "sfx_enemyprojectile",
        "sfx_pephurt",
        "sfx_hurt1",
        "sfx_hurt2",
        "sfx_hurt3",
        "sfx_tumble1",
        "sfx_tumble2",
        "sfx_tumble4",
        /* Collectibles, doors & HUD */
        "sfx_collecttopping",
        "sfx_collecttoppin",
        "sfx_collectpizza",
        "sfx_collectgiantpizza",
        "sfx_pizzacoin",
        "sfx_comboend",
        "sfx_door",
    };

    uint32_t preloaded = 0;
    for (size_t k = 0; k < sizeof(kCoreSfx) / sizeof(kCoreSfx[0]); ++k) {
        int32_t soundIndex = -1;
        for (uint32_t i = 0; i < dw->sond.count; ++i) {
            if (dw->sond.sounds[i].name != nullptr &&
                strcmp(dw->sond.sounds[i].name, kCoreSfx[k]) == 0) {
                soundIndex = (int32_t)i;
                break;
            }
        }
        if (soundIndex < 0) continue;
        if (findCachedSfxBuffer(ma, soundIndex) != 0) continue;

        Sound* sound = &dw->sond.sounds[soundIndex];
        if (sound->audioGroup != 0 || sound->audioFile < 0 ||
            (uint32_t)sound->audioFile >= dw->audo.count) continue;
        AudioEntry* entry = &dw->audo.entries[sound->audioFile];
        if (entry->dataSize == 0 || entry->dataSize > 1024U * 1024U) continue;

        uint8_t* raw = (uint8_t*)safeMalloc(entry->dataSize);
        long prev = ftell(dw->lazyLoadFile);
        fseek(dw->lazyLoadFile, (long)(dw->lazyLoadBaseOffset + entry->dataOffset), SEEK_SET);
        size_t got = fread(raw, 1, entry->dataSize, dw->lazyLoadFile);
        fseek(dw->lazyLoadFile, prev, SEEK_SET);
        if (got != entry->dataSize) {
            free(raw);
            continue;
        }

        WAVFile wav = WAV_ParseFileDataViewSized(raw, entry->dataSize);
        if (wav.data != nullptr && wav.data_length > 0 && wav.header.sample_rate > 0) {
            ALenum format;
            if (wav.header.number_of_channels == 1)
                format = wav.header.bits_per_sample == 8 ? AL_FORMAT_MONO8 : AL_FORMAT_MONO16;
            else
                format = wav.header.bits_per_sample == 8 ? AL_FORMAT_STEREO8 : AL_FORMAT_STEREO16;
            ALuint buf = 0;
            while (alGetError() != AL_NO_ERROR) {}
            alGenBuffers(1, &buf);
            if (buf != 0 && alGetError() == AL_NO_ERROR) {
                alBufferData(buf, format, wav.data, wav.data_length, wav.header.sample_rate);
                if (alGetError() == AL_NO_ERROR && cacheSfxBuffer(ma, soundIndex, buf)) {
                    preloaded++;
                } else {
                    alDeleteBuffers(1, &buf);
                }
            }
        }
        free(raw);
    }
    return preloaded;
}
#endif
