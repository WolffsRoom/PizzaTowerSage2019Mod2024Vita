#include "wolffs_room_intro.h"
#include "vita_gl_quad.h"

#include <AL/al.h>
#include <math.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vitaGL.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static GLuint wri_load_tex(const char *path) {
    return (GLuint)VitaGlQuad_loadPng(path, NULL, NULL, false, GL_NEAREST,
                                      GL_CLAMP_TO_EDGE);
}

static uint16_t wri_rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t wri_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static ALuint wri_load_wav(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 44) {
        fclose(f);
        return 0;
    }
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return 0;
    }
    if ((long)fread(buf, 1, (size_t)sz, f) != sz) {
        free(buf);
        fclose(f);
        return 0;
    }
    fclose(f);

    if (memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) {
        free(buf);
        return 0;
    }

    uint16_t channels = 0, bits = 0;
    uint32_t sampleRate = 0;
    const uint8_t *pcm = NULL;
    uint32_t pcmSize = 0;

    size_t pos = 12;
    while (pos + 8 <= (size_t)sz) {
        uint32_t chunkSize = wri_rd32(buf + pos + 4);
        if (pos + 8 + chunkSize > (size_t)sz) break;
        if (memcmp(buf + pos, "fmt ", 4) == 0 && chunkSize >= 16) {
            channels = wri_rd16(buf + pos + 10);
            sampleRate = wri_rd32(buf + pos + 12);
            bits = wri_rd16(buf + pos + 22);
        } else if (memcmp(buf + pos, "data", 4) == 0) {
            pcm = buf + pos + 8;
            pcmSize = chunkSize;
        }
        pos += 8 + chunkSize + (chunkSize & 1U);
    }

    ALuint alBuf = 0;
    if (pcm && pcmSize > 0 && sampleRate > 0) {
        ALenum fmt = 0;
        if (channels == 1 && bits == 16) fmt = AL_FORMAT_MONO16;
        else if (channels == 2 && bits == 16) fmt = AL_FORMAT_STEREO16;
        else if (channels == 1 && bits == 8) fmt = AL_FORMAT_MONO8;
        else if (channels == 2 && bits == 8) fmt = AL_FORMAT_STEREO8;
        if (fmt != 0) {
            alGenBuffers(1, &alBuf);
            if (alBuf != 0) {
                alBufferData(alBuf, fmt, pcm, (ALsizei)pcmSize, (ALsizei)sampleRate);
            }
        }
    }
    free(buf);
    return alBuf;
}

static float wri_clamp01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static float wri_smoothstep(float t) {
    t = wri_clamp01(t);
    return t * t * (3.0f - 2.0f * t);
}

static float wri_falling_y(float t, int layer) {
    static const float starts[3] = { 0.16f, 1.08f, 2.00f };
    static const float hits[3]   = { 0.86f, 1.78f, 2.70f };
    const float targetY = (544.0f - 54.0f) * 0.5f; // 245.0f
    float start = starts[layer];
    float end = hits[layer];
    if (t < start) return -128.0f;
    if (t <= end) {
        float u = (t - start) / (end - start);
        return -128.0f + (targetY + 128.0f) * u * u * u;
    }
    if (t < end + 0.23f) {
        float q = (t - end) / 0.23f;
        return targetY - 6.0f * sinf((float)M_PI * q) * (1.0f - q);
    }
    return targetY;
}

