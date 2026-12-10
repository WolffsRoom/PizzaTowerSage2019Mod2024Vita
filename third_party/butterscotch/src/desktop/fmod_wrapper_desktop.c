#include "audio/fmod_wrapper.h"

/*
 * Pizza Tower's FMOD compatibility layer currently targets the Vita OpenAL
 * backend. Keep the desktop runner available for graphics, VM and softlock
 * testing while the equivalent miniaudio bridge is developed.
 */
void FMODWrapper_registerBuiltins(VMContext* ctx) {
    (void)ctx;
}
