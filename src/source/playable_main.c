#include <psp2/ctrl.h>
#include <psp2/appmgr.h>
#include <psp2/audioout.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/gxm.h>
#include <psp2/rtc.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vitaGL.h>

#include "data_win.h"
#include "gl_renderer.h"
#include "audio/openal/al_audio_system.h"
#include "overlay_file_system.h"
#include "pak_archive.h"
#include "runner.h"
#include "runner_gamepad.h"
#include "runner_keyboard.h"
#include "runner_mouse.h"
#include "vita_gl_quad.h"
#include "wolffs_room_intro.h"
#include "loading_font_data.h"
#include "pizza_vita_policy.h"
#include "pizza_texture_quality_policy.h"
#include "pizza_vita_gamepad.h"
#include "vm.h"
#include "stb_image.h"
#include "stb_ds.h"
#include "text_utils.h"
#include "vita_frame_pacer.h"
#include "vita_trophies.h"
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"

#define DATA_ROOT "ux0:data/pt19plus/"
#define SAVE_PATH "ux0:data/pt19plus/save/"
#define LOG_PATH  "ux0:data/pt19plus/pt19plus.log"

extern int32_t Butterscotch_getGameRequestedVSync(void);
extern void Pt19Vita_getRenderResolution(int32_t *outW, int32_t *outH);
extern int32_t Pt19Vita_getRequestedFpsLimit(void);
extern void Pt19Vita_setLanguageState(int32_t currentLang, bool ptbrAvailable);
extern int32_t Pt19Vita_consumePendingLanguageRestart(void);
extern volatile const char *g_bsWatchdogCodeName;
extern volatile int32_t g_bsWatchdogObjId;
extern volatile uint32_t g_bsWatchdogPc;

static volatile uint32_t g_wdFrame = 0;
static volatile const char *g_wdPhase = "BOOT";
static volatile const char *g_wdRoomName = "?";
static volatile int g_wdStop = 0;
static DataWin *g_wdDataWin = NULL;
static SceUID g_wdThreadId = -1;

