#ifndef _BS_GL_RENDERER_H_
#define _BS_GL_RENDERER_H_

#include "common.h"
#include "renderer.h"
#include "runner.h"
#include "gl_vertex_layout.h"
#include "pizza_vita_diagnostics_policy.h"
#include "pizza_texture_quality_policy.h"
#include "pizza_bc3_ram_cache_policy.h"
#if defined(PLATFORM_VITA)
#include <vitaGL.h>
#elif defined(__EMSCRIPTEN__) || defined(__ANDROID__)
#include <GLES3/gl3.h>
#else
#include <glad/glad.h>
#endif

typedef enum {
    BATCHTYPE_QUAD,
    BATCHTYPE_TRIANGLE
} BatchType;

// ===[ GLRenderer Struct ]===
typedef struct {
    char* name; // owned
    int32_t location;
    GLenum type;
    uint32_t samplerSlot;
} GLShaderUniform;

typedef struct {
    GLuint shaderId;
    bool compiled;
    uint32_t uniformCount;
    GLShaderUniform* uniforms;
} GMLShader;

#ifdef PLATFORM_VITA
typedef struct PizzaRoomManifestEntry {
    char* name;
    uint16_t* pages;
    uint32_t pageCount;
    PizzaTextureQuality qualityCeiling;
} PizzaRoomManifestEntry;
#endif

