#include "gl_renderer.h"
#include "matrix_math.h"
#include "pizza_animation_warmup.h"
#include "pizza_batch_upload.h"
#include "pizza_optional_allocation.h"
#include "text_utils.h"

#if defined(PLATFORM_VITA)
#include <malloc.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <vitaGL.h>

#elif defined(__EMSCRIPTEN__) || defined(__ANDROID__)
#include <GLES3/gl3.h>
#else
#include <glad/glad.h>
#endif
#include "math_compat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl_common.h"
#include "image_decoder.h"
#include "pizza_room_streaming_policy.h"
#include "pizza_texture_residency_policy.h"
#include "pizza_vita_texture_policy.h"
#include "runner.h"
#include "stb_ds.h"
#include "stb_image.h"
#include "utils.h"

// ===[ Constants ]===
#define MAX_QUADS 4096
#define VERTICES_PER_TRIANGLE 3
#define VERTICES_PER_QUAD 4
#define INDICES_PER_QUAD 6
#if defined(PLATFORM_VITA) && !defined(GL_COMPRESSED_RGBA_S3TC_DXT5_EXT)
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif

// ===[ Shader Sources ]===

static const char *baseVertexShader =
    "uniform mat4 uWorldViewProjection;\n"
    "void main() {\n"
    "    gl_Position = uWorldViewProjection * vec4(aPos, 0.0, 1.0);\n"
    "    vTexCoord = aTexCoord;\n"
    "    vColor = aColor;\n"
    "}\n";

static const char *baseFragmentShader =
    "uniform sampler2D uTexture;\n"
    "uniform float uAlphaTestRef;\n"
    "uniform bool uAlphaTestEnabled;\n"
    "uniform vec4 uFogColor;\n"
    "void main() {\n"
    "    vec4 c = TEXTURE_2D(uTexture, vTexCoord) * vColor;\n"
    "    if (uAlphaTestEnabled) {\n"
    "        if (uAlphaTestRef >= c.a) discard;\n"
    "    }\n"
    "    c.rgb = mix(c.rgb, uFogColor.rgb, uFogColor.a);\n"
    "    FRAG_COLOR = c;\n"
    "}\n";

// ===[ Runtime OpenGL extension checks ]===

static bool hasFBO() {
#if defined(PLATFORM_VITA)
  return true;
#elif !defined(__EMSCRIPTEN__) && !defined(__ANDROID__)
  return (glGenFramebuffers || glGenFramebuffersEXT);
#else
  return true;
#endif
}

static bool hasVAO() {
#if defined(PLATFORM_VITA)
  return false;
#elif !defined(__EMSCRIPTEN__) && !defined(__ANDROID__)
  return (glGenVertexArrays || glGenVertexArraysOES);
#else
  return true;
#endif
}

#if defined(PLATFORM_VITA)
static void vitaModernLog(const char *message) {
  extern void PizzaVita_logLine(const char *message);
  PizzaVita_logLine(message);
}

typedef struct {
  uint32_t magic, sourceSize, sourceOffset, width, height;
} VitaModernTextureCacheHeader;

typedef struct {
  uint32_t magic, sourceSize, sourceOffset, width, height, logicalWidth,
      logicalHeight;
} VitaModernTextureCacheHeaderV2;

#define VITA_MODERN_TX_CACHE_MAGIC 0x31435456U
#define VITA_MODERN_TX_CACHE_MAGIC_V2 0x32435456U
#ifndef VITA_MODERN_TX_CACHE_ROOT
#define VITA_MODERN_TX_CACHE_ROOT                                              \
  "ux0:data/pizzatower/pizzatowervita/texture-cache"
#endif
#ifndef VITA_MODERN_PVR_ROOT
#define VITA_MODERN_PVR_ROOT "ux0:data/pizzatower/pizzatowervita/pvr"
#endif
#ifndef VITA_APP0_TX_CACHE_ROOT
#define VITA_APP0_TX_CACHE_ROOT "app0:assets/texture-cache"
#endif
#ifndef VITA_APP0_PVR_ROOT
#define VITA_APP0_PVR_ROOT "app0:assets/pvr"
#endif
#ifndef VITA_TXTR_PATCH_ROOT
#define VITA_TXTR_PATCH_ROOT "app0:assets/txtr_patches"
#endif
#define VITA_MODERN_PVR3_MAGIC 0x03525650U
#define VITA_MODERN_PVR_BC3 11ULL
#define VITA_MODERN_PVR_SRGB 1U
#define VITA_PTXP_MAGIC 0x50585450U

#ifndef VITA_ROOM_MANIFEST_PATH
#define VITA_ROOM_MANIFEST_PATH                                                \
  "ux0:data/pizzatower/pizzatowervita/room-texture-manifest.rtm"
#endif

#include "pak_archive.h"

static char *vitaModernReadTextFile(const char *path, size_t *outSize) {
  SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
  if (fd < 0) {
    uint8_t *pakData = PakVfs_readFileAnyPath(path, outSize);
    return (char *)pakData;
  }
  SceOff end = sceIoLseek(fd, 0, SCE_SEEK_END);
  if (end <= 0 || sceIoLseek(fd, 0, SCE_SEEK_SET) < 0) {
    sceIoClose(fd);
    return nullptr;
  }
  char *data = (char *)malloc((size_t)end + 1U);
  if (data == nullptr) {
    sceIoClose(fd);
    return nullptr;
  }
  int got = sceIoRead(fd, data, (unsigned int)end);
  sceIoClose(fd);
  if (got != (int)end) {
    free(data);
    return nullptr;
  }
  data[end] = '\0';
  if (outSize != nullptr)
    *outSize = (size_t)end;
  return data;
}

static uint16_t *vitaRoomManifestParsePages(const char *csv, uint32_t *outCount,
                                            uint32_t textureCount,
                                            bool *flags) {
  if (outCount != nullptr)
    *outCount = 0;
  if (csv == nullptr || csv[0] == '\0')
    return nullptr;
  uint32_t capacity = 1;
  for (const char *p = csv; *p != '\0'; ++p)
    if (*p == ',')
      capacity++;
  uint16_t *pages = (uint16_t *)safeCalloc(capacity, sizeof(uint16_t));
  char *copy = safeStrdup(csv);
  uint32_t count = 0;
  char *save = nullptr;
  for (char *token = strtok_r(copy, ",", &save); token != nullptr;
       token = strtok_r(nullptr, ",", &save)) {
    long value = strtol(token, nullptr, 10);
    if (value < 0 || (uint32_t)value >= textureCount || value > UINT16_MAX)
      continue;
    pages[count++] = (uint16_t)value;
    if (flags != nullptr)
      flags[value] = true;
  }
  free(copy);
  if (outCount != nullptr)
    *outCount = count;
  return pages;
}

static int32_t vitaRoomManifestFindRoom(const GLRenderer *gl,
                                        const char *roomName) {
  if (gl == nullptr || roomName == nullptr)
    return -1;
  for (uint32_t i = 0; i < gl->roomManifestEntryCount; ++i) {
    if (gl->roomManifestEntries[i].name != nullptr &&
        strcmp(gl->roomManifestEntries[i].name, roomName) == 0)
      return (int32_t)i;
  }
  return -1;
}

static void vitaRoomManifestClearPreload(GLRenderer *gl) {
  if (gl == nullptr || gl->textureManifestPreload == nullptr)
    return;
  memset(gl->textureManifestPreload, 0, gl->textureCount * sizeof(bool));
  gl->roomManifestPreloadIndex = -1;
  gl->roomManifestPreloadCursor = 0;
}

static bool vitaRoomManifestLoad(GLRenderer *gl) {
  if (gl == nullptr || gl->textureCount == 0)
    return false;
  size_t size = 0;
  char *data = vitaModernReadTextFile(VITA_ROOM_MANIFEST_PATH, &size);
  if (data == nullptr || size < 7 || strncmp(data, "PTVRTM1", 7) != 0) {
    free(data);
    vitaModernLog("ROOM_STREAM manifest=missing_or_invalid fallback=lazy");
    return false;
  }
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
  unsigned int declaredPageCount = 0;
  if (sscanf(data, "PTVRTM1\t%u", &declaredPageCount) != 1 ||
      declaredPageCount != gl->textureCount) {
    free(data);
    vitaModernLog("ROOM_STREAM manifest=page_count_mismatch fallback=lazy");
    return false;
  }
#endif
  gl->textureManifestCore = (bool *)safeCalloc(gl->textureCount, sizeof(bool));
  gl->textureManifestGui = (bool *)safeCalloc(gl->textureCount, sizeof(bool));
  gl->textureManifestTransition =
      (bool *)safeCalloc(gl->textureCount, sizeof(bool));
  gl->textureManifestCurrentRoom =
      (bool *)safeCalloc(gl->textureCount, sizeof(bool));
  gl->textureManifestPreload =
      (bool *)safeCalloc(gl->textureCount, sizeof(bool));
  gl->textureManifestUnexpectedLogged =
      (bool *)safeCalloc(gl->textureCount, sizeof(bool));
  gl->textureManifestWidth =
      (uint16_t *)safeCalloc(gl->textureCount, sizeof(uint16_t));
  gl->textureManifestHeight =
      (uint16_t *)safeCalloc(gl->textureCount, sizeof(uint16_t));
  gl->roomManifestCurrentIndex = -1;
  gl->roomManifestPreloadIndex = -1;
  gl->roomManifestPreloadCursor = 0;

  char *saveLine = nullptr;
  uint32_t roomCapacity = 0;
  for (char *line = strtok_r(data, "\r\n", &saveLine); line != nullptr;
       line = strtok_r(nullptr, "\r\n", &saveLine)) {
    if (strncmp(line, "PTVRTM1", 7) == 0 || line[0] == 'B')
      continue;
    char *fields[5] = {0};
    uint32_t fieldCount = 0;
    char *saveField = nullptr;
    for (char *field = strtok_r(line, "\t", &saveField);
         field != nullptr && fieldCount < 5;
         field = strtok_r(nullptr, "\t", &saveField))
      fields[fieldCount++] = field;
    if (fieldCount < 2)
      continue;
    if ((fields[0][0] == 'C' || fields[0][0] == 'G' || fields[0][0] == 'T') &&
        fieldCount >= 2) {
      bool *flags = fields[0][0] == 'C'   ? gl->textureManifestCore
                    : fields[0][0] == 'G' ? gl->textureManifestGui
                                          : gl->textureManifestTransition;
      uint32_t ignored = 0;
      uint16_t *temporary = vitaRoomManifestParsePages(fields[1], &ignored,
                                                       gl->textureCount, flags);
      free(temporary);
    } else if (fields[0][0] == 'P' && fieldCount >= 5) {
      long page = strtol(fields[1], nullptr, 10);
      long width = strtol(fields[2], nullptr, 10);
      long height = strtol(fields[3], nullptr, 10);
      if (page >= 0 && (uint32_t)page < gl->textureCount) {
        gl->textureManifestWidth[page] =
            (uint16_t)(width > 65535 ? 65535 : width);
        gl->textureManifestHeight[page] =
            (uint16_t)(height > 65535 ? 65535 : height);
        if (strcmp(fields[4], "core") == 0)
          gl->textureManifestCore[page] = true;
        else if (strcmp(fields[4], "gui") == 0)
          gl->textureManifestGui[page] = true;
        else if (strcmp(fields[4], "transition") == 0)
          gl->textureManifestTransition[page] = true;
      }
    } else if (fields[0][0] == 'R' && fieldCount >= 3) {
      if (gl->roomManifestEntryCount == roomCapacity) {
        roomCapacity = roomCapacity == 0 ? 64U : roomCapacity * 2U;
        gl->roomManifestEntries = (PizzaRoomManifestEntry *)safeRealloc(
            gl->roomManifestEntries,
            roomCapacity * sizeof(PizzaRoomManifestEntry));
      }
      PizzaRoomManifestEntry *entry =
          &gl->roomManifestEntries[gl->roomManifestEntryCount++];
      memset(entry, 0, sizeof(*entry));
      entry->name = safeStrdup(fields[1]);
      entry->qualityCeiling = PIZZA_TEXTURE_QUALITY_HIGH;
      const char *pagesField = fields[2];
      if (fieldCount >= 4) {
        if (strcmp(fields[2], "medium") == 0)
          entry->qualityCeiling = PIZZA_TEXTURE_QUALITY_MEDIUM;
        else if (strcmp(fields[2], "low") == 0)
          entry->qualityCeiling = PIZZA_TEXTURE_QUALITY_LOW;
        pagesField = fields[3];
      }
      entry->pages = vitaRoomManifestParsePages(pagesField, &entry->pageCount,
                                                gl->textureCount, nullptr);
    }
  }
  free(data);
  gl->roomManifestLoaded = true;
  char line[160];
  snprintf(line, sizeof(line),
           "ROOM_STREAM manifest=loaded rooms=%u pages=%u budget_mib=%u "
           "transient_mib=8",
           gl->roomManifestEntryCount, gl->textureCount,
           (unsigned int)(PizzaRoomStreaming_residentBudgetBytes() /
                          (1024ULL * 1024ULL)));
  vitaModernLog(line);
  return true;
}

static uint32_t vitaModernReadU32(const uint8_t *bytes) {
  return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
         ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static uint64_t vitaModernReadU64(const uint8_t *bytes) {
  return (uint64_t)vitaModernReadU32(bytes) |
         ((uint64_t)vitaModernReadU32(bytes + 4) << 32);
}

static bool vitaModernApp0HasTextureCache(void) {
  static int8_t cached = -1;
  if (cached < 0) {
    SceIoStat st;
    cached = (sceIoGetstat(VITA_APP0_TX_CACHE_ROOT "/page_000.r444", &st) >= 0)
                 ? 1
                 : 0;
  }
  return cached != 0;
}

static SceUID vitaModernOpenSlice(const char *path, uint64_t *outBaseOff,
                                  uint64_t *outSize) {
  if (outBaseOff != nullptr)
    *outBaseOff = 0;
  if (outSize != nullptr)
    *outSize = 0;
  SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
  if (fd >= 0) {
    if (outSize != nullptr) {
      SceOff sz = sceIoLseek(fd, 0, SCE_SEEK_END);
      sceIoLseek(fd, 0, SCE_SEEK_SET);
      *outSize = sz > 0 ? (uint64_t)sz : 0;
    }
    return fd;
  }
  const char *pakPath = nullptr;
  uint64_t pakOff = 0;
  uint64_t pakSize = 0;
  if (PakVfs_findAnyPath(path, &pakPath, &pakOff, &pakSize)) {
    fd = sceIoOpen(pakPath, SCE_O_RDONLY, 0);
    if (fd >= 0) {
      if (sceIoLseek(fd, (SceOff)pakOff, SCE_SEEK_SET) < 0) {
        sceIoClose(fd);
        return -1;
      }
      if (outBaseOff != nullptr)
        *outBaseOff = pakOff;
      if (outSize != nullptr)
        *outSize = pakSize;
      return fd;
    }
  }
  return -1;
}

static SceUID vitaModernOpenPreparedBc3File(uint32_t pageId,
                                            uint64_t *outBaseOff,
                                            uint64_t *outSize) {
  char path[192];
  if (vitaModernApp0HasTextureCache()) {
    snprintf(path, sizeof(path), VITA_APP0_PVR_ROOT "/page_%03u.bc3.pvr",
             pageId);
    SceUID fd = vitaModernOpenSlice(path, outBaseOff, outSize);
    if (fd >= 0)
      return fd;
  }
  snprintf(path, sizeof(path), VITA_MODERN_PVR_ROOT "/page_%03u.bc3.pvr",
           pageId);
  SceUID fd = vitaModernOpenSlice(path, outBaseOff, outSize);
  if (fd >= 0)
    return fd;
  if (!vitaModernApp0HasTextureCache()) {
    snprintf(path, sizeof(path), VITA_APP0_PVR_ROOT "/page_%03u.bc3.pvr",
             pageId);
    fd = vitaModernOpenSlice(path, outBaseOff, outSize);
  }
  return fd;
}

static bool vitaModernReadPreparedHeader(const Texture *txtr, uint32_t pageId,
                                         VitaModernTextureCacheHeader *header) {
  char path[192];
  SceUID fd = -1;
  if (vitaModernApp0HasTextureCache()) {
    snprintf(path, sizeof(path), VITA_APP0_TX_CACHE_ROOT "/page_%03u.r444",
             pageId);
    fd = vitaModernOpenSlice(path, nullptr, nullptr);
  }
  if (fd < 0) {
    snprintf(path, sizeof(path), VITA_MODERN_TX_CACHE_ROOT "/page_%03u.r444",
             pageId);
    fd = vitaModernOpenSlice(path, nullptr, nullptr);
  }
  if (fd < 0)
    return false;
  int got = sceIoRead(fd, header, sizeof(*header));
  sceIoClose(fd);
  return got == sizeof(*header) &&
         header->magic == VITA_MODERN_TX_CACHE_MAGIC &&
         header->sourceSize == txtr->blobSize &&
         header->sourceOffset == txtr->blobOffset && header->width > 0 &&
         header->height > 0 && header->width <= 4096 && header->height <= 4096;
}

static void vitaModernPreparedPath(char *path, size_t pathSize, uint32_t pageId,
                                   PizzaTextureQuality quality) {
  if (quality == PIZZA_TEXTURE_QUALITY_HIGH)
    snprintf(path, pathSize, VITA_MODERN_TX_CACHE_ROOT "/page_%03u.r444",
             pageId);
  else
    snprintf(path, pathSize, VITA_MODERN_TX_CACHE_ROOT "/%s/page_%03u.r444",
             PizzaTextureQuality_profileName(quality), pageId);
}

static uint16_t *vitaModernDownscaleR444Nearest(const uint16_t *src, int srcW,
                                                int srcH,
                                                PizzaTextureQuality quality,
                                                int *outW, int *outH) {
  if (src == nullptr || srcW <= 0 || srcH <= 0 || outW == nullptr ||
      outH == nullptr)
    return nullptr;
  uint32_t dstW =
      PizzaTextureQuality_physicalExtent((uint32_t)srcW, quality, 4);
  uint32_t dstH =
      PizzaTextureQuality_physicalExtent((uint32_t)srcH, quality, 4);
  if (dstW == (uint32_t)srcW && dstH == (uint32_t)srcH) {
    size_t bytes = (size_t)srcW * (size_t)srcH * sizeof(uint16_t);
    uint16_t *copy = (uint16_t *)malloc(bytes);
    if (copy != nullptr)
      memcpy(copy, src, bytes);
    *outW = srcW;
    *outH = srcH;
    return copy;
  }
  uint16_t *dst =
      (uint16_t *)malloc((size_t)dstW * (size_t)dstH * sizeof(uint16_t));
  if (dst == nullptr)
    return nullptr;
  for (uint32_t y = 0; y < dstH; ++y) {
    uint32_t sy = (uint32_t)(((uint64_t)y * (uint64_t)srcH) / dstH);
    if (sy >= (uint32_t)srcH)
      sy = (uint32_t)srcH - 1U;
    for (uint32_t x = 0; x < dstW; ++x) {
      uint32_t sx = (uint32_t)(((uint64_t)x * (uint64_t)srcW) / dstW);
      if (sx >= (uint32_t)srcW)
        sx = (uint32_t)srcW - 1U;
      dst[(size_t)y * dstW + x] = src[(size_t)sy * (uint32_t)srcW + sx];
    }
  }
  *outW = (int)dstW;
  *outH = (int)dstH;
  return dst;
}

static bool vitaModernPageHasPatch(uint32_t pageId) {
  char path[192];
  snprintf(path, sizeof(path), VITA_TXTR_PATCH_ROOT "/page_%03u.patch", pageId);
  SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
  if (fd >= 0) {
    sceIoClose(fd);
    return true;
  }
  return false;
}

static bool vitaModernProbePreparedTexture(const Texture *txtr, uint32_t pageId,
                                           PizzaTextureQuality quality,
                                           int *width, int *height,
                                           int *outLogicalW, int *outLogicalH) {
  if (vitaModernPageHasPatch(pageId))
    return false;
  char path[192];
  SceUID fd = -1;
  uint64_t sliceSize = 0;
  if (vitaModernApp0HasTextureCache()) {
    if (quality == PIZZA_TEXTURE_QUALITY_HIGH)
      snprintf(path, sizeof(path), VITA_APP0_TX_CACHE_ROOT "/page_%03u.r444",
               pageId);
    else
      snprintf(path, sizeof(path), VITA_APP0_TX_CACHE_ROOT "/%s/page_%03u.r444",
               PizzaTextureQuality_profileName(quality), pageId);
    fd = vitaModernOpenSlice(path, nullptr, &sliceSize);
    if (fd >= 0 &&
        sliceSize <= (uint64_t)sizeof(VitaModernTextureCacheHeader)) {
      sceIoClose(fd);
      fd = -1;
    }
  }
  if (fd < 0) {
    vitaModernPreparedPath(path, sizeof(path), pageId, quality);
    fd = vitaModernOpenSlice(path, nullptr, &sliceSize);
    if (fd >= 0 &&
        sliceSize <= (uint64_t)sizeof(VitaModernTextureCacheHeader)) {
      sceIoClose(fd);
      fd = -1;
    }
  }
  if (fd < 0)
    return false;
  VitaModernTextureCacheHeader header;
  int got = sceIoRead(fd, &header, sizeof(header));
  if (got != sizeof(header) ||
      (header.magic != VITA_MODERN_TX_CACHE_MAGIC &&
       header.magic != VITA_MODERN_TX_CACHE_MAGIC_V2) ||
      header.sourceSize != txtr->blobSize ||
      header.sourceOffset != txtr->blobOffset || header.width == 0 ||
      header.height == 0 || header.width > 4096 || header.height > 4096) {
    sceIoClose(fd);
    return false;
  }
  uint32_t logicalW = header.width;
  uint32_t logicalH = header.height;
  if (header.magic == VITA_MODERN_TX_CACHE_MAGIC_V2) {
    uint32_t dims[2] = {0, 0};
    if (sceIoRead(fd, dims, sizeof(dims)) != sizeof(dims) || dims[0] == 0 ||
        dims[1] == 0 || dims[0] > 4096 || dims[1] > 4096) {
      sceIoClose(fd);
      return false;
    }
    logicalW = dims[0];
    logicalH = dims[1];
  } else if (quality != PIZZA_TEXTURE_QUALITY_HIGH) {
    VitaModernTextureCacheHeader highHdr;
    if (vitaModernReadPreparedHeader(txtr, pageId, &highHdr)) {
      logicalW = highHdr.width;
      logicalH = highHdr.height;
    } else if (quality == PIZZA_TEXTURE_QUALITY_MEDIUM) {
      logicalW = header.width * 2U;
      logicalH = header.height * 2U;
    } else if (quality == PIZZA_TEXTURE_QUALITY_LOW) {
      logicalW = header.width * 4U;
      logicalH = header.height * 4U;
    }
  }
  sceIoClose(fd);
  if (width != nullptr)
    *width = (int)header.width;
  if (height != nullptr)
    *height = (int)header.height;
  if (outLogicalW != nullptr)
    *outLogicalW = (int)logicalW;
  if (outLogicalH != nullptr)
    *outLogicalH = (int)logicalH;
  return true;
}

static bool vitaReclaimBc3Payload(void *context);

static uint16_t *
vitaModernLoadPreparedTexture(GLRenderer *gl, const Texture *txtr,
                              uint32_t pageId, PizzaTextureQuality quality,
                              int *width, int *height, int *outLogicalW,
                              int *outLogicalH) {
  if (vitaModernPageHasPatch(pageId))
    return nullptr;
  char path[192];
  SceUID fd = -1;
  uint64_t sliceSize = 0;
  if (vitaModernApp0HasTextureCache()) {
    if (quality == PIZZA_TEXTURE_QUALITY_HIGH)
      snprintf(path, sizeof(path), VITA_APP0_TX_CACHE_ROOT "/page_%03u.r444",
               pageId);
    else
      snprintf(path, sizeof(path), VITA_APP0_TX_CACHE_ROOT "/%s/page_%03u.r444",
               PizzaTextureQuality_profileName(quality), pageId);
    fd = vitaModernOpenSlice(path, nullptr, &sliceSize);
    if (fd >= 0 &&
        sliceSize <= (uint64_t)sizeof(VitaModernTextureCacheHeader)) {
      sceIoClose(fd);
      fd = -1;
    }
  }
  if (fd < 0) {
    vitaModernPreparedPath(path, sizeof(path), pageId, quality);
    fd = vitaModernOpenSlice(path, nullptr, &sliceSize);
    if (fd >= 0 &&
        sliceSize <= (uint64_t)sizeof(VitaModernTextureCacheHeader)) {
      sceIoClose(fd);
      fd = -1;
    }
  }
  if (fd < 0)
    return nullptr;
  VitaModernTextureCacheHeader header;
  int got = sceIoRead(fd, &header, sizeof(header));
  if (got != sizeof(header) ||
      (header.magic != VITA_MODERN_TX_CACHE_MAGIC &&
       header.magic != VITA_MODERN_TX_CACHE_MAGIC_V2) ||
      header.sourceSize != txtr->blobSize ||
      header.sourceOffset != txtr->blobOffset || header.width == 0 ||
      header.height == 0 || header.width > 4096 || header.height > 4096) {
    sceIoClose(fd);
    return nullptr;
  }
  uint32_t logicalW = header.width;
  uint32_t logicalH = header.height;
  if (header.magic == VITA_MODERN_TX_CACHE_MAGIC_V2) {
    uint32_t dims[2] = {0, 0};
    if (sceIoRead(fd, dims, sizeof(dims)) != sizeof(dims) || dims[0] == 0 ||
        dims[1] == 0 || dims[0] > 4096 || dims[1] > 4096) {
      sceIoClose(fd);
      return nullptr;
    }
    logicalW = dims[0];
    logicalH = dims[1];
  } else if (quality != PIZZA_TEXTURE_QUALITY_HIGH) {
    VitaModernTextureCacheHeader highHdr;
    if (vitaModernReadPreparedHeader(txtr, pageId, &highHdr)) {
      logicalW = highHdr.width;
      logicalH = highHdr.height;
    } else if (quality == PIZZA_TEXTURE_QUALITY_MEDIUM) {
      logicalW = header.width * 2U;
      logicalH = header.height * 2U;
    } else if (quality == PIZZA_TEXTURE_QUALITY_LOW) {
      logicalW = header.width * 4U;
      logicalH = header.height * 4U;
    }
  }
  size_t bytes =
      (size_t)header.width * (size_t)header.height * sizeof(uint16_t);
  uint16_t *pixels = (uint16_t *)PizzaOptionalAllocation_allocate(
      bytes, malloc, gl != nullptr ? vitaReclaimBc3Payload : NULL, gl);
  if (pixels == nullptr ||
      sceIoRead(fd, pixels, (unsigned int)bytes) != (int)bytes) {
    free(pixels);
    sceIoClose(fd);
    return nullptr;
  }
  sceIoClose(fd);
  *width = (int)header.width;
  *height = (int)header.height;
  if (outLogicalW != nullptr)
    *outLogicalW = (int)logicalW;
  if (outLogicalH != nullptr)
    *outLogicalH = (int)logicalH;
  return pixels;
}

static bool vitaModernProbePreparedBc3(const Texture *txtr, uint32_t pageId,
                                       int *width, int *height,
                                       uint64_t *payloadBytes) {
  if (vitaModernPageHasPatch(pageId))
    return false;
  VitaModernTextureCacheHeader paired;
  if (!vitaModernReadPreparedHeader(txtr, pageId, &paired) ||
      !PizzaVitaTexturePolicy_useBc3ForPage(pageId, paired.width, paired.height,
                                            true))
    return false;

  uint64_t baseOff = 0;
  uint64_t sliceSize = 0;
  SceUID fd = vitaModernOpenPreparedBc3File(pageId, &baseOff, &sliceSize);
  if (fd < 0)
    return false;
  uint8_t header[52];
  int got = sceIoRead(fd, header, sizeof(header));
  uint32_t metadata =
      got == sizeof(header) ? vitaModernReadU32(header + 48) : 0;
  uint32_t pvrHeight =
      got == sizeof(header) ? vitaModernReadU32(header + 24) : 0;
  uint32_t pvrWidth =
      got == sizeof(header) ? vitaModernReadU32(header + 28) : 0;
  uint64_t expected =
      PizzaVitaTexturePolicy_bc3Bytes(paired.width, paired.height);
  sceIoClose(fd);
  bool valid = got == sizeof(header) &&
               vitaModernReadU32(header) == VITA_MODERN_PVR3_MAGIC &&
               vitaModernReadU32(header + 4) == 0 &&
               vitaModernReadU64(header + 8) == VITA_MODERN_PVR_BC3 &&
               vitaModernReadU32(header + 16) == VITA_MODERN_PVR_SRGB &&
               vitaModernReadU32(header + 20) == 0 &&
               pvrWidth == paired.width && pvrHeight == paired.height &&
               vitaModernReadU32(header + 32) == 1 &&
               vitaModernReadU32(header + 36) == 1 &&
               vitaModernReadU32(header + 40) == 1 &&
               vitaModernReadU32(header + 44) == 1 &&
               sliceSize == (52ULL + (uint64_t)metadata + expected);
  if (!valid)
    return false;
  *width = (int)paired.width;
  *height = (int)paired.height;
  *payloadBytes = expected;
  return true;
}

static uint8_t *vitaModernLoadPreparedBc3(GLRenderer *gl, const Texture *txtr,
                                          uint32_t pageId, int *width,
                                          int *height, uint64_t *payloadBytes) {
  VitaModernTextureCacheHeader paired;
  if (!vitaModernReadPreparedHeader(txtr, pageId, &paired) ||
      !PizzaVitaTexturePolicy_useBc3ForPage(pageId, paired.width, paired.height,
                                            true))
    return nullptr;

  uint64_t baseOff = 0;
  uint64_t sliceSize = 0;
  SceUID fd = vitaModernOpenPreparedBc3File(pageId, &baseOff, &sliceSize);
  if (fd < 0)
    return nullptr;
  uint8_t header[52];
  int got = sceIoRead(fd, header, sizeof(header));
  uint32_t metadata =
      got == sizeof(header) ? vitaModernReadU32(header + 48) : 0;
  uint32_t pvrHeight =
      got == sizeof(header) ? vitaModernReadU32(header + 24) : 0;
  uint32_t pvrWidth =
      got == sizeof(header) ? vitaModernReadU32(header + 28) : 0;
  uint64_t expected =
      PizzaVitaTexturePolicy_bc3Bytes(paired.width, paired.height);
  bool valid = got == sizeof(header) &&
               vitaModernReadU32(header) == VITA_MODERN_PVR3_MAGIC &&
               vitaModernReadU32(header + 4) == 0 &&
               vitaModernReadU64(header + 8) == VITA_MODERN_PVR_BC3 &&
               vitaModernReadU32(header + 16) == VITA_MODERN_PVR_SRGB &&
               vitaModernReadU32(header + 20) == 0 &&
               pvrWidth == paired.width && pvrHeight == paired.height &&
               vitaModernReadU32(header + 32) == 1 &&
               vitaModernReadU32(header + 36) == 1 &&
               vitaModernReadU32(header + 40) == 1 &&
               vitaModernReadU32(header + 44) == 1 &&
               sliceSize == (52ULL + (uint64_t)metadata + expected);
  if (!valid || sceIoLseek(fd, (SceOff)(baseOff + 52ULL + (uint64_t)metadata),
                           SCE_SEEK_SET) < 0) {
    sceIoClose(fd);
    return nullptr;
  }
  uint8_t *payload = (uint8_t *)PizzaOptionalAllocation_allocate(
      (size_t)expected, malloc, gl != nullptr ? vitaReclaimBc3Payload : NULL,
      gl);
  if (payload == nullptr ||
      sceIoRead(fd, payload, (unsigned int)expected) != (int)expected) {
    free(payload);
    sceIoClose(fd);
    return nullptr;
  }
  sceIoClose(fd);
  *width = (int)paired.width;
  *height = (int)paired.height;
  *payloadBytes = expected;
  return payload;
}

static void vitaModernSavePreparedTexture(const Texture *txtr, uint32_t pageId,
                                          PizzaTextureQuality quality,
                                          int width, int height, int logicalW,
                                          int logicalH,
                                          const uint16_t *pixels) {
  sceIoMkdir(VITA_MODERN_TX_CACHE_ROOT, 0777);
  if (quality != PIZZA_TEXTURE_QUALITY_HIGH) {
    char dir[192];
    snprintf(dir, sizeof(dir), VITA_MODERN_TX_CACHE_ROOT "/%s",
             PizzaTextureQuality_profileName(quality));
    sceIoMkdir(dir, 0777);
  }
  char path[192];
  vitaModernPreparedPath(path, sizeof(path), pageId, quality);
  SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
  if (fd < 0)
    return;
  size_t bytes = (size_t)width * (size_t)height * sizeof(uint16_t);
  if (quality == PIZZA_TEXTURE_QUALITY_HIGH) {
    VitaModernTextureCacheHeader header = {VITA_MODERN_TX_CACHE_MAGIC,
                                           txtr->blobSize, txtr->blobOffset,
                                           (uint32_t)width, (uint32_t)height};
    sceIoWrite(fd, &header, sizeof(header));
  } else {
    VitaModernTextureCacheHeaderV2 header = {
        VITA_MODERN_TX_CACHE_MAGIC_V2,
        txtr->blobSize,
        txtr->blobOffset,
        (uint32_t)width,
        (uint32_t)height,
        (uint32_t)(logicalW > 0 ? logicalW : width),
        (uint32_t)(logicalH > 0 ? logicalH : height)};
    sceIoWrite(fd, &header, sizeof(header));
  }
  sceIoWrite(fd, pixels, (unsigned int)bytes);
  sceIoClose(fd);
}

static void vitaModernWriteU32(uint8_t *dst, uint32_t v) {
  dst[0] = (uint8_t)(v & 0xFFU);
  dst[1] = (uint8_t)((v >> 8) & 0xFFU);
  dst[2] = (uint8_t)((v >> 16) & 0xFFU);
  dst[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void vitaModernWriteU64(uint8_t *dst, uint64_t v) {
  vitaModernWriteU32(dst, (uint32_t)(v & 0xFFFFFFFFULL));
  vitaModernWriteU32(dst + 4, (uint32_t)(v >> 32));
}

static uint16_t vitaModernPackRgb565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((uint16_t)(r >> 3) << 11) | ((uint16_t)(g >> 2) << 5) |
                    (uint16_t)(b >> 3));
}

static void vitaModernUnpackRgb565(uint16_t c, int *r, int *g, int *b) {
  int r5 = (c >> 11) & 31;
  int g6 = (c >> 5) & 63;
  int b5 = c & 31;
  *r = (r5 << 3) | (r5 >> 2);
  *g = (g6 << 2) | (g6 >> 4);
  *b = (b5 << 3) | (b5 >> 2);
}

static void vitaModernEncodeBc3Block(const uint8_t *rgba, int strideBytes,
                                     uint8_t *outBlock) {
  uint8_t minA = 255, maxA = 0;
  uint8_t minR = 255, minG = 255, minB = 255;
  uint8_t maxR = 0, maxG = 0, maxB = 0;
  bool anyOpaque = false;
  uint8_t px[16][4];

  for (int py = 0; py < 4; ++py) {
    const uint8_t *row = rgba + (size_t)py * (size_t)strideBytes;
    for (int pxIdx = 0; pxIdx < 4; ++pxIdx) {
      int i = py * 4 + pxIdx;
      uint8_t r = row[pxIdx * 4 + 0];
      uint8_t g = row[pxIdx * 4 + 1];
      uint8_t b = row[pxIdx * 4 + 2];
      uint8_t a = row[pxIdx * 4 + 3];
      px[i][0] = r;
      px[i][1] = g;
      px[i][2] = b;
      px[i][3] = a;
      if (a < minA)
        minA = a;
      if (a > maxA)
        maxA = a;
      if (a > 0) {
        anyOpaque = true;
        if (r < minR)
          minR = r;
        if (g < minG)
          minG = g;
        if (b < minB)
          minB = b;
        if (r > maxR)
          maxR = r;
        if (g > maxG)
          maxG = g;
        if (b > maxB)
          maxB = b;
      }
    }
  }

  if (maxA == 0) {
    memset(outBlock, 0, 16);
    return;
  }

  /* Alpha block (DXT5): 2 bytes endpoints + 6 bytes (16 x 3-bit indices). */
  outBlock[0] = maxA;
  outBlock[1] = minA;
  if (maxA == minA) {
    memset(outBlock + 2, 0, 6);
  } else {
    uint64_t alphaBits = 0;
    int aTable[8];
    aTable[0] = maxA;
    aTable[1] = minA;
    for (int k = 1; k <= 6; ++k)
      aTable[k + 1] = ((7 - k) * (int)maxA + k * (int)minA) / 7;
    for (int i = 0; i < 16; ++i) {
      int a = px[i][3];
      int bestIdx = 0;
      int bestErr = abs(a - aTable[0]);
      for (int k = 1; k < 8; ++k) {
        int err = abs(a - aTable[k]);
        if (err < bestErr) {
          bestErr = err;
          bestIdx = k;
        }
      }
      alphaBits |= ((uint64_t)bestIdx) << (3 * i);
    }
    for (int i = 0; i < 6; ++i)
      outBlock[2 + i] = (uint8_t)((alphaBits >> (8 * i)) & 0xFFU);
  }

  /* Color block (DXT1 4-color mode: c0 > c1). */
  uint16_t c0 = 0, c1 = 0;
  if (anyOpaque) {
    c0 = vitaModernPackRgb565(maxR, maxG, maxB);
    c1 = vitaModernPackRgb565(minR, minG, minB);
    if (c0 < c1) {
      uint16_t tmp = c0;
      c0 = c1;
      c1 = tmp;
    }
  }
  outBlock[8] = (uint8_t)(c0 & 0xFFU);
  outBlock[9] = (uint8_t)(c0 >> 8);
  outBlock[10] = (uint8_t)(c1 & 0xFFU);
  outBlock[11] = (uint8_t)(c1 >> 8);

  if (c0 == c1) {
    vitaModernWriteU32(outBlock + 12, 0);
    return;
  }

  uint32_t colorBits = 0;
  {
    int pal[4][3];
    vitaModernUnpackRgb565(c0, &pal[0][0], &pal[0][1], &pal[0][2]);
    vitaModernUnpackRgb565(c1, &pal[1][0], &pal[1][1], &pal[1][2]);
    for (int c = 0; c < 3; ++c) {
      pal[2][c] = (2 * pal[0][c] + pal[1][c]) / 3;
      pal[3][c] = (pal[0][c] + 2 * pal[1][c]) / 3;
    }
    for (int i = 0; i < 16; ++i) {
      if (px[i][3] == 0)
        continue;
      int bestIdx = 0;
      int bestErr = INT32_MAX;
      for (int k = 0; k < 4; ++k) {
        int dr = (int)px[i][0] - pal[k][0];
        int dg = (int)px[i][1] - pal[k][1];
        int db = (int)px[i][2] - pal[k][2];
        int err = dr * dr + dg * dg + db * db;
        if (err < bestErr) {
          bestErr = err;
          bestIdx = k;
        }
      }
      colorBits |= ((uint32_t)bestIdx) << (2 * i);
    }
  }
  vitaModernWriteU32(outBlock + 12, colorBits);
}

static uint8_t *vitaModernCompressAndSaveBc3(const Texture *txtr,
                                             uint32_t pageId, int width,
                                             int height, const uint8_t *rgba,
                                             uint64_t *outBytes) {
  if (rgba == nullptr || width <= 0 || height <= 0 || (width & 3) != 0 ||
      (height & 3) != 0)
    return nullptr;
  uint64_t bc3Bytes =
      PizzaVitaTexturePolicy_bc3Bytes((uint32_t)width, (uint32_t)height);
  uint8_t *payload = (uint8_t *)malloc((size_t)bc3Bytes);
  if (payload == nullptr)
    return nullptr;
  int blocksX = width >> 2;
  int blocksY = height >> 2;
  int strideBytes = width * 4;
  uint8_t *dst = payload;
  for (int by = 0; by < blocksY; ++by) {
    const uint8_t *rowPtr = rgba + (size_t)(by * 4) * (size_t)strideBytes;
    for (int bx = 0; bx < blocksX; ++bx) {
      vitaModernEncodeBc3Block(rowPtr + (size_t)(bx * 4) * 4ULL, strideBytes,
                               dst);
      dst += 16;
    }
  }

  sceIoMkdir(VITA_MODERN_TX_CACHE_ROOT, 0777);
  sceIoMkdir(VITA_MODERN_PVR_ROOT, 0777);
  if (!vitaModernPageHasPatch(pageId)) {
    char hdrPath[192];
    snprintf(hdrPath, sizeof(hdrPath),
             VITA_MODERN_TX_CACHE_ROOT "/page_%03u.r444", pageId);
    SceUID hfd =
        sceIoOpen(hdrPath, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (hfd >= 0) {
      VitaModernTextureCacheHeader header = {VITA_MODERN_TX_CACHE_MAGIC,
                                             txtr->blobSize, txtr->blobOffset,
                                             (uint32_t)width, (uint32_t)height};
      sceIoWrite(hfd, &header, sizeof(header));
      sceIoClose(hfd);
    }

    char pvrPath[192];
    snprintf(pvrPath, sizeof(pvrPath),
             VITA_MODERN_PVR_ROOT "/page_%03u.bc3.pvr", pageId);
    SceUID pfd =
        sceIoOpen(pvrPath, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (pfd >= 0) {
      uint8_t pvrHeader[52] = {0};
      vitaModernWriteU32(pvrHeader + 0, VITA_MODERN_PVR3_MAGIC);
      vitaModernWriteU32(pvrHeader + 4, 0);
      vitaModernWriteU64(pvrHeader + 8, VITA_MODERN_PVR_BC3);
      vitaModernWriteU32(pvrHeader + 16, VITA_MODERN_PVR_SRGB);
      vitaModernWriteU32(pvrHeader + 20, 0);
      vitaModernWriteU32(pvrHeader + 24, (uint32_t)height);
      vitaModernWriteU32(pvrHeader + 28, (uint32_t)width);
      vitaModernWriteU32(pvrHeader + 32, 1);
      vitaModernWriteU32(pvrHeader + 36, 1);
      vitaModernWriteU32(pvrHeader + 40, 1);
      vitaModernWriteU32(pvrHeader + 44, 1);
      vitaModernWriteU32(pvrHeader + 48, 0);
      sceIoWrite(pfd, pvrHeader, sizeof(pvrHeader));
      sceIoWrite(pfd, payload, (unsigned int)bc3Bytes);
      sceIoClose(pfd);
    }
  }
  if (outBytes != nullptr)
    *outBytes = bc3Bytes;
  return payload;
}

static bool g_vitaSuppressTextureLog = false;

static void vitaModernTextureLog(uint32_t pageId, int width, int height,
                                 const char *phase) {
  if (g_vitaSuppressTextureLog)
    return;
#if defined(PIZZA_19_PLUS)
  if (phase != nullptr &&
      (strcmp(phase, "upload_bc3") == 0 || strcmp(phase, "upload_r444") == 0 ||
       strcmp(phase, "deferred_cache_budget") == 0 ||
       strcmp(phase, "cached_bc3") == 0)) {
    return;
  }
#endif
  char line[128];
  snprintf(line, sizeof(line), "TXTR page=%u size=%dx%d phase=%s", pageId,
           width, height, phase);
  vitaModernLog(line);
}

static void vitaModernApplyTxtrPatch(uint32_t pageId, uint8_t *pixels, int w,
                                     int h) {
  if (pixels == nullptr || w <= 0 || h <= 0)
    return;
  char path[192];
  snprintf(path, sizeof(path), VITA_TXTR_PATCH_ROOT "/page_%03u.patch", pageId);
  SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
  if (fd < 0)
    return;
  uint32_t header[4];
  if (sceIoRead(fd, header, sizeof(header)) != sizeof(header) ||
      header[0] != VITA_PTXP_MAGIC || header[1] != (uint32_t)w ||
      header[2] != (uint32_t)h) {
    sceIoClose(fd);
    return;
  }
  uint32_t patchCount = header[3];
  for (uint32_t p = 0; p < patchCount; ++p) {
    uint16_t rect[4];
    if (sceIoRead(fd, rect, sizeof(rect)) != sizeof(rect))
      break;
    uint16_t rx = rect[0], ry = rect[1], rw = rect[2], rh = rect[3];
    if (rw == 0 || rh == 0 || (uint32_t)rx + rw > (uint32_t)w ||
        (uint32_t)ry + rh > (uint32_t)h)
      break;
    size_t patchBytes = (size_t)rw * (size_t)rh * 4U;
    uint8_t *buf = (uint8_t *)malloc(patchBytes);
    if (buf == nullptr)
      break;
    if (sceIoRead(fd, buf, (unsigned int)patchBytes) == (int)patchBytes) {
      for (uint32_t row = 0; row < rh; ++row) {
        memcpy(pixels + (((size_t)(ry + row) * (size_t)w) + rx) * 4U,
               buf + ((size_t)row * (size_t)rw) * 4U, (size_t)rw * 4U);
      }
    }
    free(buf);
  }
  sceIoClose(fd);
  vitaModernTextureLog(pageId, w, h, "applied_txtr_patch");
}
#else
#define vitaModernLog(message) ((void)0)
#endif

#include "gl_wrappers.h"
#include "pizza_vita_shader_policy.h"
#include "texture_cache_policy.h"

#if defined(PLATFORM_VITA)
static const char *pizzaVitaAlphaFixVertexShader =
    "#version 100\n"
    "precision highp float;\n"
    "attribute vec3 in_Position;\n"
    "attribute vec4 in_Colour;\n"
    "attribute vec2 in_TextureCoord;\n"
    "uniform mat4 gm_Matrices[5];\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  gl_Position = gm_Matrices[4] * vec4(in_Position, 1.0);\n"
    "  v_vColour = in_Colour;\n"
    "  v_vTexcoord = in_TextureCoord;\n"
    "}\n";

static const char *pizzaVitaAlphaFixFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 col = v_vColour * texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  gl_FragColor = vec4(col.rgb * col.a, col.a);\n"
    "}\n";

static const char *pizzaVitaPalSwapperVertexShader =
    "#version 100\n"
    "precision highp float;\n"
    "attribute vec2 in_Position;\n"
    "attribute vec4 in_Colour;\n"
    "attribute vec2 in_TextureCoord;\n"
    "uniform mat4 gm_Matrices[5];\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  gl_Position = gm_Matrices[4] * vec4(in_Position, 0.0, 1.0);\n"
    "  v_vColour = in_Colour;\n"
    "  v_vTexcoord = in_TextureCoord;\n"
    "}\n";

#if defined(WOH_VITA)
typedef struct {
  bool valid;
  float uvYMin;
  float uvYMax;
  int32_t count;
  float rgb[128][5][3];
} WohPaletteTable;

static WohPaletteTable s_wohPalTables[2];
static int32_t s_wohPalShaderIndex = -1;
static GLint s_wohPalUniformLoc[5] = {-1, -1, -1, -1, -1};
static float s_wohPalLastUvY = -1.0f;
static int32_t s_wohPalLastTable = -1;
static int32_t s_wohPalLastIndex = -1;
static bool s_wohPalAppliedOnProgram = false;

static void wohExtractPaletteTablesFromPage3(DataWin *dw, const uint8_t *pixels,
                                             int w, int h) {
  if (dw == nullptr || pixels == nullptr || w <= 0 || h <= 0)
    return;
  const char *names[2] = {"pal_sprite_1bit", "pal_sprite_2bit"};
  for (int t = 0; t < 2; ++t) {
    s_wohPalTables[t].valid = false;
    for (uint32_t si = 0; si < dw->sprt.count; ++si) {
      Sprite *spr = &dw->sprt.sprites[si];
      if (spr->name == nullptr || strcmp(spr->name, names[t]) != 0)
        continue;
      if (spr->textureCount == 0 || spr->tpagIndices == nullptr)
        break;
      int32_t tpagIdx = spr->tpagIndices[0];
      if (tpagIdx < 0 || (uint32_t)tpagIdx >= dw->tpag.count)
        break;
      TexturePageItem *tp = &dw->tpag.items[tpagIdx];
      if (tp->texturePageId != 3 || tp->sourceHeight < 5 || tp->sourceWidth <= 0)
        break;
      int32_t cols = tp->sourceWidth;
      if (cols > 128)
        cols = 128;
      for (int32_t col = 0; col < cols; ++col) {
        int pxX = (int)tp->sourceX + col;
        if (pxX < 0 || pxX >= w)
          continue;
        for (int row = 0; row < 5; ++row) {
          int pxY = (int)tp->sourceY + row;
          if (pxY < 0 || pxY >= h)
            continue;
          size_t off = ((size_t)pxY * (size_t)w + (size_t)pxX) * 4U;
          s_wohPalTables[t].rgb[col][row][0] = (float)pixels[off + 0] / 255.0f;
          s_wohPalTables[t].rgb[col][row][1] = (float)pixels[off + 1] / 255.0f;
          s_wohPalTables[t].rgb[col][row][2] = (float)pixels[off + 2] / 255.0f;
        }
      }
      s_wohPalTables[t].count = cols;
      s_wohPalTables[t].uvYMin = ((float)tp->sourceY - 1.0f) / (float)h;
      s_wohPalTables[t].uvYMax =
          ((float)(tp->sourceY + tp->sourceHeight) + 1.0f) / (float)h;
      s_wohPalTables[t].valid = true;
      char pline[128];
      snprintf(pline, sizeof(pline),
               "WOH_PAL_TABLE name=%s cols=%d y=%u uvY=%.4f", names[t], cols,
               (unsigned)tp->sourceY, (float)tp->sourceY / (float)h);
      vitaModernLog(pline);
      break;
    }
  }
}

/* Branchless, zero-dependent-texture, mediump palette swapper for SGX543.
 * Applies vertex tint (e.g. draw_set_color(c_black) on white font glyphs or
 * draw_rectangle) BEFORE the 5-row palette lookup so dark/colored-ink palettes
 * match PC/Switch contrast exactly (u_pal1 ink instead of raw #000000), while
 * also snapping any BC3-blended magenta/cyan/neutral edge pixels cleanly. */
static const char *wohVitaPalSwapperFragmentShader =
    "#version 100\n"
    "precision mediump float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform vec3 u_pal0;\n"
    "uniform vec3 u_pal1;\n"
    "uniform vec3 u_pal2;\n"
    "uniform vec3 u_pal3;\n"
    "uniform vec3 u_pal4;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 source = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  vec3 c = source.rgb * v_vColour.rgb;\n"
    "  vec3 baseRgb = mix(u_pal1, u_pal0, step(0.5, c.g));\n"
    "  float isMag = step(c.g + 0.12, min(c.r, c.b));\n"
    "  vec3 magRgb = mix(u_pal3, u_pal2, step(1.65, c.r + c.b));\n"
    "  float isCyan = step(c.r + 0.12, min(c.g, c.b));\n"
    "  vec3 rgb = mix(baseRgb, magRgb, isMag);\n"
    "  rgb = mix(rgb, u_pal4, isCyan);\n"
    "  gl_FragColor = vec4(rgb, source.a * v_vColour.a);\n"
    "}\n";

static const char *wohVitaCompositeFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  float sstep = 1.0 / 683.0;\n"
    "  float sstep2 = sstep * 0.5;\n"
    "  float xcoord = v_vTexcoord.x * 0.5;\n"
    "  float blue = 0.9;\n"
    "  if (mod(xcoord, sstep) < sstep2) { blue = 0.0; }\n"
    "  float amber = 1.0;\n"
    "  if (mod(xcoord + sstep2, sstep) < sstep2) { amber = 0.0; }\n"
    "  float green = (amber + blue) * 0.6;\n"
    "  vec4 colormodL = vec4(amber, green, blue, 1.0);\n"
    "  vec4 colormodR = vec4(blue, green, amber, 1.0);\n"
    "  vec4 cL = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  vec4 cR = texture2D(gm_BaseTexture, vec2(v_vTexcoord.x + sstep2, v_vTexcoord.y));\n"
    "  gl_FragColor = cL * colormodL + cR * colormodR;\n"
    "}\n";

static const char *wohVitaCompositeTwoFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  float sstep2 = 1.0 / 2732.0;\n"
    "  vec4 c0 = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  vec4 c1 = texture2D(gm_BaseTexture, vec2(v_vTexcoord.x + sstep2, v_vTexcoord.y));\n"
    "  gl_FragColor = c0 + c1;\n"
    "}\n";

static const char *wohVitaDynaDitherVertexShader =
    "#version 100\n"
    "precision highp float;\n"
    "attribute vec2 in_Position;\n"
    "attribute vec4 in_Colour;\n"
    "attribute vec2 in_TextureCoord;\n"
    "uniform mat4 gm_Matrices[5];\n"
    "varying vec3 v_vPosition;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 pos = vec4(in_Position, 0.0, 1.0);\n"
    "  gl_Position = gm_Matrices[4] * pos;\n"
    "  v_vPosition = vec3(in_Position, 0.0);\n"
    "  v_vColour = in_Colour;\n"
    "  v_vTexcoord = in_TextureCoord;\n"
    "}\n";

static const char *wohVitaDynaDitherFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec3 v_vPosition;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 c = v_vColour * texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  if (c.a <= 0.004) discard;\n"
    "  float px0 = v_vPosition.x * 0.25;\n"
    "  float px1 = fract(px0) * 4.0;\n"
    "  float px = floor(px1);\n"
    "  float py0 = v_vPosition.y * 0.25;\n"
    "  float py1 = fract(py0) * 4.0;\n"
    "  float py = floor(py1);\n"
    "  float xh0 = px * 0.5;\n"
    "  float xh = floor(xh0);\n"
    "  float xh2 = 2.0 * xh;\n"
    "  float xl = px - xh2;\n"
    "  float yh0 = py * 0.5;\n"
    "  float yh = floor(yh0);\n"
    "  float yh2 = 2.0 * yh;\n"
    "  float yl = py - yh2;\n"
    "  float b0 = abs(xl - yl);\n"
    "  float b1 = abs(xh - yh);\n"
    "  float m0 = 8.0 * b0;\n"
    "  float m1 = 4.0 * xl;\n"
    "  float m2 = 2.0 * b1;\n"
    "  float bv = m0 + m1 + m2 + xh;\n"
    "  float a16 = c.a * 16.0;\n"
    "  if (a16 < bv + 0.5) discard;\n"
    "  gl_FragColor = vec4(c.rgb, 1.0);\n"
    "}\n";
#endif

#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
static const char *pizzaVitaPalSwapperFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform vec2 texel_size;\n"
    "uniform vec4 palette_UVs;\n"
    "uniform float palette_index;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 source = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  if (source.a == 0.0 || texel_size.x < -1.0) {\n"
    "    discard;\n"
    "  }\n"
    "  int idx = int(floor(palette_index + 0.5));\n"
    "  if (idx >= 1) {\n"
    "    if (palette_UVs.x > 0.88 && palette_UVs.x < 0.94) {\n"
    "      if (distance(source.rgb, vec3(1.0000, 0.9333, 0.5333)) <= 0.08) {\n"
    "        if (idx == 1) source.rgb = vec3(0.1882, 0.3137, 0.4706);\n"
    "        else if (idx == 2) source.rgb = vec3(1.0000, 1.0000, 1.0000);\n"
    "        else if (idx == 3) source.rgb = vec3(0.5961, 0.3137, 0.9725);\n"
    "        else if (idx == 4) source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"
    "        else if (idx == 5) source.rgb = vec3(0.8471, 0.5333, 0.0941);\n"
    "        else source.rgb = vec3(1.0000, 0.6667, 0.5137);\n"
    "      } else if (distance(source.rgb, vec3(1.0000, 0.6667, 0.5333)) <= "
    "0.08) {\n"
    "        if (idx == 3) source.rgb = vec3(0.5961, 0.3137, 0.9725);\n"
    "        else if (idx == 4) source.rgb = vec3(0.3765, 0.8157, 0.2824);\n"
    "      } else if (distance(source.rgb, vec3(0.8667, 0.5333, 0.0667)) <= "
    "0.08) {\n"
    "        if (idx == 2 || idx == 5) source.rgb = vec3(0.1882, 0.3137, "
    "0.4706);\n"
    "        else if (idx == 3) source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"
    "        else if (idx == 4) source.rgb = vec3(1.0000, 1.0000, 1.0000);\n"
    "      }\n"
    "    } else if (palette_UVs.x < 0.60) {\n"
    "      if (distance(source.rgb, vec3(1.0000, 0.9333, 0.5333)) <= 0.08) {\n"
    "        source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"
    "      } else if (distance(source.rgb, vec3(1.0000, 0.6667, 0.2000)) <= "
    "0.08) {\n"
    "        source.rgb = vec3(0.3765, 0.0000, 0.0000);\n"
    "      } else if (distance(source.rgb, vec3(1.0000, 0.0000, 0.0000)) <= "
    "0.08) {\n"
    "        source.rgb = vec3(0.9725, 0.8784, 0.5020);\n"
    "      }\n"
    "    } else if (palette_UVs.x < 0.88) {\n"
    "      if (distance(source.rgb, vec3(0.5333, 0.2667, 0.0000)) <= 0.08) {\n"
    "        source.rgb = vec3(0.3804, 0.1882, 0.0000);\n"
    "      } else if (distance(source.rgb, vec3(0.8667, 0.4667, 0.0000)) <= "
    "0.08) {\n"
    "        source.rgb = vec3(0.5725, 0.3373, 0.0000);\n"
    "      } else if (distance(source.rgb, vec3(1.0000, 0.0000, 0.0000)) <= "
    "0.08) {\n"
    "        source.rgb = vec3(0.8078, 0.3216, 0.0000);\n"
    "      }\n"
    "    } else if (palette_UVs.x < 0.99) {\n"
    "      if (distance(source.rgb, vec3(1.0000, 0.0000, 0.0000)) <= 0.08) {\n"
    "        source.rgb = vec3(0.5961, 0.3137, 0.9725);\n"
    "      } else if (distance(source.rgb, vec3(0.4000, 0.0000, 0.0000)) <= "
    "0.08) {\n"
    "        source.rgb = vec3(0.3137, 0.0000, 0.7216);\n"
    "      } else if (distance(source.rgb, vec3(1.0000, 0.8667, 0.8667)) <= "
    "0.08) {\n"
    "        source.rgb = vec3(0.8471, 0.7216, 0.9725);\n"
    "      }\n"
    "    } else if (palette_UVs.y > 0.45) {\n"
    "      if (distance(source.rgb, vec3(1.0000, 0.9333, 0.5333)) <= 0.08) {\n"
    "        source.rgb = vec3(0.1882, 0.6588, 0.9725);\n"
    "      } else if (distance(source.rgb, vec3(0.9333, 0.6000, 0.0000)) <= "
    "0.08) {\n"
    "        source.rgb = vec3(0.0627, 0.4392, 0.8157);\n"
    "      }\n"
    "    } else {\n"
    "      if (distance(source.rgb, vec3(1.0000, 0.9333, 0.5333)) <= 0.08) {\n"
    "        source.rgb = vec3(0.9725, 0.4392, 0.0941);\n"
    "      } else if (distance(source.rgb, vec3(0.5333, 0.6667, 0.8000)) <= "
    "0.08) {\n"
    "        source.rgb = vec3(0.1647, 0.2745, 0.4118);\n"
    "      } else if (distance(source.rgb, vec3(0.2000, 0.3333, 0.4667)) <= "
    "0.08) {\n"
    "        source.rgb = vec3(0.1020, 0.1373, 0.1804);\n"
    "      } else if (distance(source.rgb, vec3(0.9333, 0.6000, 0.0000)) <= "
    "0.08) {\n"
    "        source.rgb = vec3(0.6588, 0.2510, 0.0000);\n"
    "      }\n"
    "    }\n"
    "  }\n"
    "  gl_FragColor = source * v_vColour;\n"
    "}\n";
#elif defined(PIZZA_DEMO_2021)
static const char *pizzaVitaPalSwapperFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform vec2 texel_size;\n"
    "uniform vec4 palette_UVs;\n"
    "uniform float palette_index;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 source = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  if (source.a == 0.0 || texel_size.x < -1.0) {\n"
    "    discard;\n"
    "  }\n"
    "  int idx = int(floor(palette_index + 0.5));\n"
    "  if (idx >= 1) {\n"
    "    if (palette_UVs.x > 0.20 && palette_UVs.x < 0.28) {\n"
    "      if (distance(source.rgb, vec3(1.0000, 1.0000, 0.2667)) <= 0.08) {\n"
    "        if (idx == 1 || idx == 2 || idx == 7) source.rgb = vec3(1.0000, "
    "1.0000, 1.0000);\n"
    "        else if (idx == 3) source.rgb = vec3(0.4706, 0.6588, 0.9725);\n"
    "        else if (idx == 4 || idx == 8) source.rgb = vec3(0.9725, 0.0000, "
    "0.0000);\n"
    "        else if (idx == 5) source.rgb = vec3(0.3765, 0.8157, 0.2824);\n"
    "        else if (idx == 6) source.rgb = vec3(0.9725, 0.9725, 0.4392);\n"
    "        else source.rgb = vec3(0.9725, 0.8784, 0.5020);\n"
    "      } else if (distance(source.rgb, vec3(1.0000, 0.6667, 0.5333)) <= "
    "0.08) {\n"
    "        if (idx == 2) source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"
    "        else if (idx == 6) source.rgb = vec3(0.9725, 0.4706, 0.3137);\n"
    "        else if (idx == 7) source.rgb = vec3(0.6784, 0.6667, 0.6784);\n"
    "        else if (idx == 8) source.rgb = vec3(1.0000, 1.0000, 1.0000);\n"
    "      } else if (distance(source.rgb, vec3(1.0000, 1.0000, 1.0000)) <= "
    "0.08) {\n"
    "        if (idx == 6) source.rgb = vec3(0.9725, 0.9725, 0.4392);\n"
    "      } else if (distance(source.rgb, vec3(0.6667, 0.2000, 0.0000)) <= "
    "0.08) {\n"
    "        if (idx == 6) source.rgb = vec3(0.9725, 0.4706, 0.3137);\n"
    "        else if (idx == 7) source.rgb = vec3(0.6784, 0.6667, 0.6784);\n"
    "        else if (idx == 8) source.rgb = vec3(0.4706, 0.6588, 0.9725);\n"
    "        else if (idx >= 9) source.rgb = vec3(1.0000, 0.6667, 0.5137);\n"
    "      }\n"
    "    } else if (palette_UVs.x > 0.95) {\n"
    "      if (palette_UVs.y < 0.38) {\n"
    "        if (distance(source.rgb, vec3(1.0000, 0.9333, 0.5333)) <= 0.08) "
    "{\n"
    "          if (idx == 2) source.rgb = vec3(1.0000, 1.0000, 1.0000);\n"
    "          else if (idx == 3) source.rgb = vec3(0.5961, 0.3137, 0.9725);\n"
    "          else if (idx == 4) source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"
    "          else if (idx == 5) source.rgb = vec3(0.8471, 0.5333, 0.0941);\n"
    "          else if (idx >= 6) source.rgb = vec3(1.0000, 0.6667, 0.5137);\n"
    "        } else if (distance(source.rgb, vec3(1.0000, 0.6667, 0.5333)) <= "
    "0.08) {\n"
    "          if (idx == 1) source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"
    "          else if (idx == 3) source.rgb = vec3(0.5961, 0.3137, 0.9725);\n"
    "          else if (idx == 4) source.rgb = vec3(0.3765, 0.8157, 0.2824);\n"
    "        } else if (distance(source.rgb, vec3(0.8667, 0.5333, 0.0667)) <= "
    "0.08) {\n"
    "          if (idx == 2 || idx == 5) source.rgb = vec3(0.1882, 0.3137, "
    "0.4706);\n"
    "          else if (idx == 3) source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"
    "          else if (idx == 4) source.rgb = vec3(1.0000, 1.0000, 1.0000);\n"
    "        }\n"
    "      } else if (palette_UVs.y < 0.415) {\n"
    "        if (distance(source.rgb, vec3(0.7333, 0.2000, 0.0000)) <= 0.08) "
    "{\n"
    "          if (idx == 1 || idx == 2) source.rgb = vec3(0.3765, 0.0000, "
    "0.0000);\n"
    "          else source.rgb = vec3(0.0314, 0.4078, 0.0000);\n"
    "        } else if (distance(source.rgb, vec3(0.8667, 0.6000, 0.4000)) <= "
    "0.08) {\n"
    "          if (idx == 1) source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"
    "          else if (idx == 2) source.rgb = vec3(0.6902, 0.1882, 0.0000);\n"
    "          else source.rgb = vec3(0.3765, 0.8157, 0.2824);\n"
    "        }\n"
    "      } else {\n"
    "        if (distance(source.rgb, vec3(0.2000, 0.3333, 0.4667)) <= 0.08) "
    "{\n"
    "          if (idx == 1) source.rgb = vec3(0.2980, 0.2706, 0.4039);\n"
    "          else if (idx == 2) source.rgb = vec3(0.4235, 0.2196, 0.3294);\n"
    "          else source.rgb = vec3(0.5843, 0.1529, 0.2314);\n"
    "        } else if (distance(source.rgb, vec3(0.5333, 0.6667, 0.8000)) <= "
    "0.08) {\n"
    "          if (idx == 1) source.rgb = vec3(0.5961, 0.5647, 0.6745);\n"
    "          else if (idx == 2) source.rgb = vec3(0.6627, 0.4627, 0.5490);\n"
    "          else source.rgb = vec3(0.8196, 0.2314, 0.2745);\n"
    "        }\n"
    "      }\n"
    "    } else if (palette_UVs.x < 0.12) {\n"
    "      if (distance(source.rgb, vec3(0.6667, 0.2000, 0.0000)) <= 0.08) "
    "source.rgb = vec3(0.7843, 0.5333, 0.0000);\n"
    "      else if (distance(source.rgb, vec3(0.2000, 0.6667, 1.0000)) <= "
    "0.08) source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"
    "    } else if (palette_UVs.x < 0.20) {\n"
    "      if (palette_UVs.y < 0.10) {\n"
    "        if (distance(source.rgb, vec3(0.5333, 0.6667, 0.8000)) <= 0.08) "
    "source.rgb = vec3(0.8784, 0.5647, 0.0000);\n"
    "        else if (distance(source.rgb, vec3(0.2000, 0.3333, 0.4667)) <= "
    "0.08) source.rgb = vec3(0.6902, 0.3765, 0.0941);\n"
    "      } else if (palette_UVs.y < 0.50) {\n"
    "        if (distance(source.rgb, vec3(1.0000, 0.9333, 0.5333)) <= 0.08) "
    "source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"
    "        else if (distance(source.rgb, vec3(1.0000, 0.6667, 0.2000)) <= "
    "0.08) source.rgb = vec3(0.3765, 0.0000, 0.0000);\n"
    "        else if (distance(source.rgb, vec3(1.0000, 0.0000, 0.0000)) <= "
    "0.08) source.rgb = vec3(0.9725, 0.8784, 0.5020);\n"
    "      } else {\n"
    "        if (distance(source.rgb, vec3(0.4667, 0.4000, 0.6000)) <= 0.08) "
    "source.rgb = vec3(0.8471, 0.4078, 0.6275);\n"
    "        else if (distance(source.rgb, vec3(0.2667, 0.2000, 0.4000)) <= "
    "0.08) source.rgb = vec3(0.5333, 0.1569, 0.3451);\n"
    "        else if (distance(source.rgb, vec3(0.7333, 0.4667, 0.6000)) <= "
    "0.08) source.rgb = vec3(0.9725, 0.6275, 0.9725);\n"
    "      }\n"
    "    } else if (palette_UVs.x < 0.50) {\n"
    "      if (distance(source.rgb, vec3(0.9333, 0.2000, 0.0000)) <= 0.08) {\n"
    "        source.rgb = (idx == 1) ? vec3(0.1882, 0.6588, 0.9725) : "
    "vec3(0.1882, 0.4706, 0.0000);\n"
    "      } else if (distance(source.rgb, vec3(1.0000, 0.8000, 0.7333)) <= "
    "0.08) {\n"
    "        source.rgb = (idx == 1) ? vec3(0.7216, 0.8471, 0.9725) : "
    "vec3(0.6902, 0.8157, 0.4078);\n"
    "      }\n"
    "    } else if (palette_UVs.x < 0.79) {\n"
    "      if (distance(source.rgb, vec3(0.5333, 0.2667, 0.0000)) <= 0.08) "
    "source.rgb = vec3(0.3804, 0.1882, 0.0000);\n"
    "      else if (distance(source.rgb, vec3(0.8667, 0.4667, 0.0000)) <= "
    "0.08) source.rgb = vec3(0.5725, 0.3373, 0.0000);\n"
    "      else if (distance(source.rgb, vec3(1.0000, 0.0000, 0.0000)) <= "
    "0.08) source.rgb = vec3(0.8078, 0.3216, 0.0000);\n"
    "    } else if (palette_UVs.x < 0.86) {\n"
    "      if (distance(source.rgb, vec3(1.0000, 0.0000, 0.0000)) <= 0.08) "
    "source.rgb = vec3(0.5961, 0.3137, 0.9725);\n"
    "      else if (distance(source.rgb, vec3(0.4000, 0.0000, 0.0000)) <= "
    "0.08) source.rgb = vec3(0.3137, 0.0000, 0.7216);\n"
    "      else if (distance(source.rgb, vec3(1.0000, 0.8667, 0.8667)) <= "
    "0.08) source.rgb = vec3(0.8471, 0.7216, 0.9725);\n"
    "    } else {\n"
    "      if (distance(source.rgb, vec3(1.0000, 0.9333, 0.5333)) <= 0.08) "
    "source.rgb = vec3(0.1882, 0.6588, 0.9725);\n"
    "      else if (distance(source.rgb, vec3(0.9333, 0.6000, 0.0000)) <= "
    "0.08) source.rgb = vec3(0.0627, 0.4392, 0.8157);\n"
    "    }\n"
    "  }\n"
    "  gl_FragColor = source * v_vColour;\n"
    "}\n";
#elif defined(PIZZA_19_PLUS)
#define PT19_INLINE_PALETTE_HELPER                                             \
    "bool pt19_match(vec3 a, vec3 b, float r2) {\n"                            \
    "  vec3 d = a - b;\n"                                                      \
    "  return dot(d, d) <= r2;\n"                                              \
    "}\n"

#define PT19_INLINE_PALETTE_BODY                                               \
    "  if (source.a == 0.0 || texel_size.x < -1.0) {\n"                        \
    "    discard;\n"                                                           \
    "  }\n"                                                                    \
    "  int idx = int(floor(palette_index + 0.5));\n"                           \
    "  if (idx >= 1) {\n"                                                      \
    "    if (palette_UVs.x < 0.250) {\n"                                       \
    "      if (pt19_match(source.rgb, vec3(0.5333, 0.6588, 0.7843), 0.0256)) " \
    "source.rgb = vec3(0.9725, 0.6588, 0.1882);\n"                             \
    "      else if (pt19_match(source.rgb, vec3(0.1882, 0.3137, 0.4706), "    \
    "0.0256)) source.rgb = vec3(0.6902, 0.3765, 0.0941);\n"                    \
    "    } else if (palette_UVs.x < 0.300) {\n"                                \
    "      vec3 csLight = (idx == 1) ? vec3(0.1882, 0.6588, 0.9725) : "        \
    "vec3(0.6902, 0.8157, 0.4078);\n"                                          \
    "      vec3 csDark = (idx == 1) ? vec3(0.0627, 0.4392, 0.8157) : "         \
    "vec3(0.1882, 0.4706, 0.0000);\n"                                          \
    "      if (pt19_match(source.rgb, vec3(0.9725, 0.8784, 0.5020), 0.0324)) " \
    "source.rgb = csLight;\n"                                                  \
    "      else if (pt19_match(source.rgb, vec3(0.8784, 0.5647, 0.0000), "     \
    "0.0324)) source.rgb = csDark;\n"                                          \
    "      else if (source.r - source.b > 0.08 && source.g - source.b > "      \
    "0.04) {\n"                                                                \
    "        float hi = max(source.r, source.g);\n"                            \
    "        if (source.r - source.g > 0.20) {\n"                              \
    "          source.rgb = csDark * clamp(hi / 0.8784, 0.0, 1.0);\n"          \
    "        } else {\n"                                                       \
    "          float t = clamp((source.r - source.b) / max(hi * 0.4705, "      \
    "0.001), 0.0, 1.0);\n"                                                     \
    "          source.rgb = mix(vec3(hi), csLight * hi, t);\n"                 \
    "        }\n"                                                              \
    "      }\n"                                                                \
    "    } else if (palette_UVs.x < 0.390) {\n"                                \
    "      if (pt19_match(source.rgb, vec3(1.0000, 1.0000, 0.2510), 0.0324)) " \
    "{\n"                                                                      \
    "        source.rgb = vec3(0.1882, 0.6588, 0.9725);\n"                     \
    "      } else if (min(source.r, source.g) - source.b > 0.05 && "           \
    "abs(source.r - source.g) < 0.22) {\n"                                     \
    "        float hi = max(source.r, source.g);\n"                            \
    "        float t = clamp((min(source.r, source.g) - source.b) / "          \
    "max(hi * 0.7490, 0.001), 0.0, 1.0);\n"                                    \
    "        source.rgb = mix(vec3(hi), vec3(0.1882, 0.6588, 0.9725) * hi, "   \
    "t);\n"                                                                    \
    "      }\n"                                                                \
    "    } else if (palette_UVs.x < 0.450) {\n"                                \
    "      if (pt19_match(source.rgb, vec3(0.9725, 0.0000, 0.0000), 0.0256)) " \
    "source.rgb = vec3(0.5961, 0.3137, 0.9725);\n"                             \
    "      else if (pt19_match(source.rgb, vec3(0.3765, 0.0000, 0.0000), "     \
    "0.0256)) source.rgb = vec3(0.3137, 0.0000, 0.7216);\n"                    \
    "      else if (pt19_match(source.rgb, vec3(0.9725, 0.8157, 0.8157), "     \
    "0.0256)) source.rgb = vec3(0.8471, 0.7216, 0.9725);\n"                    \
    "    } else if (palette_UVs.x < 0.491) {\n"                                \
    "      if (pt19_match(source.rgb, vec3(0.6902, 0.1882, 0.0000), 0.0256)) " \
    "{\n"                                                                      \
    "        if (idx == 2) source.rgb = vec3(0.3451, 0.0000, 0.0000);\n"       \
    "        else if (idx == 3) source.rgb = vec3(0.3137, 0.0000, 0.0000);\n"  \
    "        else if (idx >= 4) source.rgb = vec3(0.0314, 0.4078, 0.0000);\n"  \
    "      } else if (pt19_match(source.rgb, vec3(0.8471, 0.5647, 0.3765), "   \
    "0.0256)) {\n"                                                             \
    "        if (idx == 2) source.rgb = vec3(0.8784, 0.1882, 0.0000);\n"       \
    "        else if (idx == 3) source.rgb = vec3(0.5961, 0.1569, 0.0000);\n"  \
    "        else if (idx >= 4) source.rgb = vec3(0.3765, 0.8157, 0.2824);\n"  \
    "      }\n"                                                                \
    "    } else if (palette_UVs.x < 0.502) {\n"                                \
    "      if (pt19_match(source.rgb, vec3(0.1882, 0.3137, 0.4706), 0.0256)) " \
    "{\n"                                                                      \
    "        if (idx == 1) source.rgb = vec3(0.2980, 0.2706, 0.4039);\n"       \
    "        else if (idx == 2) source.rgb = vec3(0.4235, 0.2196, 0.3294);\n"  \
    "        else source.rgb = vec3(0.5843, 0.1529, 0.2314);\n"                \
    "      } else if (pt19_match(source.rgb, vec3(0.5333, 0.6588, 0.7843), "   \
    "0.0256)) {\n"                                                             \
    "        if (idx == 1) source.rgb = vec3(0.5961, 0.5647, 0.6745);\n"       \
    "        else if (idx == 2) source.rgb = vec3(0.6627, 0.4627, 0.5490);\n"  \
    "        else source.rgb = vec3(0.8196, 0.2314, 0.2745);\n"                \
    "      }\n"                                                                \
    "    } else if (palette_UVs.x < 0.509) {\n"                                \
    "      if (pt19_match(source.rgb, vec3(0.4706, 0.4078, 0.5961), 0.0196)) " \
    "source.rgb = vec3(0.8471, 0.4078, 0.6275);\n"                             \
    "      else if (pt19_match(source.rgb, vec3(0.2902, 0.2431, 0.3882), "     \
    "0.0196)) source.rgb = vec3(0.5333, 0.1569, 0.3451);\n"                    \
    "      else if (pt19_match(source.rgb, vec3(0.6902, 0.4706, 0.5961), "     \
    "0.0196)) source.rgb = vec3(0.9725, 0.6275, 0.9725);\n"                    \
    "    } else if (palette_UVs.x < 0.519) {\n"                                \
    "      if (pt19_match(source.rgb, vec3(0.3765, 0.8157, 0.2824), 0.0256)) " \
    "source.rgb = vec3(0.9725, 0.8784, 0.5020);\n"                             \
    "      else if (pt19_match(source.rgb, vec3(0.0000, 0.4392, 0.0000), "     \
    "0.0256)) source.rgb = vec3(0.8157, 0.4706, 0.0000);\n"                    \
    "      else if (pt19_match(source.rgb, vec3(0.9725, 0.0000, 0.0000), "     \
    "0.0256)) source.rgb = vec3(0.3765, 0.8157, 0.2824);\n"                    \
    "    } else if (palette_UVs.x < 0.534) {\n"                                \
    "      if (pt19_match(source.rgb, vec3(0.9098, 0.3137, 0.5961), 0.0256)) " \
    "{\n"                                                                      \
    "        if (idx == 1) source.rgb = vec3(0.1882, 0.6588, 0.9725);\n"       \
    "        else if (idx == 2) source.rgb = vec3(0.6902, 0.8157, 0.4078);\n"  \
    "        else if (idx == 3) source.rgb = vec3(0.9725, 0.8784, 0.5020);\n"  \
    "        else source.rgb = vec3(0.5961, 0.3137, 0.9725);\n"                \
    "      }\n"                                                                \
    "    } else if (palette_UVs.x < 0.551) {\n"                                \
    "      if (pt19_match(source.rgb, vec3(0.8471, 0.4078, 0.6275), 0.0256)) " \
    "source.rgb = vec3(0.5961, 0.3137, 0.9725);\n"                             \
    "    } else if (palette_UVs.x < 0.750) {\n"                                \
    "      if (pt19_match(source.rgb, vec3(0.6275, 0.2196, 0.0000), 0.0256)) " \
    "source.rgb = vec3(0.7843, 0.5333, 0.0000);\n"                             \
    "      else if (pt19_match(source.rgb, vec3(0.1882, 0.6588, 0.9725), "     \
    "0.0256)) source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"                    \
    "    } else if (palette_UVs.x < 0.977) {\n"                                \
    "      if (palette_UVs.y < 0.984) {\n"                                     \
    "        if (pt19_match(source.rgb, vec3(0.5333, 0.6588, 0.7843), 0.0256))" \
    " source.rgb = vec3(0.9725, 0.6588, 0.1882);\n"                            \
    "        else if (pt19_match(source.rgb, vec3(0.1882, 0.3137, 0.4706), "   \
    "0.0256)) source.rgb = vec3(0.6902, 0.3765, 0.0941);\n"                    \
    "        else if (pt19_match(source.rgb, vec3(0.6902, 0.1882, 0.0000), "   \
    "0.0256)) source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"                    \
    "      } else {\n"                                                         \
    "        if (pt19_match(source.rgb, vec3(0.1882, 0.6588, 0.9725), 0.0256))" \
    " source.rgb = vec3(0.6588, 0.3137, 0.9725);\n"                            \
    "        else if (pt19_match(source.rgb, vec3(0.0627, 0.2824, 0.6275), "   \
    "0.0256)) source.rgb = vec3(0.3451, 0.0000, 0.7216);\n"                    \
    "      }\n"                                                                \
    "    } else if (palette_UVs.x < 0.990) {\n"                                \
    "      if (pt19_match(source.rgb, vec3(0.9725, 0.0000, 0.0000), 0.0256)) " \
    "source.rgb = vec3(0.1882, 0.6588, 0.9725);\n"                             \
    "      else if (pt19_match(source.rgb, vec3(0.1882, 0.6588, 0.9725), "     \
    "0.0256)) source.rgb = vec3(0.9725, 0.0000, 0.0000);\n"                    \
    "    } else if (palette_UVs.x < 0.9935) {\n"                               \
    "      if (pt19_match(source.rgb, vec3(0.9725, 0.8784, 0.5020), 0.0324)) " \
    "source.rgb = vec3(0.1882, 0.6588, 0.9725);\n"                             \
    "      else if (pt19_match(source.rgb, vec3(0.8157, 0.4706, 0.0000), "     \
    "0.0324)) source.rgb = vec3(0.0000, 0.4078, 0.9098);\n"                    \
    "      else if (pt19_match(source.rgb, vec3(0.5333, 0.6588, 0.7843), "     \
    "0.0256)) source.rgb = vec3(0.9725, 0.6588, 0.1882);\n"                    \
    "      else if (min(source.r, source.g) - source.b > 0.08 && "             \
    "abs(source.r - source.g) < 0.22) {\n"                                     \
    "        float hi = max(source.r, source.g);\n"                            \
    "        float t = clamp((min(source.r, source.g) - source.b) / "          \
    "max(hi * 0.4705, 0.001), 0.0, 1.0);\n"                                    \
    "        source.rgb = mix(vec3(hi), vec3(0.1882, 0.6588, 0.9725) * hi, "   \
    "t);\n"                                                                    \
    "      }\n"                                                                \
    "    } else if (palette_UVs.x < 0.9963) {\n"                               \
    "      if (pt19_match(source.rgb, vec3(0.5961, 0.3137, 0.9725), 0.0256)) " \
    "{\n"                                                                      \
    "        if (idx >= 7) source.rgb = vec3(0.8784, 0.1882, 0.0000);\n"       \
    "        else if (idx >= 5) source.rgb = vec3(0.9725, 0.4392, 0.0941);\n"  \
    "        else if (idx >= 3) source.rgb = vec3(0.9725, 0.8784, 0.5020);\n"  \
    "      } else if (pt19_match(source.rgb, vec3(0.3137, 0.0000, 0.7216), "   \
    "0.0256)) {\n"                                                             \
    "        if (idx >= 7) source.rgb = vec3(0.3451, 0.0000, 0.0000);\n"       \
    "        else if (idx >= 5) source.rgb = vec3(0.6275, 0.1569, 0.0000);\n"  \
    "        else if (idx >= 3) source.rgb = vec3(0.6588, 0.2510, 0.0000);\n"  \
    "      } else if (pt19_match(source.rgb, vec3(1.0000, 1.0000, 0.2510), "   \
    "0.0324) || (min(source.r, source.g) - source.b > 0.10 && "                \
    "abs(source.r - source.g) < 0.20)) {\n"                                    \
    "        source.rgb = (mod(float(idx), 2.0) > 0.5) ? "                     \
    "vec3(0.8784, 0.5647, 0.0000) : vec3(0.5961, 0.3137, 0.9725);\n"           \
    "      } else if (pt19_match(source.rgb, vec3(0.9765, 0.2510, 1.0000), "   \
    "0.0256)) {\n"                                                             \
    "        source.rgb = (mod(float(idx), 2.0) > 0.5) ? "                     \
    "vec3(0.5961, 0.3137, 0.9725) : vec3(0.8784, 0.5647, 0.0000);\n"           \
    "      }\n"                                                                \
    "    } else if (palette_UVs.y < 0.150) {\n"                                \
    "      if (pt19_match(source.rgb, vec3(0.5333, 0.6588, 0.7843), 0.0256)) " \
    "{\n"                                                                      \
    "        if (idx == 1) source.rgb = vec3(0.8784, 0.5647, 0.0000);\n"       \
    "      } else if (pt19_match(source.rgb, vec3(0.1882, 0.3137, 0.4706), "   \
    "0.0256)) {\n"                                                             \
    "        if (idx == 1) source.rgb = vec3(0.6902, 0.3765, 0.0941);\n"       \
    "      } else if (pt19_match(source.rgb, vec3(0.9725, 0.0000, 0.0000), "   \
    "0.0256)) {\n"                                                             \
    "        if (idx >= 2) source.rgb = vec3(0.9725, 0.8784, 0.5020);\n"       \
    "      }\n"                                                                \
    "    }\n"                                                                  \
    "  }\n"

static const char *pizzaVitaPalSwapperFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform vec2 texel_size;\n"
    "uniform vec4 palette_UVs;\n"
    "uniform float palette_index;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    PT19_INLINE_PALETTE_HELPER
    "void main() {\n"
    "  vec4 source = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    PT19_INLINE_PALETTE_BODY
    "  gl_FragColor = source * v_vColour;\n"
    "}\n";
#else
static const char *pizzaVitaPalSwapperFragmentShader =
    "#version 100\n"
    "precision mediump float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform sampler2D palette_texture;\n"
    "uniform vec2 texel_size;\n"
    "uniform vec4 palette_UVs;\n"
    "uniform float palette_index;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 source = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  if (source.a == 0.0) {\n"
    "    discard;\n"
    "  }\n"
#if defined(PIZZA_SAGE_2019)
    "  bool is_pep_row1 = (source.a > 0.80 && source.a < 0.92) ||\n"
    "                     (distance(source.rgb, vec3(1.0, 1.0, 0.2588)) <= "
    "0.05);\n"
    "  if (source.a > 0.80 && source.a < 0.92) {\n"
    "    source.a = 1.0;\n"
    "  }\n"
    "  if (abs(palette_UVs.x - 0.401367) < 0.005) {\n"
    "    int idx = int(floor(palette_index + 0.5));\n"
    "    if (is_pep_row1) {\n"
    "      if (idx == 1) source.rgb = vec3(1.0, 1.0, 1.0);\n"
    "      else if (idx == 2) source.rgb = vec3(0.1882, 0.6588, 0.9725);\n"
    "      else if (idx >= 3) source.rgb = vec3(0.5098, 0.9725, 0.3647);\n"
    "    } else if (idx == 6 || idx == 8 || idx == 9) {\n"
    "      if (distance(source.rgb, vec3(1.0, 0.6667, 0.5137)) <= 0.06) {\n"
    "        if (idx == 6) source.rgb = vec3(0.9373, 0.7255, 0.0863);\n"
    "        else if (idx == 8) source.rgb = vec3(0.6353, 0.3373, 0.2078);\n"
    "        else source.rgb = vec3(1.0, 1.0, 1.0);\n"
    "      } else if (distance(source.rgb, vec3(0.6275, 0.2196, 0.0)) <= 0.06) "
    "{\n"
    "        if (idx == 6) source.rgb = vec3(0.7176, 0.3882, 0.0);\n"
    "        else if (idx == 9) source.rgb = vec3(0.1294, 0.4510, 0.7843);\n"
    "      }\n"
    "    }\n"
    "  } else {\n"
#endif
    "  if (palette_index >= 0.5) {\n"
    "    float cur_y = palette_UVs.y;\n"
    "    for (int step = 0; step < 16; ++step) {\n"
    "      if (cur_y >= palette_UVs.w) break;\n"
    "      vec4 pal_col = texture2D(palette_texture, vec2(palette_UVs.x, "
    "cur_y));\n"
    "      if (distance(source.rgb, pal_col.rgb) <= 0.08) {\n"
    "        float palette_V = palette_UVs.x + texel_size.x * palette_index;\n"
    "        source.rgb = texture2D(palette_texture, vec2(palette_V, "
    "cur_y)).rgb;\n"
    "        break;\n"
    "      }\n"
    "      cur_y += texel_size.y;\n"
    "    }\n"
    "  }\n"
#if defined(PIZZA_SAGE_2019)
    "  }\n"
#endif
    "  gl_FragColor = source * v_vColour;\n"
    "}\n";
#endif

static const char *pizzaVitaRankFragmentShader =
    "#version 100\n"
    "precision mediump float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 source = v_vColour * texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  if (source.a <= 0.004) {\n"
    "    gl_FragColor = source;\n"
    "    return;\n"
    "  }\n"
    "  vec3 black = vec3(0.3137255, 0.0, 0.0);\n"
    "  vec3 brown = vec3(0.8470588, 0.5647059, 0.3764706);\n"
    "  vec3 rgb = (distance(source, vec4(0.0, 0.0, 0.0, 1.0)) <= 0.004) ? "
    "black : brown;\n"
    "  gl_FragColor = vec4(rgb, source.a);\n"
    "}\n";

static const char *pizzaVitaGrannyMaskVertexShader =
    "#version 100\n"
    "precision highp float;\n"
    "attribute vec2 aPos;\n"
    "attribute vec4 aColor;\n"
    "attribute vec2 aTexCoord;\n"
    "uniform mat4 uWvp;\n"
    "varying vec2 vTexCoord;\n"
    "varying vec4 vColor;\n"
    "void main() {\n"
    "  gl_Position = uWvp * vec4(aPos, 0.0, 1.0);\n"
    "  vColor = aColor;\n"
    "  vTexCoord = aTexCoord;\n"
    "}\n";

static const char *pizzaVitaGrannyMaskFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform sampler2D uBgTex;\n"
    "uniform vec4 uMaskUv;\n"
    "uniform vec4 uBgUv;\n"
    "uniform vec2 uQuadSize;\n"
    "uniform vec2 uTileOffset;\n"
    "uniform vec2 uTileSize;\n"
    "varying vec2 vTexCoord;\n"
    "varying vec4 vColor;\n"
    "void main() {\n"
    "  vec4 maskCol = texture2D(gm_BaseTexture, vTexCoord);\n"
    "  if (maskCol.a <= 0.004) {\n"
    "    discard;\n"
    "  }\n"
    "  vec2 safeMaskSpan = max(uMaskUv.zw, vec2(0.0001));\n"
    "  vec2 safeTileSize = max(uTileSize, vec2(1.0));\n"
    "  vec2 localPx = ((vTexCoord - uMaskUv.xy) / safeMaskSpan) * uQuadSize;\n"
    "  vec2 tileFrac = fract((localPx - uTileOffset) / safeTileSize);\n"
    "  vec2 bgUv = uBgUv.xy + tileFrac * uBgUv.zw;\n"
    "  vec4 bgCol = texture2D(uBgTex, bgUv);\n"
    "  gl_FragColor = vec4(bgCol.rgb, bgCol.a * maskCol.a) * vColor;\n"
    "}\n";

static const char *pizzaVitaHitFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 colour = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  if (colour.a == 0.0) {\n"
    "    discard;\n"
    "  }\n"
    "  gl_FragColor = vec4(1.0, 0.9, 0.9, colour.a * v_vColour.a);\n"
    "}\n";
#if defined(PIZZA_DEMO_2021) || defined(PIZZA_19_PLUS)
static const char *pizzaVitaPanicBgFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform float time;\n"
    "uniform float panic;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec2 uv = v_vTexcoord;\n"
    "  uv.x += sin(48.0 * uv.y + 3.0 * time * panic) * 0.005 * panic;\n"
    "  vec4 texel = texture2D(gm_BaseTexture, uv);\n"
    "  texel.r += (0.5 + 0.5 * sin(2.0 * time * panic)) * 0.5 * panic;\n"
    "  gl_FragColor = texel * v_vColour;\n"
    "}\n";
#endif
#if defined(PIZZA_DEMO_2021)
static const char *pizzaVitaFiremouthFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 colour = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  if (colour.a == 0.0) {\n"
    "    discard;\n"
    "  }\n"
    "  gl_FragColor = vec4(0.97, 0.43, 0.09, colour.a * v_vColour.a);\n"
    "}\n";
#endif
#if defined(PIZZA_19_PLUS)
static const char *pizzaVitaPosVertexShader =
    "#version 100\n"
    "precision highp float;\n"
    "attribute vec2 in_Position;\n"
    "attribute vec4 in_Colour;\n"
    "attribute vec2 in_TextureCoord;\n"
    "uniform mat4 gm_Matrices[5];\n"
    "varying vec3 v_vPosition;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 pos = vec4(in_Position, 0.0, 1.0);\n"
    "  gl_Position = gm_Matrices[4] * pos;\n"
    "  v_vPosition = vec3(in_Position, 0.0);\n"
    "  v_vColour = in_Colour;\n"
    "  v_vTexcoord = in_TextureCoord;\n"
    "}\n";

static const char *pizzaVitaPremultiplyFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 c = v_vColour * texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  gl_FragColor = vec4(c.rgb * c.a, c.a);\n"
    "}\n";

static const char *pizzaVitaPalPremultiplyFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform vec2 texel_size;\n"
    "uniform vec4 palette_UVs;\n"
    "uniform float palette_index;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    PT19_INLINE_PALETTE_HELPER
    "void main() {\n"
    "  vec4 source = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    PT19_INLINE_PALETTE_BODY
    "  vec4 outc = source * v_vColour;\n"
    "  gl_FragColor = vec4(outc.rgb * outc.a, outc.a);\n"
    "}\n";

static const char *pizzaVitaSdfPremultiplyFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 texcol = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  texcol.a = smoothstep(0.42, 0.58, texcol.a);\n"
    "  vec4 c = v_vColour * texcol;\n"
    "  if (c.a <= 0.001) { discard; }\n"
    "  gl_FragColor = vec4(c.rgb * c.a, c.a);\n"
    "}\n";

static const char *pizzaVitaDarktileFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 c = v_vColour * texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  gl_FragColor = vec4(0.0, 0.0, 0.0, c.a);\n"
    "}\n";

static const char *pizzaVitaTwotoneFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 col = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  vec4 outc = v_vColour * col;\n"
    "  if (col.r + col.g + col.b > 0.001) outc.rgb = v_vColour.rgb;\n"
    "  else outc.rgb = v_vColour.rgb * 0.25;\n"
    "  gl_FragColor = outc;\n"
    "}\n";

static const char *pizzaVitaColorflashFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 c = v_vColour * texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  gl_FragColor = vec4(v_vColour.rgb, c.a);\n"
    "}\n";

static const char *pizzaVitaSonicfadeFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform float u_step;\n"
    "varying vec2 v_vTexcoord;\n"
    "void main() {\n"
    "  vec4 c = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  vec3 f = vec3(clamp(u_step, 0.0, 7.0), clamp(u_step - 7.0, 0.0, 7.0), "
    "clamp(u_step - 14.0, 0.0, 7.0));\n"
    "  c.rgb -= f * (1.0 / 7.0);\n"
    "  gl_FragColor = clamp(c, 0.0, 1.0);\n"
    "}\n";

static const char *pizzaVitaTransparentFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform float TransVal;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 c = v_vColour * texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  gl_FragColor = vec4(c.rgb, TransVal);\n"
    "}\n";

static const char *pizzaVitaNoalphaFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 c = v_vColour * texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  gl_FragColor = vec4(c.rgb, 1.0);\n"
    "}\n";

static const char *pizzaVitaMaskFragmentShader = "#version 100\n"
                                                 "precision highp float;\n"
                                                 "void main() {\n"
                                                 "  gl_FragColor = vec4(1.0);\n"
                                                 "}\n";

static const char *pizzaVitaHiddenTileFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform vec2 u_Player;\n"
    "uniform float u_Radius;\n"
    "uniform vec4 u_Blend;\n"
    "varying vec3 v_vPosition;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  float d = distance(u_Player, v_vPosition.xy);\n"
    "  if (u_Radius > 0.0 && d <= u_Radius) discard;\n"
    "  vec4 c = v_vColour * texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  if (u_Radius > 0.0 && floor(d) == floor(u_Radius)) c.rgb = vec3(0.0);\n"
    "  gl_FragColor = u_Blend * c;\n"
    "}\n";

static const char *pizzaVitaHiddenTileInactiveFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform vec4 u_Blend;\n"
    "varying vec2 v_vTexcoord;\n"
    "void main() {\n"
    "  gl_FragColor = u_Blend * texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "}\n";

static const char *pizzaVitaBlackOutlineFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform vec2 u_Texel;\n"
    "varying vec2 v_vTexcoord;\n"
    "void main() {\n"
    "  float a = texture2D(gm_BaseTexture, v_vTexcoord).a;\n"
    "  if (a >= 0.99) discard;\n"
    "  float n = max(max(texture2D(gm_BaseTexture, v_vTexcoord + "
    "vec2(u_Texel.x, 0.0)).a,\n"
    "                    texture2D(gm_BaseTexture, v_vTexcoord - "
    "vec2(u_Texel.x, 0.0)).a),\n"
    "                max(texture2D(gm_BaseTexture, v_vTexcoord + vec2(0.0, "
    "u_Texel.y)).a,\n"
    "                    texture2D(gm_BaseTexture, v_vTexcoord - vec2(0.0, "
    "u_Texel.y)).a));\n"
    "  float oa = n * (1.0 - floor(a));\n"
    "  if (oa <= 0.001) discard;\n"
    "  gl_FragColor = vec4(0.0, 0.0, 0.0, oa);\n"
    "}\n";

static const char *pizzaVitaWhiteOutlineFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform vec2 u_Texel;\n"
    "uniform float u_Alpha;\n"
    "varying vec2 v_vTexcoord;\n"
    "void main() {\n"
    "  float a = texture2D(gm_BaseTexture, v_vTexcoord).a;\n"
    "  if (a >= 0.99) discard;\n"
    "  float n = max(max(texture2D(gm_BaseTexture, v_vTexcoord + "
    "vec2(u_Texel.x, 0.0)).a,\n"
    "                    texture2D(gm_BaseTexture, v_vTexcoord - "
    "vec2(u_Texel.x, 0.0)).a),\n"
    "                max(texture2D(gm_BaseTexture, v_vTexcoord + vec2(0.0, "
    "u_Texel.y)).a,\n"
    "                    texture2D(gm_BaseTexture, v_vTexcoord - vec2(0.0, "
    "u_Texel.y)).a));\n"
    "  float oa = n * (1.0 - floor(a)) * u_Alpha;\n"
    "  if (oa <= 0.001) discard;\n"
    "  gl_FragColor = vec4(oa, oa, oa, oa);\n"
    "}\n";

static const char *pizzaVitaWindFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform float Time;\n"
    "varying vec3 v_vPosition;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec2 coord = v_vTexcoord + vec2(cos((v_vPosition.y / 500.0 + Time) * "
    "6.2831), 0.0) / vec2(256.0, 6.0) * (1.0 - v_vTexcoord.y);\n"
    "  gl_FragColor = v_vColour * texture2D(gm_BaseTexture, coord);\n"
    "}\n";

static const char *pizzaVitaWindNoalphaFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform float Time;\n"
    "varying vec3 v_vPosition;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec2 coord = v_vTexcoord + vec2(cos((v_vPosition.y / 500.0 + Time) * "
    "6.2831), 0.0) / vec2(256.0, 6.0) * (1.0 - v_vTexcoord.y);\n"
    "  vec4 c = v_vColour * texture2D(gm_BaseTexture, coord);\n"
    "  gl_FragColor = vec4(c.rgb, 1.0);\n"
    "}\n";

static const char *pizzaVitaGreyscaleFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform float g_Intensity;\n"
    "varying vec2 v_vTexcoord;\n"
    "void main() {\n"
    "  vec4 t = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  float g = dot(vec3(0.299, 0.587, 0.114), t.rgb);\n"
    "  gl_FragColor = vec4(mix(t.rgb, vec3(g), g_Intensity), t.a);\n"
    "}\n";

static const char *pizzaVitaPizzaCloneFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform sampler2D s_Pattern;\n"
    "uniform vec4 u_SprRect;\n"
    "uniform vec4 u_PatRect;\n"
    "uniform vec4 u_TexelScl;\n"
    "uniform vec2 u_SprOffset;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 sprcol = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  if (sprcol.a <= 0.001) discard;\n"
    "  vec2 sprTexel = max(u_TexelScl.zw, vec2(0.000001));\n"
    "  vec2 patTexel = max(u_TexelScl.xy, vec2(0.000001));\n"
    "  vec2 pixPos = (v_vTexcoord - u_SprRect.xy) / sprTexel;\n"
    "  vec2 patSize = max((u_PatRect.zw - u_PatRect.xy) / patTexel, vec2(1.0));\n"
    "  vec2 pOff = pixPos + u_SprOffset;\n"
    "  vec2 wrapped = pOff - patSize * floor(pOff / patSize);\n"
    "  vec2 patcoord = wrapped * patTexel + u_PatRect.xy;\n"
    "  vec4 patcol = texture2D(s_Pattern, patcoord);\n"
    "  vec3 d = abs(sprcol.rgb - floor(sprcol.rgb + vec3(0.5)));\n"
    "  if (d.r > 0.03 || d.g > 0.03 || d.b > 0.03) {\n"
    "    sprcol = vec4(patcol.rgb, sprcol.a);\n"
    "  }\n"
    "  gl_FragColor = v_vColour * sprcol;\n"
    "}\n";

static const char *pizzaVitaPatternFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform sampler2D s_Pattern;\n"
    "uniform vec4 u_Mask;\n"
    "uniform vec4 u_SprRect;\n"
    "uniform vec4 u_PatRect;\n"
    "uniform vec4 u_TexelScl;\n"
    "uniform vec2 u_SprOffset;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  vec4 sprcol = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  vec2 sprTexel = max(u_TexelScl.zw, vec2(0.000001));\n"
    "  vec2 patTexel = max(u_TexelScl.xy, vec2(0.000001));\n"
    "  vec2 pixPos = (v_vTexcoord - u_SprRect.xy) / sprTexel;\n"
    "  vec2 patSize = max((u_PatRect.zw - u_PatRect.xy) / patTexel, vec2(1.0));\n"
    "  vec2 pOff = pixPos + u_SprOffset;\n"
    "  vec2 wrapped = pOff - patSize * floor(pOff / patSize);\n"
    "  vec2 patcoord = wrapped * patTexel + u_PatRect.xy;\n"
    "  vec4 patcol = texture2D(s_Pattern, patcoord);\n"
    "  if (distance(sprcol, u_Mask) <= 0.03) {\n"
    "    sprcol = patcol;\n"
    "  }\n"
    "  gl_FragColor = v_vColour * sprcol;\n"
    "}\n";

static const char *pizzaVitaSmudgeFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform vec2 texel;\n"
    "uniform float radius;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "void main() {\n"
    "  float scale = radius * 0.25;\n"
    "  vec2 pt = vec2(scale, 0.0);\n"
    "  mat2 ang = mat2(-0.7373688, -0.6754904, 0.6754904, -0.7373688);\n"
    "  float rad = 1.0;\n"
    "  float acc = 0.0;\n"
    "  float total = 0.0;\n"
    "  for (int i = 0; i < 16; ++i) {\n"
    "    pt = ang * pt;\n"
    "    rad += 1.0 / rad;\n"
    "    vec2 coord = v_vTexcoord + pt * (rad - 1.0) * texel;\n"
    "    float w = 1.0 / rad;\n"
    "    acc += texture2D(gm_BaseTexture, coord).r * w;\n"
    "    total += w;\n"
    "  }\n"
    "  gl_FragColor = v_vColour * vec4(1.0, 1.0, 1.0, acc / max(total, 0.0001));\n"
    "}\n";
#endif
#endif

static inline uint8_t floatToUnormByte(float v) {
  if (v <= 0.0f)
    return 0;
  if (v >= 1.0f)
    return 255;
  return (uint8_t)(v * 255.0f + 0.5f);
}

#define VERTEX_COLOR_TYPE GL_UNSIGNED_BYTE
#define VERTEX_COLOR_NORMALIZED GL_TRUE
static inline uint8_t vertexColor(uint8_t v) { return v; }

// ===[ Shader Compilation ]===

#if defined(PLATFORM_VITA) && defined(VITA_SHADER_CACHE_ROOT)
static uint32_t g_vitaShaderCacheHits = 0;
static uint32_t g_vitaShaderCacheMisses = 0;

static uint64_t vitaProgramFnv1a64(const char *vertSource,
                                   const char *fragSource) {
  uint64_t h = 14695981039346656037ULL;
  const unsigned char *p = (const unsigned char *)"shc_v2:";
  while (*p) {
    h ^= (uint64_t)(*p++);
    h *= 1099511628211ULL;
  }
  p = (const unsigned char *)(vertSource != nullptr ? vertSource : "");
  while (*p) {
    h ^= (uint64_t)(*p++);
    h *= 1099511628211ULL;
  }
  h ^= 0xFFULL;
  h *= 1099511628211ULL;
  p = (const unsigned char *)(fragSource != nullptr ? fragSource : "");
  while (*p) {
    h ^= (uint64_t)(*p++);
    h *= 1099511628211ULL;
  }
  return h;
}
#endif

static GLuint compileShader(GLenum type, const char *source, bool *ok) {
  GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &source, nullptr);
  glCompileShader(shader);

  GLint success;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
  if (!success) {
    char infoLog[512];
    glGetShaderInfoLog(shader, sizeof(infoLog), nullptr, infoLog);
    fprintf(stderr, "GL: Shader compilation failed: %s\n", infoLog);
    vitaModernLog(infoLog);
    *ok = false;
    return 0;
  }
  *ok = true;
  return shader;
}

static GLuint linkProgram(const char *name, uint32_t vertexAttributeCount,
                          const char **vertexAttributes, GLuint vertShader,
                          GLuint fragShader, bool *success2) {
  GLuint program = glCreateProgram();
  glAttachShader(program, vertShader);
  glAttachShader(program, fragShader);

  repeat(vertexAttributeCount, i) {
    glBindAttribLocation(program, i, vertexAttributes[i]);
  }

  glLinkProgram(program);

  GLint success;
  glGetProgramiv(program, GL_LINK_STATUS, &success);
  if (!success) {
    char infoLog[512];
    glGetProgramInfoLog(program, sizeof(infoLog), nullptr, infoLog);
    fprintf(stderr, "GL: Shader %s linking failed: %s\n", name, infoLog);
    vitaModernLog(infoLog);
    *success2 = false;
  } else {
    *success2 = true;
    fprintf(stderr, "GL: Shader %s succesfully linked!\n", name);
  }
  return program;
}

GLShaderUniform *findShaderUniformByName(GMLShader *shader, const char *name) {
  repeat(shader->uniformCount, b) {
    if (PizzaVitaShaderPolicy_uniformNamesMatch(shader->uniforms[b].name,
                                                name)) {
      return &shader->uniforms[b];
    }
  }

  return nullptr;
}

// ===[ Batch Flush ]===

#if defined(PLATFORM_VITA) && defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
bool g_hardoweenKnightTrace = false;
#endif

static void flushBatch(GLRenderer *gl) {
  if (gl->batchCount == 0)
    return;
#if defined(PLATFORM_VITA) && defined(PIZZA_VITA_DIAGNOSTICS)
  uint64_t submitBegin = sceKernelGetProcessTimeWide();
  bool guiSubmit = gl->batchGuiOrigin;
#endif

  GLuint texToBind =
      gl->currentTextureId != 0 ? gl->currentTextureId : gl->whiteTexture;
  if (gl->base.currentShader != -1) {
    GMLShader *shader = &gl->gmlShaders[gl->base.currentShader];

    GLShaderUniform *uniform =
        findShaderUniformByName(shader, "gm_BaseTexture");
    int32_t baseSlot = uniform != nullptr ? uniform->samplerSlot : 0;
    glActiveTexture(GL_TEXTURE0 + baseSlot);
    glBindTexture(GL_TEXTURE_2D, texToBind);
#if defined(PLATFORM_VITA)
    if (vglGetTexDataPointer(GL_TEXTURE_2D) == nullptr) {
      char nullLine[128];
      snprintf(nullLine, sizeof(nullLine),
               "FLUSH_NULL_TEX0 tex=%u shader=%d batches=%d",
               (unsigned)texToBind, gl->base.currentShader, gl->batchCount);
      vitaModernLog(nullLine);
      glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
    }
    /* Validate every secondary sampler stage (e.g. palette_texture on slot 1)
     * so an evicted or unbound stage never submits NULL (0x00000000) to SGX543.
     */
    repeat(shader->uniformCount, sb) {
      if (shader->uniforms[sb].type == GL_SAMPLER_2D &&
          shader->uniforms[sb].samplerSlot < MAX_TEXTURE_STAGES &&
          (int32_t)shader->uniforms[sb].samplerSlot != baseSlot) {
        int32_t sSlot = (int32_t)shader->uniforms[sb].samplerSlot;
        glActiveTexture(GL_TEXTURE0 + sSlot);
        if (vglGetTexDataPointer(GL_TEXTURE_2D) == nullptr) {
          static int nullSamplerLogs = 0;
          if (nullSamplerLogs < 16) {
            nullSamplerLogs++;
            char sLine[128];
            snprintf(sLine, sizeof(sLine),
                     "FLUSH_NULL_SAMPLER slot=%d name=%s shader=%d", sSlot,
                     shader->uniforms[sb].name ? shader->uniforms[sb].name
                                               : "?",
                     gl->base.currentShader);
            vitaModernLog(sLine);
          }
          glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
        }
      }
    }
    glActiveTexture(GL_TEXTURE0 + baseSlot);
#endif
  } else {
    /* The default program assigns uTexture to sampler slot 0. */
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texToBind);
#if defined(PLATFORM_VITA)
    if (vglGetTexDataPointer(GL_TEXTURE_2D) == nullptr) {
      char nullLine[128];
      snprintf(nullLine, sizeof(nullLine),
               "FLUSH_NULL_TEX0 tex=%u shader=-1 batches=%d",
               (unsigned)texToBind, gl->batchCount);
      vitaModernLog(nullLine);
      glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
    }
#endif
  }

  int32_t singleVertexCount = (gl->batchType == BATCHTYPE_QUAD)
                                  ? VERTICES_PER_QUAD
                                  : VERTICES_PER_TRIANGLE;
  int32_t vertexCount = gl->batchCount * singleVertexCount;
  int32_t indexCount = gl->batchCount * INDICES_PER_QUAD;

  size_t totalVboSize = PizzaBatchUpload_bytes(vertexCount, sizeof(Vertex));
  if (hasVAO()) {
    glBindVertexArray(gl->vao);
    glBindBuffer(GL_ARRAY_BUFFER, gl->vbo);
    glBufferData(GL_ARRAY_BUFFER, totalVboSize, gl->vertexData, GL_STREAM_DRAW);
  } else {
    glBindBuffer(GL_ARRAY_BUFFER, gl->vbo);
    glBufferData(GL_ARRAY_BUFFER, totalVboSize, gl->vertexData, GL_STREAM_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl->ebo);

    int32_t stride = sizeof(Vertex);
    glVertexAttribPointer(gl->defaultPosAttrib, 2, GL_FLOAT, GL_FALSE, stride,
                          (void *)offsetof(Vertex, x));
    glEnableVertexAttribArray(gl->defaultPosAttrib);
    glVertexAttribPointer(gl->defaultColorAttrib, 4, VERTEX_COLOR_TYPE,
                          VERTEX_COLOR_NORMALIZED, stride,
                          (void *)offsetof(Vertex, r));
    glEnableVertexAttribArray(gl->defaultColorAttrib);
    glVertexAttribPointer(gl->defaultTexCoordAttrib, 2, GL_FLOAT, GL_FALSE,
                          stride, (void *)offsetof(Vertex, u));
    glEnableVertexAttribArray(gl->defaultTexCoordAttrib);
  }

  if (gl->batchType == BATCHTYPE_QUAD) {
#if defined(PLATFORM_VITA) && defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
    if (g_hardoweenKnightTrace) {
      void *p0 = vglGetTexDataPointer(GL_TEXTURE_2D);
      char kline[256];
      snprintf(kline, sizeof(kline),
               "KNIGHT_BATCH shader=%d tex0=%u p0=%p quads=%d gui=%d "
               "v0=(%.1f,%.1f,%.3f,%.3f)",
               gl->base.currentShader, (unsigned)texToBind, p0, gl->batchCount,
               (gl->base.runner && gl->base.runner->inGuiPass) ? 1 : 0,
               gl->vertexData[0].x, gl->vertexData[0].y, gl->vertexData[0].u,
               gl->vertexData[0].v);
      vitaModernLog(kline);
    }
#endif
    glDrawElements(GL_TRIANGLES, indexCount, GL_UNSIGNED_SHORT, nullptr);
  } else if (gl->batchType == BATCHTYPE_TRIANGLE) {
    glDrawArrays(GL_TRIANGLES, 0, gl->batchCount * VERTICES_PER_TRIANGLE);
  }

  if (!hasVAO()) {
    glDisableVertexAttribArray(gl->defaultPosAttrib);
    glDisableVertexAttribArray(gl->defaultColorAttrib);
    glDisableVertexAttribArray(gl->defaultTexCoordAttrib);
  }

#if defined(PLATFORM_VITA) && defined(PIZZA_VITA_DIAGNOSTICS)
  uint64_t submitElapsed = sceKernelGetProcessTimeWide() - submitBegin;
  if (guiSubmit) {
    gl->guiSubmitMicros += submitElapsed;
    gl->guiSubmitVertices += vertexCount;
    ++gl->guiSubmitBatches;
  } else {
    gl->worldSubmitMicros += submitElapsed;
    gl->worldSubmitVertices += vertexCount;
    ++gl->worldSubmitBatches;
  }
#endif
  glActiveTexture(GL_TEXTURE0);
  gl->batchCount = 0;
}

static void flushIfNeededAndSetActiveState(GLRenderer *gl, BatchType batchType,
                                           GLuint textureId) {
#ifdef PLATFORM_VITA
  bool guiOrigin = gl->base.runner && gl->base.runner->inGuiPass;
  if (gl->batchCount != 0 && gl->batchGuiOrigin != guiOrigin)
    flushBatch(gl);
  gl->batchGuiOrigin = guiOrigin;
#endif
  if (gl->batchCount != 0) {
    // TODO: This should be changed down the road from MAX_QUADS to
    // MAX_WHATEVER_BATCH_TYPE_ARE_WE_USING
    if (gl->batchType != batchType || gl->currentTextureId != textureId ||
        gl->batchCount == MAX_QUADS) {
      flushBatch(gl);
    }
  }

  gl->batchType = batchType;
  gl->currentTextureId = textureId;
}

// ===[ Vtable Implementations ]===

static bool compileProgram(GMLShader *gmlShader, const char *name,
                           const char *vertexShaderSource,
                           const char *fragmentShaderSource,
                           uint32_t vertexAttributeCount,
                           const char **vertexAttributes) {
  if (!vertexShaderSource || !fragmentShaderSource || !vertexShaderSource[0] ||
      !fragmentShaderSource[0]) {
    fprintf(stderr, "GL: Skipping %s because a GLSL stage is missing\n",
            name ? name : "unnamed");
    return false;
  }
  GLuint shaderId = 0;
  bool success = false;
#if defined(PLATFORM_VITA) && defined(VITA_SHADER_CACHE_ROOT)
  char cachePath[192];
  bool loadedFromCache = false;
  uint64_t progHash =
      vitaProgramFnv1a64(vertexShaderSource, fragmentShaderSource);
  snprintf(cachePath, sizeof(cachePath), VITA_SHADER_CACHE_ROOT "/%016llx.shc",
           (unsigned long long)progHash);
  {
    SceUID fd = sceIoOpen(cachePath, SCE_O_RDONLY, 0);
    if (fd >= 0) {
      SceOff fsize = sceIoLseek(fd, 0, SCE_SEEK_END);
      if (fsize > 12 && fsize <= 256 * 1024) {
        sceIoLseek(fd, 0, SCE_SEEK_SET);
        uint8_t *fileBuf = (uint8_t *)malloc((size_t)fsize);
        if (fileBuf != nullptr) {
          int n = sceIoRead(fd, fileBuf, (SceSize)fsize);
          if (n == (int)fsize) {
            uint32_t hdr[3];
            memcpy(hdr, fileBuf, 12);
            if (hdr[0] == 0x56475332U && hdr[1] > 0U && hdr[2] > 0U &&
                (SceOff)(12U + hdr[1] + hdr[2]) == fsize) {
              GLuint cVs = glCreateShader(GL_CG_VERTEX_SHADER_EXT);
              GLuint cFs = glCreateShader(GL_CG_FRAGMENT_SHADER_EXT);
              if (cVs != 0 && cFs != 0) {
                glShaderBinary(1, &cVs, 0, fileBuf + 12, (GLsizei)hdr[1]);
                glShaderBinary(1, &cFs, 0, fileBuf + 12 + hdr[1],
                               (GLsizei)hdr[2]);
                GLint vOk = 0, fOk = 0;
                glGetShaderiv(cVs, GL_COMPILE_STATUS, &vOk);
                glGetShaderiv(cFs, GL_COMPILE_STATUS, &fOk);
                if (vOk && fOk) {
                  shaderId = linkProgram(name, vertexAttributeCount,
                                         vertexAttributes, cVs, cFs, &success);
                  if (success) {
                    loadedFromCache = true;
                    g_vitaShaderCacheHits++;
                  } else if (shaderId != 0) {
                    glDeleteProgram(shaderId);
                    shaderId = 0;
                  }
                }
              }
              if (cVs != 0)
                glDeleteShader(cVs);
              if (cFs != 0)
                glDeleteShader(cFs);
            }
          }
          free(fileBuf);
        }
      }
      sceIoClose(fd);
      if (!loadedFromCache) {
        sceIoRemove(cachePath);
      }
    }
  }
  if (!loadedFromCache) {
    g_vitaShaderCacheMisses++;
    fprintf(stderr, "GL: Compiling %s vertex shader\n", name);
    bool vertexShaderOK = false;
    bool fragmentShaderOK = false;
    GLuint vertShaderT =
        compileShader(GL_VERTEX_SHADER, vertexShaderSource, &vertexShaderOK);
    if (!vertexShaderOK) {
      fprintf(stderr, "GL: Failed to compile %s vertex shader!\n", name);
      return false;
    }
    fprintf(stderr, "GL: Compiling %s fragment shader\n", name);
    GLuint fragShaderT = compileShader(GL_FRAGMENT_SHADER, fragmentShaderSource,
                                       &fragmentShaderOK);
    if (!fragmentShaderOK) {
      glDeleteShader(vertShaderT);
      fprintf(stderr, "GL: Failed to compile %s fragment shader!\n", name);
      return false;
    }
    shaderId = linkProgram(name, vertexAttributeCount, vertexAttributes,
                           vertShaderT, fragShaderT, &success);
    if (success && shaderId != 0) {
      static bool s_shaderCacheDirCreated = false;
      if (!s_shaderCacheDirCreated) {
        sceIoMkdir(VITA_SHADER_CACHE_ROOT, 0777);
        s_shaderCacheDirCreated = true;
      }
      GLint progBinLen = 0;
      glGetProgramiv(shaderId, GL_PROGRAM_BINARY_LENGTH, &progBinLen);
      size_t bufCap =
          (progBinLen > 4096 && progBinLen <= 256 * 1024) ? (size_t)progBinLen
                                                          : (size_t)(64 * 1024);
      uint8_t *vBuf = (uint8_t *)malloc(bufCap);
      uint8_t *fBuf = (uint8_t *)malloc(bufCap);
      if (vBuf != nullptr && fBuf != nullptr) {
        GLsizei vLen = 0, fLen = 0;
        vglGetShaderBinary(vertShaderT, (GLsizei)bufCap, &vLen, vBuf);
        vglGetShaderBinary(fragShaderT, (GLsizei)bufCap, &fLen, fBuf);
        if (vLen > 0 && fLen > 0 && (size_t)vLen <= bufCap &&
            (size_t)fLen <= bufCap) {
          SceUID outFd = sceIoOpen(
              cachePath, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
          if (outFd >= 0) {
            uint32_t hdr[3] = {0x56475332U, (uint32_t)vLen, (uint32_t)fLen};
            sceIoWrite(outFd, hdr, 12);
            sceIoWrite(outFd, vBuf, (SceSize)vLen);
            sceIoWrite(outFd, fBuf, (SceSize)fLen);
            sceIoClose(outFd);
          }
        }
      }
      free(vBuf);
      free(fBuf);
    }
    glDeleteShader(vertShaderT);
    glDeleteShader(fragShaderT);
  }
#else
  fprintf(stderr, "GL: Compiling %s vertex shader\n", name);
  bool vertexShaderOK = false;
  bool fragmentShaderOK = false;
  GLuint vertShaderT =
      compileShader(GL_VERTEX_SHADER, vertexShaderSource, &vertexShaderOK);
  if (!vertexShaderOK) {
    fprintf(stderr, "GL: Failed to compile %s vertex shader!\n", name);
    return false;
  }
  fprintf(stderr, "GL: Compiling %s fragment shader\n", name);
  GLuint fragShaderT = compileShader(GL_FRAGMENT_SHADER, fragmentShaderSource,
                                     &fragmentShaderOK);
  if (!fragmentShaderOK) {
    fprintf(stderr, "GL: Failed to compile %s fragment shader!\n", name);
    return false;
  }

  shaderId = linkProgram(name, vertexAttributeCount, vertexAttributes,
                         vertShaderT, fragShaderT, &success);
  glDeleteShader(vertShaderT);
  glDeleteShader(fragShaderT);
#endif
  // Texture Set Stage BS has to be done bruh :(
  int32_t samplerIndex = 0;
  GLint uniformCount;
  glGetProgramiv(shaderId, GL_ACTIVE_UNIFORMS, &uniformCount);

  gmlShader->uniformCount = uniformCount;
  gmlShader->uniforms =
      (GLShaderUniform *)safeCalloc(uniformCount, sizeof(GLShaderUniform));

  // We can only get the length of a specific uniform in OpenGL 4.3+...
  GLint maxUniformNameLength = 0;
  glGetProgramiv(shaderId, GL_ACTIVE_UNIFORM_MAX_LENGTH, &maxUniformNameLength);

  repeat(uniformCount, b) {
    GLsizei length = 0;
    GLint size = 0;
    GLenum type = 0;

    char *uniformName = (char *)safeMalloc(maxUniformNameLength + 1);

    glGetActiveUniform(shaderId, b, maxUniformNameLength, &length, &size, &type,
                       uniformName);

    gmlShader->uniforms[b].location =
        glGetUniformLocation(shaderId, uniformName);
    gmlShader->uniforms[b].name = uniformName;
    gmlShader->uniforms[b].type = type;
    gmlShader->uniforms[b].samplerSlot = -1;
  }

  int32_t nextSamplerSlot = 1;
  repeat(uniformCount, b) {
    if (gmlShader->uniforms[b].type == GL_SAMPLER_2D) {
      glUseProgram(shaderId);
      if (strcmp(gmlShader->uniforms[b].name, "gm_BaseTexture") == 0) {
        glUniform1i(gmlShader->uniforms[b].location, 0);
        gmlShader->uniforms[b].samplerSlot = 0;
      } else {
        glUniform1i(gmlShader->uniforms[b].location, nextSamplerSlot);
        gmlShader->uniforms[b].samplerSlot = nextSamplerSlot;
        nextSamplerSlot += 1;
      }
    }
  }

  gmlShader->shaderId = shaderId;
  gmlShader->compiled = true;
  return true;
}

#if defined(PLATFORM_VITA)
static void (*g_vitaInitProgressCb)(int step, int total) = nullptr;
void GLRenderer_setInitProgressCallback(void (*cb)(int step, int total)) {
  g_vitaInitProgressCb = cb;
}
#endif

static void glInit(Renderer *renderer, DataWin *dataWin) {
  vitaModernLog("MODERN_GL_INIT=begin");
  GLRenderer *gl = (GLRenderer *)renderer;
  renderer->dataWin = dataWin;

  Matrix4f world;
  Matrix4f_identity(&world);
  renderer->gmlMatrices[MATRIX_WORLD] = world;

  GMLShader *defaultShader = (GMLShader *)safeCalloc(1, sizeof(GMLShader));
  GLVer ver = GLCommon_getGLVersion();
  vitaModernLog("MODERN_GL_INIT=version_read");
  if (ver.major < 2) {
    fprintf(stderr,
            "GL: The modern-gl renderer requires OpenGL 2.0 or newer\n");
    abort();
  }
  gl->isGL3 = (ver.major >= 3);
  gl->isGLES = ver.isGLES;
#if defined(PLATFORM_VITA)
  gl->isGL3 = false;
  gl->isGLES = true;
  vitaModernLog("MODERN_GL_INIT=forced_gles2");
#endif

  if (!hasFBO()) {
    fprintf(stderr, "GL: The modern-gl renderer requires FBO support\n");
    abort();
  }

  char vertSrc[1024];
  char fragSrc[1024];
  const char *vertHeader = "";
  const char *fragHeader = "";

  if (gl->isGL3) {
    if (gl->isGLES) {
      vertHeader = "#version 300 es\nprecision highp float;\n";
      fragHeader = "#version 300 es\nprecision highp float;\n";

      snprintf(vertSrc, sizeof(vertSrc),
               "%s"
               "layout(location = 0) in vec2 aPos;\nlayout(location = 1) in "
               "vec4 aColor;\nlayout(location = 2) in vec2 aTexCoord;\n"
               "out vec2 vTexCoord;\nout vec4 vColor;\n%s",
               vertHeader, baseVertexShader);
    } else {
      vertHeader = "#version 130\n";
      fragHeader = "#version 130\n";

      snprintf(vertSrc, sizeof(vertSrc),
               "%s"
               "in vec2 aPos;\nin vec4 aColor;\nin vec2 aTexCoord;\n"
               "out vec2 vTexCoord;\nout vec4 vColor;\n%s",
               vertHeader, baseVertexShader);
    }

    snprintf(fragSrc, sizeof(fragSrc),
             "%s"
             "in vec2 vTexCoord;\nin vec4 vColor;\nout vec4 fragColor;\n"
             "#define TEXTURE_2D texture\n#define FRAG_COLOR fragColor\n%s",
             fragHeader, baseFragmentShader);
  } else {
    if (gl->isGLES) {
      vertHeader = "#version 100\nprecision highp float;\n";
      fragHeader = "#version 100\nprecision highp float;\n";
    } else {
      vertHeader = "#version 110\n";
      fragHeader = "#version 110\n";
    }

    snprintf(vertSrc, sizeof(vertSrc),
             "%s"
             "attribute vec2 aPos;\nattribute vec4 aColor;\nattribute vec2 "
             "aTexCoord;\n"
             "varying vec2 vTexCoord;\nvarying vec4 vColor;\n%s",
             vertHeader, baseVertexShader);

    snprintf(
        fragSrc, sizeof(fragSrc),
        "%s"
        "varying vec2 vTexCoord;\nvarying vec4 vColor;\n"
        "#define TEXTURE_2D texture2D\n#define FRAG_COLOR gl_FragColor\n%s",
        fragHeader, baseFragmentShader);
  }

  const char *defaultAttributes[] = {"aPos", "aColor", "aTexCoord"};
  bool success = compileProgram(defaultShader, "default", vertSrc, fragSrc, 3,
                                defaultAttributes);
  if (!success) {
    fprintf(stderr, "GL: Failed to compile default shaders! Bailing...\n");
    abort();
  }

  gl->defaultShaderProgram = defaultShader;
  gl->defaultPosAttrib = glGetAttribLocation(defaultShader->shaderId, "aPos");
  gl->defaultColorAttrib =
      glGetAttribLocation(defaultShader->shaderId, "aColor");
  gl->defaultTexCoordAttrib =
      glGetAttribLocation(defaultShader->shaderId, "aTexCoord");
  if (gl->defaultPosAttrib < 0)
    gl->defaultPosAttrib = 0;
  if (gl->defaultColorAttrib < 0)
    gl->defaultColorAttrib = 1;
  if (gl->defaultTexCoordAttrib < 0)
    gl->defaultTexCoordAttrib = 2;
  gl->defaultUniformWvp =
      glGetUniformLocation(defaultShader->shaderId, "uWorldViewProjection");
  gl->defaultUniformFogColor =
      glGetUniformLocation(defaultShader->shaderId, "uFogColor");
  gl->defaultUniformAlphaTestRef =
      glGetUniformLocation(defaultShader->shaderId, "uAlphaTestRef");
  gl->defaultUniformAlphaTestEnabled =
      glGetUniformLocation(defaultShader->shaderId, "uAlphaTestEnabled");
  gl->defaultUniformTexture =
      glGetUniformLocation(defaultShader->shaderId, "uTexture");
#if defined(PLATFORM_VITA)
  {
    GMLShader gmTmp = {0};
    if (compileProgram(&gmTmp, "granny_mask", pizzaVitaGrannyMaskVertexShader,
                       pizzaVitaGrannyMaskFragmentShader, 3,
                       defaultAttributes)) {
      gl->grannyMaskProgram = gmTmp.shaderId;
      gl->grannyPosAttrib = glGetAttribLocation(gl->grannyMaskProgram, "aPos");
      gl->grannyColorAttrib =
          glGetAttribLocation(gl->grannyMaskProgram, "aColor");
      gl->grannyTexCoordAttrib =
          glGetAttribLocation(gl->grannyMaskProgram, "aTexCoord");
      if (gl->grannyPosAttrib < 0)
        gl->grannyPosAttrib = 0;
      if (gl->grannyColorAttrib < 0)
        gl->grannyColorAttrib = 1;
      if (gl->grannyTexCoordAttrib < 0)
        gl->grannyTexCoordAttrib = 2;
      gl->grannyUniformWvp =
          glGetUniformLocation(gl->grannyMaskProgram, "uWvp");
      gl->grannyUniformMaskTex =
          glGetUniformLocation(gl->grannyMaskProgram, "gm_BaseTexture");
      gl->grannyUniformBgTex =
          glGetUniformLocation(gl->grannyMaskProgram, "uBgTex");
      gl->grannyUniformMaskUv =
          glGetUniformLocation(gl->grannyMaskProgram, "uMaskUv");
      gl->grannyUniformBgUv =
          glGetUniformLocation(gl->grannyMaskProgram, "uBgUv");
      gl->grannyUniformQuadSize =
          glGetUniformLocation(gl->grannyMaskProgram, "uQuadSize");
      gl->grannyUniformTileOffset =
          glGetUniformLocation(gl->grannyMaskProgram, "uTileOffset");
      gl->grannyUniformTileSize =
          glGetUniformLocation(gl->grannyMaskProgram, "uTileSize");
      glUseProgram(gl->grannyMaskProgram);
      if (gl->grannyUniformMaskTex != -1)
        glUniform1i(gl->grannyUniformMaskTex, 0);
      if (gl->grannyUniformBgTex != -1)
        glUniform1i(gl->grannyUniformBgTex, 1);
      repeat(gmTmp.uniformCount, ui) { free(gmTmp.uniforms[ui].name); }
      free(gmTmp.uniforms);
      char gmDiag[256];
      snprintf(
          gmDiag, sizeof(gmDiag),
          "VITA_SHADER name=granny_mask compiled=1 attrs=%d,%d,%d "
          "u_ok=%d%d%d%d%d%d%d%d",
          gl->grannyPosAttrib, gl->grannyColorAttrib, gl->grannyTexCoordAttrib,
          gl->grannyUniformWvp != -1, gl->grannyUniformMaskTex != -1,
          gl->grannyUniformBgTex != -1, gl->grannyUniformMaskUv != -1,
          gl->grannyUniformBgUv != -1, gl->grannyUniformQuadSize != -1,
          gl->grannyUniformTileOffset != -1, gl->grannyUniformTileSize != -1);
      vitaModernLog(gmDiag);
    } else {
      gl->grannyMaskProgram = 0;
      vitaModernLog("VITA_SHADER name=granny_mask compiled=0");
    }
  }
#endif
  vitaModernLog("MODERN_GL_INIT=default_shader_ready");

  gl->gmlShaders =
      (GMLShader *)safeCalloc(dataWin->shdr.count, sizeof(GMLShader));
  fprintf(stderr, "GL: %u Shaders Found\n", dataWin->shdr.count);

  repeat(dataWin->shdr.count, i) {
    Shader *shdr = &dataWin->shdr.shaders[i];
    GMLShader *gmlShader = &gl->gmlShaders[i];

#if defined(PLATFORM_VITA)
    /*
     * Pizza Tower stores desktop-oriented shader variants. Compiling
     * those blindly through vitaGL/libshacccg can terminate the process.
     * Compile only effects with small, reviewed Vita replacements.  The
     * alpha-fix pass is required when Longintro composites its surfaces;
     * falling back to the straight-alpha shader turns transparent white
     * pixels into an opaque white frame.
     */
    if (shdr->name != NULL && (strcmp(shdr->name, "pal_swapper") == 0 ||
                               strcmp(shdr->name, "shd_pal_swapper") == 0)) {
#if defined(WOH_VITA)
      vitaModernLog("VITA_SHADER_BEGIN name=shd_pal_swapper");
      compileProgram(gmlShader, shdr->name, pizzaVitaPalSwapperVertexShader,
                     wohVitaPalSwapperFragmentShader,
                     shdr->vertexAttributeCount, shdr->vertexAttributes);
      if (gmlShader->compiled) {
        s_wohPalShaderIndex = (int32_t)i;
        s_wohPalUniformLoc[0] = glGetUniformLocation(gmlShader->shaderId, "u_pal0");
        s_wohPalUniformLoc[1] = glGetUniformLocation(gmlShader->shaderId, "u_pal1");
        s_wohPalUniformLoc[2] = glGetUniformLocation(gmlShader->shaderId, "u_pal2");
        s_wohPalUniformLoc[3] = glGetUniformLocation(gmlShader->shaderId, "u_pal3");
        s_wohPalUniformLoc[4] = glGetUniformLocation(gmlShader->shaderId, "u_pal4");
        glUseProgram(gmlShader->shaderId);
        static const float kIdPal[5][3] = {
            {1.0f, 1.0f, 1.0f},
            {0.0f, 0.0f, 0.0f},
            {1.0f, 0.251f, 1.0f},
            {0.753f, 0.0f, 0.753f},
            {0.251f, 1.0f, 1.0f},
        };
        for (int r = 0; r < 5; ++r) {
          if (s_wohPalUniformLoc[r] >= 0) {
            glUniform3fv(s_wohPalUniformLoc[r], 1, kIdPal[r]);
          }
        }
        glUseProgram(gl->defaultShaderProgram->shaderId);
        s_wohPalLastTable = -1;
        s_wohPalLastIndex = -1;
        s_wohPalAppliedOnProgram = false;
      }
#else
      compileProgram(gmlShader, shdr->name, pizzaVitaPalSwapperVertexShader,
                     pizzaVitaPalSwapperFragmentShader,
                     shdr->vertexAttributeCount, shdr->vertexAttributes);
#endif
      char shaderStatus[128];
      GLShaderUniform *matrixUniform =
          findShaderUniformByName(gmlShader, "gm_Matrices[0]");
      snprintf(shaderStatus, sizeof(shaderStatus),
               "VITA_SHADER name=%s compiled=%d matrices=%s", shdr->name,
               (int)gmlShader->compiled,
               matrixUniform ? matrixUniform->name : "MISSING");
      vitaModernLog(shaderStatus);
#if defined(WOH_VITA)
    } else if (shdr->name != NULL &&
               (strcmp(shdr->name, "shd_composite") == 0 ||
                strcmp(shdr->name, "shd_composite_two") == 0 ||
                strcmp(shdr->name, "shd_dynadither") == 0)) {
      {
        char beginLine[96];
        snprintf(beginLine, sizeof(beginLine), "VITA_SHADER_BEGIN name=%s",
                 shdr->name);
        vitaModernLog(beginLine);
      }
      const char *vs = pizzaVitaPalSwapperVertexShader;
      const char *fs = wohVitaCompositeFragmentShader;
      if (strcmp(shdr->name, "shd_composite_two") == 0) {
        fs = wohVitaCompositeTwoFragmentShader;
      } else if (strcmp(shdr->name, "shd_dynadither") == 0) {
        vs = wohVitaDynaDitherVertexShader;
        fs = wohVitaDynaDitherFragmentShader;
      }
      compileProgram(gmlShader, shdr->name, vs, fs, shdr->vertexAttributeCount,
                     shdr->vertexAttributes);
      char shaderStatus[128];
      GLShaderUniform *matrixUniform =
          findShaderUniformByName(gmlShader, "gm_Matrices[0]");
      snprintf(shaderStatus, sizeof(shaderStatus),
               "VITA_SHADER name=%s compiled=%d matrices=%s", shdr->name,
               (int)gmlShader->compiled,
               matrixUniform ? matrixUniform->name : "MISSING");
      vitaModernLog(shaderStatus);
#endif
    } else if (shdr->name != NULL && strcmp(shdr->name, "shd_rank") == 0) {
      compileProgram(gmlShader, shdr->name, pizzaVitaPalSwapperVertexShader,
                     pizzaVitaRankFragmentShader, shdr->vertexAttributeCount,
                     shdr->vertexAttributes);
      char shaderStatus[128];
      GLShaderUniform *matrixUniform =
          findShaderUniformByName(gmlShader, "gm_Matrices[0]");
      snprintf(shaderStatus, sizeof(shaderStatus),
               "VITA_SHADER name=%s compiled=%d matrices=%s", shdr->name,
               (int)gmlShader->compiled,
               matrixUniform ? matrixUniform->name : "MISSING");
      vitaModernLog(shaderStatus);
    } else if (shdr->name != NULL && strcmp(shdr->name, "shd_hit") == 0) {
      compileProgram(gmlShader, shdr->name, pizzaVitaPalSwapperVertexShader,
                     pizzaVitaHitFragmentShader, shdr->vertexAttributeCount,
                     shdr->vertexAttributes);
      char shaderStatus[128];
      GLShaderUniform *matrixUniform =
          findShaderUniformByName(gmlShader, "gm_Matrices[0]");
      snprintf(shaderStatus, sizeof(shaderStatus),
               "VITA_SHADER name=%s compiled=%d matrices=%s", shdr->name,
               (int)gmlShader->compiled,
               matrixUniform ? matrixUniform->name : "MISSING");
      vitaModernLog(shaderStatus);
#if defined(PIZZA_DEMO_2021) || defined(PIZZA_19_PLUS)
    } else if (shdr->name != NULL && strcmp(shdr->name, "shd_panicbg") == 0) {
      compileProgram(gmlShader, shdr->name, pizzaVitaPalSwapperVertexShader,
                     pizzaVitaPanicBgFragmentShader, shdr->vertexAttributeCount,
                     shdr->vertexAttributes);
      char shaderStatus[128];
      GLShaderUniform *matrixUniform =
          findShaderUniformByName(gmlShader, "gm_Matrices[0]");
      snprintf(shaderStatus, sizeof(shaderStatus),
               "VITA_SHADER name=%s compiled=%d matrices=%s", shdr->name,
               (int)gmlShader->compiled,
               matrixUniform ? matrixUniform->name : "MISSING");
      vitaModernLog(shaderStatus);
#endif
#if defined(PIZZA_DEMO_2021)
    } else if (shdr->name != NULL &&
               strcmp(shdr->name, "shd_firemouth_afterimage") == 0) {
      compileProgram(gmlShader, shdr->name, pizzaVitaPalSwapperVertexShader,
                     pizzaVitaFiremouthFragmentShader,
                     shdr->vertexAttributeCount, shdr->vertexAttributes);
      char shaderStatus[128];
      GLShaderUniform *matrixUniform =
          findShaderUniformByName(gmlShader, "gm_Matrices[0]");
      snprintf(shaderStatus, sizeof(shaderStatus),
               "VITA_SHADER name=%s compiled=%d matrices=%s", shdr->name,
               (int)gmlShader->compiled,
               matrixUniform ? matrixUniform->name : "MISSING");
      vitaModernLog(shaderStatus);
#endif
#if defined(PIZZA_19_PLUS)
    } else if (shdr->name != NULL) {
      const char *vs = pizzaVitaPalSwapperVertexShader;
      const char *fs = NULL;
      if (strcmp(shdr->name, "shd_premultiply") == 0)
        fs = pizzaVitaPremultiplyFragmentShader;
      else if (strcmp(shdr->name, "shd_pal_premultiply") == 0)
        fs = pizzaVitaPalPremultiplyFragmentShader;
      else if (strcmp(shdr->name, "shd_sdf_premultiply") == 0)
        fs = pizzaVitaSdfPremultiplyFragmentShader;
      else if (strcmp(shdr->name, "shd_darktile") == 0)
        fs = pizzaVitaDarktileFragmentShader;
      else if (strcmp(shdr->name, "shd_twotone") == 0)
        fs = pizzaVitaTwotoneFragmentShader;
      else if (strcmp(shdr->name, "shd_colorflash") == 0)
        fs = pizzaVitaColorflashFragmentShader;
      else if (strcmp(shdr->name, "shd_sonicfade") == 0)
        fs = pizzaVitaSonicfadeFragmentShader;
      else if (strcmp(shdr->name, "shd_transparent") == 0)
        fs = pizzaVitaTransparentFragmentShader;
      else if (strcmp(shdr->name, "shd_noalpha") == 0)
        fs = pizzaVitaNoalphaFragmentShader;
      else if (strcmp(shdr->name, "shd_mask") == 0)
        fs = pizzaVitaMaskFragmentShader;
      else if (strcmp(shdr->name, "shd_hiddentile") == 0) {
        vs = pizzaVitaPosVertexShader;
        fs = pizzaVitaHiddenTileFragmentShader;
      } else if (strcmp(shdr->name, "shd_hiddentileinactive") == 0)
        fs = pizzaVitaHiddenTileInactiveFragmentShader;
      else if (strcmp(shdr->name, "shd_blackoutline") == 0)
        fs = pizzaVitaBlackOutlineFragmentShader;
      else if (strcmp(shdr->name, "shd_whiteoutline") == 0)
        fs = pizzaVitaWhiteOutlineFragmentShader;
      else if (strcmp(shdr->name, "shd_wind") == 0) {
        vs = pizzaVitaPosVertexShader;
        fs = pizzaVitaWindFragmentShader;
      } else if (strcmp(shdr->name, "shd_wind_noalpha") == 0) {
        vs = pizzaVitaPosVertexShader;
        fs = pizzaVitaWindNoalphaFragmentShader;
      } else if (strcmp(shdr->name, "_filter_greyscale_shader") == 0)
        fs = pizzaVitaGreyscaleFragmentShader;
      else if (strcmp(shdr->name, "shd_pizzaclone") == 0)
        fs = pizzaVitaPizzaCloneFragmentShader;
      else if (strcmp(shdr->name, "shd_pattern") == 0)
        fs = pizzaVitaPatternFragmentShader;
      else if (strcmp(shdr->name, "shd_smudge") == 0)
        fs = pizzaVitaSmudgeFragmentShader;
      if (fs != NULL) {
        compileProgram(gmlShader, shdr->name, vs, fs,
                       shdr->vertexAttributeCount, shdr->vertexAttributes);
        char shaderStatus[128];
        GLShaderUniform *matrixUniform =
            findShaderUniformByName(gmlShader, "gm_Matrices[0]");
        snprintf(shaderStatus, sizeof(shaderStatus),
                 "VITA_SHADER name=%s compiled=%d matrices=%s", shdr->name,
                 (int)gmlShader->compiled,
                 matrixUniform ? matrixUniform->name : "MISSING");
        vitaModernLog(shaderStatus);
      }
#endif
    } else if (PizzaVitaShaderPolicy_requiresNative(shdr->name)) {
      compileProgram(gmlShader, shdr->name, pizzaVitaAlphaFixVertexShader,
                     pizzaVitaAlphaFixFragmentShader,
                     shdr->vertexAttributeCount, shdr->vertexAttributes);
      char shaderStatus[128];
      GLShaderUniform *matrixUniform =
          findShaderUniformByName(gmlShader, "gm_Matrices[0]");
      snprintf(shaderStatus, sizeof(shaderStatus),
               "VITA_SHADER name=%s compiled=%d matrices=%s", shdr->name,
               (int)gmlShader->compiled,
               matrixUniform ? matrixUniform->name : "MISSING");
      vitaModernLog(shaderStatus);
    }
    gl->gmlShaderCount++;
    if (g_vitaInitProgressCb != nullptr) {
      g_vitaInitProgressCb((int)(i + 1), (int)dataWin->shdr.count);
    }
    continue;
#endif

    if (!shdr->present) {
      gl->gmlShaderCount++;
      fprintf(stderr, "GL: Skipping shader %d because it isn't present!\n",
              (int)i);
      continue;
    }

    fprintf(stderr, "GL: Compiling %s\n", shdr->name);

    const char *vertexShaderSource =
        gl->isGLES ? shdr->glslES_Vertex : shdr->glsl_Vertex;
    const char *fragmentShaderSource =
        gl->isGLES ? shdr->glslES_Fragment : shdr->glsl_Fragment;

    if (!vertexShaderSource || !fragmentShaderSource ||
        !vertexShaderSource[0] || !fragmentShaderSource[0]) {
      fprintf(stderr,
              "GL: Shader %s has no compatible GLSL ES source; using default "
              "fallback\n",
              shdr->name);
      gl->gmlShaderCount++;
      continue;
    }

    char *patchedVertexSource = nullptr;
    char *patchedFragmentSource = nullptr;

    if (!gl->isGLES && ver.major == 2 &&
        ver.minor == 0) { // super opengl 2.0 fuckery go go
      if (vertexShaderSource && strstr(vertexShaderSource, "#version 120")) {
        patchedVertexSource = safeStrdup(vertexShaderSource);
        char *loc = strstr(patchedVertexSource, "#version 120");
        if (loc)
          loc[10] = '1';
        vertexShaderSource = patchedVertexSource;
      }
      if (fragmentShaderSource &&
          strstr(fragmentShaderSource, "#version 120")) {
        patchedFragmentSource = safeStrdup(fragmentShaderSource);
        char *loc = strstr(patchedFragmentSource, "#version 120");
        if (loc)
          loc[10] = '1';
        fragmentShaderSource = patchedFragmentSource;
      }
    }

    compileProgram(gmlShader, shdr->name, vertexShaderSource,
                   fragmentShaderSource, shdr->vertexAttributeCount,
                   shdr->vertexAttributes);

    if (patchedVertexSource)
      free(patchedVertexSource);
    if (patchedFragmentSource)
      free(patchedFragmentSource);

    gl->gmlShaderCount++;
  }
#if defined(PLATFORM_VITA) && defined(VITA_SHADER_CACHE_ROOT)
  {
    char scLine[96];
    snprintf(scLine, sizeof(scLine), "VITA_SHADER_CACHE hits=%u misses=%u",
             g_vitaShaderCacheHits, g_vitaShaderCacheMisses);
    vitaModernLog(scLine);
  }
#endif
  gl->alphaTestEnable = false;
  gl->alphaTestRef = 0.0f;
  gl->colorWriteR = true;
  gl->colorWriteG = true;
  gl->colorWriteB = true;
  gl->colorWriteA = true;
  gl->fogEnable = false;
  gl->fogColor = 0;
  glUseProgram(gl->defaultShaderProgram->shaderId);
  if (gl->defaultUniformAlphaTestRef != -1)
    glUniform1f(gl->defaultUniformAlphaTestRef, -1.0f);
  if (gl->defaultUniformFogColor != -1)
    glUniform4f(gl->defaultUniformFogColor, 0.0f, 0.0f, 0.0f, 0.0f);

  // Create VAO/VBO/EBO
  if (hasVAO()) {
    glGenVertexArrays(1, &gl->vao);
    glBindVertexArray(gl->vao);
  }
  glGenBuffers(1, &gl->vbo);
  glGenBuffers(1, &gl->ebo);

  int32_t vboSize = MAX_QUADS * VERTICES_PER_QUAD * sizeof(Vertex);
  glBindBuffer(GL_ARRAY_BUFFER, gl->vbo);
  glBufferData(GL_ARRAY_BUFFER, vboSize, nullptr, GL_DYNAMIC_DRAW);
#ifdef PLATFORM_VITA
  gl->vboRingBase = nullptr;
  gl->vboRingSize = 0;
  gl->vboRingOffset = 0;
#endif

  int32_t eboSize = MAX_QUADS * INDICES_PER_QUAD * sizeof(uint16_t);
  uint16_t *indices = (uint16_t *)safeMalloc(eboSize);
  for (int32_t i = 0; MAX_QUADS > i; i++) {
    uint16_t base = i * 4;
    indices[i * 6 + 0] = base + 0;
    indices[i * 6 + 1] = base + 1;
    indices[i * 6 + 2] = base + 2;
    indices[i * 6 + 3] = base + 2;
    indices[i * 6 + 4] = base + 3;
    indices[i * 6 + 5] = base + 0;
  }
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl->ebo);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, eboSize, indices, GL_STATIC_DRAW);
  free(indices);

  if (hasVAO()) {
    // Vertex attributes: pos(2f), texcoord(2f), color(4f)
    int32_t stride = sizeof(Vertex);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride,
                          (void *)offsetof(Vertex, x));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, VERTEX_COLOR_TYPE, VERTEX_COLOR_NORMALIZED,
                          stride, (void *)offsetof(Vertex, r));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride,
                          (void *)offsetof(Vertex, u));
    glEnableVertexAttribArray(2);
    glBindVertexArray(0);
  }

  // Allocate CPU-side vertex buffer
  gl->vertexData =
      (Vertex *)safeMalloc(MAX_QUADS * VERTICES_PER_QUAD * sizeof(Vertex));

  // Prepare texture slots for lazy loading (PNG decode deferred to first use)
  gl->textureCount = dataWin->txtr.count;
  gl->glTextures = (GLuint *)safeMalloc(gl->textureCount * sizeof(GLuint));
  gl->textureWidths = (int32_t *)safeMalloc(gl->textureCount * sizeof(int32_t));
  gl->textureHeights =
      (int32_t *)safeMalloc(gl->textureCount * sizeof(int32_t));
  gl->textureLoaded = (bool *)safeMalloc(gl->textureCount * sizeof(bool));
#ifdef PLATFORM_VITA
  gl->textureLastUsedFrame =
      (uint32_t *)safeCalloc(gl->textureCount, sizeof(uint32_t));
  gl->textureGpuBytes =
      (uint64_t *)safeCalloc(gl->textureCount, sizeof(uint64_t));
  gl->texturePhysicalWidths =
      (int32_t *)safeCalloc(gl->textureCount, sizeof(int32_t));
  gl->texturePhysicalHeights =
      (int32_t *)safeCalloc(gl->textureCount, sizeof(int32_t));
  gl->textureLoadedQuality =
      (uint8_t *)safeCalloc(gl->textureCount, sizeof(uint8_t));
  gl->textureGuiProtectedUntil =
      (uint32_t *)safeCalloc(gl->textureCount, sizeof(uint32_t));
  gl->textureGuiPromotionRetryFrame =
      (uint32_t *)safeCalloc(gl->textureCount, sizeof(uint32_t));
  gl->residentTextureBytes = 0;
  gl->textureFrame = 1;
  gl->textureCacheBlockedFrame = 0;
  gl->textureMaintenanceRequested = false;
  gl->textureMaintenancePage = UINT32_MAX;
  gl->textureMaintenanceBytes = 0;
  gl->textureMaintenanceIsGui = false;
  gl->textureQuality = PizzaTextureQualityTransition_create();
  /* Derive atlas IDs from this data.win, never from a stale hardcoded band. */
  gl->animationWarmCount = gl->animationWarmCursor = 0;
  gl->animationWarmTransition = false;
  gl->animationWarmCharacter = -1;
  for (uint32_t s = 0; s < dataWin->sprt.count; ++s) {
    Sprite *sprite = &dataWin->sprt.sprites[s];
    if (!sprite->present || !PizzaAnimationWarmup_isCommonSprite(sprite->name))
      continue;
    for (uint32_t f = 0; f < sprite->textureCount; ++f) {
      int32_t item = sprite->tpagIndices[f];
      if (item < 0 || (uint32_t)item >= dataWin->tpag.count)
        continue;
      int32_t page = dataWin->tpag.items[item].texturePageId;
      if (page >= 0)
        PizzaAnimationWarmup_appendPage(gl->animationWarmPages,
                                        &gl->animationWarmCount, (uint32_t)page,
                                        gl->textureCount);
    }
  }
  gl->roomQualityCeiling = PIZZA_TEXTURE_QUALITY_HIGH;
  gl->inGuiPass = false;
#endif

  glGenTextures((GLsizei)gl->textureCount, gl->glTextures);

  for (uint32_t i = 0; gl->textureCount > i; i++) {
    gl->textureWidths[i] = 0;
    gl->textureHeights[i] = 0;
    gl->textureLoaded[i] = false;
  }

  // Create 1x1 white pixel texture for primitive drawing (rectangles, lines,
  // etc.)
  glGenTextures(1, &gl->whiteTexture);
  glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
  uint8_t whitePixel[4] = {255, 255, 255, 255};
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE,
               whitePixel);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                  GL_NEAREST); // I believe the old way this was done was wrong
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

  // Enable blending
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

  // Bind valid whiteTexture to stages 0..3 so no secondary sampler (e.g.
  // palette_texture on GL_TEXTURE1) ever defaults to texture slot 0 (NULL).
  for (int stage = 0; stage < 4; ++stage) {
    glActiveTexture(GL_TEXTURE0 + stage);
    glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
  }
  glActiveTexture(GL_TEXTURE0);
  gl->batchCount = 0;
  gl->currentTextureId = 0;

  // Save original counts so we know which slots are from data.win vs dynamic
  gl->originalTexturePageCount = gl->textureCount;
  gl->originalTpagCount = dataWin->tpag.count;
  gl->originalSpriteCount = dataWin->sprt.count;
#ifdef PLATFORM_VITA
  /* Keep the original GameMaker atlas coordinates, but allow a manifest that
     references those exact 287 page IDs. Repacked manifests are rejected by
     this page-count gate so their incompatible IDs cannot enter recovery. */
  gl->roomManifestLoaded = false;
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
  /* Accept only a manifest whose header matches the parsed TXTR count.
   * This permits room-aware repacked atlases without changing Vita-wide
   * manifest rules for Pizza Tower / Deltarune. */
  if (true) {
#else
  if (PizzaRoomStreaming_shouldLoadOriginalManifest(
          gl->originalTexturePageCount)) {
#endif
    if (!vitaRoomManifestLoad(gl))
      vitaModernLog("ROOM_STREAM recovery=original_atlas fallback=lazy_lru");
  } else {
    vitaModernLog("ROOM_STREAM disabled incompatible_atlas_layout lazy_lru=1");
  }
  if (gl->textureCount > 0) {
    if (gl->textureManifestCore == nullptr)
      gl->textureManifestCore =
          (bool *)safeCalloc(gl->textureCount, sizeof(bool));
    if (gl->textureManifestGui == nullptr)
      gl->textureManifestGui =
          (bool *)safeCalloc(gl->textureCount, sizeof(bool));
    if (gl->textureManifestTransition == nullptr)
      gl->textureManifestTransition =
          (bool *)safeCalloc(gl->textureCount, sizeof(bool));
    if (gl->textureManifestCurrentRoom == nullptr)
      gl->textureManifestCurrentRoom =
          (bool *)safeCalloc(gl->textureCount, sizeof(bool));
    if (gl->textureManifestPreload == nullptr)
      gl->textureManifestPreload =
          (bool *)safeCalloc(gl->textureCount, sizeof(bool));
    if (gl->textureManifestUnexpectedLogged == nullptr)
      gl->textureManifestUnexpectedLogged =
          (bool *)safeCalloc(gl->textureCount, sizeof(bool));
    if (gl->textureManifestWidth == nullptr)
      gl->textureManifestWidth =
          (uint16_t *)safeCalloc(gl->textureCount, sizeof(uint16_t));
    if (gl->textureManifestHeight == nullptr)
      gl->textureManifestHeight =
          (uint16_t *)safeCalloc(gl->textureCount, sizeof(uint16_t));
    if (!gl->roomManifestLoaded && gl->originalTexturePageCount > 48U &&
        dataWin != nullptr) {
      for (uint32_t f = 0; f < dataWin->font.count; ++f) {
        Font *font = &dataWin->font.fonts[f];
        if (font->tpagIndex >= 0 &&
            (uint32_t)font->tpagIndex < dataWin->tpag.count) {
          int16_t pid = dataWin->tpag.items[font->tpagIndex].texturePageId;
          if (pid >= 0 && (uint32_t)pid < gl->textureCount)
            gl->textureManifestGui[(uint32_t)pid] = true;
        }
      }
      for (uint32_t s = 0; s < dataWin->sprt.count; ++s) {
        Sprite *spr = &dataWin->sprt.sprites[s];
        if (!spr->present || spr->name == nullptr ||
            spr->tpagIndices == nullptr)
          continue;
        if (strstr(spr->name, "palette") != nullptr ||
            strstr(spr->name, "font") != nullptr) {
          for (uint32_t t = 0; t < spr->textureCount; ++t) {
            int32_t tidx = spr->tpagIndices[t];
            if (tidx >= 0 && (uint32_t)tidx < dataWin->tpag.count) {
              int16_t pid = dataWin->tpag.items[tidx].texturePageId;
              if (pid >= 0 && (uint32_t)pid < gl->textureCount)
                gl->textureManifestGui[(uint32_t)pid] = true;
            }
          }
        }
      }
    }
  }
#endif

  fprintf(stderr, "GL: Renderer initialized (%u texture pages)\n",
          gl->textureCount);
}

static void glShaderSettingsRefresh(Renderer *renderer);

static void glGpuResetShader(Renderer *renderer);

#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
static bool s_staticSurfRecActive = false;
static void pt19_flushStaticSurfToFbo(GLRenderer *gl, bool saveToCache);
static void pt19_invalidateAllStaticSurfs(void);
#endif

static void glGpuSetShader(Renderer *renderer, int32_t shaderIndex) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (s_staticSurfRecActive) {
    pt19_flushStaticSurfToFbo(gl, false);
  }
  // In the 2-scene direct-to-backbuffer GUI pass, blending is straight alpha
  // (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA) on an opaque backbuffer, so
  // shd_premultiply maps cleanly to the default straight-alpha program.
  if (gl->base.runner != nullptr && gl->base.runner->inGuiPass &&
      gl->base.runner->guiPassDirectToHost &&
      gl->base.runner->surfaceStack[0] == -1 && shaderIndex >= 0 &&
      (uint32_t)shaderIndex < gl->base.dataWin->shdr.count &&
      gl->base.dataWin->shdr.shaders[shaderIndex].name != nullptr &&
      strcmp(gl->base.dataWin->shdr.shaders[shaderIndex].name,
             "shd_premultiply") == 0) {
    if (renderer->currentShader == -1) {
      return;
    }
    glGpuResetShader(renderer);
    return;
  }
#endif
  flushBatch(gl);
#if !defined(PLATFORM_VITA)
  static int32_t lastLoggedShader = INT32_MIN;
  static uint32_t shaderLogCount = 0;
  if (shaderIndex != lastLoggedShader && shaderLogCount < 128) {
    const char *shaderName =
        shaderIndex >= 0 && (uint32_t)shaderIndex < gl->base.dataWin->shdr.count
            ? gl->base.dataWin->shdr.shaders[shaderIndex].name
            : "<invalid>";
    const char *roomName =
        gl->base.runner != nullptr && gl->base.runner->currentRoom != nullptr
            ? gl->base.runner->currentRoom->name
            : "<none>";
    char shaderLine[192];
    snprintf(shaderLine, sizeof(shaderLine),
             "GL_SHADER_USE index=%d name=%s room=%s compiled=%d", shaderIndex,
             shaderName != nullptr ? shaderName : "<unnamed>", roomName,
             shaderIndex >= 0 && (uint32_t)shaderIndex < gl->gmlShaderCount
                 ? (int)gl->gmlShaders[shaderIndex].compiled
                 : 0);
    fprintf(stderr, "%s\n", shaderLine);
    vitaModernLog(shaderLine);
    lastLoggedShader = shaderIndex;
    shaderLogCount++;
  }
#else
  PizzaVitaDiagnostics_noteShaderSwitch(&gl->diagnostics);
#endif
  if (shaderIndex < 0 || (uint32_t)shaderIndex >= gl->gmlShaderCount ||
      !gl->gmlShaders[shaderIndex].compiled) {
    glUseProgram(gl->defaultShaderProgram->shaderId);
    renderer->currentShader = -1;
    glShaderSettingsRefresh(renderer);
    return;
  }
  GMLShader *gmlShader = &gl->gmlShaders[shaderIndex];

  glUseProgram(gmlShader->shaderId);
  // Gotta set those built-ins! they ain't gonna set themselves
  GLShaderUniform *gmMatricesUniform =
      findShaderUniformByName(gmlShader, "gm_Matrices[0]");
  GLShaderUniform *gmFogColourUniform =
      findShaderUniformByName(gmlShader, "gm_FogColour");

  // Lights are for another time

  GLShaderUniform *gmAlphaTestEnabledUniform =
      findShaderUniformByName(gmlShader, "gm_AlphaTestEnabled");
  GLShaderUniform *gmAlphaRefValue =
      findShaderUniformByName(gmlShader, "gm_AlphaRefValue");

  Matrix4f flippedClip[MATRICES_MAX];
  memcpy(flippedClip, renderer->gmlMatrices, sizeof(flippedClip));

  Matrix4f_flipClipY(&flippedClip[MATRIX_PROJECTION]);
  Matrix4f_flipClipY(&flippedClip[MATRIX_WORLD_VIEW_PROJECTION]);

  if (gmMatricesUniform != nullptr) {
    glUniformMatrix4fv(gmMatricesUniform->location, 5, GL_FALSE,
                       flippedClip[0].m);
  }
  if (gmFogColourUniform != nullptr) {
    glUniform1i(gmFogColourUniform->location, gl->fogColor);
  }
  if (gmAlphaTestEnabledUniform != nullptr) {
    glUniform1i(gmAlphaTestEnabledUniform->location, gl->alphaTestEnable);
  }
  if (gmAlphaRefValue != nullptr) {
    glUniform1f(gmAlphaRefValue->location, gl->alphaTestRef);
  }

  renderer->currentShader = shaderIndex;
}

static void glShaderSettingsRefresh(Renderer *renderer) {
  GLRenderer *gl = (GLRenderer *)renderer;
  flushBatch(gl);
  if (renderer->currentShader != -1) {
    glGpuSetShader(renderer, (int32_t)renderer->currentShader);
  } else {
    float fogR = (float)BGR_R(gl->fogColor) / 255.0f;
    float fogG = (float)BGR_G(gl->fogColor) / 255.0f;
    float fogB = (float)BGR_B(gl->fogColor) / 255.0f;

    glUseProgram(gl->defaultShaderProgram->shaderId);

    Matrix4f flippedClip[MATRICES_MAX];
    memcpy(flippedClip, renderer->gmlMatrices, sizeof(flippedClip));
    // I was making the Legacy OpenGL renderer work with the projections, then I
    // realized I think I only need to flip the Projection(s) and not the other
    // ones
    Matrix4f_flipClipY(&flippedClip[MATRIX_PROJECTION]);
    Matrix4f_flipClipY(&flippedClip[MATRIX_WORLD_VIEW_PROJECTION]);

    if (gl->defaultUniformWvp != -1)
      glUniformMatrix4fv(gl->defaultUniformWvp, 1, GL_FALSE,
                         flippedClip[MATRIX_WORLD_VIEW_PROJECTION].m);
    if (gl->defaultUniformFogColor != -1)
      glUniform4f(gl->defaultUniformFogColor, fogR, fogG, fogB,
                  gl->fogEnable ? 1.0f : 0.0f);
    if (gl->defaultUniformAlphaTestRef != -1)
      glUniform1f(gl->defaultUniformAlphaTestRef, gl->alphaTestRef);
    if (gl->defaultUniformAlphaTestEnabled != -1)
      glUniform1i(gl->defaultUniformAlphaTestEnabled, gl->alphaTestEnable);
    /* Sprite batches bind their atlas to texture unit 0.  Keeping the
     * default sampler on unit 1 made it sample whichever page happened
     * to be uploaded last, so sprite UVs were applied to the wrong atlas. */
    if (gl->defaultUniformTexture != -1)
      glUniform1i(gl->defaultUniformTexture, 0);
  }
}

// camera_apply: swap the active world->clip projection on the current target
// without touching its viewport.
static void glApplyProjection(Renderer *renderer, const Matrix4f *viewMatrix,
                              const Matrix4f *projectionMatrix) {
  GLRenderer *gl = (GLRenderer *)renderer;

  // Flush first so pending quads draw under the projection they were issued
  // with.
  flushBatch(gl);

  Matrix4f world = renderer->gmlMatrices[MATRIX_WORLD];
  Matrix4f view = *viewMatrix;
  Matrix4f projection = *projectionMatrix;

  Matrix4f worldView;
  Matrix4f_multiply(&worldView, &view, &world);

  Matrix4f worldViewProjection;
  Matrix4f_multiply(&worldViewProjection, &projection, &worldView);

  renderer->gmlMatrices[MATRIX_VIEW] = view;
  renderer->gmlMatrices[MATRIX_PROJECTION] = projection;
  renderer->gmlMatrices[MATRIX_WORLD_VIEW] = worldView;
  renderer->gmlMatrices[MATRIX_WORLD_VIEW_PROJECTION] = worldViewProjection;
  // oh my I hope it's good enough.
  glShaderSettingsRefresh(renderer);
}

static void glGpuResetShader(Renderer *renderer) {
  GLRenderer *gl = (GLRenderer *)renderer;
  flushBatch(gl);
  glUseProgram(gl->defaultShaderProgram->shaderId);
  renderer->currentShader = -1;
  glShaderSettingsRefresh(renderer);
}

static void freeShader(GMLShader *shader) {
  if (shader->compiled)
    glDeleteProgram(shader->shaderId);

  repeat(shader->uniformCount, i) { free(shader->uniforms[i].name); }
  free(shader->uniforms);
}

static void glDestroy(Renderer *renderer) {
  GLRenderer *gl = (GLRenderer *)renderer;

  glDeleteTextures(1, &gl->whiteTexture);

  repeat(gl->gmlShaderCount, i) { freeShader(&gl->gmlShaders[i]); }
#if defined(PLATFORM_VITA)
  if (gl->grannyMaskProgram != 0) {
    glDeleteProgram(gl->grannyMaskProgram);
    gl->grannyMaskProgram = 0;
  }
#endif

  free(gl->gmlShaders);

  repeat(gl->surfaceCount, i) {
    if (gl->surfaceTexture[i] != 0)
      glDeleteTextures(1, &gl->surfaceTexture[i]);
    if (gl->surfaces[i] != 0)
      glDeleteFramebuffers(1, &gl->surfaces[i]);
  }
  free(gl->surfaces);
  free(gl->surfaceTexture);
  free(gl->surfaceWidth);
  free(gl->surfaceHeight);

  freeShader(gl->defaultShaderProgram);
  free(gl->defaultShaderProgram);
  glDeleteTextures((GLsizei)gl->textureCount, gl->glTextures);
  if (hasVAO())
    glDeleteVertexArrays(1, &gl->vao);
#ifdef PLATFORM_VITA
  if (gl->vboRingBase != nullptr) {
    glBindBuffer(GL_ARRAY_BUFFER, gl->vbo);
    vglBufferData(GL_ARRAY_BUFFER, gl->vboRingBase);
    gl->vboRingBase = nullptr;
  }
#endif
  glDeleteBuffers(1, &gl->vbo);
  glDeleteBuffers(1, &gl->ebo);

  free(gl->glTextures);
  free(gl->textureWidths);
  free(gl->textureHeights);
  free(gl->textureLoaded);
#ifdef PLATFORM_VITA
  free(gl->textureLastUsedFrame);
  for (unsigned i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i)
    free(gl->textureBc3Ram[i]);
  free(gl->textureGpuBytes);
  free(gl->texturePhysicalWidths);
  free(gl->texturePhysicalHeights);
  free(gl->textureLoadedQuality);
  free(gl->textureGuiProtectedUntil);
  free(gl->textureGuiPromotionRetryFrame);
  free(gl->textureManifestCore);
  free(gl->textureManifestGui);
  free(gl->textureManifestTransition);
  free(gl->textureManifestCurrentRoom);
  free(gl->textureManifestPreload);
  free(gl->textureManifestUnexpectedLogged);
  free(gl->textureManifestWidth);
  free(gl->textureManifestHeight);
  for (uint32_t i = 0; i < gl->roomManifestEntryCount; ++i) {
    free(gl->roomManifestEntries[i].name);
    free(gl->roomManifestEntries[i].pages);
  }
  free(gl->roomManifestEntries);
#endif
  free(gl->vertexData);
  free(gl);
}

void GLRenderer_requestTextureQuality(GLRenderer *gl,
                                      PizzaTextureQuality quality) {
#ifdef PLATFORM_VITA
  PizzaTextureQuality requested = quality;
  if (quality != PIZZA_TEXTURE_QUALITY_HIGH) {
    char marker[192];
    snprintf(marker, sizeof(marker),
             VITA_MODERN_TX_CACHE_ROOT "/%s/complete.vtc",
             PizzaTextureQuality_profileName(quality));
    SceUID fd = sceIoOpen(marker, SCE_O_RDONLY, 0);
    if (fd >= 0)
      sceIoClose(fd);
    else {
      requested = PIZZA_TEXTURE_QUALITY_HIGH;
      char line[160];
      snprintf(line, sizeof(line),
               "TEXTURE_QUALITY=fallback requested=%s active=high "
               "reason=profile_missing",
               PizzaTextureQuality_profileName(quality));
      vitaModernLog(line);
    }
  }
  PizzaTextureQualityTransition_request(&gl->textureQuality, requested);
#else
  (void)gl;
  (void)quality;
#endif
}

#ifdef PLATFORM_VITA
static PizzaTextureQuality
vitaModernEffectiveTextureQuality(const GLRenderer *gl) {
  (void)gl;
  return PIZZA_TEXTURE_QUALITY_HIGH;
}

#if defined(PIZZA_DEMO_2021)
/* Repacked Demo 2021 Core pages (optimize-datawin-2021.py v2):
 * page 0       = all 12 shd_pal_swapper palettes + fonts + PlayStation glyphs
 * pages 1..3   = Peppino core animations
 * pages 4..9   = UI / HUD / Title / LevelSelect / CharacterSelect
 * pages 12..14 = Shared enemies, debris, parry/explosion effects & props
 * = 13 pages (104.0 MiB at native HIGH RGBA4444), leaving ~112 MiB free inside
 * the 216 MiB budget so every level fits with zero first-animation stutters or
 * mid-level eviction thrashing. */
static bool vitaDemo2021PinnedPage(uint32_t pageId) {
  return pageId <= 9U || (pageId >= 12U && pageId <= 14U);
}

static bool vitaDemo2021StartupPage(uint32_t pageId) {
  return pageId <= 9U || (pageId >= 12U && pageId <= 14U);
}
#endif

static PizzaTextureQuality
vitaModernEffectiveTextureQualityForPage(const GLRenderer *gl,
                                         uint32_t pageId) {
#ifdef PIZZA_ROOM_ATLAS_R444_DIAG
  /* Keep all active Hardoween campaign 2048x2048 pages (0..15, 23, 24, 28, 29,
   * 30, 34, 42) and all 14 native smaller pages at full native HIGH resolution
   * (RGBA4444). Only unused/non-Hardoween 2048x2048 pages (31, 33, 35..39) use
   * 1024x1024 MEDIUM so all 38 active Hardoween pages stay permanently resident
   * (~207.5 MiB, leaving ~44.6 MiB free GPU memory with zero evictions). */
  if (pageId <= 15U || pageId == 23U || pageId == 24U || pageId == 28U ||
      pageId == 29U || pageId == 30U || pageId == 34U || pageId == 42U)
    return PIZZA_TEXTURE_QUALITY_HIGH;
  if (gl != nullptr && gl->textureManifestWidth != nullptr &&
      gl->textureManifestHeight != nullptr && pageId < gl->textureCount &&
      gl->textureManifestWidth[pageId] == 2048U &&
      gl->textureManifestHeight[pageId] == 2048U)
    return PIZZA_TEXTURE_QUALITY_MEDIUM;
  return PIZZA_TEXTURE_QUALITY_HIGH;
#elif defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
  (void)gl;
  (void)pageId;
  /* Use native HIGH resolution (2048x2048) RGBA4444 for all textures in
   * Hardoween. */
  return PIZZA_TEXTURE_QUALITY_HIGH;
#elif defined(PIZZA_DEMO_2021)
  (void)gl;
  (void)pageId;
  /* Use full native HIGH resolution (2048x2048) RGBA4444 for all textures in
   * Demo 2021. Every active room fits inside the 216 MiB LRU budget (~27 full
   * 2048x2048 pages) with compact 6-page pinning and room-change purging. */
  return PIZZA_TEXTURE_QUALITY_HIGH;
#else
  if (gl != nullptr && pageId < gl->textureCount &&
      gl->textureManifestGui != nullptr && gl->textureManifestGui[pageId])
    return PIZZA_TEXTURE_QUALITY_HIGH;
  return vitaModernEffectiveTextureQuality(gl);
#endif
}

static uint64_t vitaRoomManifestEstimatedUploadBytes(GLRenderer *gl,
                                                     uint32_t page);
static uint64_t vitaModernResidentBudgetBytes(const GLRenderer *gl);

static void vitaModernLogRoomDiagnostics(GLRenderer *gl, int32_t roomIndex) {
  if (gl == nullptr || roomIndex < 0 ||
      (uint32_t)roomIndex >= gl->roomManifestEntryCount ||
      gl->roomManifestEntries == nullptr || gl->roomDiagnostics.frameCount == 0)
    return;
  PizzaVitaRoomDiagnostics *d = &gl->roomDiagnostics;
  PizzaRoomManifestEntry *entry = &gl->roomManifestEntries[roomIndex];
  char line[512];
  uint64_t fpsX100 = d->frameTotalMicros == 0
                         ? 0
                         : (100000000ULL * d->frameCount) / d->frameTotalMicros;
  snprintf(line, sizeof(line),
           "ROOM_VRAM_SUMMARY room=%s index=%d frames=%u frame_us=%llu "
           "fps_x100=%llu entry=%llu avg=%llu peak=%llu working_pages=%u "
           "working_bytes=%llu uploads=%u upload_bytes=%llu upload_us=%llu "
           "largest_upload_us=%llu evictions=%u deferred=%u alloc_fail=%u "
           "worst_frame_us=%llu drops40=%u severe80=%u metric=tracked_resident",
           entry->name, roomIndex, d->frameCount,
           (unsigned long long)d->frameTotalMicros, (unsigned long long)fpsX100,
           (unsigned long long)d->entryResidentBytes,
           (unsigned long long)PizzaVitaRoomDiagnostics_averageResidentBytes(d),
           (unsigned long long)d->residentPeakBytes, d->workingSetPages,
           (unsigned long long)d->workingSetBytes, d->textureUploads,
           (unsigned long long)d->textureUploadBytes,
           (unsigned long long)d->textureUploadMicros,
           (unsigned long long)d->largestUploadMicros, d->textureEvictions,
           d->textureDeferrals, d->allocationFailures,
           (unsigned long long)d->worstFrameMicros, d->framesOver40ms,
           d->framesOver80ms);
  vitaModernLog(line);
  for (uint32_t i = 0; i < d->uploadPageSlots; ++i) {
    if (d->uploadPageCounts[i] < 2)
      continue;
    snprintf(line, sizeof(line),
             "ROOM_VRAM_REPEAT room=%s index=%d page=%u uploads=%u",
             entry->name, roomIndex, d->uploadPageIds[i],
             d->uploadPageCounts[i]);
    vitaModernLog(line);
  }
}

/* Hardoween's 38 large atlas pages must not use the unbounded
 * 'small game' permanent-residency exception. This compile-time switch
 * leaves the original Pizza Tower runner's policy unchanged. */
static bool vitaModernPermanentSmallGame(const GLRenderer *gl) {
#if defined(WOH_VITA)
  (void)gl;
  return false;
#elif defined(PIZZA_HARDOWEEN_TEXTURE_POLICY) &&                               \
    !defined(PIZZA_ROOM_ATLAS_BC3) && !defined(PIZZA_ROOM_ATLAS_R444_DIAG)
  (void)gl;
  return false;
#else
  return gl != nullptr && gl->originalTexturePageCount <= 48U;
#endif
}

void GLRenderer_onRoomChange(GLRenderer *gl) {
  if (gl == nullptr)
    return;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  pt19_invalidateAllStaticSurfs();
#endif
  if (vitaModernPermanentSmallGame(gl))
    return;
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
  if (gl->residentTextureBytes < 224ULL * 1024ULL * 1024ULL) {
    return;
  }
#elif defined(PIZZA_DEMO_2021)
  if (gl->residentTextureBytes < 192ULL * 1024ULL * 1024ULL) {
    return;
  }
#elif defined(PIZZA_19_PLUS)
  if (gl->residentTextureBytes < 148ULL * 1024ULL * 1024ULL &&
      (vglMemFree(VGL_MEM_VRAM) >= 1536ULL * 1024ULL ||
       vglMemFree(VGL_MEM_RAM) >= 48ULL * 1024ULL * 1024ULL)) {
    return;
  }
#elif defined(WOH_VITA)
  if (gl->residentTextureBytes < 184ULL * 1024ULL * 1024ULL) {
    return;
  }
#else
  if (!gl->roomManifestLoaded &&
      gl->residentTextureBytes <
          (vitaModernResidentBudgetBytes(gl) * 3ULL) / 4ULL) {
    return;
  }
#endif
  flushBatch(gl);
  /* Only pages unused for >= 60 frames are evicted below (well past VitaGL's
   * FRAME_PURGE_FREQ window), so we must NOT call glFinish() here (which would
   * force an unnecessary sceGxm scene split). */
  uint32_t evictedCount = 0;
  uint64_t evictedBytes = 0;
  for (uint32_t i = 0; i < gl->originalTexturePageCount; ++i) {
    if (!gl->textureLoaded[i])
      continue;
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
    /* Keep palette pages (0, 29) and small pages (< 8 MiB) resident
     * permanently: freeing only uniform 8 MiB (2048x2048) blocks prevents
     * VGL_MEM_RAM fragmentation and eliminates small-page reload stutters. */
    if (i == 0U || i == 29U ||
        gl->textureGpuBytes[i] < 8ULL * 1024ULL * 1024ULL)
      continue;
#elif defined(PIZZA_DEMO_2021)
    /* Keep the 6 universal palette/font/Peppino pages permanently resident
     * across room transitions (~44 MiB), freeing old room pages cleanly. */
    if (vitaDemo2021PinnedPage(i))
      continue;
#elif defined(PIZZA_19_PLUS)
    /* Keep small (< 4 MiB) font/palette/UI pages permanently resident so only
     * uniform 4 MiB BC3 blocks are freed, avoiding VGL pool fragmentation. */
    if (gl->textureGpuBytes[i] < 4ULL * 1024ULL * 1024ULL)
      continue;
#endif
    // Keep textures used recently, GUI-protected, or core
#if defined(PIZZA_DEMO_2021)
    if (TextureCachePolicy_isRecentlyUsed(gl->textureFrame,
                                          gl->textureLastUsedFrame[i], 600))
      continue;
#else
    if (TextureCachePolicy_isRecentlyUsed(gl->textureFrame,
                                          gl->textureLastUsedFrame[i], 60))
      continue;
#endif
    if (TextureCachePolicy_isProtected(gl->textureFrame,
                                       gl->textureGuiProtectedUntil[i]))
      continue;
    if (gl->roomManifestLoaded && gl->textureManifestCore != nullptr &&
        gl->textureManifestCore[i])
      continue;

    if (gl->currentTextureId == gl->glTextures[i]) {
      gl->currentTextureId = 0;
    }
    glDeleteTextures(1, &gl->glTextures[i]);
    glGenTextures(1, &gl->glTextures[i]);
    uint64_t bytes = gl->textureGpuBytes[i];
    gl->residentTextureBytes =
        gl->residentTextureBytes > bytes ? gl->residentTextureBytes - bytes : 0;
    gl->textureGpuBytes[i] = 0;
    gl->textureLoaded[i] = false;
    gl->textureWidths[i] = 0;
    gl->textureHeights[i] = 0;
    gl->textureLastUsedFrame[i] = 0;
    gl->texturePhysicalWidths[i] = 0;
    gl->texturePhysicalHeights[i] = 0;
    evictedCount++;
    evictedBytes += bytes;
  }
  if (evictedCount > 0) {
    char line[160];
    snprintf(line, sizeof(line),
             "ROOM_CHANGE_PURGE evicted=%u freed=%llu resident=%llu",
             evictedCount, (unsigned long long)evictedBytes,
             (unsigned long long)gl->residentTextureBytes);
    vitaModernLog(line);
  }
}

void GLRenderer_setCurrentRoom(GLRenderer *gl, const char *roomName) {
  if (gl == nullptr || !gl->roomManifestLoaded)
    return;
  int32_t index = vitaRoomManifestFindRoom(gl, roomName);
  if (index == gl->roomManifestCurrentIndex)
    return;
  vitaModernLogRoomDiagnostics(gl, gl->roomManifestCurrentIndex);
  vitaRoomManifestClearPreload(gl);
  memset(gl->textureManifestCurrentRoom, 0, gl->textureCount * sizeof(bool));
  gl->roomManifestCurrentIndex = index;
  gl->roomQualityCeiling = PIZZA_TEXTURE_QUALITY_HIGH;
  if (index >= 0) {
    PizzaRoomManifestEntry *entry = &gl->roomManifestEntries[index];
    gl->roomQualityCeiling = entry->qualityCeiling;
    for (uint32_t i = 0; i < entry->pageCount; ++i) {
      uint32_t page = entry->pages[i];
      if (page < gl->textureCount)
        gl->textureManifestCurrentRoom[page] = true;
    }
    uint64_t workingSetBytes = 0;
    for (uint32_t i = 0; i < entry->pageCount; ++i)
      workingSetBytes +=
          vitaRoomManifestEstimatedUploadBytes(gl, entry->pages[i]);
    PizzaVitaRoomDiagnostics_begin(&gl->roomDiagnostics,
                                   gl->residentTextureBytes, entry->pageCount,
                                   workingSetBytes);
    char line[160];
    snprintf(
        line, sizeof(line),
        "ROOM_STREAM active room=%s pages=%u ceiling=%s preferred=%s "
        "effective=%s",
        roomName, entry->pageCount,
        PizzaTextureQuality_profileName(entry->qualityCeiling),
        PizzaTextureQuality_profileName(gl->textureQuality.active),
        PizzaTextureQuality_profileName(vitaModernEffectiveTextureQuality(gl)));
    vitaModernLog(line);
    if (gl->roomManifestPreloadIndex == index)
      vitaRoomManifestClearPreload(gl);
  } else if (roomName != nullptr) {
    char line[160];
    snprintf(line, sizeof(line),
             "ROOM_STREAM room_manifest_miss room=%s fallback=lazy", roomName);
    vitaModernLog(line);
  }
}

void GLRenderer_noteFrame(GLRenderer *gl, uint64_t frameMicros) {
#ifdef PIZZA_VITA_DIAGNOSTICS
  if (gl == nullptr || gl->roomManifestCurrentIndex < 0 ||
      (uint32_t)gl->roomManifestCurrentIndex >= gl->roomManifestEntryCount ||
      gl->roomManifestEntries == nullptr)
    return;
  PizzaVitaRoomDiagnostics_noteFrame(&gl->roomDiagnostics, frameMicros);
  PizzaVitaRoomDiagnostics_sampleResident(&gl->roomDiagnostics,
                                          gl->residentTextureBytes);
  if (gl->roomDiagnostics.frameCount % PIZZA_VITA_DIAGNOSTICS_INTERVAL_FRAMES ==
      0) {
    PizzaRoomManifestEntry *entry =
        &gl->roomManifestEntries[gl->roomManifestCurrentIndex];
    char line[384];
    snprintf(
        line, sizeof(line),
        "ROOM_VRAM_SAMPLE room=%s index=%d frames=%u resident=%llu peak=%llu "
        "uploads=%u evictions=%u deferred=%u metric=tracked_resident",
        entry->name, gl->roomManifestCurrentIndex,
        gl->roomDiagnostics.frameCount,
        (unsigned long long)gl->residentTextureBytes,
        (unsigned long long)gl->roomDiagnostics.residentPeakBytes,
        gl->roomDiagnostics.textureUploads,
        gl->roomDiagnostics.textureEvictions,
        gl->roomDiagnostics.textureDeferrals);
    vitaModernLog(line);
  }
#else
  (void)gl;
  (void)frameMicros;
#endif
}

#if defined(PLATFORM_VITA) && defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
static bool vitaHardoweenStartupPage(const GLRenderer *gl, uint32_t page) {
#if defined(PIZZA_ROOM_ATLAS_R444_DIAG)
  /* Preload all 38 active Hardoween pages at boot; skip the 6 unused
     non-Hardoween SAGE/Demo pages (33, 35..39), which lazy-load on demand if
     ever touched. */
  (void)gl;
  return !(page == 33U || (page >= 35U && page <= 39U));
#elif defined(PIZZA_ROOM_ATLAS_BC3_SAFE)
  /* PS Vita hardware GPU dump: 44/44 at once left ~5 MiB video memory.
     Keep title/entrance working set plus empirically necessary dynamic pages.
     Do NOT preinstall all 141.5 MiB into GPU at boot. */
  const uint16_t extraStartup[] = {1, 4, 7, 9, 10, 20, 22};
  for (size_t i = 0; i < sizeof(extraStartup) / sizeof(extraStartup[0]); ++i)
    if (extraStartup[i] == page)
      return true;
#elif defined(PIZZA_ROOM_ATLAS_BC3)
  (void)gl;
  (void)page;
  return true;
#endif
  if (gl->roomManifestLoaded && gl->roomManifestEntries != nullptr) {
    if (page == 0U || page == 29U)
      return true;
    if (gl->textureManifestWidth != nullptr &&
        gl->textureManifestHeight != nullptr && page < gl->textureCount &&
        ((uint64_t)gl->textureManifestWidth[page] *
         (uint64_t)gl->textureManifestHeight[page]) < (2048ULL * 2048ULL))
      return true;
    if (gl->textureManifestCore != nullptr && gl->textureManifestCore[page])
      return true;
    if (gl->textureManifestGui != nullptr && gl->textureManifestGui[page])
      return true;
    int32_t entry = vitaRoomManifestFindRoom(gl, "halloween_entrance");
    if (entry >= 0) {
      const PizzaRoomManifestEntry *room = &gl->roomManifestEntries[entry];
      for (uint32_t n = 0; n < room->pageCount; ++n)
        if ((uint32_t)room->pages[n] == page)
          return true;
    }
    return false;
  }
  /* Legacy original data.win: preserve the proven v0.26 startup subset. */
  return page < 7U || page == 21U;
}
#endif

uint32_t GLRenderer_preloadAllTextures(GLRenderer *gl,
                                       void (*progressCb)(uint32_t, uint32_t,
                                                          void *),
                                       void *user) {
  if (gl == nullptr || gl->originalTexturePageCount == 0)
    return 0;
  uint32_t total = gl->originalTexturePageCount;
  uint32_t loaded = 0;
  if (progressCb != nullptr)
    progressCb(0, total, user);
#ifdef PLATFORM_VITA
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
  if (total > 0) {
#if defined(PIZZA_ROOM_ATLAS_R444_DIAG)
    const uint32_t maxStartupPages = total;
    const uint64_t maxStartupBytes = 224ULL * 1024ULL * 1024ULL;
#elif defined(PIZZA_ROOM_ATLAS_BC3_SAFE)
    const uint32_t maxStartupPages = 28U;
    const uint64_t maxStartupBytes = 96ULL * 1024ULL * 1024ULL;
#elif defined(PIZZA_ROOM_ATLAS_BC3)
    const uint32_t maxStartupPages = total;
    const uint64_t maxStartupBytes = 176ULL * 1024ULL * 1024ULL;
#else
    const uint32_t maxStartupPages = 30U;
    const uint64_t maxStartupBytes = 136ULL * 1024ULL * 1024ULL;
#endif
#elif defined(PIZZA_DEMO_2021)
  if (total > 0) {
    const uint32_t maxStartupPages = 13U;
    const uint64_t maxStartupBytes = 112ULL * 1024ULL * 1024ULL;
#else
  if (!gl->roomManifestLoaded &&
      (total > 48U || !vitaModernPermanentSmallGame(gl))) {
    const uint32_t maxStartupPages = 6U;
    const uint64_t maxStartupBytes = 24ULL * 1024ULL * 1024ULL;
#endif
    uint32_t startupTotal = 0;
    for (uint32_t i = 0; i < total; ++i) {
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
      bool isStartupPage = vitaHardoweenStartupPage(gl, i);
#elif defined(PIZZA_DEMO_2021)
      bool isStartupPage = vitaDemo2021StartupPage(i);
#else
      bool isStartupPage =
          (gl->textureManifestCore != nullptr && gl->textureManifestCore[i]) ||
          i == 21U || i == 152U;
#endif
      if (isStartupPage) {
        startupTotal++;
        if (startupTotal >= maxStartupPages)
          break;
      }
    }
    if (startupTotal == 0)
      startupTotal = 1;
    uint32_t stepDone = 0;
    g_vitaSuppressTextureLog = true;
    for (uint32_t i = 0; i < total && stepDone < maxStartupPages; ++i) {
      if (gl->residentTextureBytes >= maxStartupBytes)
        break;
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
      bool isStartupPage = vitaHardoweenStartupPage(gl, i);
#elif defined(PIZZA_DEMO_2021)
      bool isStartupPage = vitaDemo2021StartupPage(i);
#else
      bool isStartupPage =
          (gl->textureManifestCore != nullptr && gl->textureManifestCore[i]) ||
          i == 21U || i == 152U;
#endif
      if (!isStartupPage)
        continue;
      gl->textureCacheBlockedFrame = 0;
      if (GLRenderer_ensureTextureLoaded(gl, i))
        loaded++;
      stepDone++;
      if (progressCb != nullptr)
        progressCb(stepDone, startupTotal, user);
    }
    g_vitaSuppressTextureLog = false;
    gl->textureCacheBlockedFrame = 0;
    gl->textureMaintenanceRequested = false;
    if (progressCb != nullptr)
      progressCb(startupTotal, startupTotal, user);
    return loaded;
  }
#endif
  for (uint32_t i = 0; i < total; ++i) {
    if (GLRenderer_ensureTextureLoaded(gl, i))
      loaded++;
    if (progressCb != nullptr)
      progressCb(i + 1U, total, user);
  }
  if (!gl->roomManifestLoaded && total <= 48U && loaded == total) {
    for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i) {
      free(gl->textureBc3Ram[i]);
      gl->textureBc3Ram[i] = nullptr;
      gl->textureBc3RamPage[i] = 0;
      gl->textureBc3RamFrame[i] = 0;
      gl->textureBc3RamBytes[i] = 0;
      gl->textureBc3RamWidth[i] = 0;
      gl->textureBc3RamHeight[i] = 0;
    }
  }
  return loaded;
}

static uint64_t vitaRoomManifestEstimatedUploadBytes(GLRenderer *gl,
                                                     uint32_t page) {
  if (gl == nullptr || page >= gl->textureCount)
    return 0;
  uint32_t logicalW =
      gl->textureManifestWidth != nullptr ? gl->textureManifestWidth[page] : 0;
  uint32_t logicalH = gl->textureManifestHeight != nullptr
                          ? gl->textureManifestHeight[page]
                          : 0;
  if (logicalW == 0 || logicalH == 0)
    return 0;
  PizzaTextureQuality quality =
      vitaModernEffectiveTextureQualityForPage(gl, page);
  uint32_t w = PizzaTextureQuality_physicalExtent(logicalW, quality, 4);
  uint32_t h = PizzaTextureQuality_physicalExtent(logicalH, quality, 4);
  if (quality == PIZZA_TEXTURE_QUALITY_HIGH &&
      PizzaVitaTexturePolicy_useBc3ForPage(page, w, h, true))
    return PizzaVitaTexturePolicy_bc3Bytes(w, h);
  return PizzaVitaTexturePolicy_r444Bytes(w, h);
}

/* CPU-only warmup: disk latency is paid during a transition, not a new jump.
 * The optional cache remains reclaimable and GPU residency is unchanged. */
void GLRenderer_setAnimationCharacter(GLRenderer *gl, int character) {
  if (!gl || character < -1 || character > 1 ||
      gl->animationWarmCharacter == character)
    return;
  DataWin *dw = gl->base.dataWin;
  gl->animationWarmCharacter = character;
  gl->animationWarmCount = gl->animationWarmCursor = 0;
  gl->animationWarmTransition = false;
  for (uint32_t s = 0; s < dw->sprt.count; ++s) {
    Sprite *sprite = &dw->sprt.sprites[s];
    if (!sprite->present ||
        !PizzaAnimationWarmup_matchesCharacter(sprite->name, character))
      continue;
    for (uint32_t f = 0; f < sprite->textureCount; ++f) {
      int32_t item = sprite->tpagIndices[f];
      if (item < 0 || (uint32_t)item >= dw->tpag.count)
        continue;
      int32_t page = dw->tpag.items[item].texturePageId;
      if (page >= 0)
        PizzaAnimationWarmup_appendPage(gl->animationWarmPages,
                                        &gl->animationWarmCount, (uint32_t)page,
                                        gl->textureCount);
    }
  }
  char line[128];
  snprintf(line, sizeof(line),
           "ANIMATION_CHARACTER selected=%d preferred_pages=%u cache_slots=%d",
           character, gl->animationWarmCount, PIZZA_BC3_RAM_SLOTS);
  vitaModernLog(line);
  /* No forced eviction: the previous character becomes ordinary LRU and
   * remains available for a quick switch. Capture pressure can reclaim it. */
}

static bool vitaWarmAnimationStep(GLRenderer *gl, bool transition) {
  if (!gl || (!gl->roomManifestLoaded && gl->originalTexturePageCount <= 48U))
    return false;
  if (!transition) {
    gl->animationWarmTransition = false;
    return false;
  }
  if (!gl->animationWarmTransition) {
    gl->animationWarmCursor = 0;
    gl->animationWarmTransition = true;
  }
  while (gl->animationWarmCursor < gl->animationWarmCount) {
    uint32_t page = gl->animationWarmPages[gl->animationWarmCursor++];
    bool cached = false;
    for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i) {
      if (gl->textureBc3Ram[i] && gl->textureBc3RamPage[i] == page) {
        cached = true;
        gl->textureBc3RamFrame[i] = gl->textureFrame;
        break;
      }
    }
    if (cached)
      continue;
    int width = 0, height = 0;
    uint64_t bytes = 0;
    const Texture *txtr = &gl->base.dataWin->txtr.textures[page];
    if (!vitaModernProbePreparedBc3(txtr, page, &width, &height, &bytes))
      continue;
    SceKernelFreeMemorySizeInfo info = {0};
    info.size = sizeof(info);
    if (sceKernelGetFreeMemorySize(&info) < 0)
      continue;
    struct mallinfo heap = mallinfo();
    uint64_t available = (info.size_user > 0 ? (uint64_t)info.size_user : 0) +
                         (heap.fordblks > 0 ? (uint64_t)heap.fordblks : 0);
    if (!PizzaAnimationWarmup_canRead(true, false, bytes, available))
      continue;
    uint64_t begin = sceKernelGetProcessTimeWide();
    uint8_t *payload =
        vitaModernLoadPreparedBc3(gl, txtr, page, &width, &height, &bytes);
    if (!payload)
      return true;
    /* Recheck after allocation: the free-memory estimate isn't a guarantee. */
    info.size = sizeof(info);
    bool measured = sceKernelGetFreeMemorySize(&info) >= 0;
    heap = mallinfo();
    available = (info.size_user > 0 ? (uint64_t)info.size_user : 0) +
                (heap.fordblks > 0 ? (uint64_t)heap.fordblks : 0);
    if (!measured || available < 24ULL * 1024ULL * 1024ULL) {
      free(payload);
      return true;
    }
    bool occupied[PIZZA_BC3_RAM_SLOTS];
    for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i)
      occupied[i] = gl->textureBc3Ram[i] != NULL;
    bool preferred[PIZZA_BC3_RAM_SLOTS] = {0};
    for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i)
      for (uint32_t j = 0; j < gl->animationWarmCount; ++j)
        if (gl->textureBc3RamPage[i] == gl->animationWarmPages[j])
          preferred[i] = true;
    int slot = PizzaBc3RamCache_choosePreferredSlot(
        occupied, gl->textureBc3RamFrame, preferred);
    free(gl->textureBc3Ram[slot]);
    gl->textureBc3Ram[slot] = payload;
    gl->textureBc3RamPage[slot] = page;
    gl->textureBc3RamBytes[slot] = (uint32_t)bytes;
    gl->textureBc3RamWidth[slot] = width;
    gl->textureBc3RamHeight[slot] = height;
    gl->textureBc3RamFrame[slot] = gl->textureFrame;
    char line[192];
    snprintf(line, sizeof(line),
             "ANIMATION_WARM page=%u bytes=%llu elapsed_us=%llu progress=%u/%u "
             "gpu_upload=0",
             page, (unsigned long long)bytes,
             (unsigned long long)(sceKernelGetProcessTimeWide() - begin),
             gl->animationWarmCursor, gl->animationWarmCount);
    vitaModernLog(line);
    return true; /* At most one synchronous payload per transition frame. */
  }
  return false;
}

void GLRenderer_preloadRoomStep(GLRenderer *gl, const char *roomName,
                                bool transitionBudget) {
  if (gl == nullptr)
    return;
  if (vitaWarmAnimationStep(gl, transitionBudget))
    return;
  if (gl == nullptr || !gl->roomManifestLoaded || roomName == nullptr ||
      gl->roomManifestEntries == nullptr)
    return;
  int32_t index = vitaRoomManifestFindRoom(gl, roomName);
  if (index < 0 || (uint32_t)index >= gl->roomManifestEntryCount)
    return;
  if (!PizzaRoomStreaming_shouldPreload(gl->roomManifestCurrentIndex, index))
    return;
  if (gl->roomManifestPreloadIndex != index) {
    vitaRoomManifestClearPreload(gl);
    gl->roomManifestPreloadIndex = index;
    PizzaRoomManifestEntry *entry = &gl->roomManifestEntries[index];
    for (uint32_t i = 0; i < entry->pageCount; ++i) {
      uint32_t page = entry->pages[i];
      if (page < gl->textureCount)
        gl->textureManifestPreload[page] = true;
    }
    char line[160];
    snprintf(line, sizeof(line),
             "ROOM_STREAM preload_begin room=%s pages=%u transition=%d",
             roomName, entry->pageCount, transitionBudget ? 1 : 0);
    vitaModernLog(line);
  }
  PizzaRoomManifestEntry *entry = &gl->roomManifestEntries[index];
  const uint64_t byteLimit =
      transitionBudget ? 8ULL * 1024ULL * 1024ULL : 2ULL * 1024ULL * 1024ULL;
  const uint64_t microLimit = transitionBudget ? 6000ULL : 1500ULL;
  PizzaRoomPreloadBudget budget =
      PizzaRoomStreaming_makeBudget(byteLimit, microLimit);
  while (gl->roomManifestPreloadCursor < entry->pageCount) {
    uint32_t page = entry->pages[gl->roomManifestPreloadCursor];
    if (page >= gl->textureCount || gl->textureLoaded[page]) {
      gl->roomManifestPreloadCursor++;
      continue;
    }
    uint64_t estimated = vitaRoomManifestEstimatedUploadBytes(gl, page);
    if (estimated == 0 || estimated > budget.byteLimit) {
      gl->roomManifestPreloadCursor++;
      continue;
    }
    if (gl->residentTextureBytes + estimated >
        vitaModernResidentBudgetBytes(gl)) {
      break;
    }
    uint64_t stepBegin = sceKernelGetProcessTimeWide();
    GLRenderer_ensureTextureLoaded(gl, page);
    gl->roomManifestPreloadCursor++;
    uint64_t elapsed = sceKernelGetProcessTimeWide() - stepBegin;
    if (elapsed > microLimit) {
      char line[192];
      snprintf(line, sizeof(line),
               "ROOM_STREAM preload_budget_overrun room=%s page=%u "
               "elapsed_us=%llu limit_us=%llu",
               roomName, page, (unsigned long long)elapsed,
               (unsigned long long)microLimit);
      vitaModernLog(line);
    }
    break; /* at most one synchronous page attempt per frame */
  }
  if (gl->roomManifestPreloadCursor >= entry->pageCount) {
    char line[128];
    snprintf(line, sizeof(line), "ROOM_STREAM preload_complete room=%s",
             roomName);
    vitaModernLog(line);
  }
}

static uint64_t vitaModernResidentBudgetBytes(const GLRenderer *gl) {
#if defined(PIZZA_ROOM_ATLAS_R444_DIAG)
  if (gl != nullptr)
    return 224ULL * 1024ULL * 1024ULL;
#elif defined(PIZZA_ROOM_ATLAS_BC3_SAFE)
  if (gl != nullptr)
    return 112ULL * 1024ULL * 1024ULL;
#elif defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
  if (gl != nullptr)
    return 176ULL * 1024ULL * 1024ULL;
#elif defined(PIZZA_DEMO_2021)
  if (gl != nullptr)
    return 216ULL * 1024ULL * 1024ULL;
#elif defined(PIZZA_19_PLUS)
  if (gl != nullptr)
    return 180ULL * 1024ULL * 1024ULL;
#elif defined(WOH_VITA)
  if (gl != nullptr)
    return 192ULL * 1024ULL * 1024ULL;
#endif
  if (vitaModernPermanentSmallGame(gl)) {
    return 320ULL * 1024ULL * 1024ULL;
  }
  if (gl != nullptr && !gl->roomManifestLoaded &&
      gl->originalTexturePageCount > 48U) {
    return 128ULL * 1024ULL * 1024ULL;
  }
#if defined(PLATFORM_VITA) && !defined(PIZZA_HARDOWEEN_TEXTURE_POLICY) &&      \
    !defined(PIZZA_DEMO_2021) && !defined(PIZZA_ROOM_ATLAS_R444_DIAG) &&       \
    !defined(PIZZA_ROOM_ATLAS_BC3_SAFE)
  if (gl != nullptr && gl->originalTexturePageCount > 48U) {
    return 128ULL * 1024ULL * 1024ULL;
  }
#endif
  return PizzaRoomStreaming_residentBudgetBytes();
}

static void vitaModernEvictPage(GLRenderer *gl, uint32_t victim) {
  if (gl->currentTextureId == gl->glTextures[victim]) {
    gl->currentTextureId = 0;
  }
  glDeleteTextures(1, &gl->glTextures[victim]);
  glGenTextures(1, &gl->glTextures[victim]);
  // If the evicted page happened to be bound on a secondary stage (e.g.
  // GL_TEXTURE1 for palette_texture), glDeleteTextures reset that stage to 0
  // (NULL). Rebind whiteTexture immediately so no shader samples NULL.
  for (int stage = 1; stage < 4; ++stage) {
    glActiveTexture(GL_TEXTURE0 + stage);
    if (vglGetTexDataPointer(GL_TEXTURE_2D) == nullptr) {
      glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
    }
  }
  glActiveTexture(GL_TEXTURE0);
  gl->residentTextureBytes =
      gl->residentTextureBytes > gl->textureGpuBytes[victim]
          ? gl->residentTextureBytes - gl->textureGpuBytes[victim]
          : 0;
  gl->textureGpuBytes[victim] = 0;
  gl->textureLoaded[victim] = false;
  gl->textureWidths[victim] = 0;
  gl->textureHeights[victim] = 0;
  gl->textureLastUsedFrame[victim] = 0;
  gl->texturePhysicalWidths[victim] = 0;
  gl->texturePhysicalHeights[victim] = 0;
  PizzaVitaDiagnostics_noteTextureEviction(&gl->diagnostics);
  PizzaVitaRoomDiagnostics_noteEviction(&gl->roomDiagnostics);
}

static uint32_t vitaModernPerformEviction(GLRenderer *gl, uint64_t bytesNeeded,
                                          uint32_t pageToPreserve) {
  if (vitaModernPermanentSmallGame(gl)) {
    return 0;
  }
  const uint64_t cacheLimit = vitaModernResidentBudgetBytes(gl);
  if (!TextureCachePolicy_needsSpace(gl->residentTextureBytes, bytesNeeded,
                                     cacheLimit)) {
    return 0;
  }
  if (!TextureCachePolicy_canEverFit(bytesNeeded, cacheLimit)) {
    return 0;
  }

  flushBatch(gl);
  /* Victims below are strictly unused for >= 5 frames (> FRAME_PURGE_FREQ),
   * and VitaGL defers freeing active textures via mark_as_dirty. Calling
   * glFinish() mid-frame splits the active GXM scene and stalls/crashes. */
  uint32_t totalEvicted = 0;

  // Pass 1: Standard LRU - evict textures not recently used (5 frames) and not
  // pinned/protected
  while (TextureCachePolicy_needsSpace(gl->residentTextureBytes, bytesNeeded,
                                       cacheLimit)) {
    uint32_t victim = UINT32_MAX;
    uint32_t oldest = UINT32_MAX;
    bool victimStaleQuality = false;
    for (uint32_t i = 0; i < gl->originalTexturePageCount; ++i) {
      if (i == pageToPreserve)
        continue;
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
      if (i == 0U || i == 29U ||
          gl->textureGpuBytes[i] < 8ULL * 1024ULL * 1024ULL)
        continue;
#elif defined(PIZZA_DEMO_2021)
      if (vitaDemo2021PinnedPage(i))
        continue;
#elif defined(PIZZA_19_PLUS)
      if (gl->textureGpuBytes[i] < 4ULL * 1024ULL * 1024ULL)
        continue;
#elif defined(WOH_VITA)
      if (i == 3U || gl->textureGpuBytes[i] < 4ULL * 1024ULL * 1024ULL)
        continue;
#endif
      bool usedRecently = TextureCachePolicy_isRecentlyUsed(
          gl->textureFrame, gl->textureLastUsedFrame[i], 5);
      bool protectedPage = TextureCachePolicy_isProtected(
          gl->textureFrame, gl->textureGuiProtectedUntil[i]);
      if (gl->roomManifestLoaded &&
          PizzaRoomStreaming_manifestPinsPage(gl->textureManifestCore[i],
                                              gl->textureManifestCurrentRoom[i],
                                              gl->textureManifestPreload[i]))
        protectedPage = true;
      if (!TextureCachePolicy_isVictimCandidate(gl->textureLoaded[i],
                                                i == pageToPreserve,
                                                usedRecently, protectedPage))
        continue;
      PizzaTextureQuality desiredQuality =
          vitaModernEffectiveTextureQualityForPage(gl, i);
      bool staleQuality =
          gl->textureLoadedQuality[i] != (uint8_t)desiredQuality;
      if (victim == UINT32_MAX || PizzaTextureResidency_preferVictim(
                                      staleQuality, gl->textureLastUsedFrame[i],
                                      victimStaleQuality, oldest)) {
        oldest = gl->textureLastUsedFrame[i];
        victim = i;
        victimStaleQuality = staleQuality;
      }
    }
    if (victim == UINT32_MAX)
      break;
    vitaModernEvictPage(gl, victim);
    totalEvicted++;
  }

  // Pass 2: High pressure fallback - evict any page not used in active GXM
  // window (last 5 frames) and not GUI-protected
  while (TextureCachePolicy_needsSpace(gl->residentTextureBytes, bytesNeeded,
                                       cacheLimit)) {
    uint32_t victim = UINT32_MAX;
    uint32_t oldest = UINT32_MAX;
    for (uint32_t i = 0; i < gl->originalTexturePageCount; ++i) {
      if (i == pageToPreserve)
        continue;
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY)
      if (i == 0U || i == 29U ||
          gl->textureGpuBytes[i] < 8ULL * 1024ULL * 1024ULL)
        continue;
#elif defined(PIZZA_DEMO_2021)
      if (i == 0U)
        continue;
#elif defined(PIZZA_19_PLUS)
      if (gl->textureGpuBytes[i] < 4ULL * 1024ULL * 1024ULL)
        continue;
#elif defined(WOH_VITA)
      if (i == 3U || gl->textureGpuBytes[i] < 4ULL * 1024ULL * 1024ULL)
        continue;
#endif
      if (!gl->textureLoaded[i])
        continue;
      if (TextureCachePolicy_isRecentlyUsed(gl->textureFrame,
                                            gl->textureLastUsedFrame[i], 5))
        continue;
      if (TextureCachePolicy_isProtected(gl->textureFrame,
                                         gl->textureGuiProtectedUntil[i]))
        continue;
      if (gl->roomManifestLoaded && gl->textureManifestCore[i])
        continue;
      if (victim == UINT32_MAX || gl->textureLastUsedFrame[i] < oldest) {
        oldest = gl->textureLastUsedFrame[i];
        victim = i;
      }
    }
    if (victim == UINT32_MAX)
      break;
    vitaModernEvictPage(gl, victim);
    totalEvicted++;
  }

  return totalEvicted;
}
#endif

static void glBeginFrame(Renderer *renderer, int32_t gameW, int32_t gameH,
                         int32_t windowW, int32_t windowH) {
  GLRenderer *gl = (GLRenderer *)renderer;
#ifdef PLATFORM_VITA
  if (++gl->textureFrame == 0)
    gl->textureFrame = 1;
  gl->frameTextureUploadMicros = 0;
  gl->frameTextureUploads = 0;
  if (PizzaTextureQualityTransition_takePending(&gl->textureQuality, true)) {
    char qualityLine[160];
    snprintf(qualityLine, sizeof(qualityLine),
             "TEXTURE_QUALITY=preference profile=%s released=0 gradual=1",
             PizzaTextureQuality_profileName(gl->textureQuality.active));
    vitaModernLog(qualityLine);
  }
  if (gl->textureMaintenanceRequested) {
    uint32_t evicted = vitaModernPerformEviction(
        gl, gl->textureMaintenanceBytes, gl->textureMaintenancePage);
#if !defined(PIZZA_19_PLUS)
    char line[160];
    snprintf(line, sizeof(line),
             "TXTR maintenance frame=%u requested_page=%u evicted=%u "
             "resident=%llu",
             gl->textureFrame, gl->textureMaintenancePage, evicted,
             (unsigned long long)gl->residentTextureBytes);
    if (evicted > 0 || (gl->textureFrame % 300U) == 0)
      vitaModernLog(line);
#else
    (void)evicted;
#endif
    gl->textureMaintenanceRequested = false;
    gl->textureMaintenancePage = UINT32_MAX;
    gl->textureMaintenanceBytes = 0;
    gl->textureMaintenanceIsGui = false;
    gl->textureCacheBlockedFrame = 0;
  }
#ifdef PIZZA_VITA_DIAGNOSTICS
  if (PizzaVitaDiagnostics_shouldFlush(gl->textureFrame)) {
    uint64_t cacheBytes = 0;
    unsigned cachePages = 0;
    for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i)
      if (gl->textureBc3Ram[i]) {
        cacheBytes += gl->textureBc3RamBytes[i];
        ++cachePages;
      }
    SceKernelFreeMemorySizeInfo memory = {0};
    memory.size = sizeof(memory);
    int memoryStatus = sceKernelGetFreeMemorySize(&memory);
    struct mallinfo heap = mallinfo();
    char cacheLine[192];
    snprintf(cacheLine, sizeof(cacheLine),
             "BC3_CACHE pages=%u slots=%d bytes=%llu kernel_free=%d "
             "heap_free=%d memory_query=%d",
             cachePages, PIZZA_BC3_RAM_SLOTS, (unsigned long long)cacheBytes,
             memory.size_user, heap.fordblks, memoryStatus);
    vitaModernLog(cacheLine);
    char poolLine[256];
    snprintf(poolLine, sizeof(poolLine),
             "VGL_POOLS ram_free=%llu ram_total=%llu cdram_free=%llu "
             "cdram_total=%llu phy_free=%llu phy_total=%llu cdlg_free=%llu "
             "cdlg_total=%llu metric=allocator_bytes",
             (unsigned long long)vglMemFree(VGL_MEM_RAM),
             (unsigned long long)vglMemTotal(VGL_MEM_RAM),
             (unsigned long long)vglMemFree(VGL_MEM_VRAM),
             (unsigned long long)vglMemTotal(VGL_MEM_VRAM),
             (unsigned long long)vglMemFree(VGL_MEM_SLOW),
             (unsigned long long)vglMemTotal(VGL_MEM_SLOW),
             (unsigned long long)vglMemFree(VGL_MEM_BUDGET),
             (unsigned long long)vglMemTotal(VGL_MEM_BUDGET));
    vitaModernLog(poolLine);
    char submitLine[256];
    snprintf(submitLine, sizeof(submitLine),
             "DRAW_SUBMIT frame=%u world_batches=%u gui_batches=%u "
             "world_vertices=%llu gui_vertices=%llu world_cpu_us=%llu "
             "gui_cpu_us=%llu",
             gl->textureFrame, gl->worldSubmitBatches, gl->guiSubmitBatches,
             (unsigned long long)gl->worldSubmitVertices,
             (unsigned long long)gl->guiSubmitVertices,
             (unsigned long long)gl->worldSubmitMicros,
             (unsigned long long)gl->guiSubmitMicros);
    vitaModernLog(submitLine);
    gl->worldSubmitBatches = gl->guiSubmitBatches = 0;
    gl->worldSubmitVertices = gl->guiSubmitVertices = 0;
    gl->worldSubmitMicros = gl->guiSubmitMicros = 0;
    char line[384];
    snprintf(line, sizeof(line),
             "MODERN_GL_PERF frame=%u shader_switches=%u uploads=%u "
             "evictions=%u gui_draws=%u gui_misses=%u gui_host_passes=%u "
             "gui_app_passes=%u upload_us=%llu resident=%llu bc3_ram_hits=%u",
             gl->textureFrame, gl->diagnostics.shaderSwitches,
             gl->diagnostics.textureUploads, gl->diagnostics.textureEvictions,
             gl->diagnostics.guiDraws, gl->diagnostics.guiTextureMisses,
             gl->diagnostics.guiHostPasses,
             gl->diagnostics.guiApplicationSurfacePasses,
             (unsigned long long)gl->diagnostics.textureUploadMicros,
             (unsigned long long)gl->residentTextureBytes,
             gl->textureBc3RamHits);
    vitaModernLog(line);
    PizzaVitaDiagnostics_reset(&gl->diagnostics);
  }
#endif
#endif

  flushBatch(gl);
  glActiveTexture(GL_TEXTURE0);
  gl->batchCount = 0;
  gl->currentTextureId = 0;
  gl->windowW = windowW;
  gl->windowH = windowH;
  gl->gameW = gameW;
  gl->gameH = gameH;

  // Bind the application_surface
  int32_t appId = gl->base.runner->applicationSurfaceId;
  glBindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[appId]);
  glDisable(GL_DEPTH_TEST);
  glDepthMask(GL_FALSE);
  glViewport(0, 0, gameW, gameH);
  gl->base.CPortX = 0;
  gl->base.CPortY = 0;
  gl->base.CPortW = gameW;
  gl->base.CPortH = gameH;
}

static void glBeginView(Renderer *renderer, MAYBE_UNUSED int32_t viewX,
                        MAYBE_UNUSED int32_t viewY, MAYBE_UNUSED int32_t viewW,
                        MAYBE_UNUSED int32_t viewH, int32_t portX,
                        int32_t portY, int32_t portW, int32_t portH,
                        MAYBE_UNUSED float viewAngle) {
  GLRenderer *gl = (GLRenderer *)renderer;

  flushBatch(gl);
  glActiveTexture(GL_TEXTURE0);
  gl->batchCount = 0;
  gl->currentTextureId = 0;

  // Set viewport and scissor to the port rectangle within the FBO
  // FBO uses game resolution, port coordinates are in game space
  // OpenGL viewport Y is bottom-up, game Y is top-down

  glViewport(portX, portY, portW, portH);

  gl->base.CPortX = portX;
  gl->base.CPortY = portY;
  gl->base.CPortW = portW;
  gl->base.CPortH = portH;

  if (portW > 0 && portH > 0) {
    glEnable(GL_SCISSOR_TEST);
    glScissor(portX, portY, portW, portH);
  } else {
    glDisable(GL_SCISSOR_TEST);
  }

  int32_t viewCurrent = 0;
  if (renderer->runner->viewsEnabled) {
    viewCurrent = renderer->runner->viewCurrent;
  }
  RuntimeView *view = &renderer->runner->views[viewCurrent];
  gl->base.cameraCurrent = view->cameraId;
  GMLCamera *camera =
      Runner_getCameraById(renderer->runner, gl->base.cameraCurrent);
  glApplyProjection(renderer, &camera->viewMatrix, &camera->projectionMatrix);

  glShaderSettingsRefresh(renderer);
  glActiveTexture(GL_TEXTURE0);

  if (hasVAO())
    glBindVertexArray(gl->vao);
}

static void glEndView(Renderer *renderer) {
  GLRenderer *gl = (GLRenderer *)renderer;
  flushBatch(gl);
  glDisable(GL_SCISSOR_TEST);
}

#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
typedef struct {
  GLuint texId;
  float x0, y0, x1, y1, x2, y2, x3, y3;
  float u0, v0, u1, v1;
  uint8_t r0, g0, b0, r1, g1, b1, r2, g2, b2, r3, g3, b3;
  float alpha;
} DeferredGuiQuad;

#define DEFERRED_GUI_MAX_QUADS 512
static int32_t s_deferredGuiSurfId = -1;
static bool s_deferredGuiCapturing = false;
static int32_t s_deferredGuiSurfW = 0;
static int32_t s_deferredGuiSurfH = 0;
static int32_t s_deferredGuiQuadCount = 0;
static DeferredGuiQuad s_deferredGuiQuads[DEFERRED_GUI_MAX_QUADS];

/* Zero-scene-split static surface cache: caches small user surfaces
 * (obj_npc_Draw_64 dialogue/name boxes, obj_startgate/sagegate gatesurf,
 * obj_cowboyhat surf) when their clear + quads match the previous frame,
 * skipping glBindFramebuffer/glClear/draw completely on Vita GXM. */
#define STATIC_SURF_CACHE_SLOTS 8
#define STATIC_SURF_MAX_QUADS 256
typedef struct {
  bool valid;
  int32_t surfId;
  int32_t w;
  int32_t h;
  bool cleared;
  uint32_t clearColor;
  float clearAlpha;
  int32_t quadCount;
  DeferredGuiQuad quads[STATIC_SURF_MAX_QUADS];
} StaticSurfCacheEntry;

static StaticSurfCacheEntry s_staticSurfCache[STATIC_SURF_CACHE_SLOTS];
static uint32_t s_staticSurfCacheCursor = 0;
static StaticSurfCacheEntry s_staticSurfRec;

static void pt19_invalidateStaticSurf(int32_t surfId) {
  for (int i = 0; i < STATIC_SURF_CACHE_SLOTS; ++i) {
    if (s_staticSurfCache[i].valid && s_staticSurfCache[i].surfId == surfId) {
      s_staticSurfCache[i].valid = false;
    }
  }
}

static void pt19_invalidateAllStaticSurfs(void) {
  for (int i = 0; i < STATIC_SURF_CACHE_SLOTS; ++i) {
    s_staticSurfCache[i].valid = false;
  }
}

static bool pt19_staticSurfMatchesCache(const StaticSurfCacheEntry *rec) {
  if (!rec->cleared) return false;
  for (int i = 0; i < STATIC_SURF_CACHE_SLOTS; ++i) {
    const StaticSurfCacheEntry *c = &s_staticSurfCache[i];
    if (!c->valid || c->surfId != rec->surfId) continue;
    if (c->w != rec->w || c->h != rec->h || c->cleared != rec->cleared ||
        c->clearColor != rec->clearColor || c->clearAlpha != rec->clearAlpha ||
        c->quadCount != rec->quadCount) {
      return false;
    }
    if (rec->quadCount == 0 ||
        memcmp(c->quads, rec->quads,
               (size_t)rec->quadCount * sizeof(DeferredGuiQuad)) == 0) {
      return true;
    }
    return false;
  }
  return false;
}

static void pt19_storeStaticSurfCache(const StaticSurfCacheEntry *rec) {
  int slot = -1;
  for (int i = 0; i < STATIC_SURF_CACHE_SLOTS; ++i) {
    if (s_staticSurfCache[i].valid && s_staticSurfCache[i].surfId == rec->surfId) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    for (int i = 0; i < STATIC_SURF_CACHE_SLOTS; ++i) {
      if (!s_staticSurfCache[i].valid) { slot = i; break; }
    }
  }
  if (slot < 0) {
    slot = (int)(s_staticSurfCacheCursor++ % STATIC_SURF_CACHE_SLOTS);
  }
  s_staticSurfCache[slot] = *rec;
  s_staticSurfCache[slot].valid = true;
}

static void emitTexturedQuad(GLRenderer *gl, GLuint texId, float x0, float y0,
                             float x1, float y1, float x2, float y2, float x3,
                             float y3, float u0, float v0, float u1, float v1,
                             uint8_t r0, uint8_t g0, uint8_t b0, uint8_t r1,
                             uint8_t g1, uint8_t b1, uint8_t r2, uint8_t g2,
                             uint8_t b2, uint8_t r3, uint8_t g3, uint8_t b3,
                             float alpha);

static StaticSurfCacheEntry s_staticSurfFlushTmp;

static void pt19_flushStaticSurfToFbo(GLRenderer *gl, bool saveToCache) {
  if (!s_staticSurfRecActive) return;
  s_staticSurfFlushTmp = s_staticSurfRec;
  StaticSurfCacheEntry *rec = &s_staticSurfFlushTmp;
  s_staticSurfRecActive = false;
  if (rec->surfId < 0 || (uint32_t)rec->surfId >= gl->surfaceCount ||
      gl->surfaces[rec->surfId] == 0) {
    return;
  }
  Renderer *renderer = &gl->base;
  flushBatch(gl);
  glBindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[rec->surfId]);
  gl->base.cameraCurrent = SURFACE_CAMERA;
  GMLCamera *camera = &renderer->runner->surfaceCamera;
  camera->allocated = true;
  camera->viewX = 0.0;
  camera->viewY = 0.0;
  camera->viewWidth = gl->surfaceWidth[rec->surfId];
  camera->viewHeight = gl->surfaceHeight[rec->surfId];
  camera->borderX = 0;
  camera->borderY = 0;
  camera->speedX = 0;
  camera->speedY = 0;
  camera->objectId = -1;
  camera->viewAngle = 0;
  Runner_updateCameraViewSimple(camera);
  glViewport(0, 0, gl->surfaceWidth[rec->surfId], gl->surfaceHeight[rec->surfId]);
  glDisable(GL_SCISSOR_TEST);
  glApplyProjection(renderer, &camera->viewMatrix, &camera->projectionMatrix);
  if (rec->cleared) {
    glClearColor((float)BGR_R(rec->clearColor) / 255.0f,
                 (float)BGR_G(rec->clearColor) / 255.0f,
                 (float)BGR_B(rec->clearColor) / 255.0f, rec->clearAlpha);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  for (int32_t i = 0; i < rec->quadCount; ++i) {
    const DeferredGuiQuad *q = &rec->quads[i];
    emitTexturedQuad(gl, q->texId, q->x0, q->y0, q->x1, q->y1, q->x2, q->y2,
                     q->x3, q->y3, q->u0, q->v0, q->u1, q->v1, q->r0, q->g0,
                     q->b0, q->r1, q->g1, q->b1, q->r2, q->g2, q->b2, q->r3,
                     q->g3, q->b3, q->alpha);
  }
  flushBatch(gl);
  if (saveToCache && rec->cleared) {
    pt19_storeStaticSurfCache(rec);
  } else {
    pt19_invalidateStaticSurf(rec->surfId);
  }
}
#endif

static void glBeginGUI(Renderer *renderer, MAYBE_UNUSED int32_t guiW,
                       MAYBE_UNUSED int32_t guiH, int32_t portX, int32_t portY,
                       int32_t portW, MAYBE_UNUSED int32_t portH,
                       int32_t targetSurfaceId) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  // Returning from a zero-FBO deferred tiny GUI surface (e.g. newssurf 320x32):
  // the host framebuffer, viewport, scissor, and GUI projection were never left!
  if (s_deferredGuiCapturing &&
      targetSurfaceId == RENDER_TARGET_HOST_FRAMEBUFFER) {
    s_deferredGuiCapturing = false;
    return;
  }
  s_deferredGuiCapturing = false;
  if (s_staticSurfRecActive) {
    if (targetSurfaceId == RENDER_TARGET_HOST_FRAMEBUFFER &&
        pt19_staticSurfMatchesCache(&s_staticSurfRec)) {
      s_staticSurfRecActive = false;
      return;
    }
    pt19_flushStaticSurfToFbo(gl, targetSurfaceId == RENDER_TARGET_HOST_FRAMEBUFFER);
  }
#endif

  flushBatch(gl);
  glActiveTexture(GL_TEXTURE0);
  gl->batchCount = 0;
  gl->currentTextureId = 0;

#ifdef PLATFORM_VITA
  PizzaVitaDiagnostics_noteGuiTarget(
      &gl->diagnostics, targetSurfaceId == RENDER_TARGET_HOST_FRAMEBUFFER);
  // Draw GUI must not inherit destructive GPU state from the room pass.
  // Pizza Tower's HUD/dialog/pause code assumes the normal 2D state here.
  gl->alphaTestEnable = false;
  gl->fogEnable = false;
  gl->colorWriteR = gl->colorWriteG = gl->colorWriteB = gl->colorWriteA = true;
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glEnable(GL_BLEND);
  glBlendEquation(GL_FUNC_ADD);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  gl->currentBlendMode = bm_normal;
  gl->currentSFactor = GL_SRC_ALPHA;
  gl->currentDFactor = GL_ONE_MINUS_SRC_ALPHA;
  gl->currentSFactorAlpha = GL_SRC_ALPHA;
  gl->currentDFactorAlpha = GL_ONE_MINUS_SRC_ALPHA;
  renderer->drawColor = 0xFFFFFF;
  renderer->drawAlpha = 1.0f;
#if !defined(WOH_VITA)
  glGpuResetShader(renderer);
#endif
#endif

  if (portW > 0 && portH > 0) {
    if (targetSurfaceId == RENDER_TARGET_HOST_FRAMEBUFFER) {
      glBindFramebuffer(GL_FRAMEBUFFER, gl->hostFramebuffer);
      glViewport(portX, portY, portW, portH);
      glScissor(portX, portY, portW, portH);
    } else {
      require(targetSurfaceId >= 0 &&
              (uint32_t)targetSurfaceId < gl->surfaceCount);
      require(gl->surfaces[targetSurfaceId] != 0);
      glBindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[targetSurfaceId]);
      int32_t glPortY = gl->gameH - portY - portH;
      glViewport(portX, glPortY, portW, portH);
      glScissor(portX, glPortY > 0 ? glPortY : 0, portW, portH);
    }
    glEnable(GL_SCISSOR_TEST);
  } else {
    if (targetSurfaceId == RENDER_TARGET_HOST_FRAMEBUFFER) {
      glBindFramebuffer(GL_FRAMEBUFFER, gl->hostFramebuffer);
    } else {
      require(targetSurfaceId >= 0 &&
              (uint32_t)targetSurfaceId < gl->surfaceCount);
      require(gl->surfaces[targetSurfaceId] != 0);
      glBindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[targetSurfaceId]);
    }
    glDisable(GL_SCISSOR_TEST);
  }
  // I dunno hopefully this is at least somewhat correct...
  gl->base.cameraCurrent = GUI_CAMERA;
  GMLCamera *camera = &renderer->runner->guiCamera;
  camera->allocated = true;
  camera->viewX = 0.0;
  camera->viewY = 0.0;
  camera->viewWidth = guiW;
  camera->viewHeight = guiH;
  camera->borderX = 0;
  camera->borderY = 0;
  camera->speedX = 0;
  camera->speedY = 0;
  camera->objectId = -1;
  camera->viewAngle = 0;

  Matrix4f projectionMatrix;
  Matrix4f_Orthographic(&projectionMatrix, (float)guiW, (float)guiH, 32000.0,
                        0.0);

  Matrix4f viewMatrix;
  float x = (float)guiW * 0.5f;
  float y = (float)guiH * 0.5f;
  Matrix4f_identity(&viewMatrix);
  Matrix4f_LookAt(&viewMatrix, x, y, -16000.0, x, y, 16000.0, 0.0, 1.0, 0.0);
  camera->viewMatrix = viewMatrix;
  camera->projectionMatrix = projectionMatrix;
  glApplyProjection(renderer, &camera->viewMatrix, &camera->projectionMatrix);

  glActiveTexture(GL_TEXTURE0);

  if (hasVAO())
    glBindVertexArray(gl->vao);
}

static void glSetGuiProjection(Renderer *renderer, int32_t guiW, int32_t guiH,
                               MAYBE_UNUSED int32_t portW,
                               MAYBE_UNUSED int32_t portH,
                               MAYBE_UNUSED bool renderingToUserSurface) {
  GLRenderer *gl = (GLRenderer *)renderer;
  flushBatch(gl);

  // GL surfaces are stored bottom-up and draw_surface samples them with
  // vertical flip.
  gl->base.cameraCurrent = GUI_CAMERA;
  GMLCamera *camera = &renderer->runner->guiCamera;
  camera->allocated = true;
  camera->viewX = 0.0;
  camera->viewY = 0.0;
  camera->viewWidth = guiW;
  camera->viewHeight = guiH;
  camera->borderX = 0;
  camera->borderY = 0;
  camera->speedX = 0;
  camera->speedY = 0;
  camera->objectId = -1;
  camera->viewAngle = 0;

  // yeah no I have no idea how to do the GUI
  Matrix4f projectionMatrix;
  Matrix4f_Orthographic(&projectionMatrix, (float)guiW, (float)guiH, 32000.0,
                        0.0);
  if (renderingToUserSurface)
    Matrix4f_flipClipY(&projectionMatrix);
  Matrix4f viewMatrix;
  float x = (float)guiW * 0.5f;
  float y = (float)guiH * 0.5f;
  Matrix4f_identity(&viewMatrix);
  Matrix4f_LookAt(&viewMatrix, x, y, -16000.0, x, y, 16000.0, 0.0, 1.0, 0.0);
  camera->viewMatrix = viewMatrix;
  camera->projectionMatrix = projectionMatrix;
  glApplyProjection(renderer, &camera->viewMatrix, &camera->projectionMatrix);
}

static void glEndGUI(Renderer *renderer) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  s_deferredGuiCapturing = false;
  if (s_staticSurfRecActive) {
    pt19_flushStaticSurfToFbo(gl, false);
  }
#endif
  flushBatch(gl);
  glDisable(GL_SCISSOR_TEST);
}

static void glEndFrameInit(Renderer *renderer) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  s_deferredGuiCapturing = false;
  if (s_staticSurfRecActive) {
    pt19_flushStaticSurfToFbo(gl, false);
  }
#endif
  if (hasVAO())
    glBindVertexArray(0);

  if (renderer->runner->usingAppSurface &&
      !renderer->runner->appSurfaceAutoDraw) {
    glBindFramebuffer(GL_FRAMEBUFFER, gl->hostFramebuffer);
    return;
  }
}

static void glEndFrameEnd(Renderer *renderer) {
  GLRenderer *gl = (GLRenderer *)renderer;

  if (renderer->runner->usingAppSurface &&
      !renderer->runner->appSurfaceAutoDraw) {
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
    // Skip redundant mid-frame hostFramebuffer bind + clear: either our
    // 2-scene GLRenderer_blitSurfaceToHost or obj_drawcontroller_Draw_75
    // clears and presents the host framebuffer immediately after.
    return;
#else
    glBindFramebuffer(GL_FRAMEBUFFER, gl->hostFramebuffer);
    GLboolean scissorWasEnabled = glIsEnabled(GL_SCISSOR_TEST);
    if (scissorWasEnabled)
      glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (scissorWasEnabled)
      glEnable(GL_SCISSOR_TEST);
    return;
#endif
  }
  int32_t appId = gl->base.runner->applicationSurfaceId;

  if (gl->isGL3) {
    GLCommon_beginLetterboxBlit(gl->surfaces[appId], gl->hostFramebuffer);
    GLCommon_endLetterboxBlit(gl->surfaceWidth[appId], gl->surfaceHeight[appId],
                              gl->gameW, gl->gameH, gl->windowW, gl->windowH,
                              gl->hostFramebuffer);
  } else {
    glBindFramebuffer(GL_FRAMEBUFFER, gl->hostFramebuffer);
    GLboolean scissorWasEnabled = glIsEnabled(GL_SCISSOR_TEST);
    if (scissorWasEnabled)
      glDisable(GL_SCISSOR_TEST);

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glViewport(0, 0, gl->windowW, gl->windowH);

    /* The game can leave a post-processing shader or sampler active.  The
     * application-surface presentation must always use the known default
     * program, especially on Vita where desktop-only shaders fall back.
     * On WoH, god_upper leaves shd_pal_swapper active across frames so we
     * restore the active shader after presenting application_surface.
     */
    int32_t savedShader = renderer->currentShader;
    glGpuResetShader(renderer);
    renderer->vtable->setGuiProjection(renderer, gl->windowW, gl->windowH,
                                       gl->windowW, gl->windowH, false);
    glDisable(GL_BLEND);

    int32_t sx, sy, ex, ey;
    GLCommon_computeLetterbox(gl->gameW, gl->gameH, gl->windowW, gl->windowH,
                              &sx, &sy, &ex, &ey);
    float scaleX = (float)(ex - sx) / (float)gl->gameW;
    float scaleY = (float)(ey - sy) / (float)gl->gameH;

    renderer->vtable->drawSurface(renderer, appId, 0, 0, gl->gameW, gl->gameH,
                                  (float)sx, (float)sy, scaleX, scaleY, 0.0f,
                                  0xFFFFFF, 1.0f);
    flushBatch(gl);

    glEnable(GL_BLEND);
    if (scissorWasEnabled)
      glEnable(GL_SCISSOR_TEST);
#if defined(WOH_VITA)
    if (savedShader >= 0) {
      glGpuSetShader(renderer, savedShader);
    }
#else
    (void)savedShader;
#endif
  }
}

#ifdef PLATFORM_VITA
void GLRenderer_blitSurfaceToHost(GLRenderer *gl, int32_t surfaceId,
                                  int32_t portX, int32_t portY, int32_t portW,
                                  int32_t portH) {
  if (gl == nullptr)
    return;
  Renderer *renderer = &gl->base;
  flushBatch(gl);

  int32_t winW = gl->windowW > 0 ? gl->windowW : 960;
  int32_t winH = gl->windowH > 0 ? gl->windowH : 544;

  glBindFramebuffer(GL_FRAMEBUFFER, gl->hostFramebuffer);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  gl->colorWriteR = true;
  gl->colorWriteG = true;
  gl->colorWriteB = true;
  gl->colorWriteA = true;
  gl->alphaTestEnable = false;
  gl->fogEnable = false;
  glBlendEquation(GL_FUNC_ADD);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  gl->currentBlendMode = bm_normal;
  gl->currentSFactor = GL_SRC_ALPHA;
  gl->currentDFactor = GL_ONE_MINUS_SRC_ALPHA;
  gl->currentSFactorAlpha = GL_SRC_ALPHA;
  gl->currentDFactorAlpha = GL_ONE_MINUS_SRC_ALPHA;
  renderer->drawColor = 0xFFFFFF;
  renderer->drawAlpha = 1.0f;
  glActiveTexture(GL_TEXTURE0);
  gl->currentTextureId = 0;

  glViewport(0, 0, winW, winH);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);

  if (surfaceId >= 0 && (uint32_t)surfaceId < gl->surfaceCount &&
      gl->surfaces[surfaceId] != 0 && gl->surfaceTexture[surfaceId] != 0) {
    int32_t sw = gl->surfaceWidth[surfaceId];
    int32_t sh = gl->surfaceHeight[surfaceId];
    glBindTexture(GL_TEXTURE_2D, gl->surfaceTexture[surfaceId]);
    bool hasTexData = (vglGetTexDataPointer(GL_TEXTURE_2D) != nullptr);
    glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
    gl->currentTextureId = 0;
    if (sw > 0 && sh > 0 && hasTexData) {
      glGpuResetShader(renderer);
      renderer->vtable->setGuiProjection(renderer, winW, winH, winW, winH,
                                         false);
      glDisable(GL_BLEND);
      int32_t srcW = (sw >= portW && sh > portH) ? portW : sw;
      int32_t srcH = (sw >= portW && sh > portH) ? portH : sh;
      float scaleX = (float)portW / (float)srcW;
      float scaleY = (float)portH / (float)srcH;
      renderer->vtable->drawSurface(renderer, surfaceId, 0, 0, srcW, srcH,
                                    (float)portX, (float)portY, scaleX, scaleY,
                                    0.0f, 0xFFFFFF, 1.0f);
      flushBatch(gl);
      glEnable(GL_BLEND);
    }
  }
}
#endif

static void glRendererFlush(Renderer *renderer) {
  flushBatch((GLRenderer *)renderer);
}

static void glClearScreen(Renderer *renderer, uint32_t color, float alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (s_deferredGuiCapturing) {
    s_deferredGuiQuadCount = 0;
    return;
  }
  if (s_staticSurfRecActive) {
    s_staticSurfRec.cleared = true;
    s_staticSurfRec.clearColor = color;
    s_staticSurfRec.clearAlpha = alpha;
    s_staticSurfRec.quadCount = 0;
    return;
  }
#endif
  flushBatch(gl);

  float r = (float)BGR_R(color) / 255.0f;
  float g = (float)BGR_G(color) / 255.0f;
  float b = (float)BGR_B(color) / 255.0f;

  // GML draw_clear ignores the active scissor and clears the whole
  // target. Disable scissor for the clear and restore it after. No it
  // doesn't?
  glClearColor(r, g, b, alpha);
  glClear(GL_COLOR_BUFFER_BIT);
}

#ifdef PLATFORM_VITA
static bool vitaModernReserveTextureBytes(GLRenderer *gl, uint32_t pageId,
                                          uint64_t uploadBytes) {
  if (vitaModernPermanentSmallGame(gl)) {
    return true;
  }
  const uint64_t cacheLimit = vitaModernResidentBudgetBytes(gl);
  if (TextureCachePolicy_needsSpace(gl->residentTextureBytes, uploadBytes,
                                    cacheLimit)) {
    uint32_t evicted = vitaModernPerformEviction(gl, uploadBytes, pageId);
    if (evicted > 0) {
#if !defined(PIZZA_19_PLUS)
      char line[160];
      snprintf(
          line, sizeof(line),
          "TXTR synchronous_eviction frame=%u requested_page=%u evicted=%u "
          "resident=%llu needed=%llu",
          gl->textureFrame, pageId, evicted,
          (unsigned long long)gl->residentTextureBytes,
          (unsigned long long)uploadBytes);
      vitaModernLog(line);
#endif
      gl->textureCacheBlockedFrame = 0;
      if (gl->textureMaintenancePage == pageId) {
        gl->textureMaintenanceRequested = false;
        gl->textureMaintenancePage = UINT32_MAX;
        gl->textureMaintenanceBytes = 0;
        gl->textureMaintenanceIsGui = false;
      }
    }
  }
  return !TextureCachePolicy_shouldDeferUpload(gl->residentTextureBytes,
                                               uploadBytes, cacheLimit,
                                               gl->textureMaintenanceRequested);
}

static void vitaModernDeferTexture(GLRenderer *gl, uint32_t pageId, int width,
                                   int height, uint64_t uploadBytes) {
  const uint64_t cacheLimit = vitaModernResidentBudgetBytes(gl);
  if (!TextureCachePolicy_canEverFit(uploadBytes, cacheLimit)) {
    vitaModernTextureLog(pageId, width, height, "rejected_larger_than_cache");
    gl->textureLoaded[pageId] = false;
    return;
  }
  if (gl->textureLastUsedFrame[pageId] == 0 ||
      (uint32_t)(gl->textureFrame - gl->textureLastUsedFrame[pageId]) > 1U ||
      (gl->textureFrame % 300U) == 0)
    vitaModernTextureLog(pageId, width, height, "deferred_cache_budget");
  PizzaVitaRoomDiagnostics_noteDeferred(&gl->roomDiagnostics);
  gl->textureLoaded[pageId] = false;
  gl->textureWidths[pageId] = 0;
  gl->textureHeights[pageId] = 0;
  gl->textureLastUsedFrame[pageId] = gl->textureFrame;
  bool incomingIsGui = gl->base.runner != nullptr && gl->base.runner->inGuiPass;
  if (!gl->textureMaintenanceRequested ||
      TextureCachePolicy_shouldReplacePriorityMaintenance(
          gl->textureMaintenanceIsGui, gl->textureMaintenanceBytes,
          incomingIsGui, uploadBytes)) {
    gl->textureMaintenancePage = pageId;
    gl->textureMaintenanceBytes = uploadBytes;
    gl->textureMaintenanceIsGui = incomingIsGui;
  }
  gl->textureMaintenanceRequested = true;
}

/* 1=uploaded, 0=unavailable/rejected (fall back to R444), -1=deferred. */
static int vitaModernTryUploadBc3(GLRenderer *gl, const Texture *txtr,
                                  uint32_t pageId) {
#if defined(WOH_VITA)
  if (pageId == 3U) {
    return 0; /* Keep WoH palette page lossless RGBA8888 */
  }
#endif
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY) || defined(PIZZA_DEMO_2021)
  /* Always use RGBA4444 on PS Vita hardware instead of BC3 (UBC3_ABGR). */
  (void)gl;
  (void)txtr;
  (void)pageId;
  return 0;
#endif
  if (vitaModernEffectiveTextureQualityForPage(gl, pageId) !=
      PIZZA_TEXTURE_QUALITY_HIGH)
    return 0;
  int width = 0, height = 0;
  uint64_t uploadBytes = 0;
  int ramSlot = -1;
  for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i)
    if (gl->textureBc3Ram[i] && gl->textureBc3RamPage[i] == pageId) {
      ramSlot = i;
      width = gl->textureBc3RamWidth[i];
      height = gl->textureBc3RamHeight[i];
      uploadBytes = gl->textureBc3RamBytes[i];
      break;
    }
  // Probe only the tiny headers first. Avoid reading 2-4 MiB from storage
  // when the VRAM budget will defer this upload anyway.
  if (ramSlot < 0 &&
      !vitaModernProbePreparedBc3(txtr, pageId, &width, &height, &uploadBytes))
    return 0;
  if (!vitaModernReserveTextureBytes(gl, pageId, uploadBytes)) {
    vitaModernDeferTexture(gl, pageId, width, height, uploadBytes);
    return -1;
  }
  uint64_t uploadBegin = sceKernelGetProcessTimeWide();
  bool payloadWasCached = ramSlot >= 0;
  uint8_t *payload = ramSlot >= 0
                         ? gl->textureBc3Ram[ramSlot]
                         : vitaModernLoadPreparedBc3(gl, txtr, pageId, &width,
                                                     &height, &uploadBytes);
  if (payload == nullptr)
    return 0;
  uint64_t payloadMicros = sceKernelGetProcessTimeWide() - uploadBegin;
  uint64_t gpuUploadBegin = sceKernelGetProcessTimeWide();
  if (ramSlot >= 0)
    gl->textureBc3RamHits++;
  gl->textureWidths[pageId] = width;
  gl->textureHeights[pageId] = height;
  gl->texturePhysicalWidths[pageId] = width;
  gl->texturePhysicalHeights[pageId] = height;
  gl->textureLoadedQuality[pageId] = (uint8_t)PIZZA_TEXTURE_QUALITY_HIGH;
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, gl->glTextures[pageId]);
  while (glGetError() != GL_NO_ERROR) {
  }
  glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT,
                         width, height, 0, (GLsizei)uploadBytes, payload);
#if defined(PLATFORM_VITA)
  /* VitaGL's POT BC3 path issues asynchronous sceGxmTransferCopy.
     Never sample or retire staging memory before the DMA has finished. */
  sceGxmTransferFinish();
#endif
  uint64_t gpuUploadMicros = sceKernelGetProcessTimeWide() - gpuUploadBegin;
  if (glGetError() != GL_NO_ERROR) {
    if (ramSlot < 0)
      free(payload);
    vitaModernTextureLog(pageId, width, height,
                         "bc3_upload_failed_fallback_r444");
    glDeleteTextures(1, &gl->glTextures[pageId]);
    glGenTextures(1, &gl->glTextures[pageId]);
    while (glGetError() != GL_NO_ERROR) {
    }
    gl->textureWidths[pageId] = 0;
    gl->textureHeights[pageId] = 0;
    gl->texturePhysicalWidths[pageId] = 0;
    gl->texturePhysicalHeights[pageId] = 0;
    PizzaVitaRoomDiagnostics_noteAllocationFailure(&gl->roomDiagnostics);
    return 0;
  }
  SceKernelFreeMemorySizeInfo freeMemory = {0};
  freeMemory.size = sizeof(freeMemory);
  bool memoryMeasured = sceKernelGetFreeMemorySize(&freeMemory) >= 0;
  /* Do not grow the optional CPU cache into the game's allocation reserve.
     The incoming payload is already allocated; keep 24 MiB free afterwards.
   */
  /* Kernel-free excludes memory already reserved by newlib's heap. */
  struct mallinfo heap = mallinfo();
  uint64_t available =
      (freeMemory.size_user > 0 ? (uint64_t)freeMemory.size_user : 0) +
      (heap.fordblks > 0 ? (uint64_t)heap.fordblks : 0);
  bool permanentResidentMode = vitaModernPermanentSmallGame(gl);
  bool retainPayload = !permanentResidentMode && memoryMeasured &&
                       available >= 24ULL * 1024ULL * 1024ULL;
#if defined(PIZZA_ROOM_ATLAS_BC3) || defined(PIZZA_ROOM_ATLAS_BC3_SAFE) ||     \
    defined(PIZZA_19_PLUS)
  /* CPU copies of 4 MiB BC3 atlases compete with graphics/audio buffers.
     With a 160 MiB GPU resident budget, pages stay resident directly in GPU
     memory instead of bouncing through a CPU staging cache. */
  retainPayload = false;
#endif
  uint64_t bc3RamTotalBytes = 0;
  for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i) {
    if (gl->textureBc3Ram[i] != nullptr)
      bc3RamTotalBytes += gl->textureBc3RamBytes[i];
  }
  const uint64_t bc3RamCapBytes = 32ULL * 1024ULL * 1024ULL;
  if (ramSlot < 0 && retainPayload && PizzaBc3RamCache_canStore(uploadBytes)) {
    bool occupied[PIZZA_BC3_RAM_SLOTS];
    for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i)
      occupied[i] = gl->textureBc3Ram[i] != nullptr;
    bool preferred[PIZZA_BC3_RAM_SLOTS] = {0};
    for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i)
      for (uint32_t j = 0; j < gl->animationWarmCount; ++j)
        if (gl->textureBc3RamPage[i] == gl->animationWarmPages[j])
          preferred[i] = true;
    /* Cap CPU BC3 RAM cache at 48 MiB so Vita newlib heap never starves
     * OpenAL SFX, VM allocations, or incoming texture loads. */
    if (bc3RamTotalBytes + uploadBytes > bc3RamCapBytes) {
      int replaceSlot = -1;
      for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i) {
        if (gl->textureBc3Ram[i] == nullptr || preferred[i])
          continue;
        if (replaceSlot < 0 ||
            gl->textureBc3RamFrame[i] < gl->textureBc3RamFrame[replaceSlot])
          replaceSlot = i;
      }
      ramSlot = replaceSlot;
    } else {
      ramSlot = PizzaBc3RamCache_choosePreferredSlot(
          occupied, gl->textureBc3RamFrame, preferred);
    }
    if (ramSlot >= 0) {
      free(gl->textureBc3Ram[ramSlot]);
      gl->textureBc3Ram[ramSlot] = payload;
      gl->textureBc3RamPage[ramSlot] = pageId;
      gl->textureBc3RamBytes[ramSlot] = (uint32_t)uploadBytes;
      gl->textureBc3RamWidth[ramSlot] = width;
      gl->textureBc3RamHeight[ramSlot] = height;
    } else {
      free(payload);
    }
  } else if (ramSlot < 0)
    free(payload);
  if (ramSlot >= 0)
    gl->textureBc3RamFrame[ramSlot] = gl->textureFrame;
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
  gl->residentTextureBytes += uploadBytes;
  gl->textureGpuBytes[pageId] = uploadBytes;
  gl->textureLoaded[pageId] = true;
  gl->textureLastUsedFrame[pageId] = gl->textureFrame;
  if (gl->base.runner != nullptr && gl->base.runner->inGuiPass)
    gl->textureGuiProtectedUntil[pageId] = gl->textureFrame + 3U;
  PizzaVitaDiagnostics_noteTextureUpload(&gl->diagnostics);
  uint64_t uploadElapsed = sceKernelGetProcessTimeWide() - uploadBegin;
  PizzaVitaDiagnostics_addTextureUploadMicros(&gl->diagnostics, uploadElapsed);
  PizzaVitaRoomDiagnostics_noteUpload(&gl->roomDiagnostics, uploadBytes,
                                      uploadElapsed, pageId);
  gl->frameTextureUploadMicros += uploadElapsed;
  gl->frameTextureUploads++;
  vitaModernTextureLog(pageId, width, height, "upload_bc3");
#if !defined(PIZZA_19_PLUS)
  if (uploadElapsed >= 16000U) {
    char timing[192];
    snprintf(timing, sizeof(timing),
             "BC3_UPLOAD page=%u payload_us=%llu gpu_call_us=%llu "
             "total_us=%llu ram_hit=%d slots=%d",
             pageId, (unsigned long long)payloadMicros,
             (unsigned long long)gpuUploadMicros,
             (unsigned long long)uploadElapsed, payloadWasCached,
             PIZZA_BC3_RAM_SLOTS);
    vitaModernLog(timing);
  }
#else
  (void)payloadMicros;
  (void)gpuUploadMicros;
  (void)payloadWasCached;
#endif
  fprintf(stderr, "GL: Loaded TXTR page %u (%dx%d BC3)\n", pageId, width,
          height);
  return 1;
}
#endif

// Lazily decodes and uploads a TXTR page on first access.
// Returns true if the texture is ready, false if it failed to decode.
bool GLRenderer_ensureTextureLoaded(GLRenderer *gl, uint32_t pageId) {
  if (pageId >= gl->textureCount)
    return false;
#ifdef PLATFORM_VITA
  bool forceGuiPromotion = false;
#endif
  if (gl->textureLoaded[pageId]) {
#ifdef PLATFORM_VITA
    if (pageId < gl->originalTexturePageCount) {
      gl->textureLastUsedFrame[pageId] = gl->textureFrame;
      if (gl->base.runner != nullptr && gl->base.runner->inGuiPass)
        gl->textureGuiProtectedUntil[pageId] = gl->textureFrame + 3U;
    }
#endif
    return (gl->textureWidths[pageId] != 0);
  }
#ifdef PLATFORM_VITA
  if (pageId < gl->originalTexturePageCount && !forceGuiPromotion &&
      !TextureCachePolicy_shouldAttempt(gl->textureFrame,
                                        gl->textureLastUsedFrame[pageId],
                                        gl->textureCacheBlockedFrame))
    return false;
#endif

#ifdef PLATFORM_VITA
  if (gl->roomManifestLoaded && pageId < gl->originalTexturePageCount &&
      !gl->textureManifestCore[pageId] && !gl->textureManifestGui[pageId] &&
      !gl->textureManifestCurrentRoom[pageId] &&
      !gl->textureManifestPreload[pageId] &&
      !gl->textureManifestUnexpectedLogged[pageId]) {
    gl->textureManifestUnexpectedLogged[pageId] = true;
    char missLine[144];
    snprintf(missLine, sizeof(missLine),
             "ROOM_STREAM lazy_unexpected page=%u room=%s", pageId,
             gl->base.runner != nullptr &&
                     gl->base.runner->currentRoom != nullptr
                 ? gl->base.runner->currentRoom->name
                 : "<none>");
    vitaModernLog(missLine);
  }
#endif
  DataWin *dw = gl->base.dataWin;
  Texture *txtr = &dw->txtr.textures[pageId];

#ifdef PLATFORM_VITA
  uint64_t uploadBegin = sceKernelGetProcessTimeWide();
  int bc3Status = vitaModernTryUploadBc3(gl, txtr, pageId);
  if (bc3Status > 0)
    return true;
  if (bc3Status < 0)
    return false;
#endif

  int w = 0, h = 0;
  uint8_t *pixels = nullptr;
#ifdef PLATFORM_VITA
  int logicalW = 0, logicalH = 0;
  PizzaTextureQuality loadedQuality =
      vitaModernEffectiveTextureQualityForPage(gl, pageId);
  // Budget preflight happens before reading multi-megabyte prepared files
  // from storage.
  if (pageId < gl->originalTexturePageCount &&
      gl->textureManifestWidth != nullptr &&
      gl->textureManifestHeight != nullptr) {
    uint32_t manifestLogicalW = gl->textureManifestWidth[pageId];
    uint32_t manifestLogicalH = gl->textureManifestHeight[pageId];
    if (manifestLogicalW == 0 || manifestLogicalH == 0) {
      int probeW = 0, probeH = 0, probeLW = 0, probeLH = 0;
      if (vitaModernProbePreparedTexture(txtr, pageId, loadedQuality, &probeW,
                                         &probeH, &probeLW, &probeLH)) {
        manifestLogicalW = (uint32_t)probeLW;
        manifestLogicalH = (uint32_t)probeLH;
        gl->textureManifestWidth[pageId] = (uint16_t)probeLW;
        gl->textureManifestHeight[pageId] = (uint16_t)probeLH;
      }
    }
    if (manifestLogicalW > 0 && manifestLogicalH > 0) {
      uint32_t targetW = PizzaTextureQuality_physicalExtent(manifestLogicalW,
                                                            loadedQuality, 4);
      uint32_t targetH = PizzaTextureQuality_physicalExtent(manifestLogicalH,
                                                            loadedQuality, 4);
      uint64_t estimatedBytes =
          (loadedQuality == PIZZA_TEXTURE_QUALITY_HIGH &&
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY) || defined(PIZZA_DEMO_2021)
           false &&
#endif
           PizzaVitaTexturePolicy_useBc3ForPage(pageId, targetW, targetH, true))
              ? PizzaVitaTexturePolicy_bc3Bytes(targetW, targetH)
              : PizzaVitaTexturePolicy_r444Bytes(targetW, targetH);
      if (!vitaModernReserveTextureBytes(gl, pageId, estimatedBytes)) {
        vitaModernDeferTexture(gl, pageId, (int)targetW, (int)targetH,
                               estimatedBytes);
        return false;
      }
    }
  }
#if defined(WOH_VITA)
  bool skipLegacyR444 = (pageId == 3U);
#else
  bool skipLegacyR444 = false;
#endif
  uint16_t *prepared =
      skipLegacyR444
          ? nullptr
          : vitaModernLoadPreparedTexture(gl, txtr, pageId, loadedQuality, &w,
                                          &h, &logicalW, &logicalH);
  if (prepared == nullptr && loadedQuality != PIZZA_TEXTURE_QUALITY_HIGH) {
    int highW = 0, highH = 0;
    uint16_t *highPrepared = vitaModernLoadPreparedTexture(
        gl, txtr, pageId, PIZZA_TEXTURE_QUALITY_HIGH, &highW, &highH, nullptr,
        nullptr);
    if (highPrepared != nullptr) {
      prepared = vitaModernDownscaleR444Nearest(highPrepared, highW, highH,
                                                loadedQuality, &w, &h);
      free(highPrepared);
      if (prepared != nullptr) {
        logicalW = highW;
        logicalH = highH;
        vitaModernSavePreparedTexture(txtr, pageId, loadedQuality, w, h,
                                      logicalW, logicalH, prepared);
        vitaModernTextureLog(pageId, w, h, "profile_derived_from_high");
      }
    }
  }
  if (prepared != nullptr)
    vitaModernTextureLog(pageId, w, h, "prepared_cache_hit");
  if (prepared == nullptr)
#endif
  {
#ifdef PLATFORM_VITA
    uint32_t preflightDim =
        PizzaTextureQuality_physicalExtent(2048U, loadedQuality, 4);
    uint64_t preflightSoftwareBytes =
        (loadedQuality == PIZZA_TEXTURE_QUALITY_HIGH &&
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY) || defined(PIZZA_DEMO_2021)
         false &&
#endif
         PizzaVitaTexturePolicy_useBc3ForPage(pageId, preflightDim,
                                              preflightDim, true))
            ? PizzaVitaTexturePolicy_bc3Bytes(preflightDim, preflightDim)
            : PizzaVitaTexturePolicy_r444Bytes(preflightDim, preflightDim);
    if (!vitaModernReserveTextureBytes(gl, pageId, preflightSoftwareBytes)) {
      vitaModernDeferTexture(gl, pageId, (int)preflightDim, (int)preflightDim,
                             preflightSoftwareBytes);
      return false;
    }
#endif
    DataWin_loadTxtrIfNeeded(dw, pageId);
    bool gm2022_5 = DataWin_isVersionAtLeast(dw, 2022, 5, 0, 0);
    pixels = ImageDecoder_decodeToRgba(txtr->blobData, (size_t)txtr->blobSize,
                                       gm2022_5, &w, &h);
#ifdef PLATFORM_VITA
    if (pixels != nullptr) {
      vitaModernApplyTxtrPatch(pageId, pixels, w, h);
      logicalW = w;
      logicalH = h;
    }
#endif
  }
#ifdef PLATFORM_VITA
  if (prepared == nullptr && pixels != nullptr)
    vitaModernTextureLog(pageId, w, h, "runtime_decode");
  if (pixels == nullptr && prepared == nullptr) {
#else
  if (pixels == nullptr) {
#endif
    fprintf(stderr, "GL: Failed to decode TXTR page %u\n", pageId);
    gl->textureLoaded[pageId] = false;
#ifdef PLATFORM_VITA
    if (pageId < gl->originalTexturePageCount) {
      if (gl->textureLastUsedFrame[pageId] == 0 ||
          (uint32_t)(gl->textureFrame - gl->textureLastUsedFrame[pageId]) >
              1U ||
          (gl->textureFrame % 300U) == 0)
        vitaModernTextureLog(pageId, 0, 0, "decode_failed");
      gl->textureLastUsedFrame[pageId] = gl->textureFrame;
    }
#endif
    return false;
  }
  if (pixels != nullptr && !txtr->mapped) {
    free(txtr->blobData);
    txtr->blobData = nullptr;
  }

  gl->textureWidths[pageId] = w;
  gl->textureHeights[pageId] = h;

#ifdef PLATFORM_VITA
  if (logicalW <= 0)
    logicalW = w;
  if (logicalH <= 0)
    logicalH = h;
  if (pageId < gl->originalTexturePageCount &&
      gl->textureManifestWidth != nullptr &&
      gl->textureManifestHeight != nullptr) {
    gl->textureManifestWidth[pageId] = (uint16_t)logicalW;
    gl->textureManifestHeight[pageId] = (uint16_t)logicalH;
  }
  if (prepared == nullptr && loadedQuality == PIZZA_TEXTURE_QUALITY_HIGH &&
      !vitaModernPageHasPatch(pageId) &&
#if defined(WOH_VITA)
      pageId != 3U &&
#endif
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY) || defined(PIZZA_DEMO_2021)
      false &&
#endif
      PizzaVitaTexturePolicy_useBc3ForPage(pageId, (uint32_t)w, (uint32_t)h,
                                           true)) {
    uint64_t bc3Bytes = 0;
    uint8_t *bc3Payload =
        vitaModernCompressAndSaveBc3(txtr, pageId, w, h, pixels, &bc3Bytes);
    if (bc3Payload != nullptr) {
      free(pixels);
      pixels = nullptr;
      if (!vitaModernReserveTextureBytes(gl, pageId, bc3Bytes)) {
        free(bc3Payload);
        vitaModernDeferTexture(gl, pageId, w, h, bc3Bytes);
        return false;
      }
      gl->textureWidths[pageId] = logicalW;
      gl->textureHeights[pageId] = logicalH;
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, gl->glTextures[pageId]);
      while (glGetError() != GL_NO_ERROR) {
      }
      glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT,
                             w, h, 0, (GLsizei)bc3Bytes, bc3Payload);
#if defined(PLATFORM_VITA)
      sceGxmTransferFinish();
#endif
      if (glGetError() == GL_NO_ERROR) {
        free(bc3Payload);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        gl->residentTextureBytes += bc3Bytes;
        gl->textureGpuBytes[pageId] = bc3Bytes;
        gl->texturePhysicalWidths[pageId] = w;
        gl->texturePhysicalHeights[pageId] = h;
        gl->textureLoadedQuality[pageId] = (uint8_t)PIZZA_TEXTURE_QUALITY_HIGH;
        gl->textureLastUsedFrame[pageId] = gl->textureFrame;
        if (gl->base.runner != nullptr && gl->base.runner->inGuiPass)
          gl->textureGuiProtectedUntil[pageId] = gl->textureFrame + 3U;
        gl->textureLoaded[pageId] = true;
        PizzaVitaDiagnostics_noteTextureUpload(&gl->diagnostics);
        uint64_t uploadElapsed = sceKernelGetProcessTimeWide() - uploadBegin;
        PizzaVitaDiagnostics_addTextureUploadMicros(&gl->diagnostics,
                                                    uploadElapsed);
        PizzaVitaRoomDiagnostics_noteUpload(&gl->roomDiagnostics, bc3Bytes,
                                            uploadElapsed, pageId);
        gl->frameTextureUploadMicros += uploadElapsed;
        gl->frameTextureUploads++;
        vitaModernTextureLog(pageId, w, h, "upload_bc3_runtime");
        return true;
      }
      free(bc3Payload);
      vitaModernTextureLog(pageId, w, h, "bc3_runtime_upload_failed");
      glDeleteTextures(1, &gl->glTextures[pageId]);
      glGenTextures(1, &gl->glTextures[pageId]);
      gl->textureLoaded[pageId] = false;
      gl->textureWidths[pageId] = 0;
      gl->textureHeights[pageId] = 0;
      gl->texturePhysicalWidths[pageId] = 0;
      gl->texturePhysicalHeights[pageId] = 0;
      PizzaVitaRoomDiagnostics_noteAllocationFailure(&gl->roomDiagnostics);
      return false;
    }
  }
#if defined(WOH_VITA)
  if (pageId == 3U && prepared == nullptr && pixels != nullptr) {
    wohExtractPaletteTablesFromPage3(dw, pixels, w, h);
    gl->textureWidths[pageId] = logicalW;
    gl->textureHeights[pageId] = logicalH;
    uint64_t rgbaBytes = (uint64_t)w * (uint64_t)h * 4ULL;
    if (!vitaModernReserveTextureBytes(gl, pageId, rgbaBytes)) {
      free(pixels);
      vitaModernDeferTexture(gl, pageId, w, h, rgbaBytes);
      return false;
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, gl->glTextures[pageId]);
    while (glGetError() != GL_NO_ERROR) {
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 pixels);
    bool uploadFailed = (glGetError() != GL_NO_ERROR) ||
                        (vglGetTexDataPointer(GL_TEXTURE_2D) == nullptr);
    free(pixels);
    pixels = nullptr;
    if (uploadFailed) {
      vitaModernTextureLog(pageId, w, h, "upload_rgba8888_failed");
      glDeleteTextures(1, &gl->glTextures[pageId]);
      glGenTextures(1, &gl->glTextures[pageId]);
      gl->textureLoaded[pageId] = false;
      gl->textureWidths[pageId] = 0;
      gl->textureHeights[pageId] = 0;
      return false;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    gl->residentTextureBytes += rgbaBytes;
    gl->textureGpuBytes[pageId] = rgbaBytes;
    gl->texturePhysicalWidths[pageId] = w;
    gl->texturePhysicalHeights[pageId] = h;
    gl->textureLoadedQuality[pageId] = (uint8_t)PIZZA_TEXTURE_QUALITY_HIGH;
    gl->textureLastUsedFrame[pageId] = gl->textureFrame;
    gl->textureLoaded[pageId] = true;
    vitaModernTextureLog(pageId, w, h, "upload_rgba8888_palette");
    return true;
  }
#endif
  uint64_t pixelCount = (uint64_t)w * (uint64_t)h;
  uint16_t *packed = prepared != nullptr ? prepared : (uint16_t *)pixels;
  if (prepared == nullptr) {
    for (uint64_t i = 0; i < pixelCount; ++i) {
      const uint8_t *src = &pixels[i * 4ULL];
      uint16_t a = src[3] == 0 ? 0 : (uint16_t)((src[3] + 15U) >> 4);
      if (a > 15U)
        a = 15U;
      packed[i] = (uint16_t)(((uint16_t)(src[0] >> 4) << 12) |
                             ((uint16_t)(src[1] >> 4) << 8) |
                             ((uint16_t)(src[2] >> 4) << 4) | a);
    }
    if (loadedQuality != PIZZA_TEXTURE_QUALITY_HIGH) {
      int dstW = 0, dstH = 0;
      uint16_t *downscaled = vitaModernDownscaleR444Nearest(
          packed, w, h, loadedQuality, &dstW, &dstH);
      if (downscaled != nullptr) {
        vitaModernSavePreparedTexture(txtr, pageId, loadedQuality, dstW, dstH,
                                      logicalW, logicalH, downscaled);
        prepared = downscaled;
        packed = downscaled;
        w = dstW;
        h = dstH;
      } else {
        vitaModernSavePreparedTexture(txtr, pageId, PIZZA_TEXTURE_QUALITY_HIGH,
                                      w, h, logicalW, logicalH, packed);
      }
    } else {
      vitaModernSavePreparedTexture(txtr, pageId, PIZZA_TEXTURE_QUALITY_HIGH, w,
                                    h, logicalW, logicalH, packed);
    }
  }
  gl->textureWidths[pageId] = logicalW;
  gl->textureHeights[pageId] = logicalH;
  uint64_t uploadBytes =
      PizzaVitaTexturePolicy_r444Bytes((uint32_t)w, (uint32_t)h);
  if (!vitaModernReserveTextureBytes(gl, pageId, uploadBytes)) {
    free(pixels);
    free(prepared);
    vitaModernDeferTexture(gl, pageId, w, h, uploadBytes);
    return false;
  }
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, gl->glTextures[pageId]);
  while (glGetError() != GL_NO_ERROR) {
  }
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA,
               GL_UNSIGNED_SHORT_4_4_4_4, packed);
  bool uploadFailed = (glGetError() != GL_NO_ERROR) ||
                      (vglGetTexDataPointer(GL_TEXTURE_2D) == nullptr);
  if (uploadFailed) {
    vitaModernTextureLog(pageId, w, h, "upload_failed_null_gpu_ptr");
    glDeleteTextures(1, &gl->glTextures[pageId]);
    glGenTextures(1, &gl->glTextures[pageId]);
    while (glGetError() != GL_NO_ERROR) {
    }
    free(pixels);
    free(prepared);
    gl->textureLoaded[pageId] = false;
    gl->textureWidths[pageId] = 0;
    gl->textureHeights[pageId] = 0;
    gl->texturePhysicalWidths[pageId] = 0;
    gl->texturePhysicalHeights[pageId] = 0;
    PizzaVitaRoomDiagnostics_noteAllocationFailure(&gl->roomDiagnostics);
    vitaModernDeferTexture(gl, pageId, w, h, uploadBytes);
    return false;
  }
  vitaModernTextureLog(pageId, w, h, "upload_rgba4444");
  gl->residentTextureBytes += uploadBytes;
  gl->textureGpuBytes[pageId] = uploadBytes;
  gl->texturePhysicalWidths[pageId] = w;
  gl->texturePhysicalHeights[pageId] = h;
  gl->textureLoadedQuality[pageId] = (uint8_t)loadedQuality;
  gl->textureLastUsedFrame[pageId] = gl->textureFrame;
  if (gl->base.runner != nullptr && gl->base.runner->inGuiPass)
    gl->textureGuiProtectedUntil[pageId] = gl->textureFrame + 3U;
  PizzaVitaDiagnostics_noteTextureUpload(&gl->diagnostics);
  uint64_t uploadElapsed = sceKernelGetProcessTimeWide() - uploadBegin;
  PizzaVitaDiagnostics_addTextureUploadMicros(&gl->diagnostics, uploadElapsed);
  PizzaVitaRoomDiagnostics_noteUpload(&gl->roomDiagnostics, uploadBytes,
                                      uploadElapsed, pageId);
  gl->frameTextureUploadMicros += uploadElapsed;
  gl->frameTextureUploads++;
#else
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, gl->glTextures[pageId]);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE,
               pixels);
#endif

  /* Publish residency only after the upload succeeded.  Deferred or failed
   * pages therefore keep the previous frame from observing a half-loaded
   * slot, which is especially visible as one-frame GUI/atlas flicker. */
  gl->textureLoaded[pageId] = true;

  free(pixels);
#ifdef PLATFORM_VITA
  free(prepared);
#endif

  bool isPOT = (w & (w - 1)) == 0 && (h & (h - 1)) == 0;
  GLint wrapMode = isPOT ? GL_REPEAT : GL_CLAMP_TO_EDGE;

  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrapMode);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrapMode);

  fprintf(stderr, "GL: Loaded TXTR page %u (%dx%d)\n", pageId, w, h);
  return true;
}

// Resolves a TPAG index to a loaded GL texture. Returns false if drawing
// should be skipped.
static bool resolveSpriteTexture(GLRenderer *gl, int32_t tpagIndex,
                                 TexturePageItem **outTpag, GLuint *outTexId,
                                 int32_t *outTexW, int32_t *outTexH) {
  if (outTexId)
    *outTexId = gl->whiteTexture;
  if (outTexW)
    *outTexW = 1;
  if (outTexH)
    *outTexH = 1;
  if (outTpag)
    *outTpag = nullptr;
  DataWin *dw = gl->base.dataWin;
  if (0 > tpagIndex || dw->tpag.count <= (uint32_t)tpagIndex)
    return false;
  TexturePageItem *tpag = &dw->tpag.items[tpagIndex];
  if (outTpag)
    *outTpag = tpag;
  int16_t pageId = tpag->texturePageId;
  if (0 > pageId || gl->textureCount <= (uint32_t)pageId)
    return false;
  if (!GLRenderer_ensureTextureLoaded(gl, (uint32_t)pageId)) {
#ifdef PLATFORM_VITA
    if (gl->base.runner != nullptr && gl->base.runner->inGuiPass)
      PizzaVitaDiagnostics_noteGuiTextureMiss(&gl->diagnostics);
#endif
    return false;
  }
#ifdef PLATFORM_VITA
  if (gl->base.runner != nullptr && gl->base.runner->inGuiPass)
    PizzaVitaDiagnostics_noteGuiDraw(&gl->diagnostics);
#endif
  if (outTexId)
    *outTexId = gl->glTextures[pageId];
  if (outTexW)
    *outTexW = gl->textureWidths[pageId];
  if (outTexH)
    *outTexH = gl->textureHeights[pageId];
  return true;
}

// Emits a single textured quad into the batch given 4 final screen-space
// corners (TL, TR, BR, BL), 4 UVs forming a rect (u0,v0)-(u1,v1), and a flat
// color/alpha. Handles texture rebinding and batch flushing.
static void emitTexturedQuad(GLRenderer *gl, GLuint texId, float x0, float y0,
                             float x1, float y1, float x2, float y2, float x3,
                             float y3, float u0, float v0, float u1, float v1,
                             uint8_t r0, uint8_t g0, uint8_t b0, uint8_t r1,
                             uint8_t g1, uint8_t b1, uint8_t r2, uint8_t g2,
                             uint8_t b2, uint8_t r3, uint8_t g3, uint8_t b3,
                             float alpha) {
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (s_deferredGuiCapturing) {
    float maxX = x0 > x1 ? x0 : x1;
    float minX = x0 < x1 ? x0 : x1;
    if (maxX < 0.0f || minX > (float)s_deferredGuiSurfW) {
      return;
    }
    if (s_deferredGuiQuadCount < DEFERRED_GUI_MAX_QUADS) {
      DeferredGuiQuad *q = &s_deferredGuiQuads[s_deferredGuiQuadCount++];
      q->texId = texId;
      q->x0 = x0; q->y0 = y0; q->x1 = x1; q->y1 = y1;
      q->x2 = x2; q->y2 = y2; q->x3 = x3; q->y3 = y3;
      q->u0 = u0; q->v0 = v0; q->u1 = u1; q->v1 = v1;
      q->r0 = r0; q->g0 = g0; q->b0 = b0;
      q->r1 = r1; q->g1 = g1; q->b1 = b1;
      q->r2 = r2; q->g2 = g2; q->b2 = b2;
      q->r3 = r3; q->g3 = g3; q->b3 = b3;
      q->alpha = alpha;
    }
    return;
  }
  if (s_staticSurfRecActive) {
    if (s_staticSurfRec.quadCount < STATIC_SURF_MAX_QUADS &&
        gl->base.currentShader < 0 && gl->currentBlendMode == bm_normal) {
      DeferredGuiQuad *q = &s_staticSurfRec.quads[s_staticSurfRec.quadCount++];
      q->texId = texId;
      q->x0 = x0; q->y0 = y0; q->x1 = x1; q->y1 = y1;
      q->x2 = x2; q->y2 = y2; q->x3 = x3; q->y3 = y3;
      q->u0 = u0; q->v0 = v0; q->u1 = u1; q->v1 = v1;
      q->r0 = r0; q->g0 = g0; q->b0 = b0;
      q->r1 = r1; q->g1 = g1; q->b1 = b1;
      q->r2 = r2; q->g2 = g2; q->b2 = b2;
      q->r3 = r3; q->g3 = g3; q->b3 = b3;
      q->alpha = alpha;
      return;
    }
    pt19_flushStaticSurfToFbo(gl, false);
  }
#endif
  flushIfNeededAndSetActiveState(gl, BATCHTYPE_QUAD, texId);

  Vertex *verts = gl->vertexData + gl->batchCount * VERTICES_PER_QUAD;
  uint8_t ca = floatToUnormByte(alpha);

  verts[0].x = x0;
  verts[0].y = y0;
  verts[0].u = u0;
  verts[0].v = v0;
  verts[0].r = vertexColor(r0);
  verts[0].g = vertexColor(g0);
  verts[0].b = vertexColor(b0);
  verts[0].a = vertexColor(ca);
  verts[1].x = x1;
  verts[1].y = y1;
  verts[1].u = u1;
  verts[1].v = v0;
  verts[1].r = vertexColor(r1);
  verts[1].g = vertexColor(g1);
  verts[1].b = vertexColor(b1);
  verts[1].a = vertexColor(ca);
  verts[2].x = x2;
  verts[2].y = y2;
  verts[2].u = u1;
  verts[2].v = v1;
  verts[2].r = vertexColor(r2);
  verts[2].g = vertexColor(g2);
  verts[2].b = vertexColor(b2);
  verts[2].a = vertexColor(ca);
  verts[3].x = x3;
  verts[3].y = y3;
  verts[3].u = u0;
  verts[3].v = v1;
  verts[3].r = vertexColor(r3);
  verts[3].g = vertexColor(g3);
  verts[3].b = vertexColor(b3);
  verts[3].a = vertexColor(ca);

  gl->batchCount++;
}

static void drawMultiColoredTextureWithTransform(
    GLRenderer *renderer, GLuint textureId, Matrix4f transform, float localX0,
    float localY0, float localX1, float localY1, float u0, float v0, float u1,
    float v1, uint8_t r0, uint8_t g0, uint8_t b0, uint8_t r1, uint8_t g1,
    uint8_t b1, uint8_t r2, uint8_t g2, uint8_t b2, uint8_t r3, uint8_t g3,
    uint8_t b3, float alpha) {
  float x0, y0, x1, y1, x2, y2, x3, y3;
  Matrix4f_transformPoint(&transform, localX0, localY0, &x0, &y0);
  Matrix4f_transformPoint(&transform, localX1, localY0, &x1, &y1);
  Matrix4f_transformPoint(&transform, localX1, localY1, &x2, &y2);
  Matrix4f_transformPoint(&transform, localX0, localY1, &x3, &y3);

  emitTexturedQuad(renderer, textureId, x0, y0, x1, y1, x2, y2, x3, y3, u0, v0,
                   u1, v1, r0, g0, b0, r1, g1, b1, r2, g2, b2, r3, g3, b3,
                   alpha);
}

static void drawTextureWithTransform(GLRenderer *renderer, GLuint textureId,
                                     Matrix4f transform, float localX0,
                                     float localY0, float localX1,
                                     float localY1, float u0, float v0,
                                     float u1, float v1, uint32_t color,
                                     float alpha) {
  uint8_t r = (uint8_t)BGR_R(color);
  uint8_t g = (uint8_t)BGR_G(color);
  uint8_t b = (uint8_t)BGR_B(color);

  drawMultiColoredTextureWithTransform(
      renderer, textureId, transform, localX0, localY0, localX1, localY1, u0,
      v0, u1, v1, r, g, b, r, g, b, r, g, b, r, g, b, alpha);
}

static void
drawTexture(GLRenderer *renderer, GLuint textureId, float x, float y,
            // Locals = the coordinate in relation to the sprite "frame" itself,
            // includes originX/originY and trimmed transparency
            float localX0, float localY0, float localX1, float localY1,
            float u0, float v0, float u1, float v1, float xscale, float yscale,
            float angleDeg, uint32_t color, float alpha) {
  if (angleDeg == 0.0f) {
    float x0 = x + localX0 * xscale;
    float y0 = y + localY0 * yscale;
    float x1 = x + localX1 * xscale;
    float y1 = y + localY1 * yscale;
    uint8_t r = (uint8_t)BGR_R(color);
    uint8_t g = (uint8_t)BGR_G(color);
    uint8_t b = (uint8_t)BGR_B(color);
    emitTexturedQuad(renderer, textureId, x0, y0, x1, y0, x1, y1, x0, y1, u0,
                     v0, u1, v1, r, g, b, r, g, b, r, g, b, r, g, b, alpha);
    return;
  }
  // Build 2D transform: T(x,y) * R(-angleDeg) * S(xscale, yscale)
  // GML rotation is counter-clockwise, OpenGL rotation is counter-clockwise,
  // but since we have Y-down, we negate the angle to get the correct visual
  // rotation
  float angleRad = -angleDeg * ((float)M_PI / 180.0f);
  Matrix4f transform = {0};
  Matrix4f_setTransform2D(&transform, x, y, xscale, yscale, angleRad);

  drawTextureWithTransform(renderer, textureId, transform, localX0, localY0,
                           localX1, localY1, u0, v0, u1, v1, color, alpha);
}

static void glDrawSprite(Renderer *renderer, int32_t tpagIndex, float x,
                         float y, float originX, float originY, float xscale,
                         float yscale, float angleDeg, uint32_t color,
                         float alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;
  DataWin *dw = renderer->dataWin;
  if (0 > tpagIndex || dw == nullptr || dw->tpag.count <= (uint32_t)tpagIndex)
    return;
  if (alpha <= 0.0f && renderer->currentShader < 0)
    return;
  TexturePageItem *tpag = &dw->tpag.items[tpagIndex];
  float localX0 = (float)tpag->targetX - originX;
  float localY0 = (float)tpag->targetY - originY;
  float localX1 = localX0 + (float)tpag->targetWidth;
  float localY1 = localY0 + (float)tpag->targetHeight;

  // View-frustum cull offscreen world sprites BEFORE touching
  // textures or flushing batches (axis-aligned exact bounds or rotated radial bound).
  if (renderer->runner != nullptr && !renderer->runner->inGuiPass &&
      renderer->runner->surfaceStack[0] == -1 && renderer->cameraCurrent >= 0) {
    const float *wm = renderer->gmlMatrices[MATRIX_WORLD].m;
    if (wm[0] == 1.0f && wm[5] == 1.0f && wm[1] == 0.0f && wm[4] == 0.0f &&
        wm[12] == 0.0f && wm[13] == 0.0f && wm[2] == 0.0f && wm[6] == 0.0f) {
      GMLCamera *camera =
          Runner_getCameraById(renderer->runner, renderer->cameraCurrent);
      float camMinX, camMinY, camMaxX, camMaxY;
      if (GMLCamera_getWorldCullBounds(camera, &camMinX, &camMinY, &camMaxX,
                                       &camMaxY)) {
        float minX, maxX, minY, maxY;
        if (angleDeg == 0.0f) {
          float wx0 = x + localX0 * xscale;
          float wx1 = x + localX1 * xscale;
          float wy0 = y + localY0 * yscale;
          float wy1 = y + localY1 * yscale;
          minX = wx0 < wx1 ? wx0 : wx1;
          maxX = wx0 > wx1 ? wx0 : wx1;
          minY = wy0 < wy1 ? wy0 : wy1;
          maxY = wy0 > wy1 ? wy0 : wy1;
        } else {
          float ax0 = fabsf(localX0 * xscale);
          float ax1 = fabsf(localX1 * xscale);
          float ay0 = fabsf(localY0 * yscale);
          float ay1 = fabsf(localY1 * yscale);
          float rad = (ax0 > ax1 ? ax0 : ax1) + (ay0 > ay1 ? ay0 : ay1);
          minX = x - rad;
          maxX = x + rad;
          minY = y - rad;
          maxY = y + rad;
        }
        const float margin = 64.0f;
        if (maxX < camMinX - margin || minX > camMaxX + margin ||
            maxY < camMinY - margin || minY > camMaxY + margin) {
          return;
        }
      }
    }
  }

  GLuint texId;
  int32_t texW, texH;
  if (!resolveSpriteTexture(gl, tpagIndex, &tpag, &texId, &texW, &texH))
    return;

  // Compute normalized UVs from TPAG source rect
  float u0 = (float)tpag->sourceX / (float)texW;
  float v0 = (float)tpag->sourceY / (float)texH;
  float u1 = (float)(tpag->sourceX + tpag->sourceWidth) / (float)texW;
  float v1 = (float)(tpag->sourceY + tpag->sourceHeight) / (float)texH;

  drawTexture(gl, texId, x, y, localX0, localY0, localX1, localY1, u0, v0, u1,
              v1, xscale, yscale, angleDeg, color, alpha);
}

static void drawTiled(GLRenderer *gl, GLuint texId, float gridX, float gridY,
                      float tileW, float tileH, bool tileX, bool tileY,
                      float roomW, float roomH, float quadOffsetX0, float quadW,
                      float quadOffsetY0, float quadH, float u0, float v0,
                      float u1, float v1, uint32_t color, float alpha) {
  if (0 >= tileW || 0 >= tileH)
    return;

  float startX, endX, startY, endY;
  if (tileX) {
    startX = fmodf(gridX, tileW);
    if (startX > 0)
      startX -= tileW;
    endX = roomW;
  } else {
    startX = gridX;
    endX = startX + tileW;
  }
  if (tileY) {
    startY = fmodf(gridY, tileH);
    if (startY > 0)
      startY -= tileH;
    endY = roomH;
  } else {
    startY = gridY;
    endY = startY + tileH;
  }

  // Active camera / GUI viewport clipping: Clip tiled extent to visible AABB
  float visMinX = 0.0f, visMaxX = roomW;
  float visMinY = 0.0f, visMaxY = roomH;
  bool hasClip = false;

  if (gl->base.runner != nullptr) {
    Runner *runner = gl->base.runner;
    if (runner->inGuiPass) {
      visMinX = 0.0f;
      visMinY = 0.0f;
      visMaxX = runner->guiWidth > 0 ? (float)runner->guiWidth : 960.0f;
      visMaxY = runner->guiHeight > 0 ? (float)runner->guiHeight : 540.0f;
      hasClip = true;
    } else {
      GMLCamera *camera =
          Runner_getCameraById(runner, runner->renderer->cameraCurrent);
      if (camera != nullptr && camera->viewWidth > 0 &&
          camera->viewHeight > 0) {
        // Only pad by any sprite overhang outside [0, tileW]x[0, tileH];
        // the floorf() snap below already keeps the tile containing visMin.
        float padLeft = (quadOffsetX0 < 0.0f) ? -quadOffsetX0 : 0.0f;
        float padRight =
            (quadOffsetX0 + quadW > tileW) ? (quadOffsetX0 + quadW - tileW) : 0.0f;
        float padTop = (quadOffsetY0 < 0.0f) ? -quadOffsetY0 : 0.0f;
        float padBottom =
            (quadOffsetY0 + quadH > tileH) ? (quadOffsetY0 + quadH - tileH) : 0.0f;
        visMinX = (float)camera->viewX - padRight;
        visMinY = (float)camera->viewY - padBottom;
        visMaxX = (float)(camera->viewX + camera->viewWidth) + padLeft;
        visMaxY = (float)(camera->viewY + camera->viewHeight) + padTop;
        hasClip = true;
      }
    }
  }

  if (!hasClip) {
    // Fallback: Clip tiled extent to the world-space AABB of what the active
    // projection can see.
    const Matrix4f *projection =
        &gl->base.gmlMatrices[MATRIX_WORLD_VIEW_PROJECTION];
    Matrix4f invProjection;
    if (Matrix4f_isAffine2D(projection) &&
        Matrix4f_inverse(&invProjection, projection)) {
      static const float ndcCorners[4][2] = {
          {-1.0f, -1.0f}, {1.0f, -1.0f}, {-1.0f, 1.0f}, {1.0f, 1.0f}};
      repeat(4, i) {
        float wx, wy;
        Matrix4f_transformPoint(&invProjection, ndcCorners[i][0],
                                ndcCorners[i][1], &wx, &wy);
        if (i == 0 || wx < visMinX)
          visMinX = wx;
        if (i == 0 || wx > visMaxX)
          visMaxX = wx;
        if (i == 0 || wy < visMinY)
          visMinY = wy;
        if (i == 0 || wy > visMaxY)
          visMaxY = wy;
      }
      hasClip = true;
    }
  }

  if (hasClip) {
    if (tileX) {
      // Snap start forward by whole tiles so the tile containing visMinX is
      // kept
      if (visMinX > startX)
        startX += floorf((visMinX - startX) / tileW) * tileW;
      if (visMaxX < endX)
        endX = visMaxX;
    }
    if (tileY) {
      if (visMinY > startY)
        startY += floorf((visMinY - startY) / tileH) * tileH;
      if (visMaxY < endY)
        endY = visMaxY;
    }
  }
  if (startX >= endX || startY >= endY)
    return;

  uint8_t r = (uint8_t)BGR_R(color), g = (uint8_t)BGR_G(color),
          b = (uint8_t)BGR_B(color);

  // Integer tile counts avoid FP-comparison drift; the inner break handles
  // overshoot at the boundary
  int32_t tilesX = (int32_t)((endX - startX) / tileW) + 1;
  int32_t tilesY = (int32_t)((endY - startY) / tileH) + 1;
  if (0 >= tilesX || 0 >= tilesY)
    return;

  bool fullTileW = fabsf(quadW - tileW) < 0.001f;
  bool fullTileH = fabsf(quadH - tileH) < 0.001f;

  repeat(tilesY, iy) {
    float dy = startY + (float)iy * tileH;
    if (dy >= endY)
      break;
    float vy0 = dy + quadOffsetY0;
    float vy1 = fullTileH ? (startY + (float)(iy + 1) * tileH + quadOffsetY0)
                          : (vy0 + quadH);
    repeat(tilesX, ix) {
      float dx = startX + (float)ix * tileW;
      if (dx >= endX)
        break;
      float vx0 = dx + quadOffsetX0;
      float vx1 = fullTileW ? (startX + (float)(ix + 1) * tileW + quadOffsetX0)
                            : (vx0 + quadW);
      emitTexturedQuad(gl, texId, vx0, vy0, vx1, vy0, vx1, vy1, vx0, vy1, u0,
                       v0, u1, v1, r, g, b, r, g, b, r, g, b, r, g, b, alpha);
    }
  }
}

static void glDrawSpriteTiled(Renderer *renderer, int32_t tpagIndex,
                              float originX, float originY, float x, float y,
                              float xscale, float yscale, bool tileX,
                              bool tileY, float roomW, float roomH,
                              uint32_t color, float alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;
  TexturePageItem *tpag;
  GLuint texId;
  int32_t texW, texH;
  if (!resolveSpriteTexture(gl, tpagIndex, &tpag, &texId, &texW, &texH))
    return;

  float axScale = fabsf(xscale);
  float ayScale = fabsf(yscale);
  float tileW = (float)tpag->boundingWidth * axScale;
  float tileH = (float)tpag->boundingHeight * ayScale;

  float epsU = 1e-4f / (float)texW;
  float epsV = 1e-4f / (float)texH;
  float u0 = (float)tpag->sourceX / (float)texW + epsU;
  float v0 = (float)tpag->sourceY / (float)texH + epsV;
  float u1 = (float)(tpag->sourceX + tpag->sourceWidth) / (float)texW - epsU;
  float v1 = (float)(tpag->sourceY + tpag->sourceHeight) / (float)texH - epsV;

  // Use targetWidth/Height (draw size in bounding rect), not
  // sourceWidth/Height (texture sample size). They differ when the texture
  // was auto-downscaled by GMS to fit a texture page.
  float localX0 = (float)tpag->targetX - originX;
  float localY0 = (float)tpag->targetY - originY;
  // Per-tile quad origin = grid cell (dx) + originX*axScale (cancels the grid
  // anchor) + xscale*localX0
  float quadOffX0 = originX * axScale + xscale * localX0;
  float quadOffY0 = originY * ayScale + yscale * localY0;
  float quadW = xscale * (float)tpag->targetWidth;
  float quadH = yscale * (float)tpag->targetHeight;

  drawTiled(gl, texId, x - originX * axScale, y - originY * ayScale, tileW,
            tileH, tileX, tileY, roomW, roomH, quadOffX0, quadW, quadOffY0,
            quadH, u0, v0, u1, v1, color, alpha);
}

static bool glDrawMaskedTiledSprite(Renderer *renderer, int32_t maskTpagIndex,
                                    int32_t bgTpagIndex, float bgOriginX,
                                    float bgOriginY, float x, float y, float w,
                                    float h, float texX, float texY,
                                    float alpha) {
#if defined(PLATFORM_VITA)
  GLRenderer *gl = (GLRenderer *)renderer;
  if (gl->grannyMaskProgram == 0 || w <= 0.0f || h <= 0.0f)
    return false;

  TexturePageItem *maskTpag = nullptr;
  GLuint maskTexId = 0;
  int32_t maskTexW = 0, maskTexH = 0;
  if (!resolveSpriteTexture(gl, maskTpagIndex, &maskTpag, &maskTexId, &maskTexW,
                            &maskTexH))
    return true;

  TexturePageItem *bgTpag = nullptr;
  GLuint bgTexId = 0;
  int32_t bgTexW = 0, bgTexH = 0;
  if (!resolveSpriteTexture(gl, bgTpagIndex, &bgTpag, &bgTexId, &bgTexW,
                            &bgTexH))
    return true;

  if (maskTpag->sourceWidth == 0 || maskTpag->sourceHeight == 0 ||
      bgTpag->sourceWidth == 0 || bgTpag->sourceHeight == 0 ||
      bgTpag->boundingWidth == 0 || bgTpag->boundingHeight == 0)
    return true;

  flushBatch(gl);

  static bool loggedFirstGrannyDraw = false;
  if (!loggedFirstGrannyDraw) {
    char gline[128];
    snprintf(gline, sizeof(gline),
             "GRANNY_MASK first_draw_begin size=%.0fx%.0f mask=%u bg=%u", w, h,
             (unsigned)maskTexId, (unsigned)bgTexId);
    vitaModernLog(gline);
  }

  float maskU0 = (float)maskTpag->sourceX / (float)maskTexW;
  float maskV0 = (float)maskTpag->sourceY / (float)maskTexH;
  float maskU1 =
      (float)(maskTpag->sourceX + maskTpag->sourceWidth) / (float)maskTexW;
  float maskV1 =
      (float)(maskTpag->sourceY + maskTpag->sourceHeight) / (float)maskTexH;

  float epsU = 0.5f / (float)bgTexW;
  float epsV = 0.5f / (float)bgTexH;
  float bgU0 = (float)bgTpag->sourceX / (float)bgTexW + epsU;
  float bgV0 = (float)bgTpag->sourceY / (float)bgTexH + epsV;
  float bgU1 =
      (float)(bgTpag->sourceX + bgTpag->sourceWidth) / (float)bgTexW - epsU;
  float bgV1 =
      (float)(bgTpag->sourceY + bgTpag->sourceHeight) / (float)bgTexH - epsV;

  Matrix4f flippedWvp = renderer->gmlMatrices[MATRIX_WORLD_VIEW_PROJECTION];
  Matrix4f_flipClipY(&flippedWvp);

  glUseProgram(gl->grannyMaskProgram);
  if (gl->grannyUniformWvp != -1)
    glUniformMatrix4fv(gl->grannyUniformWvp, 1, GL_FALSE, flippedWvp.m);
  if (gl->grannyUniformMaskTex != -1)
    glUniform1i(gl->grannyUniformMaskTex, 0);
  if (gl->grannyUniformBgTex != -1)
    glUniform1i(gl->grannyUniformBgTex, 1);
  if (gl->grannyUniformMaskUv != -1)
    glUniform4f(gl->grannyUniformMaskUv, maskU0, maskV0, maskU1 - maskU0,
                maskV1 - maskV0);
  if (gl->grannyUniformBgUv != -1)
    glUniform4f(gl->grannyUniformBgUv, bgU0, bgV0, bgU1 - bgU0, bgV1 - bgV0);
  if (gl->grannyUniformQuadSize != -1)
    glUniform2f(gl->grannyUniformQuadSize, w, h);
  if (gl->grannyUniformTileOffset != -1)
    glUniform2f(gl->grannyUniformTileOffset, texX - bgOriginX,
                texY - bgOriginY);
  if (gl->grannyUniformTileSize != -1)
    glUniform2f(gl->grannyUniformTileSize, (float)bgTpag->boundingWidth,
                (float)bgTpag->boundingHeight);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, maskTexId);
  if (vglGetTexDataPointer(GL_TEXTURE_2D) == nullptr)
    glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);

  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, bgTexId);
  if (vglGetTexDataPointer(GL_TEXTURE_2D) == nullptr)
    glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);

  uint8_t ca = floatToUnormByte(alpha);
  Vertex *verts = gl->vertexData;
  verts[0].x = x;
  verts[0].y = y;
  verts[0].u = maskU0;
  verts[0].v = maskV0;
  verts[0].r = 255;
  verts[0].g = 255;
  verts[0].b = 255;
  verts[0].a = ca;

  verts[1].x = x + w;
  verts[1].y = y;
  verts[1].u = maskU1;
  verts[1].v = maskV0;
  verts[1].r = 255;
  verts[1].g = 255;
  verts[1].b = 255;
  verts[1].a = ca;

  verts[2].x = x + w;
  verts[2].y = y + h;
  verts[2].u = maskU1;
  verts[2].v = maskV1;
  verts[2].r = 255;
  verts[2].g = 255;
  verts[2].b = 255;
  verts[2].a = ca;

  verts[3].x = x;
  verts[3].y = y + h;
  verts[3].u = maskU0;
  verts[3].v = maskV1;
  verts[3].r = 255;
  verts[3].g = 255;
  verts[3].b = 255;
  verts[3].a = ca;

  glBindBuffer(GL_ARRAY_BUFFER, gl->vbo);
  glBufferData(GL_ARRAY_BUFFER, 4 * sizeof(Vertex), verts, GL_STREAM_DRAW);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl->ebo);
  int32_t stride = sizeof(Vertex);
  glVertexAttribPointer(gl->grannyPosAttrib, 2, GL_FLOAT, GL_FALSE, stride,
                        (void *)offsetof(Vertex, x));
  glEnableVertexAttribArray(gl->grannyPosAttrib);
  glVertexAttribPointer(gl->grannyColorAttrib, 4, VERTEX_COLOR_TYPE,
                        VERTEX_COLOR_NORMALIZED, stride,
                        (void *)offsetof(Vertex, r));
  glEnableVertexAttribArray(gl->grannyColorAttrib);
  glVertexAttribPointer(gl->grannyTexCoordAttrib, 2, GL_FLOAT, GL_FALSE, stride,
                        (void *)offsetof(Vertex, u));
  glEnableVertexAttribArray(gl->grannyTexCoordAttrib);

  glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);

  glDisableVertexAttribArray(gl->grannyPosAttrib);
  glDisableVertexAttribArray(gl->grannyColorAttrib);
  glDisableVertexAttribArray(gl->grannyTexCoordAttrib);

  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
  glActiveTexture(GL_TEXTURE0);
  gl->currentTextureId = 0;
  glShaderSettingsRefresh(renderer);
  if (!loggedFirstGrannyDraw) {
    loggedFirstGrannyDraw = true;
    vitaModernLog("GRANNY_MASK first_draw_done");
  }
  return true;
#else
  (void)renderer;
  (void)maskTpagIndex;
  (void)bgTpagIndex;
  (void)bgOriginX;
  (void)bgOriginY;
  (void)x;
  (void)y;
  (void)w;
  (void)h;
  (void)texX;
  (void)texY;
  (void)alpha;
  return false;
#endif
}

static void glDrawSpritePart(Renderer *renderer, int32_t tpagIndex,
                             int32_t srcOffX, int32_t srcOffY, int32_t srcW,
                             int32_t srcH, float x, float y, float xscale,
                             float yscale, float angleDeg, float pivotX,
                             float pivotY, uint32_t color, float alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;
  DataWin *dw = renderer->dataWin;

  if (0 > tpagIndex || dw->tpag.count <= (uint32_t)tpagIndex)
    return;

  if (angleDeg == 0.0f && renderer->runner != nullptr &&
      !renderer->runner->inGuiPass && renderer->runner->surfaceStack[0] == -1 &&
      renderer->cameraCurrent >= 0) {
    const float *wm = renderer->gmlMatrices[MATRIX_WORLD].m;
    if (wm[0] == 1.0f && wm[5] == 1.0f && wm[1] == 0.0f && wm[4] == 0.0f &&
        wm[12] == 0.0f && wm[13] == 0.0f && wm[2] == 0.0f && wm[6] == 0.0f) {
      GMLCamera *camera =
          Runner_getCameraById(renderer->runner, renderer->cameraCurrent);
      float camMinX, camMinY, camMaxX, camMaxY;
      if (GMLCamera_getWorldCullBounds(camera, &camMinX, &camMinY, &camMaxX,
                                       &camMaxY)) {
        float wx0 = x;
        float wx1 = x + (float)srcW * xscale;
        float wy0 = y;
        float wy1 = y + (float)srcH * yscale;
        float minX = (wx0 < wx1) ? wx0 : wx1;
        float maxX = (wx0 > wx1) ? wx0 : wx1;
        float minY = (wy0 < wy1) ? wy0 : wy1;
        float maxY = (wy0 > wy1) ? wy0 : wy1;
        if (maxX < camMinX || minX > camMaxX || maxY < camMinY ||
            minY > camMaxY) {
          return;
        }
      }
    }
  }

  TexturePageItem *tpag = &dw->tpag.items[tpagIndex];
  int16_t pageId = tpag->texturePageId;
  if (0 > pageId || gl->textureCount <= (uint32_t)pageId)
    return;
  if (!GLRenderer_ensureTextureLoaded(gl, (uint32_t)pageId))
    return;

  GLuint texId = gl->glTextures[pageId];
  int32_t texW = gl->textureWidths[pageId];
  int32_t texH = gl->textureHeights[pageId];

  // Compute UVs for the sub-region within the atlas
  float invW = 1.0f / (float)texW;
  float invH = 1.0f / (float)texH;
  float u0 = (float)(tpag->sourceX + srcOffX) * invW;
  float v0 = (float)(tpag->sourceY + srcOffY) * invH;
  float u1 = (float)(tpag->sourceX + srcOffX + srcW) * invW;
  float v1 = (float)(tpag->sourceY + srcOffY + srcH) * invH;

  // Convert BGR color to RGB bytes
  uint8_t r = (uint8_t)BGR_R(color), g = (uint8_t)BGR_G(color),
          b = (uint8_t)BGR_B(color);

  // Quad corners (no origin offset - draw_sprite_part ignores sprite origin)
  float cx0, cy0, cx1, cy1, cx2, cy2, cx3, cy3;
  if (angleDeg == 0.0f) {
    cx0 = x;
    cy0 = y;
    cx1 = x + (float)srcW * xscale;
    cy1 = y;
    cx2 = x + (float)srcW * xscale;
    cy2 = y + (float)srcH * yscale;
    cx3 = x;
    cy3 = y + (float)srcH * yscale;
  } else {
    float angleRad = -angleDeg * ((float)M_PI / 180.0f);
    float cosA = cosf(angleRad);
    float sinA = sinf(angleRad);
    float qx0 = x, qy0 = y;
    float qx1 = x + (float)srcW * xscale, qy1 = y;
    float qx2 = x + (float)srcW * xscale, qy2 = y + (float)srcH * yscale;
    float qx3 = x, qy3 = y + (float)srcH * yscale;
    float dx, dy;
    dx = qx0 - pivotX;
    dy = qy0 - pivotY;
    cx0 = cosA * dx - sinA * dy + pivotX;
    cy0 = sinA * dx + cosA * dy + pivotY;
    dx = qx1 - pivotX;
    dy = qy1 - pivotY;
    cx1 = cosA * dx - sinA * dy + pivotX;
    cy1 = sinA * dx + cosA * dy + pivotY;
    dx = qx2 - pivotX;
    dy = qy2 - pivotY;
    cx2 = cosA * dx - sinA * dy + pivotX;
    cy2 = sinA * dx + cosA * dy + pivotY;
    dx = qx3 - pivotX;
    dy = qy3 - pivotY;
    cx3 = cosA * dx - sinA * dy + pivotX;
    cy3 = sinA * dx + cosA * dy + pivotY;
  }

  emitTexturedQuad(gl, texId, cx0, cy0, cx1, cy1, cx2, cy2, cx3, cy3, u0, v0,
                   u1, v1, r, g, b, r, g, b, r, g, b, r, g, b, alpha);
}

static void glDrawTileLayer(Renderer *renderer, int32_t tpagIndex,
                            const uint32_t *tileData, uint32_t tilesX,
                            int32_t firstTx, int32_t firstTy, int32_t lastTx,
                            int32_t lastTy, uint32_t tileW, uint32_t tileH,
                            uint32_t borderX, uint32_t borderY,
                            uint32_t columns, float layerOffsetX,
                            float layerOffsetY) {
  GLRenderer *gl = (GLRenderer *)renderer;
  DataWin *dw = renderer->dataWin;
  if (0 > tpagIndex || dw->tpag.count <= (uint32_t)tpagIndex ||
      tileData == nullptr || firstTx >= lastTx || firstTy >= lastTy) {
    return;
  }
  TexturePageItem *tpag = &dw->tpag.items[tpagIndex];
  int16_t pageId = tpag->texturePageId;
  if (0 > pageId || gl->textureCount <= (uint32_t)pageId)
    return;
  if (!GLRenderer_ensureTextureLoaded(gl, (uint32_t)pageId))
    return;

  GLuint texId = gl->glTextures[pageId];
  if (columns == 0U)
    return;
  float invW = 1.0f / (float)gl->textureWidths[pageId];
  float invH = 1.0f / (float)gl->textureHeights[pageId];
  int32_t baseSrcX = (int32_t)tpag->sourceX + (int32_t)borderX;
  int32_t baseSrcY = (int32_t)tpag->sourceY + (int32_t)borderY;
  uint32_t strideX = tileW + 2U * borderX;
  uint32_t strideY = tileH + 2U * borderY;
  float fTileW = (float)tileW;
  float fTileH = (float)tileH;
  float du = fTileW * invW;
  float dv = fTileH * invH;
  float baseU = (float)baseSrcX * invW;
  float baseV = (float)baseSrcY * invH;
  float stepU = (float)strideX * invW;
  float stepV = (float)strideY * invH;

  // Avoid expensive ARMv7 software 32-bit div/mod inside the per-tile loop.
  bool pow2Cols = (columns & (columns - 1U)) == 0U;
  uint32_t colShift = 0U;
  uint32_t colMask = columns - 1U;
  uint64_t colRecip = 0ULL;
  if (pow2Cols) {
    uint32_t c = columns;
    while (c > 1U) {
      c >>= 1;
      colShift++;
    }
  } else {
    colRecip = (0x100000000ULL + (uint64_t)columns - 1ULL) / (uint64_t)columns;
  }

  // Hoist batch state check out of the inner tile loop; all tiles share texId.
  flushIfNeededAndSetActiveState(gl, BATCHTYPE_QUAD, texId);
  float startX = (float)firstTx * fTileW + layerOffsetX;

  for (int32_t ty = firstTy; ty < lastTy; ++ty) {
    const uint32_t *rowPtr = tileData + (size_t)ty * (size_t)tilesX;
    float y0 = (float)ty * fTileH + layerOffsetY;
    float y1 = y0 + fTileH;
    float x0 = startX;
    for (int32_t tx = firstTx; tx < lastTx; ++tx, x0 += fTileW) {
      uint32_t cell = rowPtr[tx];
      uint32_t tileIndex = cell & 0x0007FFFFU;
      if (tileIndex == 0U)
        continue;

      uint32_t row, col;
      if (pow2Cols) {
        row = tileIndex >> colShift;
        col = tileIndex & colMask;
      } else {
        row = (uint32_t)(((uint64_t)tileIndex * colRecip) >> 32);
        if (row * columns > tileIndex)
          row--;
        col = tileIndex - row * columns;
        if (col >= columns) {
          row++;
          col -= columns;
        }
      }

      float u0 = baseU + (float)col * stepU;
      float v0 = baseV + (float)row * stepV;
      float u1 = u0 + du;
      float v1 = v0 + dv;

      float x1 = x0 + fTileW;
      if ((cell & 0x10000000U) != 0U) {
        float tmp = u0;
        u0 = u1;
        u1 = tmp;
      }
      if ((cell & 0x20000000U) != 0U) {
        float tmp = v0;
        v0 = v1;
        v1 = tmp;
      }

      if (gl->batchCount >= MAX_QUADS) {
        flushBatch(gl);
        gl->batchType = BATCHTYPE_QUAD;
        gl->currentTextureId = texId;
      }
      Vertex *verts = gl->vertexData + gl->batchCount * VERTICES_PER_QUAD;
      verts[0].x = x0; verts[0].y = y0; verts[0].u = u0; verts[0].v = v0;
      verts[0].r = vertexColor(255); verts[0].g = vertexColor(255);
      verts[0].b = vertexColor(255); verts[0].a = vertexColor(255);
      verts[1].x = x1; verts[1].y = y0; verts[1].u = u1; verts[1].v = v0;
      verts[1].r = vertexColor(255); verts[1].g = vertexColor(255);
      verts[1].b = vertexColor(255); verts[1].a = vertexColor(255);
      verts[2].x = x1; verts[2].y = y1; verts[2].u = u1; verts[2].v = v1;
      verts[2].r = vertexColor(255); verts[2].g = vertexColor(255);
      verts[2].b = vertexColor(255); verts[2].a = vertexColor(255);
      verts[3].x = x0; verts[3].y = y1; verts[3].u = u0; verts[3].v = v1;
      verts[3].r = vertexColor(255); verts[3].g = vertexColor(255);
      verts[3].b = vertexColor(255); verts[3].a = vertexColor(255);
      gl->batchCount++;
    }
  }
}

static void glDrawSpritePos(Renderer *renderer, int32_t tpagIndex, float x1,
                            float y1, float x2, float y2, float x3, float y3,
                            float x4, float y4, float alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;
  TexturePageItem *tpag;
  GLuint texId;
  int32_t texW, texH;
  if (!resolveSpriteTexture(gl, tpagIndex, &tpag, &texId, &texW, &texH))
    return;

  float u0 = (float)tpag->sourceX / (float)texW;
  float v0 = (float)tpag->sourceY / (float)texH;
  float u1 = (float)(tpag->sourceX + tpag->sourceWidth) / (float)texW;
  float v1 = (float)(tpag->sourceY + tpag->sourceHeight) / (float)texH;

  emitTexturedQuad(gl, texId, x1, y1, x2, y2, x3, y3, x4, y4, u0, v0, u1, v1,
                   255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
                   alpha);
}

// Emits a single colored quad into the batch using the white pixel texture
static void emitMultiColoredQuad(GLRenderer *gl, float x0, float y0, float x1,
                                 float y1, float x2, float y2, float x3,
                                 float y3, uint8_t r0, uint8_t g0, uint8_t b0,
                                 uint8_t r1, uint8_t g1, uint8_t b1, uint8_t r2,
                                 uint8_t g2, uint8_t b2, uint8_t r3, uint8_t g3,
                                 uint8_t b3, float a) {
  emitTexturedQuad(gl, gl->whiteTexture, x0, y0, x1, y1, x2, y2, x3, y3,
                   // Points to the middle of the whiteTexture
                   0.5f, 0.5f, 0.5f, 0.5f, r0, g0, b0, r1, g1, b1, r2, g2, b2,
                   r3, g3, b3, a);
}

static void emitColoredQuad(GLRenderer *gl, float x0, float y0, float x1,
                            float y1, float x2, float y2, float x3, float y3,
                            uint8_t r, uint8_t g, uint8_t b, float a) {
  emitTexturedQuad(gl, gl->whiteTexture, x0, y0, x1, y1, x2, y2, x3, y3,
                   // Points to the middle of the whiteTexture
                   0.5f, 0.5f, 0.5f, 0.5f, r, g, b, r, g, b, r, g, b, r, g, b,
                   a);
}

// Helper method that emits a colored rectangle
static void emitMultiColoredRectangle(GLRenderer *gl, float x0, float y0,
                                      float x1, float y1, uint8_t r0,
                                      uint8_t g0, uint8_t b0, uint8_t r1,
                                      uint8_t g1, uint8_t b1, uint8_t r2,
                                      uint8_t g2, uint8_t b2, uint8_t r3,
                                      uint8_t g3, uint8_t b3, float a) {
  emitMultiColoredQuad(gl,
                       // top-left
                       x0, y0,
                       // top-right
                       x1, y0,
                       // bottom-right
                       x1, y1,
                       // bottom-left
                       x0, y1, r0, g0, b0, r1, g1, b1, r2, g2, b2, r3, g3, b3,
                       a);
}

// Helper method that emits a colored rectangle
static void emitColoredRectangle(GLRenderer *gl, float x0, float y0, float x1,
                                 float y1, uint8_t r, uint8_t g, uint8_t b,
                                 float a) {
  emitMultiColoredRectangle(gl, x0, y0, x1, y1, r, g, b, r, g, b, r, g, b, r, g,
                            b, a);
}

static void glDrawRectangle(Renderer *renderer, float x1, float y1, float x2,
                            float y2, uint32_t color, float alpha,
                            bool outline) {
  GLRenderer *gl = (GLRenderer *)renderer;

  uint8_t r = (uint8_t)BGR_R(color), g = (uint8_t)BGR_G(color),
          b = (uint8_t)BGR_B(color);

  if (outline) {
    // Draw 4 one-pixel-wide edges: top, bottom, left, right
    emitColoredRectangle(gl, x1, y1, x2 + 1, y1 + 1, r, g, b, alpha); // top
    emitColoredRectangle(gl, x1, y2, x2 + 1, y2 + 1, r, g, b,
                         alpha);                                      // bottom
    emitColoredRectangle(gl, x1, y1 + 1, x1 + 1, y2, r, g, b, alpha); // left
    emitColoredRectangle(gl, x2, y1 + 1, x2 + 1, y2, r, g, b, alpha); // right
  } else {
    // Filled rectangle: GML adds +1 to width/height for filled rects
    emitColoredRectangle(gl, x1, y1, x2 + 1, y2 + 1, r, g, b, alpha);
  }
}

// ===[ Line Drawing ]===

static void glDrawLine(Renderer *renderer, float x1, float y1, float x2,
                       float y2, float width, uint32_t color, float alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;

  uint8_t r = (uint8_t)BGR_R(color), g = (uint8_t)BGR_G(color),
          b = (uint8_t)BGR_B(color);

  // Compute perpendicular offset for line thickness
  float dx = x2 - x1;
  float dy = y2 - y1;
  float len = sqrtf(dx * dx + dy * dy);
  if (0.0001f > len)
    return;

  float halfW = width * 0.5f;
  float px = (-dy / len) * halfW;
  float py = (dx / len) * halfW;

  emitColoredQuad(gl, x1 + px, y1 + py, x1 - px, y1 - py, x2 - px, y2 - py,
                  x2 + px, y2 + py, r, g, b, alpha);
}

static void glDrawLineColor(Renderer *renderer, float x1, float y1, float x2,
                            float y2, float width, uint32_t color1,
                            uint32_t color2, float alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;

  uint8_t r1 = (uint8_t)BGR_R(color1), g1 = (uint8_t)BGR_G(color1),
          b1 = (uint8_t)BGR_B(color1);
  uint8_t r2 = (uint8_t)BGR_R(color2), g2 = (uint8_t)BGR_G(color2),
          b2 = (uint8_t)BGR_B(color2);

  // Compute perpendicular offset for line thickness
  float dx = x2 - x1;
  float dy = y2 - y1;
  float len = sqrtf(dx * dx + dy * dy);
  if (0.0001f > len)
    return;

  float halfW = width * 0.5f;
  float px = (-dy / len) * halfW;
  float py = (dx / len) * halfW;

  emitMultiColoredQuad(gl, x1 + px, y1 + py, x1 - px, y1 - py, x2 - px, y2 - py,
                       x2 + px, y2 + py, r1, g1, b1, r1, g1, b1, r2, g2, b2, r2,
                       g2, b2, alpha);
}

static void glDrawRectangleColor(Renderer *renderer, float x1, float y1,
                                 float x2, float y2, uint32_t color1,
                                 uint32_t color2, uint32_t color3,
                                 uint32_t color4, float alpha, bool outline) {
  GLRenderer *gl = (GLRenderer *)renderer;

#if defined(PLATFORM_VITA) && !defined(PIZZA_19_PLUS)
  if (!outline && renderer->runner != nullptr && renderer->runner->inGuiPass &&
      !gl->roomManifestLoaded && gl->originalTexturePageCount > 48U &&
      x1 <= 0.0f && y1 <= 0.0f && x2 >= 959.0f && y2 >= 539.0f && color1 == 0 &&
      color2 == 0 && color3 == 0 && color4 == 0 && alpha >= 0.99f) {
    alpha = 0.28f;
  }
#endif

  uint8_t r1 = (uint8_t)BGR_R(color1), g1 = (uint8_t)BGR_G(color1),
          b1 = (uint8_t)BGR_B(color1);
  uint8_t r2 = (uint8_t)BGR_R(color2), g2 = (uint8_t)BGR_G(color2),
          b2 = (uint8_t)BGR_B(color2);
  uint8_t r3 = (uint8_t)BGR_R(color3), g3 = (uint8_t)BGR_G(color3),
          b3 = (uint8_t)BGR_B(color3);
  uint8_t r4 = (uint8_t)BGR_R(color4), g4 = (uint8_t)BGR_G(color4),
          b4 = (uint8_t)BGR_B(color4);

  if (outline) {
    // Draw 4 one-pixel-wide edges: top, bottom, left, right
    glDrawLineColor(renderer, x1, y1, x2, y1, 1.0, color1, color2, alpha);
    glDrawLineColor(renderer, x2, y1, x2, y2, 1.0, color2, color3, alpha);
    glDrawLineColor(renderer, x2, y2, x1, y2, 1.0, color3, color4, alpha);
    glDrawLineColor(renderer, x1, y2, x1, y1, 1.0, color4, color1, alpha);
  } else {
    // Filled rectangle: GML adds +1 to width/height for filled rects
    emitMultiColoredRectangle(gl, x1, y1, x2 + 1, y2 + 1, r1, g1, b1, r2, g2,
                              b2, r3, g3, b3, r4, g4, b4, alpha);
  }
}

static void glDrawTriangle(Renderer *renderer, float x1, float y1, float x2,
                           float y2, float x3, float y3, uint32_t color1,
                           uint32_t color2, uint32_t color3, float alpha,
                           bool outline) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (s_staticSurfRecActive) {
    pt19_flushStaticSurfToFbo(gl, false);
  }
#endif
  if (outline) {
    glDrawLineColor(renderer, x1, y1, x2, y2, 1, color1, color2, alpha);
    glDrawLineColor(renderer, x2, y2, x3, y3, 1, color2, color3, alpha);
    glDrawLineColor(renderer, x3, y3, x1, y1, 1, color3, color1, alpha);
  } else {
    flushIfNeededAndSetActiveState(gl, BATCHTYPE_TRIANGLE, gl->whiteTexture);

    // Woo, pointers!
    // This gets the vertex data for the new triangle batch
    Vertex *verts = gl->vertexData + gl->batchCount * VERTICES_PER_TRIANGLE;
    uint8_t ca = floatToUnormByte(alpha);

    verts[0].x = x1;
    verts[0].y = y1;
    verts[0].u = 0.0f;
    verts[0].v = 0.0f;
    verts[0].r = vertexColor((uint8_t)BGR_R(color1));
    verts[0].g = vertexColor((uint8_t)BGR_G(color1));
    verts[0].b = vertexColor((uint8_t)BGR_B(color1));
    verts[0].a = vertexColor(ca);
    verts[1].x = x2;
    verts[1].y = y2;
    verts[1].u = 0.0f;
    verts[1].v = 0.0f;
    verts[1].r = vertexColor((uint8_t)BGR_R(color2));
    verts[1].g = vertexColor((uint8_t)BGR_G(color2));
    verts[1].b = vertexColor((uint8_t)BGR_B(color2));
    verts[1].a = vertexColor(ca);
    verts[2].x = x3;
    verts[2].y = y3;
    verts[2].u = 0.0f;
    verts[2].v = 0.0f;
    verts[2].r = vertexColor((uint8_t)BGR_R(color3));
    verts[2].g = vertexColor((uint8_t)BGR_G(color3));
    verts[2].b = vertexColor((uint8_t)BGR_B(color3));
    verts[2].a = vertexColor(ca);

    gl->batchCount++;
  }
}

// ===[ Text Drawing ]===

// Resolved font state shared between glDrawText and glDrawTextColor
typedef struct {
  Font *font;
  TexturePageItem
      *fontTpag; // single TPAG for regular fonts (nullptr for sprite fonts)
  GLuint texId;
  int32_t texW, texH;
  Sprite *spriteFontSprite; // source sprite for sprite fonts (nullptr for
                            // regular fonts)
} GlFontState;

// Resolves font texture state
// Returns false if the font can't be drawn
static bool glResolveFontState(GLRenderer *gl, DataWin *dw, Font *font,
                               GlFontState *state) {
  state->font = font;
  state->fontTpag = nullptr;
  state->texId = 0;
  state->texW = 0;
  state->texH = 0;
  state->spriteFontSprite = nullptr;

  if (!font->isSpriteFont) {
    int32_t fontTpagIndex = font->tpagIndex;
    if (0 > fontTpagIndex)
      return false;

    state->fontTpag = &dw->tpag.items[fontTpagIndex];
    int16_t pageId = state->fontTpag->texturePageId;
    if (0 > pageId || (uint32_t)pageId >= gl->textureCount)
      return false;
    if (!GLRenderer_ensureTextureLoaded(gl, (uint32_t)pageId))
      return false;

    state->texId = gl->glTextures[pageId];
    state->texW = gl->textureWidths[pageId];
    state->texH = gl->textureHeights[pageId];
  } else if (font->spriteIndex >= 0 &&
             dw->sprt.count > (uint32_t)font->spriteIndex) {
    state->spriteFontSprite = &dw->sprt.sprites[font->spriteIndex];
  }
  return true;
}

// Resolves UV coordinates, texture ID, and local position for a single glyph
// Returns false if the glyph can't be drawn
static bool glResolveGlyph(GLRenderer *gl, DataWin *dw, GlFontState *state,
                           FontGlyph *glyph, float cursorX, float cursorY,
                           GLuint *outTexId, float *outU0, float *outV0,
                           float *outU1, float *outV1, float *outLocalX0,
                           float *outLocalY0) {
  Font *font = state->font;
  if (font->isSpriteFont && state->spriteFontSprite != nullptr) {
    Sprite *sprite = state->spriteFontSprite;
    int32_t glyphIndex = (int32_t)(glyph - font->glyphs);
    if (0 > glyphIndex || glyphIndex >= (int32_t)sprite->textureCount)
      return false;

    int32_t tpagIdx = sprite->tpagIndices[glyphIndex];
    if (0 > tpagIdx)
      return false;

    TexturePageItem *glyphTpag = &dw->tpag.items[tpagIdx];
    int16_t pid = glyphTpag->texturePageId;
    if (0 > pid || (uint32_t)pid >= gl->textureCount)
      return false;
    if (!GLRenderer_ensureTextureLoaded(gl, (uint32_t)pid))
      return false;

    *outTexId = gl->glTextures[pid];
    int32_t tw = gl->textureWidths[pid];
    int32_t th = gl->textureHeights[pid];

    *outU0 = (float)glyphTpag->sourceX / (float)tw;
    *outV0 = (float)glyphTpag->sourceY / (float)th;
    *outU1 = (float)(glyphTpag->sourceX + glyphTpag->sourceWidth) / (float)tw;
    *outV1 = (float)(glyphTpag->sourceY + glyphTpag->sourceHeight) / (float)th;

    // Sprite-font glyphs sit at the cell offset. GM 2023.2+ subtracts the
    // sprite origin, pre-2023.2 it cancels. (See GameMaker-HTML5's commit
    // a7c5b909209d5a28602fedfe2031965386a99921)
    *outLocalX0 = cursorX + (float)glyph->offset;
    *outLocalY0 = cursorY + (float)(int32_t)glyphTpag->targetY -
                  (float)font->spriteOriginYAdjust;
  } else {
    *outTexId = state->texId;
    *outU0 =
        (float)(state->fontTpag->sourceX + glyph->sourceX) / (float)state->texW;
    *outV0 =
        (float)(state->fontTpag->sourceY + glyph->sourceY) / (float)state->texH;
    *outU1 = (float)(state->fontTpag->sourceX + glyph->sourceX +
                     glyph->sourceWidth) /
             (float)state->texW;
    *outV1 = (float)(state->fontTpag->sourceY + glyph->sourceY +
                     glyph->sourceHeight) /
             (float)state->texH;

    *outLocalX0 = cursorX + glyph->offset;
    *outLocalY0 = cursorY;
  }
  return true;
}

static void glEmitDiacriticQuadLocal(GLRenderer *gl, bool axisAligned,
                                     float originX, float originY,
                                     float axisScaleX, float axisScaleY,
                                     const Matrix4f *transform,
                                     float lx0, float ly0, float lx1, float ly1,
                                     float lx2, float ly2, float lx3, float ly3,
                                     uint8_t r, uint8_t g, uint8_t b,
                                     float alpha) {
  if (axisAligned) {
    emitTexturedQuad(gl, gl->whiteTexture,
                     originX + lx0 * axisScaleX, originY + ly0 * axisScaleY,
                     originX + lx1 * axisScaleX, originY + ly1 * axisScaleY,
                     originX + lx2 * axisScaleX, originY + ly2 * axisScaleY,
                     originX + lx3 * axisScaleX, originY + ly3 * axisScaleY,
                     0.0f, 0.0f, 1.0f, 1.0f,
                     r, g, b, r, g, b, r, g, b, r, g, b, alpha);
  } else {
    float x0 = transform->m[0] * lx0 + transform->m[4] * ly0 + transform->m[12];
    float y0 = transform->m[1] * lx0 + transform->m[5] * ly0 + transform->m[13];
    float x1 = transform->m[0] * lx1 + transform->m[4] * ly1 + transform->m[12];
    float y1 = transform->m[1] * lx1 + transform->m[5] * ly1 + transform->m[13];
    float x2 = transform->m[0] * lx2 + transform->m[4] * ly2 + transform->m[12];
    float y2 = transform->m[1] * lx2 + transform->m[5] * ly2 + transform->m[13];
    float x3 = transform->m[0] * lx3 + transform->m[4] * ly3 + transform->m[12];
    float y3 = transform->m[1] * lx3 + transform->m[5] * ly3 + transform->m[13];
    emitTexturedQuad(gl, gl->whiteTexture,
                     x0, y0, x1, y1, x2, y2, x3, y3,
                     0.0f, 0.0f, 1.0f, 1.0f,
                     r, g, b, r, g, b, r, g, b, r, g, b, alpha);
  }
}

static void glDrawDiacriticShape(GLRenderer *gl, bool axisAligned,
                                 float originX, float originY,
                                 float axisScaleX, float axisScaleY,
                                 const Matrix4f *transform,
                                 TextDiacritic diacritic,
                                 float cx, float topY, float botY, float u,
                                 float pad,
                                 uint8_t r, uint8_t g, uint8_t b, float alpha) {
  float h = u * 0.55f + pad;
  switch (diacritic) {
    case TEXT_DIACRITIC_ACUTE: {
      float dx0 = cx - u * 0.85f - pad, dy0 = topY + u * 0.55f + pad;
      float dx1 = cx + u * 1.15f + pad, dy1 = topY - u * 1.15f - pad;
      glEmitDiacriticQuadLocal(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                               dx1 - h, dy1, dx1 + h, dy1, dx0 + h, dy0, dx0 - h, dy0,
                               r, g, b, alpha);
      break;
    }
    case TEXT_DIACRITIC_GRAVE: {
      float dx0 = cx - u * 1.15f - pad, dy0 = topY - u * 1.15f - pad;
      float dx1 = cx + u * 0.85f + pad, dy1 = topY + u * 0.55f + pad;
      glEmitDiacriticQuadLocal(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                               dx0 - h, dy0, dx0 + h, dy0, dx1 + h, dy1, dx1 - h, dy1,
                               r, g, b, alpha);
      break;
    }
    case TEXT_DIACRITIC_CIRCUMFLEX: {
      float ax = cx, ay = topY - u * 1.35f - pad;
      float lx = cx - u * 1.65f - pad, ly = topY + u * 0.45f + pad;
      float rx = cx + u * 1.65f + pad, ry = ly;
      glEmitDiacriticQuadLocal(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                               ax - h * 0.6f, ay, ax + h * 0.6f, ay, lx + h, ly, lx - h, ly,
                               r, g, b, alpha);
      glEmitDiacriticQuadLocal(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                               ax - h * 0.6f, ay, ax + h * 0.6f, ay, rx + h, ry, rx - h, ry,
                               r, g, b, alpha);
      break;
    }
    case TEXT_DIACRITIC_TILDE: {
      float t = u * 0.50f + pad;
      float p0x = cx - u * 2.0f - pad, p0y = topY + u * 0.15f;
      float p1x = cx - u * 0.65f,      p1y = topY - u * 0.90f;
      float p2x = cx + u * 0.65f,      p2y = topY + u * 0.15f;
      float p3x = cx + u * 2.0f + pad, p3y = topY - u * 0.90f;
      glEmitDiacriticQuadLocal(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                               p0x, p0y - t, p1x, p1y - t, p1x, p1y + t, p0x, p0y + t,
                               r, g, b, alpha);
      glEmitDiacriticQuadLocal(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                               p1x, p1y - t, p2x, p2y - t, p2x, p2y + t, p1x, p1y + t,
                               r, g, b, alpha);
      glEmitDiacriticQuadLocal(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                               p2x, p2y - t, p3x, p3y - t, p3x, p3y + t, p2x, p2y + t,
                               r, g, b, alpha);
      break;
    }
    case TEXT_DIACRITIC_CEDILLA: {
      float t = u * 0.50f + pad;
      float sx0 = cx - t, sx1 = cx + t;
      float sy0 = botY - u * 0.15f - pad, sy1 = botY + u * 1.15f + pad;
      glEmitDiacriticQuadLocal(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                               sx0, sy0, sx1, sy0, sx1, sy1, sx0, sy1,
                               r, g, b, alpha);
      float hx0 = cx - u * 1.15f - pad, hx1 = cx + t;
      float hy0 = botY + u * 0.70f - pad, hy1 = botY + u * 1.50f + pad;
      glEmitDiacriticQuadLocal(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                               hx0, hy0, hx1, hy0, hx1, hy1, hx0, hy1,
                               r, g, b, alpha);
      break;
    }
    case TEXT_DIACRITIC_DIAERESIS: {
      float d = u * 0.55f + pad;
      float dlx = cx - u * 1.1f, drx = cx + u * 1.1f;
      float dy = topY - u * 0.35f;
      glEmitDiacriticQuadLocal(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                               dlx - d, dy - d, dlx + d, dy - d, dlx + d, dy + d, dlx - d, dy + d,
                               r, g, b, alpha);
      glEmitDiacriticQuadLocal(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                               drx - d, dy - d, drx + d, dy - d, drx + d, dy + d, drx - d, dy + d,
                               r, g, b, alpha);
      break;
    }
    default:
      break;
  }
}

static void glDrawGlyphDiacritic(GLRenderer *gl, Font *font, uint16_t ch,
                                 float localX0, float localY0,
                                 float localX1, float localY1,
                                 bool axisAligned, float originX, float originY,
                                 float axisScaleX, float axisScaleY,
                                 const Matrix4f *transform,
                                 uint8_t r, uint8_t g, uint8_t b, float alpha) {
  if (ch < 128 || TextUtils_findNativeGlyph(font, ch) != nullptr) return;
  uint16_t base = ch;
  TextDiacritic diacritic = TextUtils_decomposeDiacritic(ch, &base);
  if (diacritic == TEXT_DIACRITIC_NONE) return;

  float gw = localX1 - localX0;
  float gh = localY1 - localY0;
  if (gw <= 0.0f || gh <= 0.0f) return;

  float cx = localX0 + gw * 0.5f;
  float topY, botY, u;
  if (font->isSpriteFont) {
    u = gh * 0.115f;
    if (u < 1.5f) u = 1.5f;
    topY = localY0 - u * 1.15f;
    botY = localY1;
    // Draw a subtle black outline behind sprite-font diacritics to match Pizza Tower pixel-art fonts
    glDrawDiacriticShape(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                         diacritic, cx, topY, botY, u, fmaxf(1.0f, u * 0.45f), 0, 0, 0, alpha);
  } else {
    bool isUpper = (base >= 'A' && base <= 'Z');
    bool isLowerI = (base == 'i');
    u = gh * 0.085f;
    if (u < 1.25f) u = 1.25f;
    if (isUpper) {
      topY = localY0 + gh * 0.07f;
    } else if (isLowerI) {
      topY = localY0 + gh * 0.10f;
    } else {
      topY = localY0 + gh * 0.24f;
    }
    botY = localY0 + gh * 0.77f;
  }
  glDrawDiacriticShape(gl, axisAligned, originX, originY, axisScaleX, axisScaleY, transform,
                       diacritic, cx, topY, botY, u, 0.0f, r, g, b, alpha);
}

static void drawText(Renderer *renderer, const char *text, float x, float y,
                     float xscale, float yscale, float angleDeg,
                     float lineSeparation, uint32_t _c1, uint32_t _c2,
                     uint32_t _c3, uint32_t _c4, float alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;
  DataWin *dw = renderer->dataWin;

  int32_t fontIndex = renderer->drawFont;
  if (0 > fontIndex || dw->font.count <= (uint32_t)fontIndex) {
#ifdef PLATFORM_VITA
    static uint32_t vitaInvalidFontDrops = 0;
    vitaInvalidFontDrops++;
    if (vitaInvalidFontDrops <= 8U || (vitaInvalidFontDrops % 1024U) == 0U) {
      char line[160];
      snprintf(line, sizeof(line),
               "TEXT_DIAG invalid_font font=%d fonts=%u count=%u", fontIndex,
               dw->font.count, vitaInvalidFontDrops);
      vitaModernLog(line);
    }
#endif
    return;
  }

  Font *font = &dw->font.fonts[fontIndex];

  GlFontState fontState;
  if (!glResolveFontState(gl, dw, font, &fontState)) {
#ifdef PLATFORM_VITA
    static uint32_t vitaFontResolveDrops = 0;
    vitaFontResolveDrops++;
    if (vitaFontResolveDrops <= 8U || (vitaFontResolveDrops % 1024U) == 0U) {
      char line[160];
      snprintf(line, sizeof(line), "TEXT_DIAG resolve_failed font=%d count=%u",
               fontIndex, vitaFontResolveDrops);
      vitaModernLog(line);
    }
#endif
    return;
  }

  int32_t textLen = (int32_t)strlen(text);
  if (textLen == 0)
    return;

  int32_t c1 = _c1;
  int32_t c2 = _c2;
  int32_t c3 = _c3;
  int32_t c4 = _c4;
  bool needsLerpingOnTheFly = c1 != c2 || c2 != c3 || c3 != c4;

  // Fast path: single ASCII character, unrotated (used per-glyph by
  // dialogue/wave text!)
  if (angleDeg == 0.0f && textLen == 1 && (unsigned char)text[0] < 128 &&
      text[0] != '\n' && text[0] != '\r') {
    FontGlyph *glyph =
        TextUtils_findGlyph(font, (uint16_t)(unsigned char)text[0]);
    if (glyph == nullptr || glyph->sourceWidth == 0 || glyph->sourceHeight == 0)
      return;
    float lineStride =
        (0.0f > lineSeparation)
            ? TextUtils_lineStride(font)
            : (lineSeparation / (font->scaleY != 0.0f ? font->scaleY : 1.0f));
    float valignOffset = 0.0f;
    if (renderer->drawValign == 1)
      valignOffset = floorf(-lineStride * 0.5f);
    else if (renderer->drawValign == 2)
      valignOffset = -lineStride;
    float halignOffset = 0.0f;
    if (renderer->drawHalign == 1)
      halignOffset = floorf(-(float)glyph->shift * 0.5f);
    else if (renderer->drawHalign == 2)
      halignOffset = -(float)glyph->shift;
    float cursorY = valignOffset - (float)font->ascenderOffset;
    float u0, v0, u1, v1, localX0, localY0;
    GLuint glyphTexId;
    if (glResolveGlyph(gl, dw, &fontState, glyph, halignOffset, cursorY,
                       &glyphTexId, &u0, &v0, &u1, &v1, &localX0, &localY0)) {
      float sx = xscale * font->scaleX;
      float sy = yscale * font->scaleY;
#if defined(WOH_VITA)
      float x0 = (sx == 1.0f) ? floorf(x + localX0) : (x + localX0 * sx);
      float y0 = (sy == 1.0f) ? floorf(y + localY0) : (y + localY0 * sy);
      float x1 = x0 + (float)glyph->sourceWidth * sx;
      float y1 = y0 + (float)glyph->sourceHeight * sy;
#else
      float x0 = x + localX0 * sx;
      float y0 = y + localY0 * sy;
      float x1 = x + (localX0 + (float)glyph->sourceWidth) * sx;
      float y1 = y + (localY0 + (float)glyph->sourceHeight) * sy;
#endif
      uint8_t r0 = (uint8_t)BGR_R(c1), g0 = (uint8_t)BGR_G(c1),
              b0 = (uint8_t)BGR_B(c1);
      uint8_t r1 = (uint8_t)BGR_R(c2), g1 = (uint8_t)BGR_G(c2),
              b1 = (uint8_t)BGR_B(c2);
      uint8_t r2 = (uint8_t)BGR_R(c3), g2 = (uint8_t)BGR_G(c3),
              b2 = (uint8_t)BGR_B(c3);
      uint8_t r3 = (uint8_t)BGR_R(c4), g3 = (uint8_t)BGR_G(c4),
              b3 = (uint8_t)BGR_B(c4);
      emitTexturedQuad(gl, glyphTexId, x0, y0, x1, y0, x1, y1, x0, y1, u0, v0,
                       u1, v1, r0, g0, b0, r1, g1, b1, r2, g2, b2, r3, g3, b3,
                       alpha);
    }
    return;
  }

  // Count lines, treating \r\n and \n\r as single breaks
  int32_t lineCount = TextUtils_countLines(text, textLen);

  float lineStride =
      (0.0f > lineSeparation)
          ? TextUtils_lineStride(font)
          : (lineSeparation / (font->scaleY != 0.0f ? font->scaleY : 1.0f));

  // Vertical alignment offset
  float totalHeight = (float)lineCount * lineStride;
  float valignOffset = 0;
  if (renderer->drawValign == 1)
    valignOffset = floorf(-totalHeight / 2.0f);
  else if (renderer->drawValign == 2)
    valignOffset = -totalHeight;

  // Build transform matrix (skip sin/cos when unrotated)
  bool axisAligned = (angleDeg == 0.0f);
  float axisScaleX = xscale * font->scaleX;
  float axisScaleY = yscale * font->scaleY;
  Matrix4f transform = {0};
  if (!axisAligned) {
    float angleRad = -angleDeg * ((float)M_PI / 180.0f);
    Matrix4f_setTransform2D(&transform, x, y, axisScaleX, axisScaleY, angleRad);
  }

  // Iterate through lines. HTML5 subtracts ascenderOffset from per-line y
  // offset.
  float cursorY = valignOffset - (float)font->ascenderOffset;
  int32_t lineStart = 0;

  for (int32_t lineIdx = 0; lineCount > lineIdx; lineIdx++) {
    // Find end of current line
    int32_t lineEnd = lineStart;
    while (textLen > lineEnd && !TextUtils_isNewlineChar(text[lineEnd])) {
      lineEnd++;
    }
    int32_t lineLen = lineEnd - lineStart;

    // Horizontal alignment offset for this line
    float lineWidth =
        TextUtils_measureLineWidth(font, text + lineStart, lineLen);
    float halignOffset = 0;
    if (renderer->drawHalign == 1)
      halignOffset = floorf(-lineWidth / 2.0f);
    else if (renderer->drawHalign == 2)
      halignOffset = -lineWidth;

    float cursorX = halignOffset;
    // Pixel-position cursor for the gradient
    float gradientX = 0.0f;

    // Render each glyph in the line - decode each codepoint once and carry it
    // forward as next iteration's ch (also used for kerning)
    int32_t pos = 0;
    uint16_t ch = 0;
    bool hasCh = false;
    if (lineLen > pos) {
      ch = TextUtils_decodeUtf8(text + lineStart, lineLen, &pos);
      hasCh = true;
    }

    while (hasCh) {
      FontGlyph *glyph = TextUtils_findGlyph(font, ch);

      uint16_t nextCh = 0;
      bool hasNext = lineLen > pos;
      if (hasNext)
        nextCh = TextUtils_decodeUtf8(text + lineStart, lineLen, &pos);

      if (glyph != nullptr) {
        float advance = (float)glyph->shift;
        float leftFrac = (lineWidth > 0.0f) ? (gradientX / lineWidth) : 0.0f;
        float rightFrac =
            (lineWidth > 0.0f) ? ((gradientX + advance) / lineWidth) : 1.0f;
        if (needsLerpingOnTheFly) {
          c1 = Color_lerp(_c1, _c2, leftFrac);
          c2 = Color_lerp(_c1, _c2, rightFrac);
          c3 = Color_lerp(_c4, _c3, rightFrac);
          c4 = Color_lerp(_c4, _c3, leftFrac);
        }

        uint8_t r0 = (uint8_t)BGR_R(c1), g0 = (uint8_t)BGR_G(c1),
                b0 = (uint8_t)BGR_B(c1);
        uint8_t r1 = (uint8_t)BGR_R(c2), g1 = (uint8_t)BGR_G(c2),
                b1 = (uint8_t)BGR_B(c2);
        uint8_t r2 = (uint8_t)BGR_R(c3), g2 = (uint8_t)BGR_G(c3),
                b2 = (uint8_t)BGR_B(c3);
        uint8_t r3 = (uint8_t)BGR_R(c4), g3 = (uint8_t)BGR_G(c4),
                b3 = (uint8_t)BGR_B(c4);

        bool drewSuccessfully = false;
        if (glyph->sourceWidth != 0 && glyph->sourceHeight != 0) {
          float u0, v0, u1, v1;
          float localX0, localY0;
          GLuint glyphTexId;

          if (glResolveGlyph(gl, dw, &fontState, glyph, cursorX, cursorY,
                             &glyphTexId, &u0, &v0, &u1, &v1, &localX0,
                             &localY0)) {
            float localX1 = localX0 + (float)glyph->sourceWidth;
            float localY1 = localY0 + (float)glyph->sourceHeight;

            if (axisAligned) {
#if defined(WOH_VITA)
              float qx0 = (axisScaleX == 1.0f) ? floorf(x + localX0)
                                               : (x + localX0 * axisScaleX);
              float qy0 = (axisScaleY == 1.0f) ? floorf(y + localY0)
                                               : (y + localY0 * axisScaleY);
              float qx1 = qx0 + (float)glyph->sourceWidth * axisScaleX;
              float qy1 = qy0 + (float)glyph->sourceHeight * axisScaleY;
#else
              float qx0 = x + localX0 * axisScaleX;
              float qy0 = y + localY0 * axisScaleY;
              float qx1 = x + localX1 * axisScaleX;
              float qy1 = y + localY1 * axisScaleY;
#endif
              emitTexturedQuad(gl, glyphTexId, qx0, qy0, qx1, qy0, qx1, qy1,
                               qx0, qy1, u0, v0, u1, v1, r0, g0, b0, r1, g1, b1,
                               r2, g2, b2, r3, g3, b3, alpha);
            } else {
              drawMultiColoredTextureWithTransform(
                  gl, glyphTexId, transform, localX0, localY0, localX1, localY1,
                  u0, v0, u1, v1, r0, g0, b0, r1, g1, b1, r2, g2, b2, r3, g3,
                  b3, alpha);
            }
            if (ch >= 128) {
              glDrawGlyphDiacritic(gl, font, ch, localX0, localY0, localX1,
                                   localY1, axisAligned, x, y, axisScaleX,
                                   axisScaleY, &transform, r0, g0, b0, alpha);
            }
            drewSuccessfully = true;
          }
        }

        cursorX += glyph->shift;
        gradientX += glyph->shift;
        if (drewSuccessfully && hasNext) {
          float kern = TextUtils_getKerningOffset(glyph, nextCh);
          cursorX += kern;
          gradientX += kern;
        }
      }

      ch = nextCh;
      hasCh = hasNext;
    }

    cursorY += lineStride;
    // Skip past the newline, treating \r\n and \n\r as single breaks
    if (textLen > lineEnd) {
      lineStart = TextUtils_skipNewline(text, lineEnd, textLen);
    } else {
      lineStart = lineEnd;
    }
  }
}

static void glDrawText(Renderer *renderer, const char *text, float x, float y,
                       float xscale, float yscale, float angleDeg,
                       float lineSeparation) {
  drawText(renderer, text, x, y, xscale, yscale, angleDeg, lineSeparation,
           renderer->drawColor, renderer->drawColor, renderer->drawColor,
           renderer->drawColor, renderer->drawAlpha);
}

static void glDrawTextColor(Renderer *renderer, const char *text, float x,
                            float y, float xscale, float yscale, float angleDeg,
                            int32_t _c1, int32_t _c2, int32_t _c3, int32_t _c4,
                            float alpha, float lineSeparation) {
  drawText(renderer, text, x, y, xscale, yscale, angleDeg, lineSeparation, _c1,
           _c2, _c3, _c4, alpha);
}

// ===[ Dynamic Sprite Creation/Deletion ]===

// Finds a free dynamic texture page slot (glTextures[i] == 0), or appends a
// new one.
static uint32_t findOrAllocTexturePageSlot(GLRenderer *gl) {
  // Scan dynamic range for a reusable slot
  for (uint32_t i = gl->originalTexturePageCount; gl->textureCount > i; i++) {
    if (gl->glTextures[i] == 0)
      return i;
  }
  // No free slot found, grow the arrays
  uint32_t newPageId = gl->textureCount;
  gl->textureCount++;
  gl->glTextures =
      (GLuint *)safeRealloc(gl->glTextures, gl->textureCount * sizeof(GLuint));
  gl->textureWidths = (int32_t *)safeRealloc(
      gl->textureWidths, gl->textureCount * sizeof(int32_t));
  gl->textureHeights = (int32_t *)safeRealloc(
      gl->textureHeights, gl->textureCount * sizeof(int32_t));
  gl->textureLoaded =
      (bool *)safeRealloc(gl->textureLoaded, gl->textureCount * sizeof(bool));
  gl->glTextures[newPageId] = 0;
  gl->textureWidths[newPageId] = 0;
  gl->textureHeights[newPageId] = 0;
  gl->textureLoaded[newPageId] = false;
  return newPageId;
}

// Finds a free dynamic TPAG slot (texturePageId == -1), or appends a new one.
static uint32_t findOrAllocTpagSlot(DataWin *dw, uint32_t originalTpagCount) {
  for (uint32_t i = originalTpagCount; dw->tpag.count > i; i++) {
    if (dw->tpag.items[i].texturePageId == -1)
      return i;
  }
  uint32_t newIndex = dw->tpag.count;
  dw->tpag.count++;
  dw->tpag.items = (TexturePageItem *)safeRealloc(
      dw->tpag.items, dw->tpag.count * sizeof(TexturePageItem));
  memset(&dw->tpag.items[newIndex], 0, sizeof(TexturePageItem));
  dw->tpag.items[newIndex].texturePageId = -1;
  return newIndex;
}

static int32_t glCreateSurface(Renderer *renderer, int32_t width,
                               int32_t height) {
  GLRenderer *gl = (GLRenderer *)renderer;
  flushBatch(gl);

  // Save the current FBO binding so creating a surface doesn't change the
  // active render target.
  GLint prevBinding = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevBinding);

  uint32_t surfaceIndex = GLCommon_findOrAllocateSurfaceSlot(
      &gl->surfaces, &gl->surfaceTexture, &gl->surfaceWidth, &gl->surfaceHeight,
      &gl->surfaceCount);

  glGenFramebuffers(1, &gl->surfaces[surfaceIndex]);

  glActiveTexture(GL_TEXTURE0);
  glGenTextures(1, &gl->surfaceTexture[surfaceIndex]);
  glBindTexture(GL_TEXTURE_2D, gl->surfaceTexture[surfaceIndex]);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA,
               GL_UNSIGNED_BYTE, nullptr);
  bool isPOT = (width & (width - 1)) == 0 && (height & (height - 1)) == 0;
  GLint wrapMode = isPOT ? GL_REPEAT : GL_CLAMP_TO_EDGE;

  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrapMode);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrapMode);

  glBindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[surfaceIndex]);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                         gl->surfaceTexture[surfaceIndex], 0);

  gl->surfaceWidth[surfaceIndex] = width;
  gl->surfaceHeight[surfaceIndex] = height;

  fprintf(stderr, "GL: Created surface %u with size (%dx%d)\n", surfaceIndex,
          width, height);
#ifdef PLATFORM_VITA
  {
    char sline[96];
    snprintf(sline, sizeof(sline), "SURFACE_CREATE id=%u size=%dx%d",
             surfaceIndex, width, height);
    vitaModernLog(sline);
  }
#endif
  glBindTexture(GL_TEXTURE_2D, gl->currentTextureId != 0 ? gl->currentTextureId
                                                         : gl->whiteTexture);
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevBinding);

#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  pt19_invalidateStaticSurf((int32_t)surfaceIndex);
#endif
  return (int32_t)surfaceIndex;
}

static int32_t glEnsureApplicationSurface(Renderer *renderer, int32_t width,
                                          int32_t height) {
  GLRenderer *gl = (GLRenderer *)renderer;
  int32_t id = renderer->runner->applicationSurfaceId;

  bool needsCreate =
      (id < 0) || ((uint32_t)id >= gl->surfaceCount) || (gl->surfaces[id] == 0);
  if (needsCreate) {
    id = glCreateSurface(renderer, width, height);
    // Publish immediately so anything that re-queries the runner during this
    // frame sees the new ID.
    renderer->runner->applicationSurfaceId = id;
    return id;
  }

  if (gl->surfaceWidth[id] != width || gl->surfaceHeight[id] != height) {
    renderer->vtable->surfaceResize(renderer, id, width, height);
  }
  return id;
}

static void glSurfaceFree(Renderer *renderer, int32_t surfaceID) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (surfaceID == s_deferredGuiSurfId) {
    s_deferredGuiSurfId = -1;
    s_deferredGuiCapturing = false;
    s_deferredGuiQuadCount = 0;
  }
  if (s_staticSurfRecActive && s_staticSurfRec.surfId == surfaceID) {
    s_staticSurfRecActive = false;
  }
  pt19_invalidateStaticSurf(surfaceID);
#endif
  flushBatch(gl);

  if (0 > surfaceID || (uint32_t)surfaceID >= gl->surfaceCount)
    return;

  // Freeing the application_surface is a no-op from GML; the runner manages
  // its lifecycle via application_surface_enable.
  if (surfaceID == renderer->runner->applicationSurfaceId)
    return;

  if (gl->surfaceTexture[surfaceID] != 0) {
    if (gl->currentTextureId == gl->surfaceTexture[surfaceID])
      gl->currentTextureId = 0;
    glDeleteTextures(1, &gl->surfaceTexture[surfaceID]);
#if defined(PLATFORM_VITA)
    for (int stage = 1; stage < 4; ++stage) {
      glActiveTexture(GL_TEXTURE0 + stage);
      if (vglGetTexDataPointer(GL_TEXTURE_2D) == nullptr) {
        glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
      }
    }
    glActiveTexture(GL_TEXTURE0);
#endif
  }
  if (gl->surfaces[surfaceID] != 0)
    glDeleteFramebuffers(1, &gl->surfaces[surfaceID]);
  gl->surfaces[surfaceID] = 0;
  gl->surfaceTexture[surfaceID] = 0;
  gl->surfaceWidth[surfaceID] = 0;
  gl->surfaceHeight[surfaceID] = 0;
  fprintf(stderr, "GL: Freed Surface %u\n", surfaceID);
#ifdef PLATFORM_VITA
  {
    char sline[64];
    snprintf(sline, sizeof(sline), "SURFACE_FREE id=%d", surfaceID);
    vitaModernLog(sline);
  }
#endif
}

static void glSurfaceResize(Renderer *renderer, int32_t surfaceID,
                            int32_t width, int32_t height) {
  GLRenderer *gl = (GLRenderer *)renderer;

  if (0 > surfaceID || (uint32_t)surfaceID >= gl->surfaceCount)
    return;
  if (gl->surfaces[surfaceID] == 0)
    return;
  if (gl->surfaceWidth[surfaceID] == width &&
      gl->surfaceHeight[surfaceID] == height)
    return;
  flushBatch(gl);

  GLint prevBinding = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevBinding);

  if (gl->surfaceTexture[surfaceID] != 0) {
    if (gl->currentTextureId == gl->surfaceTexture[surfaceID])
      gl->currentTextureId = 0;
    glDeleteTextures(1, &gl->surfaceTexture[surfaceID]);
#if defined(PLATFORM_VITA)
    for (int stage = 1; stage < 4; ++stage) {
      glActiveTexture(GL_TEXTURE0 + stage);
      if (vglGetTexDataPointer(GL_TEXTURE_2D) == nullptr) {
        glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
      }
    }
    glActiveTexture(GL_TEXTURE0);
#endif
  }

  glActiveTexture(GL_TEXTURE0);
  glGenTextures(1, &gl->surfaceTexture[surfaceID]);
  glBindTexture(GL_TEXTURE_2D, gl->surfaceTexture[surfaceID]);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA,
               GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

  glBindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[surfaceID]);

  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                         gl->surfaceTexture[surfaceID], 0);

  gl->surfaceWidth[surfaceID] = width;
  gl->surfaceHeight[surfaceID] = height;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  pt19_invalidateStaticSurf(surfaceID);
#endif

  fprintf(stderr, "GL: Resized Surface %u Size (%dx%d)\n", surfaceID, width,
          height);
  glBindTexture(GL_TEXTURE_2D, gl->currentTextureId != 0 ? gl->currentTextureId
                                                         : gl->whiteTexture);
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevBinding);
}

static bool glSurfaceExists(Renderer *renderer, int32_t surfaceId) {
  GLRenderer *gl = (GLRenderer *)renderer;
  if (0 > surfaceId || (uint32_t)surfaceId >= gl->surfaceCount)
    return false;
  return gl->surfaces[surfaceId] != 0;
}

static bool glSurfaceGetPixels(Renderer *renderer, int32_t surfaceId,
                               uint8_t *outRGBA) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (s_staticSurfRecActive) {
    pt19_flushStaticSurfToFbo(gl, false);
  }
#endif
  flushBatch(gl);
  return GLCommon_surfaceGetPixels(gl->surfaces, gl->surfaceWidth,
                                   gl->surfaceHeight, gl->surfaceCount,
                                   surfaceId, outRGBA);
}

static bool glSetRenderTarget(Renderer *renderer, int32_t surfaceId,
                              bool implicitApplicationSurface) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (s_staticSurfRecActive) {
    if (implicitApplicationSurface &&
        surfaceId == renderer->runner->applicationSurfaceId &&
        pt19_staticSurfMatchesCache(&s_staticSurfRec)) {
      s_staticSurfRecActive = false;
      return true;
    }
    pt19_flushStaticSurfToFbo(gl, implicitApplicationSurface &&
                                      surfaceId == renderer->runner->applicationSurfaceId);
  }
  // Avoid splitting the 960x544 host backbuffer GXM scene (+6.7ms!) for tiny
  // clipped GUI marquee surfaces (e.g. obj_drawcontroller newssurf 320x32).
  // Capture quads on CPU and replay directly onto the host backbuffer with
  // hardware glScissor when draw_surface_ext is called!
  if (!implicitApplicationSurface && renderer->runner != nullptr &&
      renderer->runner->inGuiPass && renderer->runner->guiPassDirectToHost &&
      surfaceId >= 0 && (uint32_t)surfaceId < gl->surfaceCount &&
      gl->surfaces[surfaceId] != 0 &&
      gl->surfaceWidth[surfaceId] > 0 && gl->surfaceWidth[surfaceId] <= 400 &&
      gl->surfaceHeight[surfaceId] > 0 && gl->surfaceHeight[surfaceId] <= 96) {
    s_deferredGuiSurfId = surfaceId;
    s_deferredGuiCapturing = true;
    s_deferredGuiSurfW = gl->surfaceWidth[surfaceId];
    s_deferredGuiSurfH = gl->surfaceHeight[surfaceId];
    s_deferredGuiQuadCount = 0;
    return true;
  }
  s_deferredGuiCapturing = false;

  // Speculatively record simple user surfaces (dialogue boxes, hub gates,
  // cowboy hat) so unchanged frames skip FBO scene splits completely.
  if (!implicitApplicationSurface && renderer->runner != nullptr &&
      surfaceId >= 0 && (uint32_t)surfaceId < gl->surfaceCount &&
      gl->surfaces[surfaceId] != 0 &&
      surfaceId != renderer->runner->applicationSurfaceId &&
      gl->surfaceWidth[surfaceId] > 0 && gl->surfaceWidth[surfaceId] <= 800 &&
      gl->surfaceHeight[surfaceId] > 0 && gl->surfaceHeight[surfaceId] <= 512 &&
      gl->base.currentShader < 0 && gl->currentBlendMode == bm_normal) {
    int32_t vc = renderer->runner->viewsEnabled ? renderer->runner->viewCurrent : 0;
    int32_t viewSurf = renderer->runner->views[vc].surfaceId;
    if (surfaceId != viewSurf) {
      s_staticSurfRecActive = true;
      s_staticSurfRec.valid = false;
      s_staticSurfRec.surfId = surfaceId;
      s_staticSurfRec.w = gl->surfaceWidth[surfaceId];
      s_staticSurfRec.h = gl->surfaceHeight[surfaceId];
      s_staticSurfRec.cleared = false;
      s_staticSurfRec.clearColor = 0;
      s_staticSurfRec.clearAlpha = 0.0f;
      s_staticSurfRec.quadCount = 0;
      return true;
    }
  }
#endif
  flushBatch(gl);

  int32_t viewCurrent = 0;
  if (renderer->runner->viewsEnabled) {
    viewCurrent = renderer->runner->viewCurrent;
  }
  RuntimeView *view = &renderer->runner->views[viewCurrent];
  gl->base.cameraCurrent = view->cameraId;
  GMLCamera *camera =
      Runner_getCameraById(renderer->runner, gl->base.cameraCurrent);

  if (0 > surfaceId || (uint32_t)surfaceId >= gl->surfaceCount)
    return false;
  if (gl->surfaces[surfaceId] == 0)
    return false;

  glBindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[surfaceId]);

  if (surfaceId == renderer->runner->applicationSurfaceId &&
      implicitApplicationSurface) {
    glViewport(gl->base.CPortX, gl->base.CPortY, gl->base.CPortW,
               gl->base.CPortH);
    if (gl->base.CPortW > 0 && gl->base.CPortH > 0) {
      glEnable(GL_SCISSOR_TEST);
      glScissor(gl->base.CPortX, gl->base.CPortY, gl->base.CPortW,
                gl->base.CPortH);
    } else {
      glDisable(GL_SCISSOR_TEST);
    }

    glApplyProjection(renderer, &camera->viewMatrix, &camera->projectionMatrix);

    return true;
  }

  if (surfaceId == view->surfaceId) {
    // the surface belongs to the view we are rending, we use the view's
    // camera.
    glViewport(0, 0, gl->surfaceWidth[surfaceId], gl->surfaceHeight[surfaceId]);
    glDisable(GL_SCISSOR_TEST);
    glApplyProjection(renderer, &camera->viewMatrix, &camera->projectionMatrix);
    return true;
  } else {
    // camera will use full surface.
    gl->base.cameraCurrent = SURFACE_CAMERA;
    GMLCamera *camera = &renderer->runner->surfaceCamera;

    camera->allocated = true;
    camera->viewX = 0.0;
    camera->viewY = 0.0;
    camera->viewWidth = gl->surfaceWidth[surfaceId];
    camera->viewHeight = gl->surfaceHeight[surfaceId];
    camera->borderX = 0;
    camera->borderY = 0;
    camera->speedX = 0;
    camera->speedY = 0;
    camera->objectId = -1;
    camera->viewAngle = 0;
    Runner_updateCameraViewSimple(camera);

    glViewport(0, 0, gl->surfaceWidth[surfaceId], gl->surfaceHeight[surfaceId]);
    glDisable(GL_SCISSOR_TEST);
    glApplyProjection(renderer, &camera->viewMatrix, &camera->projectionMatrix);
    return true;
  }

  glViewport(0, 0, gl->surfaceWidth[surfaceId], gl->surfaceHeight[surfaceId]);
  glDisable(GL_SCISSOR_TEST);

  return true;
}

static void glSurfaceCopy(Renderer *renderer, int32_t destSurfaceID,
                          int32_t destX, int32_t destY, int32_t srcSurfaceID,
                          int32_t srcX, int32_t srcY, int32_t srcW,
                          int32_t srcH, bool part) {
  GLRenderer *gl = (GLRenderer *)renderer;
  flushBatch(gl);

  if (0 > srcSurfaceID || (uint32_t)srcSurfaceID >= gl->surfaceCount ||
      gl->surfaces[srcSurfaceID] == 0)
    return;
  if (0 > destSurfaceID || (uint32_t)destSurfaceID >= gl->surfaceCount ||
      gl->surfaces[destSurfaceID] == 0)
    return;

  if (gl->isGL3) {
    GLCommon_surfaceBlit(gl->surfaces, gl->surfaceWidth, gl->surfaceHeight,
                         gl->surfaceCount, destSurfaceID, destX, destY,
                         srcSurfaceID, srcX, srcY, srcW, srcH, part);
  } else {
    GLint prevBinding = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevBinding);
    Matrix4f prevProj = renderer->gmlMatrices[MATRIX_WORLD_VIEW_PROJECTION];
    bool prevBlend = glIsEnabled(GL_BLEND);
    GLint prevViewport[4];
    glGetIntegerv(GL_VIEWPORT, prevViewport);

    glBindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[destSurfaceID]);
    glViewport(0, 0, gl->surfaceWidth[destSurfaceID],
               gl->surfaceHeight[destSurfaceID]);
    glDisable(GL_BLEND);

    renderer->vtable->setGuiProjection(
        renderer, gl->surfaceWidth[destSurfaceID],
        gl->surfaceHeight[destSurfaceID], gl->surfaceWidth[destSurfaceID],
        gl->surfaceHeight[destSurfaceID], true);

    int32_t sX = part ? srcX : 0;
    int32_t sY = part ? srcY : 0;
    int32_t sW = part ? srcW : gl->surfaceWidth[srcSurfaceID];
    int32_t sH = part ? srcH : gl->surfaceHeight[srcSurfaceID];

    renderer->vtable->drawSurface(renderer, srcSurfaceID, sX, sY, sW, sH,
                                  (float)destX, (float)destY, 1.0f, 1.0f, 0.0f,
                                  0xFFFFFF, 1.0f);
    flushBatch(gl);

    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevBinding);
    renderer->gmlMatrices[MATRIX_WORLD_VIEW_PROJECTION] = prevProj;
    glShaderSettingsRefresh(renderer);
    if (prevBlend)
      glEnable(GL_BLEND);
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2],
               prevViewport[3]);
  }
}

static float glGetSurfaceWidth(Renderer *renderer, int32_t surfaceId) {
  GLRenderer *gl = (GLRenderer *)renderer;
  if (0 > surfaceId || (uint32_t)surfaceId >= gl->surfaceCount)
    return 0.0f;
  if (gl->surfaces[surfaceId] == 0)
    return 0.0f;
  return (float)gl->surfaceWidth[surfaceId];
}

static float glGetSurfaceHeight(Renderer *renderer, int32_t surfaceId) {
  GLRenderer *gl = (GLRenderer *)renderer;
  if (0 > surfaceId || (uint32_t)surfaceId >= gl->surfaceCount)
    return 0.0f;
  if (gl->surfaces[surfaceId] == 0)
    return 0.0f;
  return (float)gl->surfaceHeight[surfaceId];
}

static void glDrawSurface(Renderer *renderer, int32_t surfaceID,
                          int32_t srcLeft, int32_t srcTop, int32_t srcWidth,
                          int32_t srcHeight, float x, float y, float xscale,
                          float yscale, float angleDeg, uint32_t color,
                          float alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (s_staticSurfRecActive) {
    pt19_flushStaticSurfToFbo(gl, false);
  }
#endif

  if (0 > surfaceID || (uint32_t)surfaceID >= gl->surfaceCount)
    return;
  if (gl->surfaceTexture[surfaceID] == 0)
    return;

#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (!s_deferredGuiCapturing && surfaceID == s_deferredGuiSurfId &&
      surfaceID >= 0 && angleDeg == 0.0f &&
      renderer->runner != nullptr && renderer->runner->inGuiPass &&
      renderer->runner->guiPassDirectToHost &&
      renderer->runner->guiPassW > 0 && renderer->runner->guiPassH > 0) {
    if (s_deferredGuiQuadCount > 0 && alpha > 0.0f) {
      flushBatch(gl);
      int32_t guiW = renderer->runner->guiPassW;
      int32_t guiH = renderer->runner->guiPassH;
      int32_t portX = renderer->runner->guiPassPortX;
      int32_t portY = renderer->runner->guiPassPortY;
      int32_t portW = renderer->runner->guiPassPortW;
      int32_t portH = renderer->runner->guiPassPortH;
      float scaleX = (float)portW / (float)guiW;
      float scaleY = (float)portH / (float)guiH;
      float clipW = (float)s_deferredGuiSurfW * fabsf(xscale);
      float clipH = (float)s_deferredGuiSurfH * fabsf(yscale);
      int32_t sx = portX + (int32_t)(x * scaleX);
      int32_t sw = (int32_t)(clipW * scaleX + 0.5f);
      int32_t sh = (int32_t)(clipH * scaleY + 0.5f);
      int32_t sy = portY + portH - (int32_t)((y + clipH) * scaleY + 0.5f);
      if (sx < portX) { sw -= (portX - sx); sx = portX; }
      if (sy < portY) { sh -= (portY - sy); sy = portY; }
      if (sx + sw > portX + portW) sw = portX + portW - sx;
      if (sy + sh > portY + portH) sh = portY + portH - sy;
      if (sw > 0 && sh > 0) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(sx, sy, sw, sh);
        for (int32_t i = 0; i < s_deferredGuiQuadCount; ++i) {
          const DeferredGuiQuad *q = &s_deferredGuiQuads[i];
          emitTexturedQuad(
              gl, q->texId,
              x + q->x0 * xscale, y + q->y0 * yscale,
              x + q->x1 * xscale, y + q->y1 * yscale,
              x + q->x2 * xscale, y + q->y2 * yscale,
              x + q->x3 * xscale, y + q->y3 * yscale,
              q->u0, q->v0, q->u1, q->v1,
              q->r0, q->g0, q->b0, q->r1, q->g1, q->b1,
              q->r2, q->g2, q->b2, q->r3, q->g3, q->b3,
              q->alpha * alpha);
        }
        flushBatch(gl);
        glScissor(portX, portY, portW, portH);
      }
    }
    return;
  }
#endif

  GLuint texId = gl->surfaceTexture[surfaceID];
  int32_t texW = gl->surfaceWidth[surfaceID];
  int32_t texH = gl->surfaceHeight[surfaceID];

  if (0 > srcWidth) {
    srcLeft = 0;
    srcTop = 0;
    srcWidth = texW;
    srcHeight = texH;
  }

  float u0 = (float)srcLeft / (float)texW;
  float v0 = (float)srcTop / (float)texH;
  float u1 = (float)(srcLeft + srcWidth) / (float)texW;
  float v1 = (float)(srcTop + srcHeight) / (float)texH;

  float localX1 = (float)srcWidth;
  float localY1 = (float)srcHeight;

  drawTexture(gl, texId, x, y, 0.0f, 0.0f, localX1, localY1, u0, v0, u1, v1,
              xscale, yscale, angleDeg, color, alpha);
}

static void glDrawSurfaceTiled(Renderer *renderer, int32_t surfaceID, float x,
                               float y, float xscale, float yscale, float roomW,
                               float roomH, uint32_t color, float alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (s_staticSurfRecActive) {
    pt19_flushStaticSurfToFbo(gl, false);
  }
#endif

  if (0 > surfaceID || (uint32_t)surfaceID >= gl->surfaceCount)
    return;
  if (gl->surfaceTexture[surfaceID] == 0)
    return;

  GLuint texId = gl->surfaceTexture[surfaceID];
  int32_t texW = gl->surfaceWidth[surfaceID];
  int32_t texH = gl->surfaceHeight[surfaceID];

  float tileW = (float)texW * fabsf(xscale);
  float tileH = (float)texH * fabsf(yscale);

  drawTiled(gl, texId, x, y, tileW, tileH, true, true, roomW, roomH, 0.0f,
            xscale * (float)texW, 0.0f, yscale * (float)texH, 0.0f, 0.0f, 1.0f,
            1.0f, color, alpha);
}

#ifdef PLATFORM_VITA
static bool vitaReclaimBc3Payload(void *context) {
  GLRenderer *gl = context;
  int slot = -1;
  for (int i = 0; i < PIZZA_BC3_RAM_SLOTS; ++i) {
    if (!gl->textureBc3Ram[i])
      continue;
    if (slot < 0 || gl->textureBc3RamFrame[i] < gl->textureBc3RamFrame[slot])
      slot = i;
  }
  if (slot < 0)
    return false;
  char line[128];
  snprintf(line, sizeof(line),
           "BC3_CACHE reclaim page=%u bytes=%u reason=surface_capture_pressure",
           gl->textureBc3RamPage[slot], gl->textureBc3RamBytes[slot]);
  vitaModernLog(line);
  free(gl->textureBc3Ram[slot]);
  gl->textureBc3Ram[slot] = NULL;
  gl->textureBc3RamBytes[slot] = 0;
  return true;
}
#endif

static int32_t glCreateSpriteFromSurface(Renderer *renderer, int32_t surfaceID,
                                         int32_t x, int32_t y, int32_t w,
                                         int32_t h, bool removeback,
                                         bool smooth, int32_t xorig,
                                         int32_t yorig) {
  // TODO: implement these
  (void)smooth;
  (void)removeback;
  GLRenderer *gl = (GLRenderer *)renderer;
  DataWin *dw = renderer->dataWin;

  if (0 >= w || 0 >= h)
    return -1;
  if (0 > surfaceID || (uint32_t)surfaceID >= gl->surfaceCount)
    return -1;
  if (gl->surfaces[surfaceID] == 0)
    return -1;
  if ((size_t)w > SIZE_MAX / 4U / (size_t)h)
    return -1;
  size_t captureBytes = (size_t)w * (size_t)h * 4U;
#ifdef PLATFORM_VITA
  uint64_t captureBegin = sceKernelGetProcessTimeWide();
  uint8_t *pixels = PizzaOptionalAllocation_allocate(captureBytes, malloc,
                                                     vitaReclaimBc3Payload, gl);
#else
  uint8_t *pixels =
      PizzaOptionalAllocation_allocate(captureBytes, malloc, NULL, NULL);
#endif
  if (!pixels) {
#ifdef PLATFORM_VITA
    vitaModernLog("SURFACE_CAPTURE allocation_failed recoverable=1");
#endif
    return -1;
  }

  // Flush any pending draws before reading pixels
  flushBatch(gl);
#ifdef PLATFORM_VITA
  {
    char sline[96];
    snprintf(sline, sizeof(sline), "SURFACE_CAPTURE begin id=%d size=%dx%d",
             surfaceID, w, h);
    vitaModernLog(sline);
  }
#endif

  GLint previousFramebuffer = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
  while (glGetError() != GL_NO_ERROR) {
  }
  glBindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[surfaceID]);

  glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
  GLenum captureError = glGetError();
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)previousFramebuffer);
  if (captureError != GL_NO_ERROR) {
    free(pixels);
#ifdef PLATFORM_VITA
    vitaModernLog("SURFACE_CAPTURE read_failed recoverable=1");
#endif
    return -1;
  }

  // Create a new GL texture from the captured pixels
  GLuint newTexId;
  glGenTextures(1, &newTexId);
  glBindTexture(GL_TEXTURE_2D, newTexId);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE,
               pixels);
  if (glGetError() != GL_NO_ERROR) {
    glDeleteTextures(1, &newTexId);
    free(pixels);
#ifdef PLATFORM_VITA
    vitaModernLog("SURFACE_CAPTURE upload_failed recoverable=1");
#endif
    return -1;
  }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

  free(pixels);
#ifdef PLATFORM_VITA
  char captureLine[160];
  snprintf(captureLine, sizeof(captureLine),
           "SURFACE_CAPTURE bytes=%llu elapsed_us=%llu size=%dx%d",
           (unsigned long long)captureBytes,
           (unsigned long long)(sceKernelGetProcessTimeWide() - captureBegin),
           w, h);
  vitaModernLog(captureLine);
#endif

  // Find or allocate slots for texture page, TPAG, and sprite
  uint32_t pageId = findOrAllocTexturePageSlot(gl);
  gl->glTextures[pageId] = newTexId;
  gl->textureWidths[pageId] = w;
  gl->textureHeights[pageId] = h;
  gl->textureLoaded[pageId] = true;

  uint32_t tpagIndex = findOrAllocTpagSlot(dw, gl->originalTpagCount);
  TexturePageItem *tpag = &dw->tpag.items[tpagIndex];
  tpag->sourceX = 0;
  tpag->sourceY = 0;
  tpag->sourceWidth = (uint16_t)w;
  tpag->sourceHeight = (uint16_t)h;
  tpag->targetX = 0;
  tpag->targetY = 0;
  tpag->targetWidth = (uint16_t)w;
  tpag->targetHeight = (uint16_t)h;
  tpag->boundingWidth = (uint16_t)w;
  tpag->boundingHeight = (uint16_t)h;
  tpag->texturePageId = (int16_t)pageId;

  uint32_t spriteIndex = DataWin_allocSpriteSlot(dw, gl->originalSpriteCount);
  Sprite *sprite = &dw->sprt.sprites[spriteIndex];
  // name was set by DataWin_allocSpriteSlot ("__newsprite<N>"); don't
  // overwrite it here
  sprite->width = (uint32_t)w;
  sprite->height = (uint32_t)h;
  sprite->originX = xorig;
  sprite->originY = yorig;
  sprite->textureCount = 1;
  sprite->tpagIndices = (int32_t *)safeMalloc(sizeof(int32_t));
  sprite->tpagIndices[0] = (int32_t)tpagIndex;
  sprite->maskCount = 0;
  sprite->masks = nullptr;

  fprintf(stderr,
          "GL: Created dynamic sprite %u (%dx%d) from surface %d at (%d,%d)\n",
          spriteIndex, w, h, surfaceID, x, y);
  return (int32_t)spriteIndex;
}

static void glDeleteSprite(Renderer *renderer, int32_t spriteIndex) {
  GLRenderer *gl = (GLRenderer *)renderer;
  DataWin *dw = renderer->dataWin;

  if (0 > spriteIndex || dw->sprt.count <= (uint32_t)spriteIndex)
    return;

  // Refuse to delete original data.win sprites
  if (gl->originalSpriteCount > (uint32_t)spriteIndex) {
    fprintf(stderr, "GL: Cannot delete data.win sprite %d\n", spriteIndex);
    return;
  }

  Sprite *sprite = &dw->sprt.sprites[spriteIndex];
  if (sprite->textureCount == 0)
    return; // already deleted

  // Clean up GL texture and TPAG entries owned by this sprite.
  // Slots with index >= originalTpagCount are dynamically allocated and ours
  // to free.
  repeat(sprite->textureCount, i) {
    int32_t tpagIdx = sprite->tpagIndices[i];
    if (tpagIdx >= 0 && (uint32_t)tpagIdx >= gl->originalTpagCount) {
      TexturePageItem *tpag = &dw->tpag.items[tpagIdx];
      int16_t pageId = tpag->texturePageId;
      if (pageId >= 0 && gl->textureCount > (uint32_t)pageId) {
        glDeleteTextures(1, &gl->glTextures[pageId]);
        gl->glTextures[pageId] = 0;
      }
      // Mark TPAG slot as free for reuse
      tpag->texturePageId = -1;
    }
  }

  // Clear the sprite entry so it won't be drawn and can be reused. Preserve
  // `name` across the memset: the slot is still in sprt.count and must keep a
  // valid string for asset_get_index / name lookups.
  free(sprite->tpagIndices);
  const char *keepName = sprite->name;
  memset(sprite, 0, sizeof(Sprite));
  sprite->name = keepName;

  fprintf(stderr, "GL: Deleted sprite %d\n", spriteIndex);
}

static BlendFactors glGpuGetBlendFactors(Renderer *renderer) {
  GLRenderer *gl = (GLRenderer *)renderer;
  return (BlendFactors){gl->currentSFactor, gl->currentDFactor,
                        gl->currentSFactorAlpha, gl->currentDFactorAlpha};
}

static int32_t glGpuGetBlendMode(Renderer *renderer) {
  GLRenderer *gl = (GLRenderer *)renderer;
  return gl->currentBlendMode;
}

static void glGpuSetBlendMode(Renderer *renderer, int32_t mode) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (s_staticSurfRecActive && mode != bm_normal) {
    pt19_flushStaticSurfToFbo(gl, false);
  }
#endif
  flushBatch(gl);

  gl->currentBlendMode = mode;
  gl->currentSFactor = GLCommon_blendModeToSFactor(mode);
  gl->currentDFactor = GLCommon_blendModeToDFactor(mode);
  gl->currentSFactorAlpha = gl->currentSFactor;
  gl->currentDFactorAlpha = gl->currentDFactor;

  glBlendEquation(GLCommon_blendModeToEquation(mode));
  glBlendFunc(gl->currentSFactor, gl->currentDFactor);
}

static void glGpuSetBlendModeExt(Renderer *renderer, int32_t sfactor,
                                 int32_t dfactor, int32_t sfactor_alpha,
                                 int32_t dfactor_alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (s_staticSurfRecActive) {
    pt19_flushStaticSurfToFbo(gl, false);
  }
#endif
  flushBatch(gl);
  gl->currentBlendMode = bm_complex;
  gl->currentSFactor = sfactor;
  gl->currentDFactor = dfactor;
  gl->currentSFactorAlpha = sfactor_alpha;
  gl->currentDFactorAlpha = dfactor_alpha;

  glBlendFuncSeparate(GLCommon_blendFactorToGL(sfactor),
                      GLCommon_blendFactorToGL(dfactor),
                      GLCommon_blendFactorToGL(sfactor_alpha),
                      GLCommon_blendFactorToGL(dfactor_alpha));
}

static void glGpuSetBlendEnable(Renderer *renderer, bool enable) {
#if defined(PLATFORM_VITA) && defined(PIZZA_19_PLUS)
  if (s_staticSurfRecActive) {
    pt19_flushStaticSurfToFbo((GLRenderer *)renderer, false);
  }
#endif
  flushBatch((GLRenderer *)renderer);
  enable ? glEnable(GL_BLEND) : glDisable(GL_BLEND);
}

static bool glGpuGetBlendEnable(Renderer *renderer) {
  (void)renderer;
  return glIsEnabled(GL_BLEND);
}

static void glGpuSetAlphaTestEnable(Renderer *renderer, bool enable) {
  GLRenderer *gl = (GLRenderer *)renderer;
  if (gl->alphaTestEnable == enable)
    return;
  flushBatch(gl);
  gl->alphaTestEnable = enable;
  glShaderSettingsRefresh(renderer);
}

static void glGpuSetAlphaTestRef(Renderer *renderer, uint8_t ref) {
  GLRenderer *gl = (GLRenderer *)renderer;
  float refF = ref / 255.0f;
  if (gl->alphaTestRef == refF)
    return;
  flushBatch(gl);
  gl->alphaTestRef = refF;
  glShaderSettingsRefresh(renderer);
}

static void glGpuSetColorWriteEnable(Renderer *renderer, bool red, bool green,
                                     bool blue, bool alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;
  flushBatch(gl);
  gl->colorWriteR = red;
  gl->colorWriteG = green;
  gl->colorWriteB = blue;
  gl->colorWriteA = alpha;
  glColorMask(red, green, blue, alpha);
}

static void glGpuGetColorWriteEnable(Renderer *renderer, bool *red, bool *green,
                                     bool *blue, bool *alpha) {
  GLRenderer *gl = (GLRenderer *)renderer;
  *red = gl->colorWriteR;
  *green = gl->colorWriteG;
  *blue = gl->colorWriteB;
  *alpha = gl->colorWriteA;
}

static void glGpuSetFog(Renderer *renderer, bool enable, uint32_t color) {
  GLRenderer *gl = (GLRenderer *)renderer;
  if (gl->fogEnable == enable && gl->fogColor == color)
    return;
  flushBatch(gl);
  gl->fogEnable = enable;
  gl->fogColor = color;
  glShaderSettingsRefresh(renderer);
}

static int32_t glShaderGetUniform(Renderer *renderer, int32_t shaderIndex,
                                  char *uniform) {
  GLRenderer *gl = (GLRenderer *)renderer;
  if (shaderIndex < 0 || (uint32_t)shaderIndex >= gl->gmlShaderCount)
    return -1;
  GMLShader *shader = &gl->gmlShaders[shaderIndex];
  repeat(shader->uniformCount, b) {
    if (strcmp(shader->uniforms[b].name, uniform) == 0)
      return b;
  }
#if defined(WOH_VITA)
  if (shaderIndex == s_wohPalShaderIndex && uniform != nullptr) {
    if (strcmp(uniform, "texel_size") == 0)
      return 0x10001;
    if (strcmp(uniform, "palette_UVs") == 0)
      return 0x10002;
    if (strcmp(uniform, "palette_index") == 0)
      return 0x10003;
  }
#endif
  return -1;
}

static int32_t glShaderGetSamplerIndex(Renderer *renderer, int32_t shaderIndex,
                                       char *uniform) {
  GLRenderer *gl = (GLRenderer *)renderer;
  if (shaderIndex < 0 || (uint32_t)shaderIndex >= gl->gmlShaderCount)
    return -1;
  GMLShader *shader = &gl->gmlShaders[shaderIndex];

  repeat(shader->uniformCount, b) {
    if (strcmp(shader->uniforms[b].name, uniform) == 0) {
      return shader->uniforms[b].samplerSlot;
    }
  }

#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY) || defined(PIZZA_DEMO_2021) || \
    defined(PIZZA_19_PLUS) || defined(WOH_VITA)
  if (uniform != nullptr && strcmp(uniform, "palette_texture") == 0) {
    return 1;
  }
#endif

  fprintf(stderr, "GL: Sampler Index %s not found for shader %d!\n", uniform,
          shaderIndex);
  return -1;
}

static void glShaderSetUniformF(Renderer *renderer, int32_t handle,
                                MAYBE_UNUSED int32_t count, float value1,
                                float value2, float value3, float value4) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(WOH_VITA)
  if (handle >= 0x10001 && handle <= 0x10003) {
    if (handle == 0x10001) {
      return; /* texel_size unused by uniform palette shader */
    }
    if (handle == 0x10002) {
      s_wohPalLastUvY = value2;
      return;
    }
    /* handle == 0x10003: palette_index -> select exact RGB table & upload u_pal0..u_pal4 */
    if (renderer->currentShader != s_wohPalShaderIndex ||
        s_wohPalShaderIndex < 0) {
      return;
    }
    int32_t tableIdx = 0;
    if (s_wohPalTables[1].valid &&
        s_wohPalLastUvY >= s_wohPalTables[1].uvYMin &&
        s_wohPalLastUvY <= s_wohPalTables[1].uvYMax) {
      tableIdx = 1;
    } else if (!s_wohPalTables[0].valid && s_wohPalTables[1].valid) {
      tableIdx = 1;
    }
    WohPaletteTable *tbl = &s_wohPalTables[tableIdx];
    if (!tbl->valid || tbl->count <= 0) {
      return;
    }
    int32_t idx = (int32_t)floorf(value1 + 0.5f);
    if (idx < 0)
      idx = 0;
    if (idx >= tbl->count)
      idx = tbl->count - 1;
    if (s_wohPalAppliedOnProgram && tableIdx == s_wohPalLastTable &&
        idx == s_wohPalLastIndex) {
      return;
    }
    flushBatch(gl);
    for (int r = 0; r < 5; ++r) {
      if (s_wohPalUniformLoc[r] >= 0) {
        glUniform3fv(s_wohPalUniformLoc[r], 1, tbl->rgb[idx][r]);
      }
    }
    s_wohPalLastTable = tableIdx;
    s_wohPalLastIndex = idx;
    s_wohPalAppliedOnProgram = true;
    return;
  }
#endif
  flushBatch(gl);

  if (handle >= 0 && renderer->currentShader >= 0 &&
      (uint32_t)renderer->currentShader < gl->gmlShaderCount) {
    GMLShader *shader = &gl->gmlShaders[renderer->currentShader];
    if ((uint32_t)handle >= shader->uniformCount)
      return;
    GLShaderUniform uniform = shader->uniforms[handle];

#ifdef PIZZA_SAGE_2019
    if (uniform.name && strcmp(uniform.name, "palette_index") == 0) {
      static int paletteSeen = 0;
      if (value1 >= 0.0f && value1 < 16.0f) {
        int bit = 1 << (int)value1;
        if (!(paletteSeen & bit)) {
          char line[96];
          snprintf(line, sizeof(line), "SAGE_PALETTE index=%.0f uniform=%d",
                   value1, uniform.location);
          vitaModernLog(line);
          paletteSeen |= bit;
        }
      }
    }
#endif
    if (uniform.type == GL_FLOAT) {
      glUniform1f(uniform.location, value1);
    } else if (uniform.type == GL_FLOAT_VEC2) {
      glUniform2f(uniform.location, value1, value2);
    } else if (uniform.type == GL_FLOAT_VEC3) {
      glUniform3f(uniform.location, value1, value2, value3);
    } else if (uniform.type == GL_FLOAT_VEC4) {
      glUniform4f(uniform.location, value1, value2, value3, value4);
    }
  }
}

static void glShaderSetUniformFArray(Renderer *renderer, int32_t handle,
                                     float *values, uint32_t count) {
  GLRenderer *gl = (GLRenderer *)renderer;
  flushBatch(gl);

  if (handle >= 0 && renderer->currentShader >= 0 &&
      (uint32_t)renderer->currentShader < gl->gmlShaderCount) {
    GMLShader *shader = &gl->gmlShaders[renderer->currentShader];
    if ((uint32_t)handle >= shader->uniformCount)
      return;
    GLShaderUniform uniform = shader->uniforms[handle];

    if (uniform.type == GL_FLOAT)
      glUniform1fv(uniform.location, count, values);
    else if (uniform.type == GL_FLOAT_VEC2)
      glUniform2fv(uniform.location, count / 2, values);
    else if (uniform.type == GL_FLOAT_VEC3)
      glUniform3fv(uniform.location, count / 3, values);
    else if (uniform.type == GL_FLOAT_VEC4)
      glUniform4fv(uniform.location, count / 4, values);
    else if (uniform.type == GL_FLOAT_MAT4)
      glUniformMatrix4fv(uniform.location, count / 16, GL_FALSE, values);
    else if (uniform.type == GL_FLOAT_MAT3)
      glUniformMatrix3fv(uniform.location, count / 9, GL_FALSE, values);
    else if (uniform.type == GL_FLOAT_MAT2)
      glUniformMatrix2fv(uniform.location, count / 4, GL_FALSE, values);
  }
}

static void glShaderSetUniformI(Renderer *renderer, int32_t handle,
                                MAYBE_UNUSED int32_t count, int32_t value1,
                                int32_t value2, int32_t value3,
                                int32_t value4) {
  GLRenderer *gl = (GLRenderer *)renderer;
  flushBatch(gl);

  if (handle >= 0 && renderer->currentShader >= 0 &&
      (uint32_t)renderer->currentShader < gl->gmlShaderCount) {
    GMLShader *shader = &gl->gmlShaders[renderer->currentShader];
    if ((uint32_t)handle >= shader->uniformCount)
      return;
    GLShaderUniform uniform = shader->uniforms[handle];

    if (uniform.type == GL_INT)
      glUniform1i(uniform.location, value1);
    else if (uniform.type == GL_INT_VEC2)
      glUniform2i(uniform.location, value1, value2);
    else if (uniform.type == GL_INT_VEC3)
      glUniform3i(uniform.location, value1, value2, value3);
    else if (uniform.type == GL_INT_VEC4)
      glUniform4i(uniform.location, value1, value2, value3, value4);
  }
}

static uint32_t glSpriteGetTexture(Renderer *renderer, int32_t tpagIndex) {
  GLRenderer *gl = (GLRenderer *)renderer;
  TexturePageItem *tpag;
  GLuint texId;
  int32_t texW, texH;
  if (!resolveSpriteTexture(gl, tpagIndex, &tpag, &texId, &texW, &texH))
    return 0;
  return (uint32_t)(tpagIndex + 1);
}

// Decode a texture handle produced by glSpriteGetTexture (sprite/tpag) or
// glSurfaceGetTexture (surface) back into its GL id and pixel size. *outTpag
// is set to NULL for surface handles (no tpag sub-region). Returns false for
// the 0
// ("no texture") handle or an unresolvable one.
static bool glResolveTextureHandle(GLRenderer *gl, uint32_t texHandle,
                                   TexturePageItem **outTpag, GLuint *outTexId,
                                   int32_t *outTexW, int32_t *outTexH) {
  if (outTexId)
    *outTexId = gl->whiteTexture;
  if (outTexW)
    *outTexW = 1;
  if (outTexH)
    *outTexH = 1;
  if (outTpag)
    *outTpag = nullptr;
  if (texHandle == 0)
    return false;
  if (texHandle & GL_SURFACE_TEXTURE_FLAG) {
    uint32_t sid = texHandle & ~GL_SURFACE_TEXTURE_FLAG;
    if (sid >= gl->surfaceCount || gl->surfaceTexture[sid] == 0)
      return false;
    if (outTpag)
      *outTpag = nullptr;
    if (outTexId)
      *outTexId = gl->surfaceTexture[sid];
    if (outTexW)
      *outTexW = gl->surfaceWidth[sid];
    if (outTexH)
      *outTexH = gl->surfaceHeight[sid];
    return true;
  }
  return resolveSpriteTexture(gl, (int32_t)texHandle - 1, outTpag, outTexId,
                              outTexW, outTexH);
}

// surface_get_texture: returns a handle that
// texture_get_texel_*/texture_get_uvs/texture_set_stage resolve.
static uint32_t glSurfaceGetTexture(Renderer *renderer, int32_t surfaceID) {
  GLRenderer *gl = (GLRenderer *)renderer;
  if (surfaceID < 0 || (uint32_t)surfaceID >= gl->surfaceCount)
    return 0;
  if (gl->surfaceTexture[surfaceID] == 0)
    return 0;
  return GL_SURFACE_TEXTURE_FLAG | (uint32_t)surfaceID;
}

static void glTextureSetStage(Renderer *renderer, int32_t slot,
                              uint32_t texHandle) {
  GLRenderer *gl = (GLRenderer *)renderer;
#if defined(WOH_VITA)
  if (slot > 0) {
    return; /* palette_texture is served via uniform registers u_pal0..u_pal4 */
  }
#endif
  flushBatch(gl);
  if (slot < 0) {
    fprintf(stderr, "GL: Invalid Texture Stage\n");
    return;
  }
#if defined(PIZZA_HARDOWEEN_TEXTURE_POLICY) || defined(PIZZA_DEMO_2021)
  if (slot > 0) {
    return;
  }
#elif defined(PIZZA_19_PLUS)
  if (slot > 0) {
    // Only skip palette_texture binding on shd_pal_swapper (uses u_pal uniforms).
    // Allow s_Pattern (slot 1) to bind for shd_pizzaclone and shd_pattern.
    int32_t curShd = gl->base.currentShader;
    if (curShd >= 0 && gl->base.dataWin != nullptr &&
        (uint32_t)curShd < gl->base.dataWin->shdr.count) {
      const char *shdName = gl->base.dataWin->shdr.shaders[curShd].name;
      if (shdName != nullptr &&
          (strcmp(shdName, "shd_pal_swapper") == 0 ||
           strcmp(shdName, "shd_pal_premultiply") == 0)) {
        return;
      }
    }
  }
#endif
  TexturePageItem *tpag = nullptr;
  GLuint texID = gl->whiteTexture;
  int32_t texW = 1, texH = 1;
  glResolveTextureHandle(gl, texHandle, &tpag, &texID, &texW, &texH);
  if (texID == 0) {
    texID = gl->whiteTexture;
  }
  if (slot == 0) {
    gl->currentTextureId = texID;
  }
  if (slot >= MAX_TEXTURE_STAGES) {
    fprintf(stderr, "GL: Texture Stage Higher Than Max\n");
    return;
  }
  glActiveTexture(GL_TEXTURE0 + slot);
  glBindTexture(GL_TEXTURE_2D, texID);
#if defined(PLATFORM_VITA)
  if (vglGetTexDataPointer(GL_TEXTURE_2D) == nullptr) {
    static int stageNullLogs = 0;
    if (stageNullLogs < 16) {
      stageNullLogs++;
      char sLine[128];
      snprintf(sLine, sizeof(sLine), "STAGE_NULL_TEX slot=%d handle=%u tex=%u",
               slot, (unsigned)texHandle, (unsigned)texID);
      vitaModernLog(sLine);
    }
    glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
  }
#endif
  glActiveTexture(GL_TEXTURE0);
}

// Look up a texture's pixel size from the renderer's own tables.
MAYBE_UNUSED static bool lookupTextureSize(GLRenderer *gl, uint32_t texID,
                                           int32_t *outW, int32_t *outH) {
  repeat(gl->textureCount, i) {
    if (gl->textureLoaded[i] && gl->glTextures[i] == (GLuint)texID) {
      *outW = gl->textureWidths[i];
      *outH = gl->textureHeights[i];
      return true;
    }
  }

  repeat(gl->textureCount, i) {
    if (gl->surfaceTexture[i] == (GLuint)texID) {
      *outW = gl->surfaceWidth[i];
      *outH = gl->surfaceHeight[i];
      return true;
    }
  }

  return false;
}

static float glTextureGetTexelWidth(Renderer *renderer, uint32_t texHandle) {
  GLRenderer *gl = (GLRenderer *)renderer;
  TexturePageItem *tpag;
  GLuint texId;
  int32_t width = 0, height = 0;
  if (!glResolveTextureHandle(gl, texHandle, &tpag, &texId, &width, &height) ||
      0 >= width)
    return 1.0f;
  return 1.0f / (float)width;
}

static float glTextureGetTexelHeight(Renderer *renderer, uint32_t texHandle) {
  GLRenderer *gl = (GLRenderer *)renderer;
  TexturePageItem *tpag;
  GLuint texId;
  int32_t width = 0, height = 0;
  if (!glResolveTextureHandle(gl, texHandle, &tpag, &texId, &width, &height) ||
      0 >= height)
    return 1.0f;
  return 1.0f / (float)height;
}

static bool glTextureGetUVs(Renderer *renderer, uint32_t texHandle,
                            float *outUVs) {
  GLRenderer *gl = (GLRenderer *)renderer;
  TexturePageItem *tpag;
  GLuint texId;
  int32_t width = 0, height = 0;
  if (!glResolveTextureHandle(gl, texHandle, &tpag, &texId, &width, &height) ||
      0 >= width || 0 >= height)
    return false;
  // Surface handles cover the whole texture (no tpag sub-region).
  if (tpag == nullptr) {
    outUVs[0] = 0.0f;
    outUVs[1] = 0.0f;
    outUVs[2] = 1.0f;
    outUVs[3] = 1.0f;
    return true;
  }
  float divW = 1.0f / (float)width;
  float divH = 1.0f / (float)height;
  outUVs[0] = (float)tpag->sourceX * divW;                  // left
  outUVs[1] = (float)tpag->sourceY * divH;                  // top
  outUVs[2] = outUVs[0] + (float)tpag->sourceWidth * divW;  // right
  outUVs[3] = outUVs[1] + (float)tpag->sourceHeight * divH; // bottom
  return true;
}

static bool glShaderIsCompiled(Renderer *renderer, int32_t shaderID) {
  GLRenderer *gl = (GLRenderer *)renderer;
  DataWin *dw = gl->base.dataWin;
  if (0 > shaderID || (uint32_t)shaderID >= dw->shdr.count)
    return false;
  return gl->gmlShaders[shaderID].compiled;
}

static bool glShadersSupported(void) { return true; }

static void glSetMatrix(Renderer *renderer, int32_t matrixType,
                        Matrix4f matrix) {
  GLRenderer *gl = (GLRenderer *)renderer;
  flushBatch(gl);
  renderer->gmlMatrices[matrixType] = matrix;
  // yeah just recalculate everything when we change a matrix
  // TODO LATR: only allow these 3 to be changed directly, other ones should
  // only be allowed to be calculated by the rest of the function
  Matrix4f world = renderer->gmlMatrices[MATRIX_WORLD];
  Matrix4f view = renderer->gmlMatrices[MATRIX_VIEW];
  Matrix4f projection = renderer->gmlMatrices[MATRIX_PROJECTION];

  Matrix4f worldView;
  Matrix4f_multiply(&worldView, &view, &world);

  Matrix4f worldViewProjection;
  Matrix4f_multiply(&worldViewProjection, &projection, &worldView);

  renderer->gmlMatrices[MATRIX_WORLD_VIEW] = worldView;
  renderer->gmlMatrices[MATRIX_WORLD_VIEW_PROJECTION] = worldViewProjection;

  glShaderSettingsRefresh(renderer);
}

// ===[ Vtable ]===

static RendererVtable glVtable;

// ===[ Public API ]===

Renderer *GLRenderer_create(void) {
  GLRenderer *gl = (GLRenderer *)safeCalloc(1, sizeof(GLRenderer));
  gl->base.vtable = &glVtable;
  glVtable.init = glInit;
  glVtable.destroy = glDestroy;
  glVtable.beginFrame = glBeginFrame;
  glVtable.endFrameInit = glEndFrameInit;
  glVtable.endFrameEnd = glEndFrameEnd;
  glVtable.beginView = glBeginView;
  glVtable.endView = glEndView;
  glVtable.applyProjection = glApplyProjection;
  glVtable.beginGUI = glBeginGUI;
  glVtable.setGuiProjection = glSetGuiProjection;
  glVtable.endGUI = glEndGUI;
  glVtable.drawSprite = glDrawSprite;
  glVtable.drawSpritePos = glDrawSpritePos;
  glVtable.drawSpritePart = glDrawSpritePart;
  glVtable.drawTileLayer = glDrawTileLayer;
  glVtable.drawRectangle = glDrawRectangle;
  glVtable.drawRectangleColor = glDrawRectangleColor;
  glVtable.drawLine = glDrawLine;
  glVtable.drawLineColor = glDrawLineColor;
  glVtable.drawTriangle = glDrawTriangle;
  glVtable.drawText = glDrawText;
  glVtable.drawTextColor = glDrawTextColor;
  glVtable.flush = glRendererFlush;
  glVtable.clearScreen = glClearScreen;
  glVtable.createSpriteFromSurface = glCreateSpriteFromSurface;
  glVtable.deleteSprite = glDeleteSprite;
  glVtable.gpuGetBlendFactors = glGpuGetBlendFactors;
  glVtable.gpuGetBlendMode = glGpuGetBlendMode;
  glVtable.gpuSetBlendMode = glGpuSetBlendMode;
  glVtable.gpuSetBlendModeExt = glGpuSetBlendModeExt;
  glVtable.gpuSetBlendEnable = glGpuSetBlendEnable;
  glVtable.gpuSetAlphaTestEnable = glGpuSetAlphaTestEnable;
  glVtable.gpuSetAlphaTestRef = glGpuSetAlphaTestRef;
  glVtable.gpuSetColorWriteEnable = glGpuSetColorWriteEnable;
  glVtable.gpuGetColorWriteEnable = glGpuGetColorWriteEnable;
  glVtable.gpuSetFog = glGpuSetFog;
  glVtable.gpuGetBlendEnable = glGpuGetBlendEnable;
  glVtable.drawTile = nullptr;
  glVtable.drawSpriteTiled = glDrawSpriteTiled;
  glVtable.drawMaskedTiledSprite = glDrawMaskedTiledSprite;
  glVtable.createSurface = glCreateSurface;
  glVtable.surfaceExists = glSurfaceExists;
  glVtable.setRenderTarget = glSetRenderTarget;
  glVtable.ensureApplicationSurface = glEnsureApplicationSurface;
  glVtable.surfaceCopy = glSurfaceCopy;
  glVtable.surfaceGetPixels = glSurfaceGetPixels;
  glVtable.getSurfaceWidth = glGetSurfaceWidth;
  glVtable.getSurfaceHeight = glGetSurfaceHeight;
  glVtable.drawSurface = glDrawSurface;
  glVtable.drawSurfaceTiled = glDrawSurfaceTiled;
  glVtable.surfaceResize = glSurfaceResize;
  glVtable.surfaceFree = glSurfaceFree;
  glVtable.gpuSetShader = glGpuSetShader,
  glVtable.gpuResetShader = glGpuResetShader,
  glVtable.shaderGetUniform = glShaderGetUniform,
  glVtable.shaderSetUniformF = glShaderSetUniformF,
  glVtable.shaderSetUniformFArray = glShaderSetUniformFArray,
  glVtable.shaderSetUniformI = glShaderSetUniformI,
  glVtable.spriteGetTexture = glSpriteGetTexture,
  glVtable.surfaceGetTexture = glSurfaceGetTexture,
  glVtable.textureGetTexelWidth = glTextureGetTexelWidth,
  glVtable.textureGetTexelHeight = glTextureGetTexelHeight,
  glVtable.textureGetUVs = glTextureGetUVs,
  glVtable.shaderGetSamplerIndex = glShaderGetSamplerIndex,
  glVtable.textureSetStage = glTextureSetStage,
  glVtable.shaderIsCompiled = glShaderIsCompiled,
  glVtable.shadersSupported = glShadersSupported,
  glVtable.setMatrix = glSetMatrix,

  gl->base.drawColor = 0xFFFFFF; // white (BGR)
  gl->base.drawAlpha = 1.0f;
  gl->base.drawFont = -1;
  gl->base.drawHalign = 0;
  gl->base.drawValign = 0;
  gl->base.circlePrecision = 24;
  gl->base.currentShader = -1;
  gl->base.cameraCurrent = 0;
  return (Renderer *)gl;
}
