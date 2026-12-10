#ifndef WOLFFS_ROOM_INTRO_H
#define WOLFFS_ROOM_INTRO_H

#include "renderer.h"

// Plays the authentic Wolff's Room startup intro (falling 3-layer pixel logo +
// 8-bit chiptune fall/hit SFX + credit fade-in + 24-frame shine sweep + fade-out)
// directly on VitaGL + OpenAL, freeing all temporary textures/buffers on exit.
void WolffsRoomIntro_play(Renderer *renderer);

#endif /* WOLFFS_ROOM_INTRO_H */