// Exposed in the header so platform-specific code (main.c) can access FBO fields for screenshots.
typedef struct {
    Renderer base; // Must be first field for struct embedding

    GMLShader* defaultShaderProgram;
    GMLShader* gmlShaders;
    uint32_t gmlShaderCount;

    bool alphaTestEnable;
    float alphaTestRef;
    bool colorWriteR, colorWriteG, colorWriteB, colorWriteA;
    bool fogEnable;
    uint32_t fogColor; // BGR

    GLuint vao, vbo, ebo;
    GLint defaultPosAttrib;
    GLint defaultColorAttrib;
    GLint defaultTexCoordAttrib;
    GLint defaultUniformWvp;
    GLint defaultUniformFogColor;
    GLint defaultUniformAlphaTestRef;
    GLint defaultUniformAlphaTestEnabled;
    GLint defaultUniformTexture;
    Vertex* vertexData; // MAX_QUADS * VERTICES_PER_QUAD vertices

    BatchType batchType;
    int32_t batchCount;
    GLuint currentTextureId;

    GLuint* glTextures;       // one GL texture per TXTR page
    int32_t* textureWidths;   // needed for UV normalization
    int32_t* textureHeights;
    bool* textureLoaded;      // lazy loading: true once PNG decoded and uploaded
    uint32_t textureCount;
#ifdef PLATFORM_VITA
    uint32_t* textureLastUsedFrame;
    uint64_t* textureGpuBytes;
    int32_t* texturePhysicalWidths;
    int32_t* texturePhysicalHeights;
    uint8_t* textureLoadedQuality;
    uint32_t* textureGuiProtectedUntil;
    uint32_t* textureGuiPromotionRetryFrame;
    uint64_t residentTextureBytes;
    uint32_t textureFrame;
    uint32_t textureCacheBlockedFrame;
    bool textureMaintenanceRequested;
    uint32_t textureMaintenancePage;
    uint64_t textureMaintenanceBytes;
    bool textureMaintenanceIsGui;
    PizzaTextureQualityTransition textureQuality;
    bool inGuiPass;
    // v0.29 Room-oriented streaming manifest.
    bool roomManifestLoaded;
    bool* textureManifestCore;
    bool* textureManifestGui;
    bool* textureManifestTransition;
    bool* textureManifestCurrentRoom;
    bool* textureManifestPreload;
    bool* textureManifestUnexpectedLogged;
    uint16_t* textureManifestWidth;
    uint16_t* textureManifestHeight;
    PizzaRoomManifestEntry* roomManifestEntries;
    uint32_t roomManifestEntryCount;
    int32_t roomManifestCurrentIndex;
    int32_t roomManifestPreloadIndex;
    uint32_t roomManifestPreloadCursor;
    PizzaTextureQuality roomQualityCeiling;
    uint64_t frameTextureUploadMicros;
    uint32_t frameTextureUploads;
    PizzaVitaDiagnostics diagnostics;
    PizzaVitaRoomDiagnostics roomDiagnostics;
    /* Bounded CPU-side staging cache, independent of the 96 MiB GPU budget. */
    uint8_t* textureBc3Ram[PIZZA_BC3_RAM_SLOTS];
    uint32_t textureBc3RamPage[PIZZA_BC3_RAM_SLOTS];
    uint32_t textureBc3RamFrame[PIZZA_BC3_RAM_SLOTS];
    uint32_t textureBc3RamBytes[PIZZA_BC3_RAM_SLOTS];
    int textureBc3RamWidth[PIZZA_BC3_RAM_SLOTS], textureBc3RamHeight[PIZZA_BC3_RAM_SLOTS];
    uint32_t textureBc3RamHits;
    uint32_t animationWarmPages[PIZZA_BC3_RAM_SLOTS];
    uint32_t animationWarmCount, animationWarmCursor;
    bool animationWarmTransition;
    int animationWarmCharacter;
#ifdef PIZZA_VITA_DIAGNOSTICS
    uint64_t worldSubmitMicros, guiSubmitMicros;
    uint64_t worldSubmitVertices, guiSubmitVertices;
    uint32_t worldSubmitBatches, guiSubmitBatches;
#endif
    bool batchGuiOrigin;
    uint8_t* vboRingBase;
    size_t vboRingSize;
    size_t vboRingOffset;
    GLuint grannyMaskProgram;
    GLint grannyPosAttrib;
    GLint grannyColorAttrib;
    GLint grannyTexCoordAttrib;
    GLint grannyUniformWvp;
    GLint grannyUniformMaskTex;
    GLint grannyUniformBgTex;
    GLint grannyUniformMaskUv;
    GLint grannyUniformBgUv;
    GLint grannyUniformQuadSize;
    GLint grannyUniformTileOffset;
    GLint grannyUniformTileSize;
#endif

    GLuint whiteTexture; // 1x1 white pixel for drawing primitives (rectangles, lines, etc.)

    int32_t windowW; // stored from beginFrame for endFrame blit
    int32_t windowH;
    int32_t gameW; // game width (matches the application_surface size)
    int32_t gameH; // game height (matches the application_surface size)

    GLuint hostFramebuffer; // present target for the composited frame, where 0 == the window

    // Original counts from data.win (dynamic slots start at these indices)
    uint32_t originalTexturePageCount;
    uint32_t originalTpagCount;
    uint32_t originalSpriteCount;
    GLuint* surfaces;
    GLuint* surfaceTexture;
    int32_t* surfaceWidth;
    int32_t* surfaceHeight;
    uint32_t surfaceCount;

    // Blending mode + factors
    int32_t currentBlendMode;
    int32_t currentSFactor;
    int32_t currentDFactor;
    int32_t currentSFactorAlpha;
    int32_t currentDFactorAlpha;

    bool isGL3; // TRUE if running on OpenGL (ES) 3.x+
    bool isGLES;  // TRUE if running on OpenGL ES (GLES)
} GLRenderer;

bool GLRenderer_ensureTextureLoaded(GLRenderer* gl, uint32_t pageId);
void GLRenderer_requestTextureQuality(GLRenderer* gl, PizzaTextureQuality quality);
#ifdef PLATFORM_VITA
void GLRenderer_onRoomChange(GLRenderer* gl);
void GLRenderer_setCurrentRoom(GLRenderer* gl, const char* roomName);
void GLRenderer_setAnimationCharacter(GLRenderer* gl, int character);
void GLRenderer_preloadRoomStep(GLRenderer* gl, const char* roomName, bool transitionBudget);
uint32_t GLRenderer_preloadAllTextures(GLRenderer* gl, void (*progressCb)(uint32_t, uint32_t, void*), void* user);
void GLRenderer_noteFrame(GLRenderer* gl, uint64_t frameMicros);
void GLRenderer_blitSurfaceToHost(GLRenderer* gl, int32_t surfaceId, int32_t portX, int32_t portY, int32_t portW, int32_t portH);
void GLRenderer_setInitProgressCallback(void (*cb)(int step, int total));
#endif
Renderer* GLRenderer_create(void);

#endif /* _BS_GL_RENDERER_H_ */
