#ifndef FMOD_RETRY_POLICY_H
#define FMOD_RETRY_POLICY_H
#include <stdbool.h>
#include <stdint.h>
/* A failed upload must not trigger disk reads on every gameplay frame.
 * Use wall time so slow frames do not lengthen the recovery interval. */
#define FMOD_UPLOAD_RETRY_US 2000000ULL
static inline bool FmodRetry_shouldWait(uint64_t now, uint64_t retryAt) {
    return now < retryAt;
}
#endif