void WolffsRoomIntro_play(Renderer *renderer) {
    GLuint layers[3];
    layers[0] = wri_load_tex("app0:assets/intro_wolff/layer3.png");
    layers[1] = wri_load_tex("app0:assets/intro_wolff/layer2.png");
    layers[2] = wri_load_tex("app0:assets/intro_wolff/layer1.png");
    GLuint creditTex = wri_load_tex("app0:assets/intro_wolff/credit.png");
    GLuint shineTex  = wri_load_tex("app0:assets/intro_wolff/shine_atlas.png");

    if (!layers[0] && !layers[1] && !layers[2]) {
        if (creditTex) glDeleteTextures(1, &creditTex);
        if (shineTex) glDeleteTextures(1, &shineTex);
        return;
    }

    ALuint sfxFall = wri_load_wav("app0:assets/intro_wolff/logo_fall.wav");
    ALuint sfxHit[3];
    sfxHit[0] = wri_load_wav("app0:assets/intro_wolff/logo_hit3.wav");
    sfxHit[1] = wri_load_wav("app0:assets/intro_wolff/logo_hit2.wav");
    sfxHit[2] = wri_load_wav("app0:assets/intro_wolff/logo_hit1.wav");

    ALuint sources[4] = {0};
    alGenSources(4, sources);
    int nextSrc = 0;

    const float logoX = 283.0f;
    const float targetY = (544.0f - 54.0f) * 0.5f; // 245.0f
    const float creditX = 406.0f;
    const float creditY = targetY - 66.0f;         // 179.0f
    const float creditColor = 102.0f / 255.0f;
    const float creditMaxAlpha = 0.55f;
    const float logoFinish = 3.42f;
    const float holdDuration = 0.85f;
    const float fadeDuration = 0.55f;
    const float totalDuration = logoFinish + holdDuration + fadeDuration;
    static const float starts[3] = { 0.16f, 1.08f, 2.00f };
    static const float hits[3]   = { 0.86f, 1.78f, 2.70f };

    bool fallPlayed[3] = { false, false, false };
    bool hitPlayed[3]  = { false, false, false };

    SceCtrlData prevPad = {0};
    sceCtrlPeekBufferPositive(0, &prevPad, 1);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    uint64_t t0 = sceKernelGetProcessTimeWide();
    bool skipped = false;

    while (!skipped) {
        uint64_t now = sceKernelGetProcessTimeWide();
        float elapsed = (float)((double)(now - t0) / 1000000.0);
        if (elapsed >= totalDuration) break;

        SceCtrlData pad = {0};
        sceCtrlPeekBufferPositive(0, &pad, 1);
        uint32_t newlyPressed = pad.buttons & ~prevPad.buttons;
        prevPad = pad;
        if (elapsed >= 0.35f &&
            (newlyPressed & (SCE_CTRL_CROSS | SCE_CTRL_START)) != 0) {
            skipped = true;
            break;
        }

        // Trigger authentic 8-bit fall & hit SFX
        for (int i = 0; i < 3; ++i) {
            if (elapsed >= starts[i] && !fallPlayed[i]) {
                fallPlayed[i] = true;
                if (sfxFall != 0 && sources[nextSrc] != 0) {
                    ALuint src = sources[nextSrc];
                    nextSrc = (nextSrc + 1) & 3;
                    alSourceStop(src);
                    alSourcei(src, AL_BUFFER, (ALint)sfxFall);
                    alSourcef(src, AL_GAIN, 0.65f);
                    alSourcef(src, AL_PITCH, 1.0f);
                    alSourcePlay(src);
                }
            }
            if (elapsed >= hits[i] && !hitPlayed[i]) {
                hitPlayed[i] = true;
                if (sfxHit[i] != 0 && sources[nextSrc] != 0) {
                    ALuint src = sources[nextSrc];
                    nextSrc = (nextSrc + 1) & 3;
                    alSourceStop(src);
                    alSourcei(src, AL_BUFFER, (ALint)sfxHit[i]);
                    alSourcef(src, AL_GAIN, 0.65f);
                    alSourcef(src, AL_PITCH, 1.0f);
                    alSourcePlay(src);
                }
            }
        }

        float fadeOpacity = 1.0f;
        if (elapsed >= logoFinish + holdDuration) {
            float fadeT = (elapsed - (logoFinish + holdDuration)) / fadeDuration;
            fadeOpacity = 1.0f - wri_clamp01(fadeT);
        }

        float creditAlpha = 0.0f;
        if (elapsed < logoFinish + holdDuration) {
            creditAlpha = creditMaxAlpha * wri_smoothstep((elapsed - 3.02f) / 0.32f);
        } else {
            creditAlpha = creditMaxAlpha * wri_smoothstep(fadeOpacity);
        }

        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glViewport(0, 0, 960, 544);
        VitaGlQuad_begin(renderer, 960, 544);

        // 1. Falling / landed 3-layer pixel-art wordmark (393x54 at 50% scale)
        for (int i = 0; i < 3; ++i) {
            if (!layers[i] || elapsed < starts[i]) continue;
            float y = (elapsed < logoFinish) ? wri_falling_y(elapsed, i) : targetY;
            if (y > -70.0f && fadeOpacity > 0.0f) {
                VitaGlQuad_drawTex(layers[i], logoX, y, 393.0f, 54.0f,
                                   0.0f, 0.0f, 1.0f, 1.0f,
                                   1.0f, 1.0f, 1.0f, fadeOpacity);
            }
        }

        // 2. Port credit label above logo
        if (creditTex && creditAlpha > 0.001f) {
            VitaGlQuad_drawTex(creditTex, creditX, creditY, 147.0f, 21.0f,
                               0.0f, 0.0f, 1.0f, 1.0f,
                               creditColor, creditColor, creditColor, creditAlpha);
        }

        // 3. 24-frame shine sweep across landed logo during hold phase
        if (shineTex && elapsed >= logoFinish && elapsed < logoFinish + holdDuration) {
            float noticeTime = elapsed - logoFinish;
            float progress = (noticeTime - 0.08f) / 0.70f;
            if (progress >= 0.0f && progress < 1.0f) {
                int frame = (int)(progress * 24.0f);
                if (frame < 0) frame = 0;
                if (frame > 23) frame = 23;
                int col = frame % 4;
                int row = frame / 4;
                float u0 = (float)col * 0.25f;
                float u1 = (float)(col + 1) * 0.25f;
                float v0 = (float)row / 6.0f;
                float v1 = (float)(row + 1) / 6.0f;
                VitaGlQuad_drawTex(shineTex, logoX, targetY, 393.0f, 54.0f,
                                   u0, v0, u1, v1,
                                   1.0f, 1.0f, 1.0f, 1.0f);
            }
        }

        VitaGlQuad_end(renderer);
        vglWaitVblankStart(GL_TRUE);
        vglSwapBuffers(GL_FALSE);
    }

    // Present one clean solid black frame before handing back to the cutscene
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    vglWaitVblankStart(GL_TRUE);
    vglSwapBuffers(GL_FALSE);

    // Stop and free all temporary OpenAL resources
    for (int i = 0; i < 4; ++i) {
        if (sources[i] != 0) {
            alSourceStop(sources[i]);
            alSourcei(sources[i], AL_BUFFER, 0);
        }
    }
    alDeleteSources(4, sources);
    if (sfxFall != 0) alDeleteBuffers(1, &sfxFall);
    for (int i = 0; i < 3; ++i) {
        if (sfxHit[i] != 0) alDeleteBuffers(1, &sfxHit[i]);
    }

    // Free all temporary GL textures so 0 bytes remain resident during gameplay
    for (int i = 0; i < 3; ++i) {
        if (layers[i] != 0) glDeleteTextures(1, &layers[i]);
    }
    if (creditTex != 0) glDeleteTextures(1, &creditTex);
    if (shineTex != 0) glDeleteTextures(1, &shineTex);
}