static int pt19_watchdog_thread(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    uint32_t lastFrame = g_wdFrame;
    uint32_t stalledTicks = 0;
    uint32_t reportsForStall = 0;
    while (!g_wdStop) {
        sceKernelDelayThread(500000);
        if (g_wdStop) break;
        const char *phase = (const char *)g_wdPhase;
        if (phase != NULL && strcmp(phase, "WOLFF_INTRO") == 0) {
            lastFrame = g_wdFrame;
            stalledTicks = 0;
            reportsForStall = 0;
            continue;
        }
        uint32_t curFrame = g_wdFrame;
        if (curFrame != lastFrame) {
            lastFrame = curFrame;
            stalledTicks = 0;
            reportsForStall = 0;
            continue;
        }
        stalledTicks++;
        if (stalledTicks >= 6U && (stalledTicks % 6U) == 0U && reportsForStall < 5U) {
            reportsForStall++;
            const char *room = (const char *)g_wdRoomName;
            const char *code = (const char *)g_bsWatchdogCodeName;
            int32_t objId = g_bsWatchdogObjId;
            uint32_t pc = g_bsWatchdogPc;
            const char *objName = "?";
            DataWin *dw = g_wdDataWin;
            if (dw != NULL && objId >= 0 && (uint32_t)objId < dw->objt.count &&
                dw->objt.objects[objId].name != NULL) {
                objName = dw->objt.objects[objId].name;
            }
            char line[384];
            int len = snprintf(line, sizeof(line),
                               "FREEZE_WATCHDOG frame=%u stall_s=%u phase=%s room=%s code=%s obj=%s(%d) pc=0x%X\n",
                               curFrame, stalledTicks / 2U,
                               phase ? phase : "?",
                               room ? room : "?",
                               code ? code : "?",
                               objName, objId, pc);
            if (len > 0) {
                SceUID fd = sceIoOpen(LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
                if (fd >= 0) {
                    sceIoLseek(fd, 0, SCE_SEEK_END);
                    sceIoWrite(fd, line, (unsigned)(len < (int)sizeof(line) ? len : (int)sizeof(line) - 1));
                    sceIoClose(fd);
                }
            }
        }
    }
    return 0;
}

static void pt19_watchdog_start(DataWin *dw) {
    if (g_wdThreadId >= 0) return;
    g_wdDataWin = dw;
    g_wdStop = 0;
    g_wdFrame = 1;
    g_wdThreadId = sceKernelCreateThread("pt19_watchdog", pt19_watchdog_thread,
                                         0xA8, 32 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (g_wdThreadId >= 0) {
        sceKernelStartThread(g_wdThreadId, 0, NULL);
    }
}

static void pt19_watchdog_stop(void) {
    if (g_wdThreadId >= 0) {
        g_wdStop = 1;
        int stat = 0;
        sceKernelWaitThreadEnd(g_wdThreadId, &stat, NULL);
        sceKernelDeleteThread(g_wdThreadId);
        g_wdThreadId = -1;
    }
}

int g_vitaDisplayOffsetX = 0;
int g_vitaDisplayOffsetY = 0;
int g_vitaDisplayZoom = 100;
int g_vitaTouchEnabled = 0;
void VitaBorders_draw(int windowW, int windowH) { (void)windowW; (void)windowH; }

unsigned int sceUserMainThreadStackSize = 4 * 1024 * 1024;

static SceUID probe_log_fd = -1;
static void PizzaVita_flushLog(void) {
    if (probe_log_fd >= 0) {
        sceIoClose(probe_log_fd);
        probe_log_fd = -1;
    }
}
void PizzaVita_logLine(const char *text) {
    char line[1024];
    int length = snprintf(line, sizeof(line), "%s\n", text);
    if (probe_log_fd < 0)
        probe_log_fd = sceIoOpen(LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (probe_log_fd >= 0 && length > 0) {
        sceIoLseek(probe_log_fd, 0, SCE_SEEK_END);
        int written = sceIoWrite(probe_log_fd, line,
                                 (unsigned)(length < (int)sizeof(line) ? length : (int)sizeof(line) - 1));
        if (written < 0) { sceIoClose(probe_log_fd); probe_log_fd = -1; }
    }
    if (text != NULL && (strncmp(text, "GML_LOOP_ABORT", 14) == 0 || strncmp(text, "FREEZE_", 7) == 0)) {
        PizzaVita_flushLog();
    }
}
static void log_line(const char *text) { PizzaVita_logLine(text); }

#define PT19_BUILD_VERSION "v0.34"
#define PT19_LOADING_VERSION "v1.0"
#define LANG_CFG_PATH "ux0:data/pt19plus/lang.cfg"
#define PTBR_PAK_PATH "ux0:data/pt19plus/pt19plus_ptbr.pak"

static VitaGlTex loading_bg_sky = 0;
static VitaGlTex loading_bg_clouds = 0;
static VitaGlTex loading_bg_ground = 0;
static VitaGlTex loading_thinfont = 0;
static VitaGlTex loading_white_tex = 0;
static VitaGlTex loading_frame_textures[3] = {0};
static uint64_t g_loading_start_us = 0;
static uint64_t g_loading_last_draw_us = 0;
static volatile float g_loading_target_ratio = 0.0f;

// Loading screen stays silent on PS Vita so the single hardware BGM audio port
// remains free for OpenAL / FMOD Studio initialization during boot.
static void loading_audio_start(void) {}
static void loading_audio_stop(void) {}

static void loading_screen_init(void) {
    loading_bg_sky = VitaGlQuad_loadPng("app0:assets/loading/bg_sky.png",
                                        NULL, NULL, false, GL_NEAREST, GL_CLAMP_TO_EDGE);
    loading_bg_clouds = VitaGlQuad_loadPng("app0:assets/loading/bg_clouds.png",
                                           NULL, NULL, false, GL_NEAREST, GL_CLAMP_TO_EDGE);
    loading_bg_ground = VitaGlQuad_loadPng("app0:assets/loading/bg_ground.png",
                                           NULL, NULL, false, GL_NEAREST, GL_CLAMP_TO_EDGE);
    loading_thinfont = VitaGlQuad_loadPng("app0:assets/loading/thinfont.png",
                                          NULL, NULL, false, GL_NEAREST, GL_CLAMP_TO_EDGE);
    uint32_t whitePx = 0xFFFFFFFFU;
    GLuint wt = 0;
    glGenTextures(1, &wt);
    glBindTexture(GL_TEXTURE_2D, wt);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &whitePx);
    loading_white_tex = (VitaGlTex)wt;
    char path[96];
    for (int i = 0; i < 3; ++i) {
        snprintf(path, sizeof(path), "app0:assets/loading/frame_%d.png", i);
        loading_frame_textures[i] = VitaGlQuad_loadPng(path, NULL, NULL, false, GL_NEAREST, GL_CLAMP_TO_EDGE);
    }
    g_loading_start_us = sceKernelGetProcessTimeWide();
    g_loading_last_draw_us = 0;
    loading_audio_start();
}

static void loading_screen_shutdown(void) {
    loading_audio_stop();
    VitaGlQuad_deleteTex(&loading_bg_sky);
    VitaGlQuad_deleteTex(&loading_bg_clouds);
    VitaGlQuad_deleteTex(&loading_bg_ground);
    VitaGlQuad_deleteTex(&loading_thinfont);
    VitaGlQuad_deleteTex(&loading_white_tex);
    for (int i = 0; i < 3; ++i) {
        VitaGlQuad_deleteTex(&loading_frame_textures[i]);
    }
}

static float loading_measure_text(const char *s, float scale) {
    float total = 0.0f;
    int32_t len = (int32_t)strlen(s);
    int32_t pos = 0;
    while (pos < len) {
        uint16_t cp = TextUtils_decodeUtf8(s, len, &pos);
        uint16_t base = cp;
        if (cp >= 128) TextUtils_decomposeDiacritic(cp, &base);
        if (base == ' ') {
            total += 14.0f * scale;
        } else if (base < 128) {
            int8_t gi = kLoadingFontAsciiToGlyph[base];
            if (gi >= 0 && gi < LOADING_FONT_GLYPHS) {
                total += ((float)kLoadingFontGlyphW[gi] + 3.0f) * scale;
            }
        }
    }
    return total;
}

static void loading_draw_diacritic(TextDiacritic d, float cx, float topY, float botY, float scale,
                                   float r, float g, float b) {
    if (loading_white_tex == 0 || d == TEXT_DIACRITIC_NONE) return;
    float u = 3.2f * scale;
    if (d == TEXT_DIACRITIC_CIRCUMFLEX) {
        VitaGlQuad_drawTex(loading_white_tex, cx - u * 1.4f, topY - u * 0.6f, u * 1.6f, u * 0.85f, 0,0,1,1, 0,0,0, 0.9f);
        VitaGlQuad_drawTex(loading_white_tex, cx - u * 0.2f, topY - u * 0.6f, u * 1.6f, u * 0.85f, 0,0,1,1, 0,0,0, 0.9f);
        VitaGlQuad_drawTex(loading_white_tex, cx - u * 0.7f, topY - u * 1.3f, u * 1.4f, u * 0.9f, 0,0,1,1, r,g,b, 1.0f);
        VitaGlQuad_drawTex(loading_white_tex, cx - u * 1.3f, topY - u * 0.5f, u * 0.9f, u * 0.7f, 0,0,1,1, r,g,b, 1.0f);
        VitaGlQuad_drawTex(loading_white_tex, cx + u * 0.4f, topY - u * 0.5f, u * 0.9f, u * 0.7f, 0,0,1,1, r,g,b, 1.0f);
    } else if (d == TEXT_DIACRITIC_ACUTE) {
        VitaGlQuad_drawTex(loading_white_tex, cx - u * 0.3f, topY - u * 1.2f, u * 1.2f, u * 0.9f, 0,0,1,1, r,g,b, 1.0f);
    } else if (d == TEXT_DIACRITIC_TILDE) {
        VitaGlQuad_drawTex(loading_white_tex, cx - u * 1.5f, topY - u * 0.9f, u * 3.0f, u * 0.85f, 0,0,1,1, r,g,b, 1.0f);
    } else if (d == TEXT_DIACRITIC_CEDILLA) {
        VitaGlQuad_drawTex(loading_white_tex, cx - u * 0.4f, botY - u * 0.1f, u * 0.9f, u * 1.2f, 0,0,1,1, r,g,b, 1.0f);
    }
}

static void loading_draw_text_col(const char *s, float x, float y, float scale, int align,
                                  float r, float g, float b) {
    if (loading_thinfont == 0 || s == NULL) return;
    float w = loading_measure_text(s, scale);
    if (align == 1) x -= w * 0.5f;
    else if (align == 2) x -= w;
    float cx = x;
    const float invW = 1.0f / (float)LOADING_FONT_ATLAS_W;
    const float invH = 1.0f / (float)LOADING_FONT_ATLAS_H;
    const float cellH = (float)LOADING_FONT_CELL;
    int32_t len = (int32_t)strlen(s);
    int32_t pos = 0;
    while (pos < len) {
        uint16_t cp = TextUtils_decodeUtf8(s, len, &pos);
        uint16_t base = cp;
        TextDiacritic diac = (cp >= 128) ? TextUtils_decomposeDiacritic(cp, &base) : TEXT_DIACRITIC_NONE;
        if (base == ' ') {
            cx += 14.0f * scale;
            continue;
        }
        if (base >= 128) continue;
        int8_t gi = kLoadingFontAsciiToGlyph[base];
        if (gi < 0 || gi >= LOADING_FONT_GLYPHS) continue;
        int col = gi % LOADING_FONT_COLS;
        int row = gi / LOADING_FONT_COLS;
        float gx0 = (float)kLoadingFontGlyphX0[gi];
        float gw = (float)kLoadingFontGlyphW[gi];
        float u0 = ((float)(col * LOADING_FONT_CELL) + gx0) * invW;
        float u1 = ((float)(col * LOADING_FONT_CELL) + gx0 + gw) * invW;
        float v0 = (float)(row * LOADING_FONT_CELL) * invH;
        float v1 = (float)((row + 1) * LOADING_FONT_CELL) * invH;
        float dw = gw * scale;
        float dh = cellH * scale;
        VitaGlQuad_drawTex(loading_thinfont, cx + 3.0f, y + 3.0f, dw, dh,
                           u0, v0, u1, v1, 0.0f, 0.0f, 0.0f, 0.86f);
        VitaGlQuad_drawTex(loading_thinfont, cx, y, dw, dh,
                           u0, v0, u1, v1, r, g, b, 1.0f);
        if (diac != TEXT_DIACRITIC_NONE) {
            loading_draw_diacritic(diac, cx + dw * 0.5f, y + 2.0f * scale, y + dh - 2.0f * scale,
                                   scale, r, g, b);
        }
        cx += (gw + 3.0f) * scale;
    }
}

static void loading_draw_text(const char *s, float x, float y, float scale, int align) {
    loading_draw_text_col(s, x, y, scale, align, 1.0f, 1.0f, 1.0f);
}

static bool pt19_select_language_if_available(void) {
    SceIoStat st;
    if (sceIoGetstat(PTBR_PAK_PATH, &st) < 0) {
        return false; // No PT-BR overlay pak installed -> English directly
    }

    int savedLang = -1; // -1=unset, 0=EN, 1=PT-BR
    SceUID fd = sceIoOpen(LANG_CFG_PATH, SCE_O_RDONLY, 0);
    if (fd >= 0) {
        char buf[32] = {0};
        int n = sceIoRead(fd, buf, sizeof(buf) - 1);
        sceIoClose(fd);
        if (n > 0) {
            if (strncmp(buf, "ptbr", 4) == 0 || strncmp(buf, "PTBR", 4) == 0) savedLang = 1;
            else if (strncmp(buf, "en", 2) == 0 || strncmp(buf, "EN", 2) == 0) savedLang = 0;
        }
    }

    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    sceCtrlPeekBufferPositive(0, &pad, 1);
    bool forceMenu = ((pad.buttons & SCE_CTRL_SELECT) != 0) ||
                     ((pad.buttons & (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER)) ==
                      (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER));
    if (savedLang >= 0 && !forceMenu) {
        return (savedLang == 1);
    }

    int cursor = (savedLang == 1) ? 1 : 0;
    uint32_t prevButtons = pad.buttons;
    while (true) {
        memset(&pad, 0, sizeof(pad));
        sceCtrlPeekBufferPositive(0, &pad, 1);
        uint32_t pressed = pad.buttons & ~prevButtons;
        prevButtons = pad.buttons;

        if (pressed & (SCE_CTRL_UP | SCE_CTRL_DOWN)) {
            cursor ^= 1;
        }
        if (pressed & (SCE_CTRL_CROSS | SCE_CTRL_START)) {
            break;
        }

        uint64_t now = sceKernelGetProcessTimeWide();
        double elapsed = (double)(now - g_loading_start_us) / 1000000.0;
        glClearColor(0.06f, 0.05f, 0.09f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glViewport(0, 0, 960, 544);
        glDisable(GL_SCISSOR_TEST);
        VitaGlQuad_begin(NULL, 960, 544);

        if (loading_bg_sky != 0) {
            VitaGlQuad_drawTex(loading_bg_sky, 0.0f, 0.0f, 960.0f, 544.0f,
                               0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        }
        if (loading_bg_clouds != 0) {
            float cloudOff = fmodf((float)(elapsed * 36.0), 960.0f);
            VitaGlQuad_drawTex(loading_bg_clouds, -cloudOff, 0.0f, 960.0f, 380.0f,
                               0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
            VitaGlQuad_drawTex(loading_bg_clouds, 960.0f - cloudOff, 0.0f, 960.0f, 380.0f,
                               0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        }
        if (loading_bg_ground != 0) {
            float groundOff = fmodf((float)(elapsed * 220.0), 960.0f);
            VitaGlQuad_drawTex(loading_bg_ground, -groundOff, 324.0f, 960.0f, 220.0f,
                               0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
            VitaGlQuad_drawTex(loading_bg_ground, 960.0f - groundOff, 324.0f, 960.0f, 220.0f,
                               0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        }

        loading_draw_text_col("SELECT LANGUAGE / IDIOMA", 480.0f, 118.0f, 1.20f, 1, 1.0f, 1.0f, 1.0f);
        if (cursor == 0) {
            loading_draw_text_col("> ENGLISH <", 480.0f, 210.0f, 1.35f, 1, 1.0f, 0.88f, 0.25f);
            loading_draw_text_col("PORTUGUÊS (BR)", 480.0f, 274.0f, 1.15f, 1, 0.85f, 0.85f, 0.85f);
        } else {
            loading_draw_text_col("ENGLISH", 480.0f, 210.0f, 1.15f, 1, 0.85f, 0.85f, 0.85f);
            loading_draw_text_col("> PORTUGUÊS (BR) <", 480.0f, 274.0f, 1.35f, 1, 1.0f, 0.88f, 0.25f);
        }
        loading_draw_text_col("D-PAD + X TO CONFIRM", 480.0f, 412.0f, 0.85f, 1, 1.0f, 1.0f, 1.0f);
        loading_draw_text_col("HOLD SELECT AT BOOT TO CHANGE", 480.0f, 448.0f, 0.72f, 1, 0.82f, 0.82f, 0.82f);
        loading_draw_text("by Wolff's Room", 20.0f, 504.0f, 0.85f, 0);
        loading_draw_text(PT19_LOADING_VERSION, 940.0f, 504.0f, 0.85f, 2);

        VitaGlQuad_end(NULL);
        vglWaitVblankStart(GL_TRUE);
        vglSwapBuffers(GL_FALSE);
    }

    SceUID outFd = sceIoOpen(LANG_CFG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (outFd >= 0) {
        const char *val = (cursor == 1) ? "ptbr\n" : "en\n";
        sceIoWrite(outFd, val, strlen(val));
        sceIoClose(outFd);
    }
    return (cursor == 1);
}

static void draw_loading_screen(bool showProgress, float ratio, bool vsync) {
    uint64_t now = sceKernelGetProcessTimeWide();
    g_loading_last_draw_us = now;
    double elapsed = (double)(now - g_loading_start_us) / 1000000.0;

    glClearColor(0.06f, 0.05f, 0.09f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(0, 0, 960, 544);
    glDisable(GL_SCISSOR_TEST);
    VitaGlQuad_begin(NULL, 960, 544);

    // 1. Static sky, moon, water, cliffs
    if (loading_bg_sky != 0) {
        VitaGlQuad_drawTex(loading_bg_sky, 0.0f, 0.0f, 960.0f, 544.0f,
                           0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
    }

    // 2. Slowly scrolling parallax clouds (-0.5 px/frame at 60 FPS, matching Scootertransition)
    if (loading_bg_clouds != 0) {
        float cloudOff = fmodf((float)(elapsed * 30.0), 960.0f);
        VitaGlQuad_drawTex(loading_bg_clouds, -cloudOff, 0.0f, 960.0f, 380.0f,
                           0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        VitaGlQuad_drawTex(loading_bg_clouds, 960.0f - cloudOff, 0.0f, 960.0f, 380.0f,
                           0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
    }

    // 3. Fast scrolling grass & dirt road (faithful energetic speed to Scootertransition)
    if (loading_bg_ground != 0) {
        float groundOff = fmodf((float)(elapsed * 780.0), 960.0f);
        VitaGlQuad_drawTex(loading_bg_ground, -groundOff, 324.0f, 960.0f, 220.0f,
                           0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        VitaGlQuad_drawTex(loading_bg_ground, 960.0f - groundOff, 324.0f, 960.0f, 220.0f,
                           0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
    }

    // 4. Animated Blue Peppino riding the scooter (image_speed=0.35 -> ~21 fps = 47.6ms/frame)
    int animationFrame = (int)((now / 47600ULL) % 3ULL);
    if (loading_frame_textures[animationFrame] != 0) {
        float clampedRatio = ratio;
        if (clampedRatio < 0.0f) clampedRatio = 0.0f;
        if (clampedRatio > 1.0f) clampedRatio = 1.0f;
        float surge = sinf((float)(elapsed * 3.5)) * 6.0f;
        float peppinoX = 40.0f + clampedRatio * 780.0f + surge;
        float bob = sinf((float)(elapsed * 28.0)) * 2.0f;
        VitaGlQuad_drawTex(loading_frame_textures[animationFrame],
                           peppinoX, 304.0f + bob, 100.0f, 100.0f,
                           0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
    }

    // 5. Percentage in spr_thinfont (no progress bar) + corner credits & build version
    if (showProgress) {
        if (ratio < 0.0f) ratio = 0.0f;
        if (ratio > 1.0f) ratio = 1.0f;
        int pct = (int)(ratio * 100.0f + 0.5f);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        char pctText[16];
        snprintf(pctText, sizeof(pctText), "%d%%", pct);
        loading_draw_text(pctText, 480.0f, 432.0f, 1.35f, 1);
    }
    loading_draw_text("by Wolff's Room", 20.0f, 504.0f, 0.85f, 0);
    loading_draw_text(PT19_LOADING_VERSION, 940.0f, 504.0f, 0.85f, 2);

    VitaGlQuad_end(NULL);
    vglWaitVblankStart(vsync ? GL_TRUE : GL_FALSE);
    vglSwapBuffers(GL_FALSE);
}

static float g_loading_displayed_ratio = 0.0f;

static void loading_step_toward(float target, float maxDelta, bool vsync) {
    if (target < 0.0f) target = 0.0f;
    if (target > 1.0f) target = 1.0f;
    if (g_loading_displayed_ratio < target) {
        float diff = target - g_loading_displayed_ratio;
        float step = diff * 0.28f;
        if (step < 0.004f) step = 0.004f;
        if (maxDelta > 0.0f && step > maxDelta) step = maxDelta;
        if (step > diff) step = diff;
        g_loading_displayed_ratio += step;
    }
    draw_loading_screen(true, g_loading_displayed_ratio, vsync);
}

static void loading_glide_to(float target, float maxStepPerFrame) {
    int guard = 0;
    while (g_loading_displayed_ratio + 0.002f < target && guard < 90) {
        loading_step_toward(target, maxStepPerFrame, true);
        guard++;
    }
    if (g_loading_displayed_ratio < target) {
        g_loading_displayed_ratio = target;
        draw_loading_screen(true, g_loading_displayed_ratio, true);
    }
}

static void texture_loading_progress(uint32_t current, uint32_t total, void *user) {
    (void)user;
    float ratio = total > 0 ? (0.92f + 0.06f * ((float)current / (float)total)) : 0.98f;
    uint64_t now = sceKernelGetProcessTimeWide();
    if (now - g_loading_last_draw_us >= 16000ULL || current >= total) {
        loading_step_toward(ratio, 0.025f, false);
    }
}

static void shader_loading_progress(int step, int total) {
    float frac = (total > 0) ? ((float)step / (float)total) : 1.0f;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    float target = 0.74f + 0.18f * frac;
    uint64_t now = sceKernelGetProcessTimeWide();
    if (now - g_loading_last_draw_us >= 14000ULL || step >= total) {
        loading_step_toward(target, 0.03f, false);
    }
}

static void progress(const char *chunk, int index, int total, DataWin *dw, void *user) {
    (void)dw; (void)user;
    char line[96];
    snprintf(line, sizeof(line), "LOAD chunk=%.4s %d/%d", chunk, index + 1, total);
    log_line(line);
    // Weight progress by actual parse time instead of linear chunk index
    // (chunks 0..25 are fast metadata, CODE/STRG/TXTR/AUDO dominate parse time).
    float ratio = 0.35f;
    if (total > 0) {
        int c = index + 1;
        if (c <= 26) {
            ratio = 0.28f * ((float)c / 26.0f);
        } else if (c == 27) {
            ratio = 0.44f; // CODE
        } else if (c <= 30) {
            ratio = 0.44f + 0.08f * ((float)(c - 27) / 3.0f); // VARI, FUNC, FEAT
        } else if (c == 31) {
            ratio = 0.58f; // STRG
        } else if (c == 32) {
            ratio = 0.64f; // TXTR
        } else {
            ratio = 0.68f; // AUDO
        }
    }
    g_loading_target_ratio = ratio;
}

typedef struct {
    char path[192];
    DataWinParserOptions options;
    DataWin *volatile result;
    VMContext *volatile vmResult;
    volatile int done;
} DataWinLoadJob;

static DataWinLoadJob g_datawin_load_job;

static int datawin_load_thread(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    DataWin *dw = DataWin_parse(g_datawin_load_job.path, g_datawin_load_job.options);
    g_datawin_load_job.result = dw;
    g_loading_target_ratio = 0.70f;
    if (dw != NULL) {
        g_datawin_load_job.vmResult = VM_create(dw);
    }
    g_loading_target_ratio = 0.74f;
    g_datawin_load_job.done = 1;
    return 0;
}

static bool vita_get_window_size(int32_t *outW, int32_t *outH) {
    if (outW) *outW = 960;
    if (outH) *outH = 540;
    return true;
}

static void vita_set_window_size(int32_t width, int32_t height) {
    (void)width;
    (void)height;
}

static bool pt19_is_transition_room(const char *name) {
    if (name == NULL) return false;
    return strstr(name, "loading") != NULL || strstr(name, "Loading") != NULL ||
           strstr(name, "rank") != NULL;
}

typedef struct {
    bool initialized;
    int32_t objDrawController;
    int32_t objPause;
    int32_t objSonicFade;
    int32_t objWind;
    int32_t varPause;
    int32_t varCopyApp;
    int32_t varSurf;
    int32_t varScreenEffect;
    int32_t varBorder;
} Pt19PresentCache;

static Pt19PresentCache g_pt19Present = {0};

static int32_t pt19_find_obj(DataWin *dw, const char *name) {
    for (uint32_t i = 0; i < dw->objt.count; ++i) {
        if (dw->objt.objects[i].name != NULL && strcmp(dw->objt.objects[i].name, name) == 0)
            return (int32_t)i;
    }
    return -1;
}

static Instance *pt19_first_active_instance(Runner *runner, int32_t objId) {
    if (objId < 0 || runner->instancesByObject == NULL || (uint32_t)objId >= runner->dataWin->objt.count)
        return NULL;
    Instance **list = runner->instancesByObject[objId];
    ptrdiff_t n = arrlen(list);
    for (ptrdiff_t i = 0; i < n; ++i) {
        if (list[i] != NULL && list[i]->active && !list[i]->destroyed)
            return list[i];
    }
    return NULL;
}

// Returns true when we can bypass obj_drawcontroller's 5 redundant full-screen
// 960x540 FBO passes (finalsurf + guisurf + finalsurf RMW) and composite in
// 1-2 GXM scenes directly onto the Vita backbuffer.
static bool pt19_can_direct_present(Runner *runner, int32_t *outSurfaceId, bool *outSkipWorldPass) {
    *outSurfaceId = runner->applicationSurfaceId;
    *outSkipWorldPass = false;
    if (!g_pt19Present.initialized) {
        g_pt19Present.initialized = true;
        g_pt19Present.objDrawController = pt19_find_obj(runner->dataWin, "obj_drawcontroller");
        g_pt19Present.objPause = pt19_find_obj(runner->dataWin, "obj_pause");
        g_pt19Present.objSonicFade = pt19_find_obj(runner->dataWin, "obj_sonicfadeout");
        g_pt19Present.objWind = pt19_find_obj(runner->dataWin, "obj_wind");
        g_pt19Present.varPause = VM_getOrAllocateVarID(runner->vmContext, "pause");
        g_pt19Present.varCopyApp = VM_getOrAllocateVarID(runner->vmContext, "copyapp");
        g_pt19Present.varSurf = VM_getOrAllocateVarID(runner->vmContext, "surf");
        g_pt19Present.varScreenEffect = VM_getOrAllocateVarID(runner->vmContext, "screeneffect");
        g_pt19Present.varBorder = VM_getOrAllocateVarID(runner->vmContext, "border");
    }
    Instance *dc = pt19_first_active_instance(runner, g_pt19Present.objDrawController);
    if (dc == NULL) return false;
    if (pt19_first_active_instance(runner, g_pt19Present.objSonicFade) != NULL) return false;
    if (pt19_first_active_instance(runner, g_pt19Present.objWind) != NULL) {
        RValue se = Instance_getSelfVar(runner->vmContext->globalScopeInstance, g_pt19Present.varScreenEffect);
        if (RValue_toBool(se)) return false;
    }
    RValue borderVal = Instance_getSelfVar(runner->vmContext->globalScopeInstance, g_pt19Present.varBorder);
    if (RValue_toInt32(borderVal) != 0) return false;

    Instance *pauseInst = pt19_first_active_instance(runner, g_pt19Present.objPause);
    if (pauseInst != NULL && RValue_toBool(Instance_getSelfVar(pauseInst, g_pt19Present.varPause))) {
        if (RValue_toBool(Instance_getSelfVar(dc, g_pt19Present.varCopyApp))) {
            // Frame 1 of pause must run Draw_77 to capture surfbuffer & deactivate room objects.
            return false;
        }
        int32_t pauseSurf = RValue_toInt32(Instance_getSelfVar(pauseInst, g_pt19Present.varSurf));
        if (pauseSurf < 0 || !runner->renderer->vtable->surfaceExists(runner->renderer, pauseSurf)) {
            return false;
        }
        *outSurfaceId = pauseSurf;
        *outSkipWorldPass = true;
        return true;
    }
    return true;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    sceIoMkdir("ux0:data/pt19plus", 0777);
    sceIoMkdir(DATA_ROOT, 0777);
    sceIoMkdir(SAVE_PATH, 0777);
    sceIoRemove(LOG_PATH);

    log_line("Pizza Tower '19 Plus: SAGE Demo Vita " PT19_BUILD_VERSION " | VitaGL");
    log_line("MAIN_STACK=4194304 AUDIO=openal+yyfmod OPTIONS=native STORAGE=pak+loose");

    if (PakVfs_mount(DATA_ROOT "pt19plus_data.pak")) {
        log_line("PAK=mounted path=ux0:data/pt19plus/pt19plus_data.pak");
    }
    if (PakVfs_mount(DATA_ROOT "pt19plus_tex.pak")) {
        log_line("PAK=mounted path=ux0:data/pt19plus/pt19plus_tex.pak");
    }
    if (PakVfs_mount("app0:assets/pt19plus_patch.pak")) {
        log_line("PAK=mounted path=app0:assets/pt19plus_patch.pak");
    }
    if (PakVfs_mount(DATA_ROOT "pt19plus_patch.pak")) {
        log_line("PAK=mounted path=ux0:data/pt19plus/pt19plus_patch.pak");
    }

    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    scePowerSetArmClockFrequency(PIZZA_VITA_CPU_CLOCK_MHZ);
    scePowerSetBusClockFrequency(PIZZA_VITA_BUS_CLOCK_MHZ);
    scePowerSetGpuClockFrequency(PIZZA_VITA_GPU_CLOCK_MHZ);
    scePowerSetGpuXbarClockFrequency(PIZZA_VITA_XBAR_CLOCK_MHZ);
    log_line("PERFORMANCE_PROFILE=cpu444_bus222_gpu222_xbar166 target_fps=60");

    vglSetupRuntimeShaderCompiler(SHARK_OPT_SLOW, 0, 0, 0);
    log_line("VITAGL=init_begin reserve=67108864");
    vglInitExtended(0, 960, 544, 64 * 1024 * 1024, SCE_GXM_MULTISAMPLE_NONE);
    log_line("VITAGL=init_complete");

    {
        bool nativeTrophies = VitaTrophies_init();
        char tline[192];
        snprintf(tline, sizeof(tline), "TROPHIES_NATIVE=%s stage=%s result=0x%08X",
                 nativeTrophies ? "ready" : "unavailable",
                 VitaTrophies_lastStage(),
                 (unsigned int)VitaTrophies_lastResult());
        log_line(tline);
    }

    loading_screen_init();
    bool ptbr_available = false;
    {
        SceIoStat ptSt;
        ptbr_available = (sceIoGetstat(PTBR_PAK_PATH, &ptSt) >= 0);
    }
    bool use_ptbr = pt19_select_language_if_available();
    if (use_ptbr) {
        if (PakVfs_mount(PTBR_PAK_PATH)) {
            log_line("LANG=ptbr PAK=mounted path=ux0:data/pt19plus/pt19plus_ptbr.pak");
        } else {
            use_ptbr = false;
        }
    } else {
        log_line("LANG=en");
    }
    Pt19Vita_setLanguageState(use_ptbr ? 1 : 0, ptbr_available);

    char game_path[192];
    char bundle_path[128];
    snprintf(game_path, sizeof(game_path), DATA_ROOT "data.win");
    snprintf(bundle_path, sizeof(bundle_path), DATA_ROOT);

    SceIoStat st;
    if (sceIoGetstat(game_path, &st) >= 0) {
        char stat_line[128];
        snprintf(stat_line, sizeof(stat_line), "DATAWIN=file_found size=%llu",
                 (unsigned long long)st.st_size);
        log_line(stat_line);
    } else if (PakVfs_exists("data.win")) {
        uint64_t pakOff = 0, pakSize = 0;
        PakVfs_find("data.win", NULL, &pakOff, &pakSize);
        char stat_line[128];
        snprintf(stat_line, sizeof(stat_line), "DATAWIN=pak_found offset=%llu size=%llu",
                 (unsigned long long)pakOff, (unsigned long long)pakSize);
        log_line(stat_line);
    } else if (sceIoGetstat("app0:data.win", &st) >= 0) {
        snprintf(game_path, sizeof(game_path), "app0:data.win");
        snprintf(bundle_path, sizeof(bundle_path), "app0:");
    } else {
        log_line("ERROR=data.win_not_found expected=ux0:data/pt19plus/data.win_or_pt19plus_data.pak");
    }

    DataWinParserOptions options = {0};
    options.parseGen8 = true; options.parseOptn = true; options.parseLang = true;
    options.parseExtn = true; options.parseSond = true; options.parseAgrp = true;
    options.parseSprt = true; options.parseBgnd = true; options.parsePath = true;
    options.parseScpt = true; options.parseGlob = true; options.parseShdr = true;
    options.parseFont = true; options.parseTmln = true; options.parseObjt = true;
    options.parseRoom = true; options.parseTpag = true; options.parseCode = true;
    options.parseVari = true; options.parseFunc = true; options.parseStrg = true;
    options.parseTxtr = true; options.parseAudo = true;
    options.skipLoadingPreciseMasksForNonPreciseSprites = true;
    options.lazyLoadRooms = true;
    options.lazyLoadTextures = true;
    options.lazyLoadAudio = true;
    options.loadType = DATAWINLOADTYPE_LOAD_PER_CHUNK;
    options.progressCallback = progress;

    g_loading_target_ratio = 0.0f;
    g_loading_displayed_ratio = 0.0f;
    draw_loading_screen(true, 0.0f, true);

    log_line("DATAWIN=parse_begin");
    memset(&g_datawin_load_job, 0, sizeof(g_datawin_load_job));
    snprintf(g_datawin_load_job.path, sizeof(g_datawin_load_job.path), "%s", game_path);
    g_datawin_load_job.options = options;
    g_datawin_load_job.result = NULL;
    g_datawin_load_job.done = 0;

    SceUID load_thid = sceKernelCreateThread("pt19_dw_load", datawin_load_thread,
                                             0x10000100, 1024 * 1024, 0, 0, NULL);
    if (load_thid >= 0 && sceKernelStartThread(load_thid, 0, NULL) >= 0) {
        while (!g_datawin_load_job.done) {
            float target = g_loading_target_ratio;
            float creep_cap = target + 0.04f;
            if (creep_cap > 0.74f) creep_cap = 0.74f;
            if (g_loading_displayed_ratio < target) {
                loading_step_toward(target, 0.018f, true);
            } else if (g_loading_displayed_ratio < creep_cap) {
                g_loading_displayed_ratio += 0.0015f;
                draw_loading_screen(true, g_loading_displayed_ratio, true);
            } else {
                draw_loading_screen(true, g_loading_displayed_ratio, true);
            }
        }
        sceKernelWaitThreadEnd(load_thid, NULL, NULL);
        sceKernelDeleteThread(load_thid);
    } else {
        if (load_thid >= 0) sceKernelDeleteThread(load_thid);
        g_datawin_load_job.result = DataWin_parse(game_path, options);
        if (g_datawin_load_job.result != NULL) {
            g_datawin_load_job.vmResult = VM_create(g_datawin_load_job.result);
        }
    }
    DataWin *dw = g_datawin_load_job.result;
    VMContext *vm = g_datawin_load_job.vmResult;
    log_line("DATAWIN=parse_complete");
    loading_glide_to(0.74f, 0.024f);

    OverlayFileSystem *fs = OverlayFileSystem_create(bundle_path, SAVE_PATH);
    Renderer *renderer = GLRenderer_create();
    AudioSystem *audio = (AudioSystem *)AlAudioSystem_create();
    log_line("SUBSYSTEMS=create_complete");

    GLRenderer_setInitProgressCallback(shader_loading_progress);
    Runner *runner = Runner_create(dw, vm, renderer, (FileSystem *)fs, audio);
    GLRenderer_setInitProgressCallback(NULL);
    runner->osType = OS_WINDOWS;
    runner->getWindowSize = vita_get_window_size;
    runner->setWindowSize = vita_set_window_size;
    runner->applicationWidth = 960;
    runner->applicationHeight = 544;
    runner->oldApplicationWidth = 960;
    runner->oldApplicationHeight = 544;

    char *game_args[] = {"eboot.bin", "-game", "data.win"};
    Runner_setGameArgs(runner, game_args, 3);
    runner->debugMode = false;
    log_line("RUNNER=create_complete");
    loading_glide_to(0.92f, 0.024f);

    log_line("TEXTURE_PRELOAD=begin");
    uint32_t cached = GLRenderer_preloadAllTextures((GLRenderer *)renderer, texture_loading_progress, NULL);
    // Pre-upload all tiny <= 128x128 pages (palettes & small LUTs, < 256 KB total) AND
    // spr_thinfont's texture pages during the loading screen so the Disclaimer (Aviso)
    // spin animation, menus, and HUD start at a smooth 60 FPS with zero frame-0 upload stalls.
    {
        uint32_t tinyPreloaded = 0;
        uint32_t fontPreloaded = 0;
        uint32_t preloadTotal = 0;
        uint32_t preloadDone = 0;
        uint32_t nPages = dw->txtr.count;
        if (nPages > 0 && nPages <= 256) {
            uint16_t maxDim[256];
            bool wantPreload[256];
            bool isFontPage[256];
            memset(maxDim, 0, sizeof(maxDim));
            memset(wantPreload, 0, sizeof(wantPreload));
            memset(isFontPage, 0, sizeof(isFontPage));
            for (uint32_t ti = 0; ti < dw->tpag.count; ++ti) {
                int16_t pid = dw->tpag.items[ti].texturePageId;
                if (pid >= 0 && (uint32_t)pid < nPages) {
                    uint16_t rx = (uint16_t)(dw->tpag.items[ti].sourceX + dw->tpag.items[ti].sourceWidth);
                    uint16_t ry = (uint16_t)(dw->tpag.items[ti].sourceY + dw->tpag.items[ti].sourceHeight);
                    if (rx > maxDim[pid]) maxDim[pid] = rx;
                    if (ry > maxDim[pid]) maxDim[pid] = ry;
                }
            }
            for (uint32_t pid = 0; pid < nPages; ++pid) {
                if (maxDim[pid] > 0 && maxDim[pid] <= 128U) {
                    wantPreload[pid] = true;
                }
            }
            for (uint32_t si = 0; si < dw->sprt.count; ++si) {
                const char *sn = dw->sprt.sprites[si].name;
                if (sn != NULL && strcmp(sn, "spr_thinfont") == 0) {
                    Sprite *spr = &dw->sprt.sprites[si];
                    for (uint32_t fi = 0; fi < spr->textureCount; ++fi) {
                        int32_t tpagIdx = spr->tpagIndices[fi];
                        if (tpagIdx >= 0 && (uint32_t)tpagIdx < dw->tpag.count) {
                            int16_t pid = dw->tpag.items[tpagIdx].texturePageId;
                            if (pid >= 0 && (uint32_t)pid < nPages) {
                                wantPreload[pid] = true;
                                isFontPage[pid] = true;
                            }
                        }
                    }
                    break;
                }
            }
            for (uint32_t pid = 0; pid < nPages; ++pid) {
                if (wantPreload[pid]) preloadTotal++;
            }
            for (uint32_t pid = 0; pid < nPages; ++pid) {
                if (!wantPreload[pid]) continue;
                if (GLRenderer_ensureTextureLoaded((GLRenderer *)renderer, pid)) {
                    if (isFontPage[pid]) fontPreloaded++;
                    else tinyPreloaded++;
                }
                preloadDone++;
                if (preloadTotal > 0) {
                    uint64_t now = sceKernelGetProcessTimeWide();
                    if (now - g_loading_last_draw_us >= 14000ULL || preloadDone >= preloadTotal) {
                        loading_step_toward(0.92f + 0.06f * ((float)preloadDone / (float)preloadTotal), 0.025f, false);
                    }
                }
            }
        }
        char cache_line[160];
        snprintf(cache_line, sizeof(cache_line),
                 "TEXTURE_PRELOAD=complete prepared=%u tiny_uploaded=%u font_uploaded=%u total=%u",
                 cached, tinyPreloaded, fontPreloaded, dw->txtr.count);
        log_line(cache_line);
    }
    loading_glide_to(1.0f, 0.020f);
    for (int f = 0; f < 6; ++f) {
        draw_loading_screen(true, 1.0f, true);
    }
    loading_screen_shutdown();

    GLRenderer_requestTextureQuality((GLRenderer *)renderer, PIZZA_TEXTURE_QUALITY_HIGH);

    {
        PizzaVitaGamepadInput init_gp = {0};
        PizzaVitaGamepad_applyExclusive(runner->gamepads, runner->keyboard, &init_gp, false);
    }
    Runner_initFirstRoom(runner);
    log_line("RUNNER=first_room_complete");

    bool vsync_enabled = true;
    uint32_t frame = 0;
    uint64_t last_time = sceKernelGetProcessTimeWide();
    VitaFramePacer frame_pacer;
    VitaFramePacer_init(&frame_pacer, 60, last_time);
    int32_t obj_logos_idx = pt19_find_obj(dw, "obj_logos");
    int32_t obj_manual_idx = pt19_find_obj(dw, "obj_manual");
    int32_t var_manual_page = VM_getOrAllocateVarID(vm, "page");
    int32_t var_manual_maxpage = VM_getOrAllocateVarID(vm, "maxpage");
    bool seen_fmod_splash = false;
    bool played_wolff_intro = false;
    int32_t logged_room_index = -999;
    int32_t frame0_ok_room_index = -999;
    uint64_t perf_window_start = last_time;
    uint64_t perf_work_total_us = 0;
    uint64_t perf_step_total_us = 0;
    uint64_t perf_aud_total_us = 0;
    uint64_t perf_draw_total_us = 0;
    uint64_t perf_swap_total_us = 0;
    uint32_t perf_frames = 0;
    uint32_t perf_last_uploads = ((GLRenderer *)renderer)->diagnostics.textureUploads;
    uint32_t perf_last_evictions = ((GLRenderer *)renderer)->diagnostics.textureEvictions;

    pt19_watchdog_start(dw);

    while (!runner->shouldExit) {
        g_wdFrame++;
        g_wdRoomName = (runner->currentRoom && runner->currentRoom->name) ? runner->currentRoom->name : "?";
        g_wdPhase = "INPUT";
        int32_t gameVsync = Butterscotch_getGameRequestedVSync();
        if (gameVsync >= 0 && ((gameVsync != 0) != vsync_enabled)) {
            vsync_enabled = (gameVsync != 0);
            VitaFramePacer_reset(&frame_pacer, sceKernelGetProcessTimeWide());
            log_line(vsync_enabled ? "VSYNC=native_enabled" : "VSYNC=native_disabled");
        }

        RunnerKeyboard_beginFrame(runner->keyboard);
        RunnerGamepad_beginFrame(runner->gamepads);
        RunnerMouse_beginFrame(runner->mouse);

        SceCtrlData pad = {0};
        sceCtrlPeekBufferPositive(0, &pad, 1);

        int dx = (int)pad.lx - 128;
        int dy = (int)pad.ly - 128;
        const int STICK_DEADZONE = 40;
        float ax = 0.0f;
        float ay = 0.0f;
        if (abs(dx) > STICK_DEADZONE) {
            float norm = (float)(abs(dx) - STICK_DEADZONE) / (127.0f - STICK_DEADZONE);
            if (norm > 1.0f) norm = 1.0f;
            ax = (dx > 0) ? norm : -norm;
        }
        if (abs(dy) > STICK_DEADZONE) {
            float norm = (float)(abs(dy) - STICK_DEADZONE) / (127.0f - STICK_DEADZONE);
            if (norm > 1.0f) norm = 1.0f;
            ay = (dy > 0) ? norm : -norm;
        }
        bool stick_up = (dy <= -68) && (abs(dy) >= abs(dx) + 12);
        bool stick_down = (dy >= 68) && (abs(dy) >= abs(dx) + 12);
        if (abs(dy) > STICK_DEADZONE && !stick_up && !stick_down) ay = 0.0f;

        PizzaVitaGamepadInput gp = {0};
        gp.leftX = ax;
        gp.leftY = -ay;
        gp.up = ((pad.buttons & SCE_CTRL_UP) != 0) || stick_up;
        gp.down = ((pad.buttons & SCE_CTRL_DOWN) != 0) || stick_down;
        gp.left = ((pad.buttons & SCE_CTRL_LEFT) != 0) || (ax < -0.40f);
        gp.right = ((pad.buttons & SCE_CTRL_RIGHT) != 0) || (ax > 0.40f);
        gp.cross = (pad.buttons & SCE_CTRL_CROSS) != 0;
        gp.circle = (pad.buttons & SCE_CTRL_CIRCLE) != 0;
        gp.square = (pad.buttons & SCE_CTRL_SQUARE) != 0;
        gp.triangle = (pad.buttons & SCE_CTRL_TRIANGLE) != 0;
        gp.leftShoulder = (pad.buttons & SCE_CTRL_LTRIGGER) != 0;
        gp.rightShoulder = (pad.buttons & SCE_CTRL_RTRIGGER) != 0;
        gp.start = (pad.buttons & SCE_CTRL_START) != 0;
        gp.select = (pad.buttons & SCE_CTRL_SELECT) != 0;
        PizzaVitaGamepad_applyExclusive(runner->gamepads, runner->keyboard, &gp, false);

        uint64_t frame_begin = sceKernelGetProcessTimeWide();
        runner->deltaTime = (double)(frame_begin - last_time);
        last_time = frame_begin;

        g_wdPhase = "STEP";
        Runner_step(runner);
        if (obj_manual_idx >= 0) {
            Instance *manualInst = pt19_first_active_instance(runner, obj_manual_idx);
            if (manualInst != NULL) {
                int32_t mpage = RValue_toInt32(Instance_getSelfVar(manualInst, var_manual_page));
                int32_t mmax = RValue_toInt32(Instance_getSelfVar(manualInst, var_manual_maxpage));
                Pt19Trophies_onManualPage(mpage, mmax);
            }
        }
        uint64_t after_step = sceKernelGetProcessTimeWide();

        // If Runner_step queued a room transition (e.g. obj_fadeout calling room_goto in Step_0),
        // handle it IMMEDIATELY without drawing the outgoing frame: while pendingRoom >= 0,
        // isEventBlockedByPendingRoom() blocks EVERY Draw_0 / Draw_64 event (including obj_fadeout!),
        // which would otherwise flash the outgoing room empty with no black fade overlay before
        // loading the next room. Keeping the previous (black) backbuffer displayed while switching
        // and skipping Frame 0 draw until the new room's first Step runs makes transitions seamless.
        bool transitionedRoom = false;
        if (runner->pendingRoom >= 0 || runner->pendingRoom == ROOM_RESTARTGAME) {
            g_wdPhase = "ROOM_CHANGE";
            renderer->vtable->flush(renderer);
            glFinish();
            Runner_handlePendingRoomChange(runner);
            transitionedRoom = true;
        }

        // Also free any leaked unpaused obj_pause 960x600 surface on room change (prevents 5ms swap stall).
        if (transitionedRoom || runner->currentRoomIndex != logged_room_index) {
            g_wdPhase = "ROOM_ENTER";
            if (g_pt19Present.initialized) {
                Instance *pauseInst = pt19_first_active_instance(runner, g_pt19Present.objPause);
                if (pauseInst != NULL && !RValue_toBool(Instance_getSelfVar(pauseInst, g_pt19Present.varPause))) {
                    int32_t pauseSurf = RValue_toInt32(Instance_getSelfVar(pauseInst, g_pt19Present.varSurf));
                    if (pauseSurf >= 0 && renderer->vtable->surfaceExists(renderer, pauseSurf)) {
                        renderer->vtable->surfaceFree(renderer, pauseSurf);
                        Instance_setSelfVar(pauseInst, g_pt19Present.varSurf, RValue_makeInt32(-1));
                    }
                }
            }
            logged_room_index = runner->currentRoomIndex;
            VitaFramePacer_reset(&frame_pacer, sceKernelGetProcessTimeWide());
            GLRenderer_onRoomChange((GLRenderer *)renderer);
            char rline[128];
            snprintf(rline, sizeof(rline), "ROOM_ENTER idx=%d name=%s",
                     logged_room_index,
                     runner->currentRoom && runner->currentRoom->name ? runner->currentRoom->name : "?");
            log_line(rline);
            if (runner->currentRoom && runner->currentRoom->name) {
                Pt19Trophies_onRoomEnter(runner->currentRoom->name);
            }
            PizzaVita_flushLog();
            continue;
        }

        // Trigger Wolff's Room intro right after FMOD splash (obj_logos) finishes,
        // right before the opening cutscene begins.
        if (!played_wolff_intro && obj_logos_idx >= 0) {
            bool has_logos = (pt19_first_active_instance(runner, obj_logos_idx) != NULL);
            if (has_logos) {
                seen_fmod_splash = true;
            } else if (seen_fmod_splash) {
                played_wolff_intro = true;
                g_wdPhase = "WOLFF_INTRO";
                log_line("WOLFFS_ROOM_INTRO=begin");
                if (runner->audioSystem && runner->audioSystem->vtable &&
                    runner->audioSystem->vtable->suspend) {
                    runner->audioSystem->vtable->suspend(runner->audioSystem);
                }
                WolffsRoomIntro_play(renderer);
                if (runner->audioSystem && runner->audioSystem->vtable &&
                    runner->audioSystem->vtable->resume) {
                    runner->audioSystem->vtable->resume(runner->audioSystem);
                }
                log_line("WOLFFS_ROOM_INTRO=end");
                last_time = sceKernelGetProcessTimeWide();
                VitaFramePacer_reset(&frame_pacer, last_time);
                perf_window_start = last_time;
                perf_work_total_us = 0;
                perf_step_total_us = 0;
                perf_aud_total_us = 0;
                perf_draw_total_us = 0;
                perf_swap_total_us = 0;
                perf_frames = 0;
                continue;
            }
        }

        GLRenderer *streamingRenderer = (GLRenderer *)renderer;
        const char *activeRoomName = runner->currentRoom != NULL ? runner->currentRoom->name : NULL;
        GLRenderer_setCurrentRoom(streamingRenderer, activeRoomName);
        const char *preloadRoomName = activeRoomName;
        bool transitionBudget = pt19_is_transition_room(activeRoomName);
        if (runner->pendingRoom >= 0 && (uint32_t)runner->pendingRoom < dw->room.count) {
            preloadRoomName = dw->room.rooms[runner->pendingRoom].name;
            transitionBudget = true;
        }
        if (preloadRoomName != NULL) {
            g_wdPhase = "PRELOAD";
            GLRenderer_preloadRoomStep(streamingRenderer, preloadRoomName, transitionBudget);
        }

        g_wdPhase = "AUDIO";
        uint64_t aud_begin = sceKernelGetProcessTimeWide();
        runner->audioSystem->vtable->update(runner->audioSystem, (float)(runner->deltaTime / 1000000.0));
        uint64_t after_aud = sceKernelGetProcessTimeWide();

        int32_t pendingLang = Pt19Vita_consumePendingLanguageRestart();
        if (pendingLang >= 0) {
            pt19_watchdog_stop();
            SceUID outFd = sceIoOpen(LANG_CFG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
            if (outFd >= 0) {
                const char *val = (pendingLang != 0) ? "ptbr\n" : "en\n";
                sceIoWrite(outFd, val, strlen(val));
                sceIoClose(outFd);
            }
            log_line(pendingLang != 0 ? "LANG_CHANGE=restarting target=ptbr"
                                      : "LANG_CHANGE=restarting target=en");
            VitaTrophies_shutdown();
            if (probe_log_fd >= 0) { sceIoClose(probe_log_fd); probe_log_fd = -1; }
            Runner_free(runner);
            DataWin_free(dw);
            PakVfs_unmountAll();
            sceAppMgrLoadExec("app0:eboot.bin", NULL, NULL);
            sceKernelExitProcess(0);
            return 0;
        }

        int32_t reqRenderW = 960, reqRenderH = 544;
        Pt19Vita_getRenderResolution(&reqRenderW, &reqRenderH);
        int game_w = reqRenderW > 0 ? reqRenderW : 960;
        int game_h = reqRenderH > 0 ? reqRenderH : 544;
        static int32_t lastAppliedRenderW = 960;
        static int32_t lastAppliedRenderH = 544;
        if (game_w != lastAppliedRenderW || game_h != lastAppliedRenderH) {
            lastAppliedRenderW = game_w;
            lastAppliedRenderH = game_h;
            if (runner->applicationSurfaceId >= 0 &&
                renderer->vtable->surfaceExists(renderer, runner->applicationSurfaceId)) {
                renderer->vtable->surfaceResize(renderer, runner->applicationSurfaceId, game_w, game_h);
            }
            runner->applicationWidth = game_w;
            runner->applicationHeight = game_h;
        }
        runner->widescreenExtraWidth = 0;
        runner->widescreenExtraHeight = 0;

        int32_t directSurfId = runner->applicationSurfaceId;
        bool skipWorldPass = false;
        bool directPresent = pt19_can_direct_present(runner, &directSurfId, &skipWorldPass);
        if (!skipWorldPass) {
            g_wdPhase = "DRAW_WORLD";
            Runner_beginFrame(runner, game_w, game_h, 960, 544, 960, 544);
            Runner_drawPre(runner, game_w, game_h);
            Runner_drawViews(runner, game_w, game_h, false);
            renderer->vtable->endFrameInit(renderer);
            renderer->vtable->endFrameEnd(renderer);
            if (directPresent) {
                directSurfId = runner->applicationSurfaceId;
            }
        }
        g_wdPhase = "DRAW_GUI";
        if (directPresent) {
            GLRenderer_blitSurfaceToHost((GLRenderer *)renderer, directSurfId, 0, 0, 960, 544);
            Runner_drawDirectGUI(runner, 960, 540, 0, 0, 960, 544);
        } else {
            Runner_drawPost(runner, 960, 544);
            Runner_drawGUI(runner, 960, 544, 960, 540);
        }
        uint64_t after_draw = sceKernelGetProcessTimeWide();

        g_wdPhase = "SWAP";
        int32_t fps_limit = Pt19Vita_getRequestedFpsLimit();
        bool hw_vsync = vsync_enabled && (fps_limit != 40);
        vglWaitVblankStart(hw_vsync ? GL_TRUE : GL_FALSE);
        vglSwapBuffers(GL_FALSE);
        uint64_t after_swap = sceKernelGetProcessTimeWide();

        if (runner->currentRoomIndex != frame0_ok_room_index) {
            frame0_ok_room_index = runner->currentRoomIndex;
            char okline[128];
            snprintf(okline, sizeof(okline), "ROOM_FRAME0_OK idx=%d name=%s direct=%d",
                     frame0_ok_room_index,
                     activeRoomName ? activeRoomName : "?",
                     directPresent ? 1 : 0);
            log_line(okline);
        }

        if (runner->pendingRoom >= 0) {
            renderer->vtable->flush(renderer);
            glFinish();
            Runner_handlePendingRoomChange(runner);
        }

        if (runner->currentRoomIndex != logged_room_index) {
            logged_room_index = runner->currentRoomIndex;
            VitaFramePacer_reset(&frame_pacer, sceKernelGetProcessTimeWide());
            GLRenderer_onRoomChange((GLRenderer *)renderer);
            char rline[128];
            snprintf(rline, sizeof(rline), "ROOM_ENTER idx=%d name=%s",
                     logged_room_index,
                     runner->currentRoom && runner->currentRoom->name ? runner->currentRoom->name : "?");
            log_line(rline);
            if (runner->currentRoom && runner->currentRoom->name) {
                Pt19Trophies_onRoomEnter(runner->currentRoom->name);
            }
            PizzaVita_flushLog();
        }

        g_wdPhase = "PACE";
        uint64_t work_us = sceKernelGetProcessTimeWide() - frame_begin;
        uint64_t wait_us = 0;
        uint32_t pace_fps = (fps_limit > 0) ? (uint32_t)fps_limit : 0U;
        // When VSync is enabled, never let FPS run uncapped or exceed 60 FPS even
        // if VitaGL's triple-buffered swapchain returns early after a slow frame.
        if (vsync_enabled && (pace_fps == 0U || pace_fps > 60U)) {
            pace_fps = 60U;
        }
        if (hw_vsync && pace_fps == 60U) {
            const uint64_t min_frame_us = 16667ULL;
            uint64_t now_us = sceKernelGetProcessTimeWide();
            if (now_us < frame_begin + min_frame_us) {
                uint64_t wait_begin = now_us;
                uint64_t rem = (frame_begin + min_frame_us) - now_us;
                if (rem > 500ULL) {
                    sceKernelDelayThread((SceUInt)(rem - 350ULL));
                }
                while (sceKernelGetProcessTimeWide() < frame_begin + min_frame_us) {
                }
                wait_us = sceKernelGetProcessTimeWide() - wait_begin;
            }
        } else if (pace_fps > 0U) {
            uint64_t wait_begin = sceKernelGetProcessTimeWide();
            VitaFramePacer_setRate(&frame_pacer, pace_fps, wait_begin);
            VitaFramePacerPlan plan = VitaFramePacer_plan(&frame_pacer, wait_begin);
            if (plan.enabled) {
                if (plan.coarseSleepUs > 0) {
                    uint64_t sleep_before = sceKernelGetProcessTimeWide();
                    sceKernelDelayThread(plan.coarseSleepUs);
                    uint64_t sleep_after = sceKernelGetProcessTimeWide();
                    VitaFramePacer_noteSleep(&frame_pacer, plan.coarseSleepUs, sleep_after - sleep_before);
                }
                while (sceKernelGetProcessTimeWide() < plan.deadlineUs) {
                }
            }
            wait_us = sceKernelGetProcessTimeWide() - wait_begin;
            VitaFramePacer_finish(&frame_pacer, sceKernelGetProcessTimeWide());
        }
        uint64_t frame_us = PizzaVitaPolicy_deliveredFrameMicros(work_us, wait_us);
        GLRenderer_noteFrame((GLRenderer *)renderer, frame_us);

        uint64_t frame_end = sceKernelGetProcessTimeWide();
        perf_work_total_us += work_us;
        perf_step_total_us += (after_step - frame_begin);
        perf_aud_total_us += (after_aud - aud_begin);
        perf_draw_total_us += (after_draw - after_aud);
        perf_swap_total_us += (after_swap - after_draw);
        perf_frames++;
        if (frame_end - perf_window_start >= 5000000ULL && perf_frames > 0) {
            GLRenderer *glr = (GLRenderer *)renderer;
            uint32_t cur_up = glr->diagnostics.textureUploads;
            uint32_t cur_ev = glr->diagnostics.textureEvictions;
            uint32_t win_up = cur_up - perf_last_uploads;
            uint32_t win_ev = cur_ev - perf_last_evictions;
            perf_last_uploads = cur_up;
            perf_last_evictions = cur_ev;
            double sec = (double)(frame_end - perf_window_start) / 1000000.0;
            double fps = (double)perf_frames / sec;
            double inv = 1.0 / ((double)perf_frames * 1000.0);
            char pline[280];
            snprintf(pline, sizeof(pline),
                     "PERF fps=%.1f avg_ms=%.2f step=%.2f aud=%.2f draw=%.2f swap=%.2f up=%u ev=%u res=%uM room=%s vram_free=%u ram_free=%u",
                     fps, (double)perf_work_total_us * inv,
                     (double)perf_step_total_us * inv, (double)perf_aud_total_us * inv,
                     (double)perf_draw_total_us * inv, (double)perf_swap_total_us * inv,
                     win_up, win_ev,
                     (unsigned)(glr->residentTextureBytes / (1024ULL * 1024ULL)),
                     activeRoomName ? activeRoomName : "?",
                     (unsigned)vglMemFree(VGL_MEM_VRAM),
                     (unsigned)vglMemFree(VGL_MEM_RAM));
            log_line(pline);
            PizzaVita_flushLog();
            perf_window_start = frame_end;
            perf_work_total_us = 0;
            perf_step_total_us = 0;
            perf_aud_total_us = 0;
            perf_draw_total_us = 0;
            perf_swap_total_us = 0;
            perf_frames = 0;
        }

        frame++;
    }

    pt19_watchdog_stop();
    VitaTrophies_shutdown();
    log_line("SHUTDOWN=clean");
    if (probe_log_fd >= 0) { sceIoClose(probe_log_fd); probe_log_fd = -1; }
    Runner_free(runner);
    DataWin_free(dw);
    PakVfs_unmountAll();
    sceKernelExitProcess(0);
    return 0;
}
