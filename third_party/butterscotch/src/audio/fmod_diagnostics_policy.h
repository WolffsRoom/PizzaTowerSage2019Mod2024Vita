#ifndef _BS_FMOD_DIAGNOSTICS_POLICY_H_
#define _BS_FMOD_DIAGNOSTICS_POLICY_H_

typedef enum FmodDiagnostic {
    FMOD_DIAGNOSTIC_NO_INSTANCE_SLOT,
    FMOD_DIAGNOSTIC_OPENAL_BUFFER_CREATE,
    FMOD_DIAGNOSTIC_OPENAL_BUFFER_UPLOAD
} FmodDiagnostic;

static inline const char* FmodDiagnosticsPolicy_name(FmodDiagnostic diagnostic) {
    switch (diagnostic) {
        case FMOD_DIAGNOSTIC_NO_INSTANCE_SLOT: return "no_free_instance_slots";
        case FMOD_DIAGNOSTIC_OPENAL_BUFFER_CREATE: return "openal_buffer_create_failed";
        case FMOD_DIAGNOSTIC_OPENAL_BUFFER_UPLOAD: return "openal_buffer_upload_failed";
        default: return "unknown_audio_failure";
    }
}

#endif
