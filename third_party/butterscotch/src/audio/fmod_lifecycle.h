#ifndef _BS_FMOD_LIFECYCLE_H_
#define _BS_FMOD_LIFECYCLE_H_

#include <stdbool.h>

typedef struct {
    bool active;
    bool everStarted;
    bool playing;
    bool releaseRequested;
} FmodLifecycle;

static inline FmodLifecycle FmodLifecycle_created(bool startsPlaying) {
    FmodLifecycle state = {true, startsPlaying, startsPlaying, false};
    return state;
}

static inline void FmodLifecycle_play(FmodLifecycle* state) {
    state->everStarted = true;
    state->playing = true;
}

static inline bool FmodLifecycle_isFirstStart(const FmodLifecycle* state) {
    return state != NULL && state->active && !state->everStarted;
}

static inline void FmodLifecycle_finished(FmodLifecycle* state) {
    state->playing = false;
}

static inline void FmodLifecycle_release(FmodLifecycle* state) {
    state->releaseRequested = true;
}

static inline bool FmodLifecycle_shouldDestroy(const FmodLifecycle* state) {
    return state->active && state->releaseRequested && !state->playing;
}

static inline bool FmodLifecycle_shouldRestartBackend(const FmodLifecycle* state,
                                                      bool backendPlaying) {
    return state != NULL && state->active && state->everStarted &&
           !state->playing && !backendPlaying;
}

#endif
