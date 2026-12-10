#ifndef _BS_AL_AUDIO_SYSTEM_H_
#define _BS_AL_AUDIO_SYSTEM_H_

#include "common.h"
#include "audio_system.h"
#ifdef __APPLE__
#include <OpenAL/al.h>
#include <OpenAL/alc.h>
#else
#include <AL/al.h>
#include <AL/alc.h>
#endif
#ifdef PLATFORM_VITA
#include <psp2/kernel/threadmgr.h>
#endif

#define MAX_SOUND_INSTANCES 128
#define SOUND_INSTANCE_ID_BASE 100000
#define MAX_AUDIO_STREAMS 32
#define MAX_SFX_BUFFER_CACHE 128
// This is the index space that the native runner uses
#define AUDIO_STREAM_INDEX_BASE 300000

// Keep roughly one second of music queued. Room/texture transitions on Vita can
// block the main thread for hundreds of milliseconds, and the former ~370 ms
// queue produced audible underruns during those stalls.
#define AL_STREAM_BUFFER_COUNT 24
#define AL_STREAM_BUFFER_SAMPLES 2048
#ifdef PLATFORM_VITA
#define AL_STREAM_STAGE_SLOTS 6
#endif

struct stb_vorbis;

typedef struct {
    bool active;
    int32_t soundIndex; // SOND resource that spawned this
    int32_t instanceId; // unique ID returned to GML
    ALuint alSource; // OpenAL source object
    ALuint alBuffer; // OpenAL buffer object (only valid when streaming == false)
    float targetGain;
    float currentGain;
    float fadeTimeRemaining;
    float fadeTotalTime;
    float startGain;
    int32_t priority;
    bool music;
    bool sharedBuffer;
    bool pausedByDisabled;
    bool pausedByTransition;
    bool pausedByGame;

    // Streaming state (only valid when streaming == true)
    volatile bool streaming;
    volatile bool streamReady;
    bool loop;
    volatile bool streamEnded; // decoder produced no more samples; waiting for queue to drain
    struct stb_vorbis* vorbis;
    FILE* wavFile;
    uint32_t wavDataStart;
    uint32_t wavDataSize;
    uint32_t wavReadPos;
    ALuint streamBuffers[AL_STREAM_BUFFER_COUNT];
    int streamPrimedCount;
    int streamBufferTarget;
    int16_t* decodeScratch; // sized for AL_STREAM_BUFFER_SAMPLES * streamChannels shorts
    int streamChannels;
    int streamSampleRate;
    ALenum streamFormat;
    float streamLengthSeconds;
    uint64_t playedSamples; // cumulative per-channel samples that have left the queue
#ifdef PLATFORM_VITA
    SceKernelLwMutexWork streamLock;
    bool streamLockCreated;
    int16_t* stagePcm[AL_STREAM_STAGE_SLOTS];
    uint32_t stageBytes[AL_STREAM_STAGE_SLOTS];
    uint32_t stageCapacityBytes;
    int stageRead;
    int stageWrite;
    volatile int stageCount;
    volatile bool decoderEof;
#endif
} SoundInstance;

typedef struct {
    bool active;
    char* filePath; // resolved file path (owned, freed on destroy)
} AudioStreamEntry;

typedef struct {
    bool active;
    int32_t soundIndex;
    ALuint buffer;
} SfxBufferCacheEntry;

typedef struct {
    AudioSystem base;
    ALCdevice* alDevice;
    ALCcontext* alContext;
    SoundInstance instances[MAX_SOUND_INSTANCES];
    int32_t nextInstanceCounter;
    FileSystem* fileSystem;
    AudioStreamEntry streams[MAX_AUDIO_STREAMS];
    SfxBufferCacheEntry sfxBufferCache[MAX_SFX_BUFFER_CACHE];
    float musicGain;
    float sfxGain;
#ifdef PLATFORM_VITA
    SceUID streamThreadId;
    volatile bool streamThreadStop;
    volatile bool streamThreadPaused;
#endif
} AlAudioSystem;

AlAudioSystem* AlAudioSystem_create(void);
void AlAudioSystem_setCategoryGains(AlAudioSystem* audio, float musicGain, float sfxGain);
#if defined(PIZZA_DEMO_2021)
uint32_t AlAudioSystem_preloadCoreSfx(AlAudioSystem* audio);
#endif

#endif /* _BS_AL_AUDIO_SYSTEM_H_ */
